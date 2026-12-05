'use strict';
// Decompresses single zstd chunks of enshrouded.kfc_resources for rebuild_lootdata.py. Developer tool, not
// part of the build. It only reads the game files: at idle priority, one chunk at a time, with pauses.
//
// Usage: node read_kfc_chunks.js <enshrouded.kfc> <enshrouded.kfc_resources> <output folder> <chunk number> ...
const fs = require('fs'), os = require('os'), path = require('path'), zlib = require('zlib');

os.setPriority(0, os.constants.priority.PRIORITY_LOW);
const [,, kfcFile, resourceFile, outDir, ...wanted] = process.argv;
if (wanted.length === 0) throw new Error('usage: <kfc> <kfc_resources> <output folder> <chunk number> ...');
if (/steam/i.test(fs.realpathSync.native(outDir))) throw new Error('refusing this output folder');

const kfc = fs.readFileSync(kfcFile, { flag: 'r' });
const table = 0x88 + kfc.readInt32LE(0x88), count = kfc.readUInt32LE(0x8c);
const sleep = ms => Atomics.wait(new Int32Array(new SharedArrayBuffer(4)), 0, 0, ms);

for (const text of wanted) {
  const number = Number(text);
  if (!Number.isInteger(number) || number < 0 || number >= count) throw new Error('no chunk ' + text);
  const out = path.join(outDir, 'chunk' + String(number).padStart(2, '0') + '.bin');
  if (fs.existsSync(out)) {
    console.log('have', number);
    continue;
  }
  // Entry: offset, ?, compressed size, offset and size of the decompressed data.
  const entry = table + 20 * number;
  const offset = kfc.readUInt32LE(entry), packedSize = kfc.readUInt32LE(entry + 8), size = kfc.readUInt32LE(entry + 16);
  const packed = Buffer.alloc(packedSize);
  const file = fs.openSync(resourceFile, 'r');
  try {
    for (let done = 0; done < packedSize;) {
      const read = fs.readSync(file, packed, done, Math.min(262144, packedSize - done), offset + done);
      if (read <= 0) throw new Error('chunk ' + number + ' is cut off');
      done += read;
      sleep(20);
    }
  } finally {
    fs.closeSync(file);
  }
  const data = zlib.zstdDecompressSync(packed);
  if (data.length !== size) throw new Error('chunk ' + number + ' has the wrong size');
  fs.writeFileSync(out, data);
  console.log('chunk', number, 'packed', packedSize, 'size', data.length);
  sleep(1500);
}
