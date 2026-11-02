/* Packs the single-file page into the gzipped file that the firmware embeds.
 * Node standard library only. The mtime stays 0, so the same page gives the same bytes. */
const fs = require('node:fs');
const path = require('node:path');
const zlib = require('node:zlib');

// Gzip size target and hard ceiling in bytes.
const TARGET = 80 * 1024;
const CEILING = 100 * 1024;

/* Reads an HTML file, gzips it at the top level, and writes it to outPath. Prints the sizes and throws on a bad page. */
module.exports = function pack(htmlPath, outPath) {
  // The page text.
  const html = fs.readFileSync(htmlPath, 'utf8');
  // Opening and closing script tags. A mismatch means an inline "</script" would end the element early.
  const opens = (html.match(/<script\b/gi) || []).length;
  const closes = (html.match(/<\/script/gi) || []).length;
  if (opens !== closes) throw new Error('The inline script contains "</script", which would end the script element early.');
  // The compressed page. Node writes mtime 0, so the output is the same for the same input.
  const gz = zlib.gzipSync(Buffer.from(html, 'utf8'), { level: 9 });
  fs.mkdirSync(path.dirname(outPath), { recursive: true });
  fs.writeFileSync(outPath, gz);
  console.log(`${path.basename(outPath)}: raw ${html.length} bytes, gzip ${gz.length} bytes (${(gz.length / 1024).toFixed(1)} KiB, target ${TARGET / 1024} KiB, ceiling ${CEILING / 1024} KiB)`);
  if (gz.length > TARGET) console.warn(`Warning: the page is above the ${TARGET / 1024} KiB target.`);
  if (gz.length > CEILING) throw new Error('The page is larger than the 100 KiB ceiling.');
};
