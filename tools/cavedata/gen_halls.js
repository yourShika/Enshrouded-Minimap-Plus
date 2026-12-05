'use strict';
// Hollow Halls ("Hallen der Erloschenen") boxes from the game's own data, for the minimap's cave detector.
// Developer tool, read-only on the game files, idle priority, no full decompression (only the zstd
// chunks that hold the two resources it needs).
//
// Source of the boxes (a type reflection dump of the 27093864 exe):
//   keen::SceneResource (type hash 0x2BC68EBE), the scene whose resetPlayersOutOfBounds.worldMax is 10240:
//     +0x88 resetPlayersOutOfBounds : SceneResetPlayersOutOfBounds (0x40)
//           +0x08 worldMin, +0x20 worldMax : WorldPosition (3 x int64, signed 32.32 fixed)
//           +0x38 playableAreas : BlobArray<ScenePlayableAreaBox> {u32 rel (from the field), u32 count}
//   keen::ScenePlayableAreaBox (0x38): +0x00 areaMin, +0x18 areaMax (WorldPosition), +0x30 flags
//     (SceneAreaFlagMask, bit 0 = BigDungeon), +0x34 mapMarkerId (LocaTagId).
// The game's own test (0xEB9700 on 27093864) ORs the flags of every box with min <= pos < max on all
// three axes (signed int64 compares). The region of a mapMarkerId comes from the quest journal
// (keen::JournalRegistryResource, type hash 0x60B5ED8A): entries {title, text, marker} LocaTagIds;
// the nearest region name in the loca text around the marker id names the hall.
//
// Usage:
//   node gen_halls.js --kfc-dir <folder with enshrouded.kfc + enshrouded.kfc_resources>
//        [--reader <kfc_reader.js, default ../mapdata/kfc_reader.js>] [--loca-de <loca bin> --loca-en <loca bin> | --game <game dir>]
//        [--out <folder>]   (writes halls.json, halls.tsv, cave_halls_table.h)
//        [--check <halls.json>]  (exit 1 if the boxes or ids differ from that file)
//        [--check-header <cave_halls_table.h>]  (exit 1 if its box rows or hall ids differ from the game data)
// The names in cave_halls_table.h are written with \x escapes: the C++ sources stay ASCII, so the
// compiler's code page cannot change them, and they reach the log as UTF-8.
// After every game update: --check and --check-header against the new data (docs/cave-detect.md).
const fs = require('fs'), os = require('os'), path = require('path'), zlib = require('zlib');
try { os.setPriority(0, os.constants.priority.PRIORITY_LOW); } catch (_) { }

const args = {};
for (let i = 2; i < process.argv.length; i += 2) args[process.argv[i].replace(/^--/, '')] = process.argv[i + 1];
if (!args['kfc-dir']) throw new Error('usage: --kfc-dir <dir> [--reader kfc_reader.js] [--loca-de f --loca-en f | --game dir] [--out dir] [--check halls.json]');
const reader = require(path.resolve(args.reader || path.join(__dirname, '../mapdata/kfc_reader.js')));
const kfc = reader.openKfc(path.resolve(args['kfc-dir']));

const kSceneResource = 0x2BC68EBE, kJournalRegistry = 0x60B5ED8A;
const kResetOffset = 0x88, kAreasField = kResetOffset + 0x38, kBoxStride = 0x38, kBigDungeon = 1;
const kFixed = 4294967296;

function resourceBytes(r, k = kfc) {
    const out = Buffer.alloc(r.size);
    const fd = fs.openSync(k.resourcesPath, 'r');
    try {
        for (const c of k.chunks) {
            const a = Math.max(c.decompOffset, r.offset), b = Math.min(c.decompOffset + c.decompSize, r.offset + r.size);
            if (a >= b) continue;
            const comp = Buffer.alloc(c.compSize);
            if (fs.readSync(fd, comp, 0, c.compSize, c.compOffset) !== c.compSize) throw new Error('short read');
            const plain = zlib.zstdDecompressSync(comp);
            if (plain.length !== c.decompSize) throw new Error('chunk size');
            plain.copy(out, a - r.offset, a - c.decompOffset, b - c.decompOffset);
        }
    } finally { fs.closeSync(fd); }
    return out;
}
const pos3 = (b, o) => [0, 1, 2].map(i => b.readBigInt64LE(o + 8 * i));

