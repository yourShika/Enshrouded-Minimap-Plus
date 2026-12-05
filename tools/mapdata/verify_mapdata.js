'use strict';
// Verifies the extracted map layers against the shipped realmap and renders preview PNGs.
//
//   node tools/mapdata/verify_mapdata.js --assets assets --out <preview dir> [--realmap <rgba>]
//
// Checks (exit code 1 when one fails):
//   * both files parse with the same rules as MinimapLayers (magic, size, CRC, levels, min/max)
//     and their CRCs match embervale_mapdata.json;
//   * all three realmaps are the ones render_realmap.js makes from this height layer, byte for
//     byte, and match their manifest entries (an outdated, damaged or mixed set fails);
//   * height alignment: the realmap is a gradient/isoline/hillshade render of baseHeight, so the
//     gradient magnitudes of both must correlate best within one texel of (0, 0), the raw
//     luminance must follow the height, and both must be far worse with the rows flipped. Both
//     must also be high enough for a current map, also in the north alone (the realmap of
//     2026-04 showed an older north and passed the alignment);
//   * shroud alignment and plausibility: zones fill valleys, so the share of zone texels lying in
//     a local depression of the height layer must be high and peak within one texel of (0, 0).
// Previews (never written into the asset folder):
//   shroud_levels.png, height.png, overlay_shroud_contours.png, crop_*_3x.png

const fs = require('fs');
const path = require('path');
const common = require('./mapdata_common.js');
const realmap = require('./render_realmap.js');

const kContourStep = 520;           // MapPush.heightInfo.z
const kMaxShift = 4;
const kNorthRows = 448;             // z > 6656
// Outdated realmap of 2026-04 / current one: gradient 0.18 / 0.45, luminance 0.70 / 0.90, in the
// north 0.07 / 0.50 and 0.38 / 0.81.
const kMinGradient = 0.30;
const kMinLuminance = 0.80;
const kMinNorthLuminance = 0.60;
const kLevelColors = [               // preview legend, level 1..10
    [64, 160, 255], [56, 200, 220], [60, 210, 140], [150, 220, 70], [230, 220, 60],
    [250, 170, 50], [240, 110, 50], [220, 60, 90], [180, 60, 200], [120, 70, 230],
];

function parseArgs(argv) {
    const args = {};
    for (let i = 0; i < argv.length; i++) {
        const key = argv[i];
        const value = argv[++i];
        if (value === undefined) throw new Error('missing value for ' + key);
        if (key === '--assets') args.assets = value;
        else if (key === '--out') args.out = value;
        else if (key === '--realmap') args.realmap = value;
        else throw new Error('unknown argument ' + key);
    }
    if (!args.assets || !args.out) throw new Error('usage: verify_mapdata.js --assets <dir> --out <dir> [--realmap <rgba>]');
    return args;
}

// Pearson correlation of a(x, y) with b(x + dx, y + dy) over the interior (every 2nd texel).
function correlationAtShift(a, b, size, dx, dy, flipY = false) {
    let n = 0, sa = 0, sb = 0, saa = 0, sbb = 0, sab = 0;
    for (let y = kMaxShift; y < size - kMaxShift; y += 2) {
        const by = flipY ? size - 1 - (y + dy) : y + dy;
        for (let x = kMaxShift; x < size - kMaxShift; x += 2) {
            const va = a[y * size + x];
            const vb = b[by * size + x + dx];
            n++; sa += va; sb += vb; saa += va * va; sbb += vb * vb; sab += va * vb;
        }
    }
    const cov = sab / n - (sa / n) * (sb / n);
    return cov / Math.sqrt(Math.max(1e-12, (saa / n - (sa / n) ** 2) * (sbb / n - (sb / n) ** 2)));
}

// Pearson correlation over the texels that pass the filter.
function correlationWhere(a, b, filter) {
    let n = 0, sa = 0, sb = 0, saa = 0, sbb = 0, sab = 0;
    for (let i = 0; i < a.length; i++) {
        if (!filter(i)) continue;
        n++; sa += a[i]; sb += b[i]; saa += a[i] * a[i]; sbb += b[i] * b[i]; sab += a[i] * b[i];
    }
    const cov = sab / n - (sa / n) * (sb / n);
    return cov / Math.sqrt(Math.max(1e-12, (saa / n - (sa / n) ** 2) * (sbb / n - (sb / n) ** 2)));
}

