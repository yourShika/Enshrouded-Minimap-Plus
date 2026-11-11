'use strict';
// Offline, read-only extractor for the Pergament map layers (docs/pergament-rework.md section 7).
//
//   node tools/mapdata/extract_mapdata.js --game "<Enshrouded folder>"
//        --out assets --cache <scratch>\mapdata\cache [--size 1280] [--preview <dir>] [--realmap <rgba>]
//
// Source: the in-game world map resource (UiMapResource GUID 01bcbd07-...): the
// "_map_shader_parameters_baseHeight" texture and the 10x10 "FogZone(x,y)" BC5 tiles
// (R = distance to the zone border, G = shroud level). Writes
//   embervale_shroud_<N>.bin  (EMSHRD02: level plane + edge plane)
//   embervale_height_<H>.u16  (EMHGT001: raw baseHeight)
//   embervale_mapdata.json    (provenance, CRCs, level histogram)
// Game files are only opened for reading. Outputs go to *.tmp first and are renamed only
// after every step succeeded, so a failed run never leaves a partial asset behind.

const fs = require('fs');
const path = require('path');
const kfcReader = require('./kfc_reader.js');
const common = require('./mapdata_common.js');

const kUiMapGuid = '01bcbd07-bdbf-41c0-9999-5d58fb1a3aa1';
const kTypeUiMapResource = 3775288814;
const kTypeUiTextureResource = 4192758167;
const kHeightName = '_map_shader_parameters_baseHeight';
const kFogZonePattern = /^FogZone\((\d+),(\d+)\)$/;
const kFormatR16Unorm = 70;    // Vulkan VkFormat numbering
const kFormatBc5Unorm = 141;
const kTileTexels = 1024;      // one FogZone texel = one world unit
const kSourceOutside = 16;     // G value of the area outside the playable world
const pendingTemporaries = [];

function usage(message) {
    if (message) console.error('error: ' + message);
    console.error('usage: node extract_mapdata.js --game <Enshrouded dir> --out <dir> [--cache <dir>] [--size 640|1280|2560] [--preview <dir>] [--realmap <rgba>]');
    process.exit(2);
}

function parseArgs(argv) {
    const args = { size: 1280 };
    for (let i = 0; i < argv.length; i++) {
        const key = argv[i];
        const value = () => {
            if (i + 1 >= argv.length) usage('missing value for ' + key);
            return argv[++i];
        };
        if (key === '--game') args.game = value();
        else if (key === '--out') args.out = value();
        else if (key === '--cache') args.cache = value();
        else if (key === '--size') args.size = Number(value());
        else if (key === '--preview') args.preview = value();
        else if (key === '--realmap') args.realmap = value();
        else usage('unknown argument ' + key);
    }
    if (!args.game || !args.out) usage();
    if (!common.kAllowedSizes.includes(args.size)) usage('--size must be one of ' + common.kAllowedSizes.join(', '));
    return args;
}

// UiTextureResource descriptor: {ContentHash data @0, BlobString debugName @0x20 (rel, len),
// uint2 size @0x28, TextureType @0x30, PixelFormat @0x31, levelCount @0x32, isTiled @0x33}.
function parseTextureDescriptor(bytes, resource) {
    if (bytes.length < 0x34) throw new Error(`texture descriptor part ${resource.part} too small (${bytes.length})`);
    const nameAt = 0x20 + bytes.readUInt32LE(0x20);
    const nameLength = bytes.readUInt32LE(0x24);
    if (nameAt + nameLength > bytes.length) throw new Error(`texture descriptor part ${resource.part} has a bad debug name`);
    return {
        part: resource.part,
        name: bytes.toString('latin1', nameAt, nameAt + nameLength),
        contentHash: Buffer.from(bytes.subarray(0, 16)),
        contentSize: bytes.readUInt32LE(0),
        width: bytes.readUInt32LE(0x28),
        height: bytes.readUInt32LE(0x2c),
        textureType: bytes[0x30],
        format: bytes[0x31],
        levels: bytes[0x32],
        tiled: bytes[0x33],
    };
}