// ---- boxes ----
const scenes = kfc.resources.filter(r => r.type === kSceneResource);
let main = null, mainBytes = null;
for (const r of scenes) {
    const b = resourceBytes(r);
    if (b.length < kAreasField + 8) continue;
    const worldMax = pos3(b, kResetOffset + 0x20);
    if (Number(worldMax[0]) / kFixed === 10240 && Number(worldMax[2]) / kFixed === 10240) {
        if (main) throw new Error('two main-world SceneResources');
        main = r; mainBytes = b;
    }
}
if (!main) throw new Error('no SceneResource with worldMax 10240');
const rel = mainBytes.readUInt32LE(kAreasField), count = mainBytes.readUInt32LE(kAreasField + 4);
if (count === 0 || count > 256 || kAreasField + rel + count * kBoxStride > mainBytes.length) throw new Error('playableAreas out of range');
const boxes = [];
for (let i = 0; i < count; i++) {
    const o = kAreasField + rel + i * kBoxStride;
    const min = pos3(mainBytes, o), max = pos3(mainBytes, o + 0x18);
    const flags = mainBytes[o + 0x30], pad = mainBytes.readUIntLE(o + 0x31, 3), marker = mainBytes.readUInt32LE(o + 0x34);
    if (pad !== 0 || (flags & ~1) !== 0) throw new Error(`box ${i}: unexpected flags/pad ${flags}/${pad}`);
    for (let a = 0; a < 3; a++) if (!(min[a] < max[a])) throw new Error(`box ${i}: min >= max on axis ${a}`);
    boxes.push({ index: i, min: min.map(String), max: max.map(String), minWorld: min.map(v => Number(v) / kFixed),
        maxWorld: max.map(v => Number(v) / kFixed), flags, marker });
}

// ---- names ----
function loadLoca(file) {
    const b = Buffer.isBuffer(file) ? file : fs.readFileSync(file);
    const n = b.readUInt32LE(4), m = new Map();
    for (let i = 0; i < n; i++) { const e = 8 + 24 * i; const s = e + 4 + b.readInt32LE(e + 4); m.set(b.readUInt32LE(e), b.toString('utf8', s, s + b.readUInt32LE(e + 8))); }
    return m;
}
let de = null, en = null;
if (args['loca-de'] && args['loca-en']) { de = loadLoca(args['loca-de']); en = loadLoca(args['loca-en']); }
else if (args.game) {
    // Loca package 163bb0a2-dc73-428b-b01a-a11e2eff947c: {u32 language, u32 ?, ContentHash} entries;
    // language 3 = German, 1 = English. Reads the .dat read-only.
    const g = reader.openKfc(path.resolve(args.game));
    const r = g.findResources('163bb0a2-dc73-428b-b01a-a11e2eff947c')[0];
    if (!r) throw new Error('loca package not found');
    const b = resourceBytes(r, g);
    for (let i = 8; i + 16 <= b.length; i += 4) {
        const loc = g.contents.get(b.toString('hex', i, i + 16)); if (!loc) continue;
        const lang = b.readUInt32LE(i - 8);
        if (lang === 3) de = loadLoca(g.readContent(loc, loc.size));
        if (lang === 1) en = loadLoca(g.readContent(loc, loc.size));
    }
}
const kRegions = [
    { key: 'grassland', en: 'Springlands', de: 'Hochweiden', re: /Springlands/ },
    { key: 'deepforest', en: 'Revelwood', de: 'Düsterdickicht', re: /Revelwood/ },
    { key: 'steppes', en: 'Nomad Highlands', de: 'Nomaden-Anhöhen', re: /Nomad Highlands/ },
    { key: 'desert', en: 'Kindlewastes', de: 'Ödland', re: /Kindlewastes/ },
    { key: 'coldheights', en: 'Albaneve Summits', de: 'Albapracht-Gipfel', re: /Albaneve/ },
    { key: 'wetlands', en: 'Veilwater Basin', de: 'Wogschimmer-Grund', re: /Veilwater/ },
];
const journal = kfc.resources.find(r => r.type === kJournalRegistry);
const jb = journal ? resourceBytes(journal) : null;
function regionOf(marker) {
    if (!jb || !en) return null;
    let best = null;
    for (let o = 0; o + 4 <= jb.length; o += 4) {
        if (jb.readUInt32LE(o) !== marker) continue;
        for (let d = -0x120; d <= 0x60; d += 4) {
            const s = o + d >= 0 && o + d + 4 <= jb.length ? en.get(jb.readUInt32LE(o + d)) : undefined;
            if (!s) continue;
            const reg = kRegions.find(x => x.re.test(s));
            if (reg && (!best || Math.abs(d) < best.dist)) best = { reg, dist: Math.abs(d), text: s.slice(0, 80) };
        }
    }
    return best;
}
const markers = [...new Set(boxes.map(b => b.marker))];
const halls = markers.map(m => {
    const nameDe = de ? de.get(m) : undefined, nameEn = en ? en.get(m) : undefined;
    const r = /Hollow Halls/.test(nameEn || '') ? regionOf(m) : null;
    return { marker: m, markerHex: '0x' + m.toString(16).padStart(8, '0'), nameDe, nameEn,
        isHollowHall: /Hollow Halls/.test(nameEn || ''), region: r ? r.reg.key : null, regionEn: r ? r.reg.en : null,
        regionDe: r ? r.reg.de : null, evidence: r ? r.text : null, boxes: boxes.filter(b => b.marker === m).map(b => b.index) };
});