function gradientMagnitude(values, size) {
    const out = new Float32Array(size * size);
    for (let y = 1; y < size - 1; y++) {
        for (let x = 1; x < size - 1; x++) {
            const gx = values[y * size + x + 1] - values[y * size + x - 1];
            const gy = values[(y + 1) * size + x] - values[(y - 1) * size + x];
            out[y * size + x] = Math.sqrt(gx * gx + gy * gy);
        }
    }
    return out;
}

// Best shift of score(dx, dy) over [-kMaxShift, kMaxShift]^2.
function scanShifts(score) {
    let best = { dx: 0, dy: 0, score: -Infinity };
    for (let dy = -kMaxShift; dy <= kMaxShift; dy++) {
        for (let dx = -kMaxShift; dx <= kMaxShift; dx++) {
            const v = score(dx, dy);
            if (v > best.score) best = { dx, dy, score: v };
        }
    }
    return best;
}

// Nearest-neighbour resample of an N x N plane to M x M.
function resample(plane, n, m, Type = Uint8Array) {
    if (n === m) return plane;
    const out = new Type(m * m);
    for (let y = 0; y < m; y++) {
        const sy = Math.min(n - 1, Math.floor((y + 0.5) * n / m));
        for (let x = 0; x < m; x++) out[y * m + x] = plane[sy * n + Math.min(n - 1, Math.floor((x + 0.5) * n / m))];
    }
    return out;
}

// Bilinear sample with texel centres at (i + 0.5) and clamp-to-edge (section 2 convention).
function bilinear(values, size, fx, fy) {
    const x = Math.min(size - 1, Math.max(0, fx - 0.5));
    const y = Math.min(size - 1, Math.max(0, fy - 0.5));
    const x0 = Math.floor(x), y0 = Math.floor(y);
    const x1 = Math.min(size - 1, x0 + 1), y1 = Math.min(size - 1, y0 + 1);
    const tx = x - x0, ty = y - y0;
    const top = values[y0 * size + x0] * (1 - tx) + values[y0 * size + x1] * tx;
    const bottom = values[y1 * size + x0] * (1 - tx) + values[y1 * size + x1] * tx;
    return top * (1 - ty) + bottom * ty;
}

function blend(out, o, color, alpha) {
    for (let j = 0; j < 3; j++) out[o + j] = Math.round(out[o + j] * (1 - alpha) + color[j] * alpha);
}

// Side-by-side 3x crop around texel (cx, cy): left the plain realmap, right the same with
// iso-lines of the height layer (bilinear, step kContourStep, red) and shroud zone outlines
// (level colour; white = border of the outside-the-world area).
function writeCrop(file, map, M, heights, level, cx, cy, half) {
    const scale = 3;
    const w = half * 2 * scale;
    const out = Buffer.alloc(w * 2 * w * 3);
    const band = new Int32Array(w * w);
    const zone = new Uint8Array(w * w);
    for (let y = 0; y < w; y++) {
        for (let x = 0; x < w; x++) {
            const fx = cx - half + (x + 0.5) / scale;
            const fy = cy - half + (y + 0.5) / scale;
            band[y * w + x] = Math.floor(bilinear(heights, M, fx, fy) / kContourStep);
            const sx = Math.min(M - 1, Math.max(0, Math.floor(fx)));
            const sy = Math.min(M - 1, Math.max(0, Math.floor(fy)));
            zone[y * w + x] = level[sy * M + sx];
            const s = (sy * M + sx) * 4;
            for (const panel of [0, 1]) {
                const o = (y * w * 2 + panel * w + x) * 3;
                out[o] = map[s]; out[o + 1] = map[s + 1]; out[o + 2] = map[s + 2];
            }
        }
    }
    for (let y = 0; y < w - 1; y++) {
        for (let x = 0; x < w - 1; x++) {
            const i = y * w + x;
            const o = (y * w * 2 + w + x) * 3;
            if (zone[i] !== zone[i + 1] || zone[i] !== zone[i + w]) {
                const lv = Math.max(zone[i], zone[i + 1], zone[i + w]);
                blend(out, o, lv === common.kLevelOutside ? [255, 255, 255] : kLevelColors[Math.min(10, Math.max(1, lv)) - 1], 0.95);
            } else if (band[i] !== band[i + 1] || band[i] !== band[i + w]) {
                blend(out, o, [255, 50, 30], 0.8);
            }
        }
    }
    common.writePng(file, w * 2, w, 3, out);
}

