'use strict';
// Read-only reader for Enshrouded's KFC4 pack directory (enshrouded.kfc), its zstd
// resource blob (enshrouded.kfc_resources) and the raw content in enshrouded_NNN.dat.
//
// The layout was worked out from the files (shroud investigation, build 26404966; also right for 27054636):
//   0x00 "KFC4"; every header field at 0x10..0x88 is {int32 rel, u32 count}, rel counted
//   from the field's own position.
//   0x10 version string (count = length)
//   0x18 dat files      16 B {u64 size, u64 count}
//   0x48 content keys   16 B ContentHash {u32 size, u32 h0, u32 h1, u32 h2}
//   0x50 content locs   16 B {u32 offset, u16 flags, u16 datIndex, u64 0}
//   0x60 resource keys  32 B {GUID (MS order) 16, u32 typeHash, u32 part, u64 0}
//   0x68 resource locs   8 B {u32 offset, u32 size} into the decompressed resource blob
//   0x88 zstd chunks    20 B {u32 compOffset, u32 alignedSize, u32 compSize, u32 decompOffset, u32 decompSize}
// Every game file is opened with flag 'r'; nothing is ever written next to the game.

const fs = require('fs');
const path = require('path');
const zlib = require('zlib');

const KFC_FILE = 'enshrouded.kfc';
const RESOURCES_FILE = 'enshrouded.kfc_resources';
const CACHE_FILE = 'kfc_resources.dec';
const CACHE_KEY_FILE = 'kfc_resources.dec.key.json';

const kFields = {
    version: { at: 0x10, entry: 1 },
    dats: { at: 0x18, entry: 16 },
    contentKeys: { at: 0x48, entry: 16 },
    contentLocations: { at: 0x50, entry: 16 },
    resourceKeys: { at: 0x60, entry: 32 },
    resourceLocations: { at: 0x68, entry: 8 },
    chunks: { at: 0x88, entry: 20 },
};

function fail(message) {
    throw new Error('[kfc] ' + message);
}

function readWholeFileReadOnly(file) {
    const fd = fs.openSync(file, 'r');
    try {
        const size = fs.fstatSync(fd).size;
        const buffer = Buffer.alloc(size);
        let done = 0;
        while (done < size) {
            const n = fs.readSync(fd, buffer, done, size - done, done);
            if (n <= 0) fail('short read on ' + file);
            done += n;
        }
        return buffer;
    } finally {
        fs.closeSync(fd);
    }
}

function readRangeReadOnly(file, offset, size) {
    const fd = fs.openSync(file, 'r');
    try {
        const fileSize = fs.fstatSync(fd).size;
        if (offset < 0 || size < 0 || offset + size > fileSize)
            fail(`range ${offset}+${size} outside ${path.basename(file)} (${fileSize} bytes)`);
        const buffer = Buffer.alloc(size);
        let done = 0;
        while (done < size) {
            const n = fs.readSync(fd, buffer, done, size - done, offset + done);
            if (n <= 0) fail('short read on ' + file);
            done += n;
        }
        return buffer;
    } finally {
        fs.closeSync(fd);
    }
}

// MS mixed-endian GUID bytes -> canonical lower-case string.
function guidString(bytes) {
    const hex = (b) => Buffer.from(b).toString('hex');
    const rev = (b) => Buffer.from(b).reverse();
    return hex(rev(bytes.subarray(0, 4))) + '-' + hex(rev(bytes.subarray(4, 6))) + '-' +
        hex(rev(bytes.subarray(6, 8))) + '-' + hex(bytes.subarray(8, 10)) + '-' + hex(bytes.subarray(10, 16));
}

// Resolves a path to its long, absolute, case-folded form (the parent chain may not exist yet).
function canonicalPath(p) {
    let current = path.resolve(p);
    const tail = [];
    for (;;) {
        try {
            const real = fs.realpathSync.native(current);
            return path.join(real, ...tail).toLowerCase();
        } catch (_) {
            const parent = path.dirname(current);
            if (parent === current) return path.resolve(p).toLowerCase();
            tail.unshift(path.basename(current));
            current = parent;
        }
    }
}

function isInside(child, parent) {
    const rel = path.relative(canonicalPath(parent), canonicalPath(child));
    return rel === '' || (!rel.startsWith('..') && !path.isAbsolute(rel));
}

// Output and cache folders must never be the game or a Steam folder.
function assertWritableOutsideGame(gameDir, target, label) {
    if (isInside(target, gameDir))
        fail(`refusing to write ${label} under the game folder: ${target}`);
    assertOutsideSteam(target, label);
}

