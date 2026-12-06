// Renders docs/mockup/mockup.html to docs/mockup.png with headless Chromium.
//
//   npm install playwright && npx playwright install chromium   (once)
//   node scripts/design/render_mockup.mjs
//
// The page loads the real control icons from resources/icons/controls, so
// re-run this after changing them.
import { chromium } from 'playwright';
import { fileURLToPath, pathToFileURL } from 'node:url';
import path from 'node:path';

const root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..', '..');
const page_ = pathToFileURL(path.join(root, 'docs', 'mockup', 'mockup.html')).href;
const out = path.join(root, 'docs', 'mockup.png');

const browser = await chromium.launch();
try {
  const page = await browser.newPage({ viewport: { width: 1600, height: 860 }, deviceScaleFactor: 2 });
  await page.goto(page_, { waitUntil: 'load' });
  // Wait for web fonts; return a plain value, since a FontFaceSet doesn't serialise.
  await page.evaluate(() => document.fonts.ready.then(() => true));
  const broken = await page.$$eval('img', imgs => imgs.filter(i => !i.naturalWidth).map(i => i.src));
  if (broken.length) throw new Error('images failed to load: ' + broken.join(', '));
  await page.screenshot({ path: out });
  console.log('wrote', path.relative(root, out));
} finally {
  await browser.close();
}
