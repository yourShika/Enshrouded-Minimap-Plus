'use strict';
// Renders the map texture (embervale_realmap_1280/1024/512.rgba) from the extracted height
// layer and records it in embervale_mapdata.json. Run it after extract_mapdata.js, which
// writes a new manifest without these entries:
//
//   node tools/mapdata/render_realmap.js --assets assets [--out <dir>]
//
// No game files are read. The look (palette by height, hillshade from the north-west, darker
// iso-lines) was fitted once to the first realmap (commit 49b7fc1), whose tool is not known;
// it showed an older world. It is neither that renderer nor the game's map shader. The
// constants are fixed and only + - * / and sqrt are used, so the same heights always give the
// same bytes and verify_mapdata.js can compare them.

const fs = require('fs');
const path = require('path');
const common = require('./mapdata_common.js');
const kfcReader = require('./kfc_reader.js');

const kTool = 'tools/mapdata/render_realmap.js';
const kRecipe = 1;                   // raise it whenever a constant or a formula below changes
const kSize = 1280;                  // rendered; the other sizes are box-filtered from it
const kSizes = [1280, 1024, 512];
const kManifestName = 'embervale_mapdata.json';
const kHeightName = 'embervale_height_1280.u16';

// [height, r, g, b]: ground colour before shading, linear in between, clamped outside.
const kPalette = [
    [9088, 30, 26, 34], [9344, 31, 28, 34], [9600, 33, 30, 34], [9856, 38, 34, 38], [10112, 42, 37, 38],
    [10368, 43, 38, 38], [10624, 45, 42, 39], [10880, 49, 45, 42], [11136, 50, 46, 42], [11392, 51, 47, 43],
    [11648, 57, 52, 45], [11904, 59, 56, 46], [12160, 60, 59, 47], [12416, 61, 61, 48], [12672, 62, 63, 48],
    [12928, 64, 65, 50], [13184, 65, 67, 50], [13440, 66, 71, 51], [13696, 68, 74, 52], [13952, 68, 74, 52],
    [14208, 72, 77, 54], [14464, 74, 79, 57], [14720, 76, 82, 58], [14976, 76, 82, 57], [15232, 75, 81, 57],
    [15488, 75, 82, 58], [15744, 78, 87, 60], [16000, 79, 89, 60], [16256, 79, 90, 60], [16512, 80, 91, 61],
    [16768, 81, 92, 62], [17024, 81, 93, 62], [17280, 85, 97, 64], [17536, 86, 99, 65], [17792, 85, 97, 64],
    [18048, 82, 94, 63], [18304, 90, 101, 68], [18560, 86, 96, 65], [18816, 85, 94, 65], [18944, 87, 96, 68],
    [19968, 92, 99, 72], [20992, 97, 102, 78], [22016, 101, 104, 82], [23040, 110, 111, 88], [24064, 116, 115, 92],
    [25088, 126, 124, 100], [26112, 135, 131, 107], [27136, 149, 143, 117], [28160, 161, 156, 126], [29184, 178, 172, 140],
    [30208, 190, 182, 149], [31232, 186, 178, 146], [32256, 199, 188, 154],
];
// Light direction (x east, y south, z up): azimuth 124.1 degrees north-west, elevation 36.
const kLight = [-0.453896, -0.669829, 0.587629];
const kSlopeScale = 0.003875;        // half the height difference of both neighbours -> slope
const kShadeStrength = 0.425;
const kShadeMin = 0.4258;
const kShadeMax = 1.3;
const kLineStep = 585;               // raw height units between two iso-lines
const kLineOffset = 450;
const kLineShade = 0.8;

function paletteAt(height, channel) {
    if (height <= kPalette[0][0]) return kPalette[0][channel];
    for (let i = 1; i < kPalette.length; i++) {
        const [h1] = kPalette[i];
        if (height > h1) continue;
        const [h0] = kPalette[i - 1];
        const t = (height - h0) / (h1 - h0);
        return kPalette[i - 1][channel] * (1 - t) + kPalette[i][channel] * t;
    }
    return kPalette[kPalette.length - 1][channel];
}