function assertOutsideSteam(target, label) {
    const parts = canonicalPath(target).split(path.sep);
    if (parts.includes('steamapps') || parts.some((part) => part === 'steam'))
        fail(`refusing to write ${label} under a Steam folder: ${target}`);
}

function openKfc(gameDir) {
    const kfcPath = path.join(gameDir, KFC_FILE);
    const resourcesPath = path.join(gameDir, RESOURCES_FILE);
    if (!fs.existsSync(kfcPath)) fail('missing ' + kfcPath);
    if (!fs.existsSync(resourcesPath)) fail('missing ' + resourcesPath);

    const k = readWholeFileReadOnly(kfcPath);
    if (k.length < 0x90 || k.toString('latin1', 0, 4) !== 'KFC4')
        fail('not a KFC4 directory (magic ' + JSON.stringify(k.toString('latin1', 0, 4)) + ')');

    const field = {};
    for (const [name, spec] of Object.entries(kFields)) {
        const rel = k.readInt32LE(spec.at);
        const count = k.readUInt32LE(spec.at + 4);
        const abs = spec.at + rel;
        if (abs < 0x90 || abs + count * spec.entry > k.length)
            fail(`header field ${name} @0x${spec.at.toString(16)} out of range (abs 0x${abs.toString(16)}, count ${count})`);
        field[name] = { abs, count };
    }
    if (field.contentKeys.count !== field.contentLocations.count)
        fail('content key/location counts differ');
    if (field.resourceKeys.count !== field.resourceLocations.count)
        fail('resource key/location counts differ');
    if (field.chunks.count === 0 || field.dats.count === 0 || field.resourceKeys.count === 0)
        fail('empty KFC table');

    const version = k.toString('latin1', field.version.abs, field.version.abs + field.version.count);
    if (!/^[\x20-\x7e]+$/.test(version)) fail('version string is not printable');

    const dats = [];
    for (let i = 0; i < field.dats.count; i++) {
        const o = field.dats.abs + i * 16;
        dats.push({ index: i, size: Number(k.readBigUInt64LE(o)), count: Number(k.readBigUInt64LE(o + 8)) });
    }

    const contents = new Map(); // hex(ContentHash) -> location
    for (let i = 0; i < field.contentKeys.count; i++) {
        const ko = field.contentKeys.abs + i * 16;
        const lo = field.contentLocations.abs + i * 16;
        contents.set(k.toString('hex', ko, ko + 16), {
            index: i,
            size: k.readUInt32LE(ko),
            offset: k.readUInt32LE(lo),
            flags: k.readUInt16LE(lo + 4),
            dat: k.readUInt16LE(lo + 6),
            reserved: k.readBigUInt64LE(lo + 8),
        });
    }

    const resources = [];
    for (let i = 0; i < field.resourceKeys.count; i++) {
        const ko = field.resourceKeys.abs + i * 32;
        const lo = field.resourceLocations.abs + i * 8;
        resources.push({
            index: i,
            guid: guidString(k.subarray(ko, ko + 16)),
            type: k.readUInt32LE(ko + 16),
            part: k.readUInt32LE(ko + 20),
            offset: k.readUInt32LE(lo),
            size: k.readUInt32LE(lo + 4),
        });
    }

    const chunks = [];
    let expectedDecomp = 0;
    for (let i = 0; i < field.chunks.count; i++) {
        const o = field.chunks.abs + i * 20;
        const chunk = {
            compOffset: k.readUInt32LE(o),
            alignedSize: k.readUInt32LE(o + 4),
            compSize: k.readUInt32LE(o + 8),
            decompOffset: k.readUInt32LE(o + 12),
            decompSize: k.readUInt32LE(o + 16),
        };
        if (chunk.decompOffset !== expectedDecomp)
            fail(`zstd chunk ${i} decompOffset ${chunk.decompOffset} != ${expectedDecomp}`);
        if (chunk.compSize === 0 || chunk.compSize > chunk.alignedSize || chunk.decompSize === 0)
            fail(`zstd chunk ${i} has implausible sizes`);
        expectedDecomp += chunk.decompSize;
        chunks.push(chunk);
    }
    const resourcesSize = fs.statSync(resourcesPath).size;
    const lastChunk = chunks[chunks.length - 1];
    if (lastChunk.compOffset + lastChunk.compSize > resourcesSize)
        fail('zstd chunk table exceeds ' + RESOURCES_FILE);

    const kfc = {
        gameDir,
        kfcPath,
        resourcesPath,
        resourcesSize,
        version,
        dats,
        contents,
        resources,
        chunks,
        decompressedSize: expectedDecomp,
        _data: null,
    };
    kfc.resourceData = (cacheDir) => resourceData(kfc, cacheDir);
    kfc.contentLocation = (hash16) => contentLocation(kfc, hash16);
    kfc.readContent = (location, size) => readContent(gameDir, location, size, kfc);
    kfc.findResources = (guid, type) => resources.filter((r) => r.guid === guid && (type === undefined || r.type === type));
    kfc.resourceBytes = (resource) => resourceBytes(kfc, resource);
    return kfc;
}