function run(options) {
    const assets = path.resolve(options.assets);
    const outDir = path.resolve(options.out);
    const shroudName = options.shroudName || 'embervale_shroud_1280.bin';
    const heightName = options.heightName || 'embervale_height_1280.u16';
    const realmapPath = path.resolve(options.realmap || path.join(assets, 'embervale_realmap_1280.rgba'));
    const failures = [];
    const check = (ok, message) => {
        console.log(`${ok ? 'PASS' : 'FAIL'} ${message}`);
        if (!ok) failures.push(message);
    };

    const shroudBuffer = fs.readFileSync(path.join(assets, shroudName));
    const heightBuffer = fs.readFileSync(path.join(assets, heightName));
    const shroud = common.parseShroudFile(shroudBuffer);
    const height = common.parseHeightFile(heightBuffer);
    check(true, `${shroudName}: ${shroud.size}^2, ${shroudBuffer.length} bytes, payload crc 0x${shroudBuffer.readUInt32LE(28).toString(16)}`);
    check(true, `${heightName}: ${height.size}^2, min ${height.minValue}, max ${height.maxValue}`);
    const manifestPath = path.join(assets, 'embervale_mapdata.json');
    let manifest = null;
    if (fs.existsSync(manifestPath)) {
        manifest = JSON.parse(fs.readFileSync(manifestPath, 'utf8'));
        for (const [name, buffer] of [[shroudName, shroudBuffer], [heightName, heightBuffer]]) {
            const entry = manifest.files.find((f) => f.name === name);
            const crc = '0x' + common.crc32(buffer).toString(16).padStart(8, '0');
            check(Boolean(entry) && entry.crc32 === crc && entry.bytes === buffer.length, `manifest entry for ${name} matches (${crc})`);
        }
    } else {
        check(false, 'embervale_mapdata.json present');
    }

    if (height.size === 1280) {
        const rendered = realmap.renderAll(height.values);
        const expected = realmap.manifestEntry(rendered, heightBuffer);
        check(manifest !== null && JSON.stringify(manifest.realmap) === JSON.stringify(expected),
            'manifest entry for the realmaps matches (renderer, height layer, sizes and CRCs)');
        for (const f of rendered) {
            const file = f.size === 1280 ? realmapPath : path.join(assets, f.name);
            check(fs.existsSync(file) && fs.readFileSync(file).equals(f.data), `${f.name} is the current render of ${heightName}`);
        }
    }

    const histogram = new Array(16).fill(0);
    for (const v of shroud.level) histogram[v]++;
    console.log('level histogram: ' + histogram.map((v, i) => (v ? `L${i}=${v}` : null)).filter(Boolean).join(' '));
    const zoneTexels = histogram.slice(1, 11).reduce((a, b) => a + b, 0);
    check(zoneTexels > 0 && histogram[15] > 0, 'level histogram has shroud zones and an outside area');
    const playerLevel = shroud.size === 1280 ? shroud.level[1101 * 1280 + 468] : 0;
    check(shroud.size !== 1280 || playerLevel !== common.kLevelOutside, `player test texel (468, 1101) is in-world (level ${playerLevel})`);

    const map = fs.readFileSync(realmapPath);
    const M = 1280;
    if (map.length !== M * M * 4) throw new Error('realmap must be 1280x1280 RGBA');
    const level = resample(shroud.level, shroud.size, M);
    const edge = resample(shroud.edge, shroud.size, M);
    const heights = resample(height.values, height.size, M, Uint16Array);

    // Alignment 1: height gradient vs realmap luminance gradient.
    const luminance = new Float32Array(M * M);
    for (let i = 0; i < M * M; i++) luminance[i] = 0.299 * map[i * 4] + 0.587 * map[i * 4 + 1] + 0.114 * map[i * 4 + 2];
    const gradMap = gradientMagnitude(luminance, M);
    const gradHeight = gradientMagnitude(heights, M);
    const h0 = correlationAtShift(gradMap, gradHeight, M, 0, 0);
    const hBest = scanShifts((dx, dy) => correlationAtShift(gradMap, gradHeight, M, dx, dy));
    const hFlip = correlationAtShift(gradMap, gradHeight, M, 0, 0, true);
    console.log(`height gradient vs realmap gradient: r(0,0) ${h0.toFixed(4)}, best (${hBest.dx},${hBest.dy}) ${hBest.score.toFixed(4)}, flipped rows ${hFlip.toFixed(4)}`);
    const raw0 = correlationAtShift(luminance, heights, M, 0, 0);
    const rawFlip = correlationAtShift(luminance, heights, M, 0, 0, true);
    console.log(`realmap luminance vs height: r ${raw0.toFixed(4)}, flipped rows ${rawFlip.toFixed(4)}`);
    check(Math.abs(hBest.dx) <= 1 && Math.abs(hBest.dy) <= 1 && h0 > hFlip + 0.1 && raw0 > 0.5 && raw0 > rawFlip + 0.3,
        'height layer aligned with the realmap (gradient correlation peaks within 1 texel of 0, flipped much worse)');
    check(h0 >= kMinGradient && raw0 >= kMinLuminance, `the realmap shows the current world (gradient >= ${kMinGradient}, luminance >= ${kMinLuminance})`);
    const north = (i) => i < kNorthRows * M && level[i] !== common.kLevelOutside;
    const northGradient = correlationWhere(gradMap, gradHeight, north);
    const northLuminance = correlationWhere(luminance, heights, north);
    console.log(`in-world north (z > ${common.kWorldSize - kNorthRows * 8}): gradient r ${northGradient.toFixed(4)}, luminance r ${northLuminance.toFixed(4)}`);
    check(northGradient >= kMinGradient && northLuminance >= kMinNorthLuminance,
        `and also in the north alone (gradient >= ${kMinGradient}, luminance >= ${kMinNorthLuminance})`);

    // Alignment 2 and plausibility: share of zone texels whose (shifted) height lies below its
    // 33x33 local mean.
    const integral = new Float64Array((M + 1) * (M + 1));
    for (let y = 0; y < M; y++) {
        let rowSum = 0;
        for (let x = 0; x < M; x++) {
            rowSum += heights[y * M + x];
            integral[(y + 1) * (M + 1) + x + 1] = integral[y * (M + 1) + x + 1] + rowSum;
        }
    }
    const depression = new Uint8Array(M * M);
    for (let y = 0; y < M; y++) {
        for (let x = 0; x < M; x++) {
            const x0 = Math.max(0, x - 16), y0 = Math.max(0, y - 16), x1 = Math.min(M, x + 17), y1 = Math.min(M, y + 17);
            const sum = integral[y1 * (M + 1) + x1] - integral[y0 * (M + 1) + x1] - integral[y1 * (M + 1) + x0] + integral[y0 * (M + 1) + x0];
            depression[y * M + x] = heights[y * M + x] < sum / ((x1 - x0) * (y1 - y0)) ? 1 : 0;
        }
    }
    const zoneScore = (dx, dy, flipY = false) => {
        let inZone = 0, below = 0;
        for (let y = kMaxShift; y < M - kMaxShift; y++) {
            for (let x = kMaxShift; x < M - kMaxShift; x++) {
                const lv = level[y * M + x];
                if (lv < 1 || lv > 10) continue;
                inZone++;
                const hy = flipY ? M - 1 - (y + dy) : y + dy;
                below += depression[hy * M + x + dx];
            }
        }
        return below / inZone;
    };
    const z0 = zoneScore(0, 0);
    const zBest = scanShifts(zoneScore);
    const zFlip = zoneScore(0, 0, true);
    console.log(`shroud zone texels in local depressions: ${(100 * z0).toFixed(1)} % at (0,0), best (${zBest.dx},${zBest.dy}) ${(100 * zBest.score).toFixed(1)} %, flipped rows ${(100 * zFlip).toFixed(1)} %`);
    check(Math.abs(zBest.dx) <= 1 && Math.abs(zBest.dy) <= 1 && z0 > 0.7 && z0 > zFlip + 0.15,
        'shroud layer aligned with the terrain (zones in depressions, peak within 1 texel, flip much worse)');

    // Info: the outside-the-world area (level 15) should be mostly low ground (sea).
    let outside = 0, outsideLow = 0;
    const lowThreshold = height.minValue + 0.08 * (height.maxValue - height.minValue);
    for (let i = 0; i < M * M; i++) {
        if (level[i] !== common.kLevelOutside) continue;
        outside++;
        if (heights[i] <= lowThreshold) outsideLow++;
    }
    console.log(`level 15 texels at low height (<= ${Math.round(lowThreshold)}): ${(100 * outsideLow / outside).toFixed(1)} % of ${outside}`);

    // ---- previews ----
    fs.mkdirSync(outDir, { recursive: true });
    const levelsRgb = Buffer.alloc(M * M * 3);
    const overlayRgb = Buffer.alloc(M * M * 3);
    const heightGray = Buffer.alloc(M * M);
    const coarseBand = (v) => Math.floor(v / (4 * kContourStep));
    for (let y = 0; y < M; y++) {
        for (let x = 0; x < M; x++) {
            const i = y * M + x;
            const lv = level[i];
            const e = edge[i] / 255;
            const o = i * 3;
            for (let j = 0; j < 3; j++) {
                levelsRgb[o + j] = map[i * 4 + j] * 0.45;
                overlayRgb[o + j] = map[i * 4 + j];
            }
            if (lv >= 1 && lv <= 10) {
                blend(levelsRgb, o, kLevelColors[lv - 1], 0.35 + 0.55 * e);
                blend(overlayRgb, o, lv > 5 ? [150, 70, 210] : [70, 140, 240], 0.55 * Math.min(1, e * 1.5));
            } else if (lv === common.kLevelOutside) {
                blend(levelsRgb, o, [20, 24, 60], 0.6);
            }
            if (x + 1 < M && y + 1 < M) {
                const b = coarseBand(heights[i]);
                if (b !== coarseBand(heights[i + 1]) || b !== coarseBand(heights[i + M])) blend(overlayRgb, o, [255, 60, 30], 0.7);
            }
            heightGray[i] = Math.round((heights[i] - height.minValue) * 255 / Math.max(1, height.maxValue - height.minValue));
        }
    }
    // Legend strip on the levels preview (bottom-left): squares for L1..L10, left to right.
    for (let lv = 1; lv <= 10; lv++) {
        for (let y = M - 40; y < M - 12; y++) {
            for (let x = 12 + (lv - 1) * 34; x < 12 + (lv - 1) * 34 + 28; x++) blend(levelsRgb, (y * M + x) * 3, kLevelColors[lv - 1], 1);
        }
    }
    common.writePng(path.join(outDir, 'shroud_levels.png'), M, M, 3, levelsRgb);
    common.writePng(path.join(outDir, 'height.png'), M, M, 1, heightGray);
    common.writePng(path.join(outDir, 'overlay_shroud_contours.png'), M, M, 3, overlayRgb);
    writeCrop(path.join(outDir, 'crop_player_3x.png'), map, M, heights, level, 468, 1101, 80);
    writeCrop(path.join(outDir, 'crop_north_3x.png'), map, M, heights, level, 560, 290, 80);
    writeCrop(path.join(outDir, 'crop_coast_3x.png'), map, M, heights, level, 760, 1180, 80);
    console.log('previews written to ' + outDir);

    if (failures.length) {
        console.error(`${failures.length} check(s) failed`);
        process.exitCode = 1;
    }
    return failures.length === 0;
}

module.exports = { run };

if (require.main === module) {
    try {
        run(parseArgs(process.argv.slice(2)));
    } catch (error) {
        console.error('verify_mapdata failed: ' + error.message);
        process.exitCode = 1;
    }
}
