'use strict';
// Decompresses enshrouded.kfc_resources once into <cache>\kfc_resources.dec (+ .key.json) for cavegen,
// which has no zstd of its own. Read-only on the game files; the cache folder must be outside the game
// and Steam folders (kfc_reader.js refuses otherwise). Needs Node 22.15 or newer (zlib zstd).
//   node tools\cavegen\make_cache.js --game <Enshrouded folder> --cache <folder>
const path = require('path');
const kfcReader = require('../mapdata/kfc_reader.js');

const args = {};
for (let i = 2; i + 1 < process.argv.length; i += 2) args[process.argv[i].replace(/^--/, '')] = process.argv[i + 1];
if (!args.game || !args.cache) {
    console.error('usage: node make_cache.js --game <Enshrouded folder> --cache <folder outside the game folder>');
    process.exit(2);
}
const game = path.resolve(args.game);
const cache = path.resolve(args.cache);
kfcReader.assertWritableOutsideGame(game, cache, '--cache');
const kfc = kfcReader.openKfc(game);
console.log(`kfc version: ${kfc.version}`);
const started = Date.now();
kfc.resourceData(cache);
console.log(`resource blob: ${kfc.decompressedSize} bytes in ${cache} (${Date.now() - started} ms)`);
