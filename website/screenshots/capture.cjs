// Captures light and dark screenshots of an `mn map --format html` map for the documentation.
// Usage: node website/screenshots/capture.cjs <map.html> <name>=<symbol>:<tab>...
// Each shot opens <symbol> with Ctrl K, opens <tab>, and writes
// website/static/images/<name>.png (light) and <name>-dark.png.
// Requires Playwright with Chromium; it is not a project dependency. See README.md.
const { chromium } = require('playwright');
const path = require('node:path');

const [html, ...shots] = process.argv.slice(2);
if (!html || !shots.length || shots.some((s) => !/^[\w-]+=[^:]+:.+$/.test(s))) {
  console.error('usage: capture.cjs <map.html> <name>=<symbol>:<tab>...');
  process.exit(2);
}
const out = path.join(__dirname, '../static/images');

(async () => {
  const browser = await chromium.launch();
  for (const scheme of ['light', 'dark']) {
    const context = await browser.newContext({ viewport: { width: 1280, height: 760 }, deviceScaleFactor: 2, colorScheme: scheme });
    const page = await context.newPage();
    await page.goto('file://' + path.resolve(html));
    await page.waitForTimeout(800);
    for (const shot of shots) {
      const [name, rest] = shot.split('=');
      const [symbol, tab] = [rest.slice(0, rest.indexOf(':')), rest.slice(rest.indexOf(':') + 1)];
      await page.keyboard.press('Control+k');
      await page.keyboard.type(symbol);
      await page.keyboard.press('Enter');
      await page.locator('#tabs').getByText(tab, { exact: true }).click();
      await page.waitForTimeout(600);
      // Keep the review queue at the top of the explorer in view.
      await page.evaluate(() => document.querySelectorAll('#side, #side *').forEach((e) => { e.scrollTop = 0; }));
      await page.screenshot({ path: path.join(out, `${name}${scheme === 'dark' ? '-dark' : ''}.png`) });
    }
    await context.close();
  }
  await browser.close();
})();