function decompressAll(kfc) {
    if (typeof zlib.zstdDecompressSync !== 'function')
        fail('this Node has no zlib.zstdDecompressSync (need Node 22.15 or newer)');
    const fd = fs.openSync(kfc.resourcesPath, 'r');
    try {
        const out = Buffer.alloc(kfc.decompressedSize);
        kfc.chunks.forEach((chunk, i) => {
            const comp = Buffer.alloc(chunk.compSize);
            if (fs.readSync(fd, comp, 0, chunk.compSize, chunk.compOffset) !== chunk.compSize)
                fail(`short read of zstd chunk ${i}`);
            const plain = zlib.zstdDecompressSync(comp);
            if (plain.length !== chunk.decompSize)
                fail(`zstd chunk ${i} decompressed to ${plain.length}, expected ${chunk.decompSize}`);
            plain.copy(out, chunk.decompOffset);
        });
        return out;
    } finally {
        fs.closeSync(fd);
    }
}

// Decompressed kfc_resources. With cacheDir the blob is cached as <cacheDir>\kfc_resources.dec,
// keyed by the KFC version string and the source size, so a game update re-extracts it.
function resourceData(kfc, cacheDir) {
    if (kfc._data) return kfc._data;
    const key = { version: kfc.version, resourcesSize: kfc.resourcesSize, decompressedSize: kfc.decompressedSize };
    if (cacheDir) {
        assertWritableOutsideGame(kfc.gameDir, cacheDir, 'cache');
        const cacheFile = path.join(cacheDir, CACHE_FILE);
        const keyFile = path.join(cacheDir, CACHE_KEY_FILE);
        try {
            const stored = JSON.parse(fs.readFileSync(keyFile, 'utf8'));
            if (stored.version === key.version && stored.resourcesSize === key.resourcesSize &&
                stored.decompressedSize === key.decompressedSize && fs.statSync(cacheFile).size === key.decompressedSize) {
                kfc._data = fs.readFileSync(cacheFile);
                return kfc._data;
            }
        } catch (_) {
            // missing or stale cache: rebuild below
        }
        const data = decompressAll(kfc);
        fs.mkdirSync(cacheDir, { recursive: true });
        fs.writeFileSync(cacheFile + '.tmp', data);
        fs.renameSync(cacheFile + '.tmp', cacheFile);
        fs.writeFileSync(keyFile, JSON.stringify(key, null, 1));
        kfc._data = data;
        return data;
    }
    kfc._data = decompressAll(kfc);
    return kfc._data;
}

function resourceBytes(kfc, resource) {
    const data = resourceData(kfc);
    if (resource.offset + resource.size > data.length)
        fail(`resource ${resource.guid} part ${resource.part} outside the resource blob`);
    return data.subarray(resource.offset, resource.offset + resource.size);
}

function contentLocation(kfc, hash16) {
    const hex = Buffer.isBuffer(hash16) ? hash16.toString('hex') : String(hash16).toLowerCase();
    return kfc.contents.get(hex) || null;
}

// Raw content bytes. Only uncompressed content (flags 0) is supported; anything else is
// an error rather than a silent misread.
function readContent(gameDir, location, size, kfc) {
    if (!location) fail('content location missing');
    if (location.flags !== 0) fail(`content flags 0x${location.flags.toString(16)} (compressed content is not supported)`);
    if (location.reserved !== undefined && location.reserved !== 0n) fail('content location has unknown non-zero fields');
    if (size === undefined) size = location.size;
    if (size > location.size) fail(`content read of ${size} bytes exceeds its size ${location.size}`);
    if (kfc) {
        const dat = kfc.dats[location.dat];
        if (!dat) fail('content references dat ' + location.dat + ' outside the dat table');
        if (location.offset + size > dat.size) fail(`content ${location.offset}+${size} outside dat ${location.dat}`);
    }
    const file = path.join(gameDir, 'enshrouded_' + String(location.dat).padStart(3, '0') + '.dat');
    return readRangeReadOnly(file, location.offset, size);
}

module.exports = {
    openKfc,
    resourceData,
    contentLocation,
    readContent,
    guidString,
    canonicalPath,
    isInside,
    assertWritableOutsideGame,
    assertOutsideSteam,
};