function requireTexture(texture, format, width, height, bytes) {
    const problems = [];
    if (texture.format !== format) problems.push(`format ${texture.format} != ${format}`);
    if (texture.width !== width || texture.height !== height) problems.push(`size ${texture.width}x${texture.height} != ${width}x${height}`);
    if (texture.levels !== 1) problems.push(`levelCount ${texture.levels} != 1`);
    if (texture.tiled !== 0) problems.push('texture is tiled');
    if (texture.contentSize !== bytes) problems.push(`content size ${texture.contentSize} != ${bytes}`);
    if (problems.length) throw new Error(`${texture.name}: ${problems.join(', ')}`);
}

// One BC4 block (8 bytes) -> 4x4 texels of an image with the given stride.
function decodeBc4Block(src, offset, dst, stride, x0, y0) {
    const a0 = src[offset];
    const a1 = src[offset + 1];
    const palette = [a0, a1, 0, 0, 0, 0, 0, 0];
    if (a0 > a1) {
        for (let i = 1; i < 7; i++) palette[i + 1] = Math.round(((7 - i) * a0 + i * a1) / 7);
    } else {
        for (let i = 1; i < 5; i++) palette[i + 1] = Math.round(((5 - i) * a0 + i * a1) / 5);
        palette[6] = 0;
        palette[7] = 255;
    }
    const lo = src[offset + 2] | (src[offset + 3] << 8) | (src[offset + 4] << 16);
    const hi = src[offset + 5] | (src[offset + 6] << 8) | (src[offset + 7] << 16);
    for (let i = 0; i < 16; i++) {
        const index = i < 8 ? (lo >> (3 * i)) & 7 : (hi >> (3 * (i - 8))) & 7;
        dst[(y0 + (i >> 2)) * stride + x0 + (i & 3)] = palette[index];
    }
}

// BC5 = two BC4 blocks per 4x4 (R then G).
function decodeBc5(raw, size) {
    const red = new Uint8Array(size * size);
    const green = new Uint8Array(size * size);
    const blocks = size / 4;
    for (let by = 0; by < blocks; by++) {
        for (let bx = 0; bx < blocks; bx++) {
            const o = (by * blocks + bx) * 16;
            decodeBc4Block(raw, o, red, size, bx * 4, by * 4);
            decodeBc4Block(raw, o + 8, green, size, bx * 4, by * 4);
        }
    }
    return { red, green };
}

function mapSourceLevel(g) {
    return g === kSourceOutside ? common.kLevelOutside : Math.min(g, 10);
}