const result = { build: kfc.version, resource: { type: '0x2BC68EBE keen::SceneResource', guid: main.guid, part: main.part,
    field: '+0x88 resetPlayersOutOfBounds +0x38 playableAreas', count }, boxes, halls };
for (const b of boxes) {
    const h = halls.find(x => x.marker === b.marker);
    console.log(`box ${String(b.index).padStart(2)} min ${b.minWorld.map(v => v.toFixed(2)).join('/')} max ${b.maxWorld.map(v => v.toFixed(2)).join('/')}` +
        ` flags ${b.flags} marker 0x${b.marker.toString(16).padStart(8, '0')} ${h.nameEn || '?'} | ${h.regionEn || '-'}`);
}
for (const h of halls) console.log(h.markerHex, h.nameDe, '|', h.nameEn, '|', h.regionDe, '/', h.regionEn, '| boxes', h.boxes.join(','), '|', h.evidence || '');

// C string literal; every byte outside printable ASCII (and " and \) becomes \xHH. A hex digit right
// after an escape starts a new literal ("\xC3\x96" "dland"): \x would take it as part of the number.
function cstr(text) {
    let out = '"', escaped = false;
    for (const byte of Buffer.from(text, 'utf8')) {
        const ch = String.fromCharCode(byte);
        if (byte < 0x20 || byte > 0x7e || ch === '"' || ch === '\\') {
            out += '\\x' + byte.toString(16).toUpperCase().padStart(2, '0');
            escaped = true;
            continue;
        }
        if (escaped && /[0-9A-Fa-f]/.test(ch)) out += '" "';
        out += ch;
        escaped = false;
    }
    return out + '"';
}
const hex = v =>(BigInt(v) < 0n ? '-' : '') + '0x' + (BigInt(v) < 0n ? -BigInt(v) : BigInt(v)).toString(16).toUpperCase() + 'LL';
const lines = [
    '#pragma once', '',
    '// GENERATED by gen_halls.js from ' + kfc.version.split('|')[0] + ' (' + kfc.version.split('|').slice(2).join('|') + ')',
    '// keen::SceneResource ' + main.guid + ' +0x88 resetPlayersOutOfBounds +0x38 playableAreas (' + count + ' boxes).',
    '// Positions are the game\'s signed 32.32 fixed point; a box holds p when min <= p < max on all axes.',
    '', '#include <cstdint>', '', 'namespace CaveHalls', '{',
    '    constexpr std::uint32_t kDataVersion = ' + Number(kfc.version.split('|')[0]) + ';   // game data (kfc) of the table', '',
    '    struct Hall { std::uint32_t marker; const char* key; const char* nameDe; const char* nameEn; bool hollowHall; };',
    '    struct Box { std::int64_t min[3], max[3]; std::uint8_t flags; std::uint32_t marker; };', '',
    '    constexpr Hall kHalls[] = {'];
