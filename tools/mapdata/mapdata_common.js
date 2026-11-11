'use strict';
// Shared helpers for the mapdata tools: CRC32 (IEEE, zlib), PNG writer, the two asset
// formats (docs/pergament-rework.md section 7.2) and their validating parsers.

const fs = require('fs');
const zlib = require('zlib');

const kWorldSize = 10240;
const kShroudMagic = 'EMSHRD02';
const kHeightMagic = 'EMHGT001';
const kHeaderSize = 32;
const kFlagNorthUp = 1;
const kAllowedSizes = [640, 1280, 2560];
const kLevelOutside = 15;

const crcTable = (() => {
    const t = new Uint32Array(256);
    for (let n = 0; n < 256; n++) {
        let c = n;
        for (let k = 0; k < 8; k++) c = c & 1 ? 0xedb88320 ^ (c >>> 1) : c >>> 1;
        t[n] = c >>> 0;
    }
    return t;
})();

function crc32(buffer, seed = 0) {
    let c = (seed ^ 0xffffffff) >>> 0;
    for (let i = 0; i < buffer.length; i++) c = crcTable[(c ^ buffer[i]) & 255] ^ (c >>> 8);
    return (c ^ 0xffffffff) >>> 0;
}

function writePng(file, width, height, channels, pixels) {
    const colorType = { 1: 0, 3: 2, 4: 6 }[channels];
    if (colorType === undefined) throw new Error('png: channels must be 1, 3 or 4');
    const stride = width * channels;
    const raw = Buffer.alloc((stride + 1) * height);
    for (let y = 0; y < height; y++) {
        raw[y * (stride + 1)] = 0;
        Buffer.from(pixels.buffer, pixels.byteOffset + y * stride, stride).copy(raw, y * (stride + 1) + 1);
    }
    const chunk = (type, data) => {
        const len = Buffer.alloc(4);
        len.writeUInt32BE(data.length);
        const body = Buffer.concat([Buffer.from(type, 'latin1'), data]);
        const crc = Buffer.alloc(4);
        crc.writeUInt32BE(crc32(body));
        return Buffer.concat([len, body, crc]);
    };
    const ihdr = Buffer.alloc(13);
    ihdr.writeUInt32BE(width, 0);
    ihdr.writeUInt32BE(height, 4);
    ihdr[8] = 8;
    ihdr[9] = colorType;
    fs.writeFileSync(file, Buffer.concat([
        Buffer.from([137, 80, 78, 71, 13, 10, 26, 10]),
        chunk('IHDR', ihdr),
        chunk('IDAT', zlib.deflateSync(raw, { level: 6 })),
        chunk('IEND', Buffer.alloc(0)),
    ]));
}

function buildShroudFile(size, level, edge) {
    if (level.length !== size * size || edge.length !== size * size) throw new Error('shroud plane size mismatch');
    const payload = Buffer.concat([Buffer.from(level), Buffer.from(edge)]);
    const header = Buffer.alloc(kHeaderSize);
    header.write(kShroudMagic, 0, 'latin1');
    header.writeUInt32LE(size, 8);
    header.writeUInt32LE(size, 12);
    header.writeFloatLE(kWorldSize, 16);
    header.writeUInt32LE(2, 20);
    header.writeUInt32LE(kFlagNorthUp, 24);
    header.writeUInt32LE(crc32(payload), 28);
    return Buffer.concat([header, payload]);
}

function buildHeightFile(size, values) {
    if (values.length !== size * size) throw new Error('height plane size mismatch');
    let minValue = 65535;
    let maxValue = 0;
    for (const v of values) {
        if (v < minValue) minValue = v;
        if (v > maxValue) maxValue = v;
    }
    const payload = Buffer.alloc(size * size * 2);
    for (let i = 0; i < values.length; i++) payload.writeUInt16LE(values[i], i * 2);
    const header = Buffer.alloc(kHeaderSize);
    header.write(kHeightMagic, 0, 'latin1');
    header.writeUInt32LE(size, 8);
    header.writeUInt32LE(size, 12);
    header.writeFloatLE(kWorldSize, 16);
    header.writeUInt16LE(minValue, 20);
    header.writeUInt16LE(maxValue, 22);
    header.writeUInt32LE(kFlagNorthUp, 24);
    header.writeUInt32LE(crc32(payload), 28);
    return { file: Buffer.concat([header, payload]), minValue, maxValue };
}

// Mirrors MinimapLayers::LoadShroudLayer (same checks, same order of messages).
function parseShroudFile(buffer) {
    if (buffer.length < kHeaderSize) throw new Error('file too small');
    if (buffer.toString('latin1', 0, 8) !== kShroudMagic) throw new Error('bad magic');
    const size = buffer.readUInt32LE(8);
    if (buffer.readUInt32LE(12) !== size || !kAllowedSizes.includes(size)) throw new Error('unsupported size ' + size);
    if (buffer.readFloatLE(16) !== kWorldSize) throw new Error('world size is not 10240');
    if (buffer.readUInt32LE(20) !== 2) throw new Error('plane count is not 2');
    if (!(buffer.readUInt32LE(24) & kFlagNorthUp)) throw new Error('rows are not north-up');
    if (buffer.length !== kHeaderSize + 2 * size * size) throw new Error('file size mismatch');
    const payload = buffer.subarray(kHeaderSize);
    if (crc32(payload) !== buffer.readUInt32LE(28)) throw new Error('crc mismatch');
    const level = payload.subarray(0, size * size);
    const edge = payload.subarray(size * size);
    for (const v of level) if (v > 10 && v !== kLevelOutside) throw new Error('invalid level ' + v);
    return { size, level, edge };
}

function parseHeightFile(buffer) {
    if (buffer.length < kHeaderSize) throw new Error('file too small');
    if (buffer.toString('latin1', 0, 8) !== kHeightMagic) throw new Error('bad magic');
    const size = buffer.readUInt32LE(8);
    if (buffer.readUInt32LE(12) !== size || !kAllowedSizes.includes(size)) throw new Error('unsupported size ' + size);
    if (buffer.readFloatLE(16) !== kWorldSize) throw new Error('world size is not 10240');
    if (!(buffer.readUInt32LE(24) & kFlagNorthUp)) throw new Error('rows are not north-up');
    if (buffer.length !== kHeaderSize + 2 * size * size) throw new Error('file size mismatch');
    const payload = buffer.subarray(kHeaderSize);
    if (crc32(payload) !== buffer.readUInt32LE(28)) throw new Error('crc mismatch');
    const values = new Uint16Array(size * size);
    let minValue = 65535;
    let maxValue = 0;
    for (let i = 0; i < values.length; i++) {
        const v = payload.readUInt16LE(i * 2);
        values[i] = v;
        if (v < minValue) minValue = v;
        if (v > maxValue) maxValue = v;
    }
    if (minValue !== buffer.readUInt16LE(20) || maxValue !== buffer.readUInt16LE(22)) throw new Error('min/max mismatch');
    return { size, values, minValue, maxValue };
}

module.exports = {
    kWorldSize,
    kShroudMagic,
    kHeightMagic,
    kHeaderSize,
    kAllowedSizes,
    kLevelOutside,
    crc32,
    writePng,
    buildShroudFile,
    buildHeightFile,
    parseShroudFile,
    parseHeightFile,
};