function main() {
    const args = parseArgs(process.argv.slice(2));
    const game = path.resolve(args.game);
    const outDir = path.resolve(args.out);
    kfcReader.assertWritableOutsideGame(game, outDir, '--out');
    if (args.cache) kfcReader.assertWritableOutsideGame(game, args.cache, '--cache');
    if (args.preview) kfcReader.assertWritableOutsideGame(game, args.preview, '--preview');
    if (args.preview && kfcReader.isInside(args.preview, outDir))
        throw new Error('--preview must not be inside the asset folder');

    const kfc = kfcReader.openKfc(game);
    console.log(`kfc version: ${kfc.version}`);
    console.log(`kfc tables: ${kfc.resources.length} resources, ${kfc.contents.size} contents, ${kfc.chunks.length} zstd chunks, ${kfc.dats.length} dat files`);
    const started = Date.now();
    kfc.resourceData(args.cache ? path.resolve(args.cache) : undefined);
    console.log(`resource blob: ${kfc.decompressedSize} bytes (${Date.now() - started} ms)`);

    // 1. UiMapResource -> tile count and world size.
    const mapParts = kfc.findResources(kUiMapGuid, kTypeUiMapResource);
    if (mapParts.length !== 1) throw new Error(`expected 1 UiMapResource for ${kUiMapGuid}, found ${mapParts.length}`);
    const mapBytes = kfc.resourceBytes(mapParts[0]);
    if (mapBytes.length < 8) throw new Error('UiMapResource is too small');
    const tilesX = mapBytes.readUInt32LE(0);
    const tilesY = mapBytes.readUInt32LE(4);
    if (tilesX !== tilesY || kTileTexels * tilesX !== common.kWorldSize)
        throw new Error(`UiMapResource tileCount ${tilesX}x${tilesY} does not give world size ${common.kWorldSize}`);
    console.log(`UiMapResource: tileCount ${tilesX}x${tilesY}, world ${kTileTexels * tilesX}`);

    // 2. Texture descriptors, looked up by debug name (part indices may move between builds).
    const textures = kfc.findResources(kUiMapGuid, kTypeUiTextureResource)
        .map((r) => parseTextureDescriptor(kfc.resourceBytes(r), r));
    const heightTextures = textures.filter((t) => t.name === kHeightName);
    if (heightTextures.length !== 1) throw new Error(`expected 1 ${kHeightName}, found ${heightTextures.length}`);
    const heightTexture = heightTextures[0];
    const heightSize = heightTexture.width;
    if (!common.kAllowedSizes.includes(heightSize)) throw new Error(`${kHeightName} size ${heightSize} is not supported`);
    requireTexture(heightTexture, kFormatR16Unorm, heightSize, heightSize, heightSize * heightSize * 2);
    const heightRaw = kfc.readContent(kfc.contentLocation(heightTexture.contentHash), heightTexture.contentSize);
    const heightValues = new Uint16Array(heightSize * heightSize);
    for (let i = 0; i < heightValues.length; i++) heightValues[i] = heightRaw.readUInt16LE(i * 2);
    const height = common.buildHeightFile(heightSize, heightValues);
    console.log(`${kHeightName}: ${heightSize}x${heightSize} R16_UNORM, min ${height.minValue}, max ${height.maxValue}`);

    // 3. FogZone tiles -> level (mode, ties to the higher level) and edge (rounded mean).
    const size = args.size;
    const perTile = size / tilesX;
    const step = kTileTexels / perTile;
    if (!Number.isInteger(perTile) || !Number.isInteger(step)) throw new Error(`--size ${size} does not divide the ${tilesX} tiles evenly`);
    const level = new Uint8Array(size * size);
    const edge = new Uint8Array(size * size);
    const seen = new Set();
    const unexpected = {};
    const check2560 = new Array(17).fill(0); // investigation comparison: 2560^2 grid, R > 128
    const counts = new Uint32Array(16);
    for (const texture of textures) {
        const match = kFogZonePattern.exec(texture.name);
        if (!match) continue;
        const tx = Number(match[1]);
        const ty = Number(match[2]);
        if (tx >= tilesX || ty >= tilesY) throw new Error(`${texture.name} lies outside the ${tilesX}x${tilesY} tile grid`);
        if (seen.has(tx + ',' + ty)) throw new Error(`duplicate ${texture.name}`);
        seen.add(tx + ',' + ty);
        requireTexture(texture, kFormatBc5Unorm, kTileTexels, kTileTexels, kTileTexels * kTileTexels);
        const raw = kfc.readContent(kfc.contentLocation(texture.contentHash), texture.contentSize);
        const { red, green } = decodeBc5(raw, kTileTexels);
        for (let i = 0; i < green.length; i++) {
            const g = green[i];
            if (g > 10 && g !== kSourceOutside) unexpected[g] = (unexpected[g] || 0) + 1;
        }
        for (let y = 0; y < kTileTexels; y += 4) {
            for (let x = 0; x < kTileTexels; x += 4) {
                const s = y * kTileTexels + x;
                if (red[s] > 128) check2560[green[s]] = (check2560[green[s]] || 0) + 1;
            }
        }
        // Tile (tx, ty) covers X [1024 tx, +1024), Z [1024 ty, +1024); texel row 0 is its north
        // edge, so tile rows are placed from the north.
        const rowBase = (tilesY - 1 - ty) * perTile;
        const colBase = tx * perTile;
        for (let oy = 0; oy < perTile; oy++) {
            for (let ox = 0; ox < perTile; ox++) {
                counts.fill(0);
                let sum = 0;
                for (let sy = 0; sy < step; sy++) {
                    const row = (oy * step + sy) * kTileTexels + ox * step;
                    for (let sx = 0; sx < step; sx++) {
                        counts[mapSourceLevel(green[row + sx])]++;
                        sum += red[row + sx];
                    }
                }
                let best = 0;
                for (let lv = 1; lv < 16; lv++) if (counts[lv] >= counts[best]) best = lv;
                const o = (rowBase + oy) * size + colBase + ox;
                level[o] = best;
                edge[o] = Math.round(sum / (step * step));
            }
        }
    }
    if (seen.size !== tilesX * tilesY) throw new Error(`found ${seen.size} FogZone tiles, expected ${tilesX * tilesY}`);
    const histogram = {};
    for (const v of level) histogram[v] = (histogram[v] || 0) + 1;
    console.log(`FogZone: ${seen.size} BC5 tiles decoded, output ${size}x${size} (${step}x${step} texels per output texel)`);
    console.log('level histogram (' + size + '^2): ' + Object.entries(histogram).map(([k, v]) => `L${k}=${v}`).join(' '));
    console.log('check histogram (2560^2, R>128): ' + check2560.map((v, i) => (v ? `G${i}=${v}` : null)).filter(Boolean).join(' '));
    if (Object.keys(unexpected).length)
        console.warn('warning: unexpected FogZone G values (mapped to level 10): ' + JSON.stringify(unexpected));

    // 4. Write *.tmp, then rename.
    const shroudFile = common.buildShroudFile(size, level, edge);
    const shroudName = `embervale_shroud_${size}.bin`;
    const heightName = `embervale_height_${heightSize}.u16`;
    const files = [
        { name: shroudName, data: shroudFile },
        { name: heightName, data: height.file },
    ];
    common.parseShroudFile(shroudFile); // self-check through the loader-equivalent parser
    common.parseHeightFile(height.file);
    const manifest = {
        kfcVersion: kfc.version,
        guid: kUiMapGuid,
        generatedUtc: new Date().toISOString(),
        tool: 'tools/mapdata/extract_mapdata.js',
        tileCount: [tilesX, tilesY],
        worldSize: common.kWorldSize,
        files: files.map((f) => ({
            name: f.name,
            bytes: f.data.length,
            crc32: '0x' + common.crc32(f.data).toString(16).padStart(8, '0'),
            payloadCrc32: '0x' + f.data.readUInt32LE(28).toString(16).padStart(8, '0'),
        })),
        levelHistogram: histogram,
        height: { size: heightSize, minValue: height.minValue, maxValue: height.maxValue },
        sourceCheckHistogram2560R128: Object.fromEntries(check2560.map((v, i) => [i, v]).filter(([, v]) => v)),
    };
    files.push({ name: 'embervale_mapdata.json', data: Buffer.from(JSON.stringify(manifest, null, 2) + '\n') });

    fs.mkdirSync(outDir, { recursive: true });
    for (const f of files) {
        const temporary = path.join(outDir, f.name + '.tmp');
        pendingTemporaries.push(temporary);
        fs.writeFileSync(temporary, f.data);
    }
    for (const f of files) fs.renameSync(path.join(outDir, f.name + '.tmp'), path.join(outDir, f.name));
    pendingTemporaries.length = 0;
    for (const f of manifest.files) console.log(`wrote ${path.join(outDir, f.name)} (${f.bytes} bytes, crc ${f.crc32})`);
    console.log(`wrote ${path.join(outDir, 'embervale_mapdata.json')}`);

    // 5. Optional previews (never into the asset folder).
    if (args.preview) {
        const verify = require('./verify_mapdata.js');
        const realmap = args.realmap || path.join(outDir, 'embervale_realmap_1280.rgba');
        verify.run({ assets: outDir, out: path.resolve(args.preview), realmap, shroudName, heightName });
    }
}

try {
    main();
} catch (error) {
    // Any failure before the renames leaves the existing assets untouched; drop the temporaries.
    for (const temporary of pendingTemporaries) {
        try { fs.unlinkSync(temporary); } catch (_) { /* already gone */ }
    }
    console.error('extract_mapdata failed: ' + error.message);
    process.exitCode = 1;
}