function renderBase(heights) {
    const n = kSize;
    if (heights.length !== n * n) throw new Error(`the height layer must be ${n}x${n}`);
    const line = (height) => Math.floor((height - kLineOffset) / kLineStep);
    const out = Buffer.alloc(n * n * 4, 255);
    for (let y = 0; y < n; y++) {
        const up = Math.max(0, y - 1) * n, down = Math.min(n - 1, y + 1) * n;
        for (let x = 0; x < n; x++) {
            const i = y * n + x;
            const left = y * n + Math.max(0, x - 1), right = y * n + Math.min(n - 1, x + 1);
            const nx = -(heights[right] - heights[left]) / 2 * kSlopeScale;
            const ny = -(heights[down + x] - heights[up + x]) / 2 * kSlopeScale;
            const light = (nx * kLight[0] + ny * kLight[1] + kLight[2]) / Math.sqrt(nx * nx + ny * ny + 1);
            let shade = Math.min(kShadeMax, Math.max(kShadeMin, 1 + kShadeStrength * (light - kLight[2])));
            const here = line(heights[i]);
            if (here !== line(heights[right]) || here !== line(heights[down + x])) shade *= kLineShade;
            for (let c = 0; c < 3; c++) out[i * 4 + c] = Math.min(255, Math.round(paletteAt(heights[i], c + 1) * shade));
        }
    }
    return out;
}

// Area average in whole numbers: a source texel is `unit` wide, a target texel `span`.
function boxFilter(source, size, target) {
    const gcd = (a, b) => (b ? gcd(b, a % b) : a);
    const unit = target / gcd(size, target), span = size / gcd(size, target);
    const out = Buffer.alloc(target * target * 4, 255);
    const weights = [];                  // per target index: [source index, weight]
    for (let t = 0; t < target; t++) {
        const row = [];
        for (let s = Math.floor(t * span / unit); s * unit < (t + 1) * span; s++)
            row.push([s, Math.min((s + 1) * unit, (t + 1) * span) - Math.max(s * unit, t * span)]);
        weights.push(row);
    }
    for (let y = 0; y < target; y++) {
        for (let x = 0; x < target; x++) {
            for (let c = 0; c < 3; c++) {
                let sum = 0;
                for (const [sy, wy] of weights[y]) {
                    for (const [sx, wx] of weights[x]) sum += source[(sy * size + sx) * 4 + c] * wy * wx;
                }
                out[(y * target + x) * 4 + c] = Math.round(sum / (span * span));
            }
        }
    }
    return out;
}

const fileName = (size) => `embervale_realmap_${size}.rgba`;
const hex = (value) => '0x' + value.toString(16).padStart(8, '0');

// [{ name, size, data }], largest first.
function renderAll(heights) {
    const base = renderBase(heights);
    return kSizes.map((size) => ({ name: fileName(size), size, data: size === kSize ? base : boxFilter(base, kSize, size) }));
}

function manifestEntry(rendered, heightFile) {
    return {
        tool: kTool,
        recipe: kRecipe,
        heightPayloadCrc32: hex(heightFile.readUInt32LE(28)),
        files: rendered.map((f) => ({ name: f.name, size: f.size, bytes: f.data.length, crc32: hex(common.crc32(f.data)) })),
    };
}

function main() {
    const args = {};
    for (let i = 2; i < process.argv.length; i += 2) {
        const key = process.argv[i], value = process.argv[i + 1];
        if ((key !== '--assets' && key !== '--out') || value === undefined)
            throw new Error('usage: render_realmap.js --assets <dir> [--out <dir>]');
        args[key.slice(2)] = path.resolve(value);
    }
    if (!args.assets) throw new Error('usage: render_realmap.js --assets <dir> [--out <dir>]');
    const outDir = args.out || args.assets;
    kfcReader.assertOutsideSteam(outDir, '--out');

    const heightFile = fs.readFileSync(path.join(args.assets, kHeightName));
    const height = common.parseHeightFile(heightFile);
    const manifest = JSON.parse(fs.readFileSync(path.join(args.assets, kManifestName), 'utf8'));
    const source = manifest.files.find((f) => f.name === kHeightName);
    if (!source || source.crc32 !== hex(common.crc32(heightFile)))
        throw new Error(`${kHeightName} is not the one in ${kManifestName}; run extract_mapdata.js first`);

    const rendered = renderAll(height.values);
    manifest.realmap = manifestEntry(rendered, heightFile);
    const outputs = [...rendered, { name: kManifestName, data: Buffer.from(JSON.stringify(manifest, null, 2) + '\n') }];
    fs.mkdirSync(outDir, { recursive: true });
    const temporary = (f) => path.join(outDir, f.name + '.tmp');
    try {
        for (const f of outputs) fs.writeFileSync(temporary(f), f.data);
    } catch (error) {
        for (const f of outputs) fs.rmSync(temporary(f), { force: true });
        throw error;
    }
    for (const f of outputs) fs.renameSync(temporary(f), path.join(outDir, f.name));
    for (const f of manifest.realmap.files) console.log(`wrote ${path.join(outDir, f.name)} (${f.bytes} bytes, crc ${f.crc32})`);
    console.log(`updated ${path.join(outDir, kManifestName)}`);
}

module.exports = { renderAll, manifestEntry };

if (require.main === module) {
    try {
        main();
    } catch (error) {
        console.error('render_realmap failed: ' + error.message);
        process.exitCode = 1;
    }
}