for (const h of halls) lines.push(`        { 0x${h.marker.toString(16).padStart(8, '0').toUpperCase()}u, ${cstr(h.region || 'other')}, ` +
    `${cstr(h.regionDe ? h.nameDe + ' (' + h.regionDe + ')' : (h.nameDe || ''))}, ${cstr(h.regionEn ? h.regionEn + ' ' + h.nameEn : (h.nameEn || ''))}, ${h.isHollowHall} },`);
lines.push('    };', '', '    constexpr Box kBoxes[] = {');
for (const b of boxes) lines.push(`        { { ${b.min.map(hex).join(', ')} }, { ${b.max.map(hex).join(', ')} }, ${b.flags}, 0x${b.marker.toString(16).padStart(8, '0').toUpperCase()}u },` +
    ` // ${b.minWorld.map(v => v.toFixed(2)).join('/')} .. ${b.maxWorld.map(v => v.toFixed(2)).join('/')}`);
lines.push('    };', '}', '');
const headerText = lines.join(String.fromCharCode(13, 10));
if (args.out) {
    const out = path.resolve(args.out);
    if (/steam/i.test(out)) throw new Error('refusing an output folder under Steam');
    fs.mkdirSync(out, { recursive: true });
    fs.writeFileSync(path.join(out, 'halls.json'), JSON.stringify(result, null, 1));
    fs.writeFileSync(path.join(out, 'halls.tsv'), ['index\tmarker\tregion\tname_de\tname_en\tmin_x\tmin_y\tmin_z\tmax_x\tmax_y\tmax_z\tflags']
        .concat(boxes.map(b => { const h = halls.find(x => x.marker === b.marker);
            return [b.index, '0x' + b.marker.toString(16).padStart(8, '0'), h.region || '-', h.regionDe ? `${h.nameDe} (${h.regionDe})` : (h.nameDe || '-'),
                h.regionEn ? `${h.regionEn} ${h.nameEn}` : (h.nameEn || '-'), ...b.minWorld.map(v => v.toFixed(4)), ...b.maxWorld.map(v => v.toFixed(4)), b.flags].join('\t'); })).join('\n') + '\n');
    fs.writeFileSync(path.join(out, 'cave_halls_table.h'), headerText);
    console.log('wrote', out);
}
if (args.check) {
    const want = JSON.parse(fs.readFileSync(args.check, 'utf8'));
    const key = x => JSON.stringify(x.boxes.map(b => [b.min, b.max, b.flags, b.marker]));
    if (key(want) !== key(result)) { console.log('CHECK FAILED: the boxes differ from', args.check); process.exit(1); }
    console.log('CHECK OK:', count, 'boxes match', args.check);
}
if (args['check-header']) {
    // Numbers only (box rows and hall ids): the names need the loca files, the numbers do not.
    const rows = t => t.split(/\r?\n/).filter(l => /^\s+\{ \{ /.test(l)).map(l => l.replace(/\s*\/\/.*$/, '').trim())
        .concat(t.split(/\r?\n/).filter(l => /^\s+\{ 0x[0-9A-F]{8}u,/.test(l)).map(l => l.trim().slice(0, 14)));
    const have = rows(fs.readFileSync(args['check-header'], 'utf8')), want = rows(headerText);
    if (JSON.stringify(have) !== JSON.stringify(want)) { console.log('CHECK FAILED: the table in', args['check-header'], 'differs from the game data'); process.exit(1); }
    console.log('CHECK OK:', have.length, 'table rows match', args['check-header']);
}
