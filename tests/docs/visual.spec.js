const { test, expect } = require('@playwright/test')

test.skip(process.platform !== 'linux' || process.arch !== 'x64',
  'Use the pinned Linux x64 Playwright image for screenshot comparisons.')

for (const [layout, width, height] of [['desktop', 1440, 960], ['mobile', 390, 844]]) {
  for (const [name, path] of [['home', './'], ['guide', 'how-to/quick-start/']]) {
    test(layout + ' ' + name + ' in light and dark modes', async ({ page }) => {
      await page.setViewportSize({ width, height })
      await page.goto(path)
      await page.evaluate(() => document.fonts.ready)
      if (name === 'home') {
        await page.waitForFunction(() => {
          const animation = document.querySelector('.terminal').contentDocument?.getAnimations()[0]
          return animation?.playState === 'paused' && animation.currentTime > 0
        })
      }
      // The static checks verify the live release number separately.
      await page.locator('.release').evaluate(link => { link.textContent = 'v1.0.0' })
      for (const theme of ['dark', 'light']) {
        if (theme === 'light') {
          await page.locator('.md-header__option label:visible').click()
          await expect(page.locator('body')).toHaveAttribute('data-md-color-scheme', 'default')
          await page.mouse.move(0, 0)
        }
        await expect(page).toHaveScreenshot([name, layout, theme].join('-') + '.png')
      }
    })
  }
}
