const { readdirSync } = require('node:fs')
const { test, expect } = require('@playwright/test')
const { AxeBuilder } = require('@axe-core/playwright')

async function checkAccessibility(page, state) {
  await page.evaluate(() => document.fonts.ready)
  const { violations } = await new AxeBuilder({ page }).analyze()
  const findings = violations.map(({ id, help, nodes }) => ({
    id, help, count: nodes.length, element: nodes[0].target, why: nodes[0].failureSummary,
  }))
  expect.soft(findings, state).toEqual([])
}

for (const file of readdirSync('../../docs/site', { recursive: true })) {
  if (!file.endsWith('.html')) continue
  test(file + ' passes axe in both themes', async ({ page }) => {
    await page.goto(file)
    await checkAccessibility(page, 'dark')
    await page.locator('.md-header__option label:visible').click()
    await expect(page.locator('body')).toHaveAttribute('data-md-color-scheme', 'default')
    await checkAccessibility(page, 'light')
  })
}

test('mobile drawer and recording dialog', async ({ page }) => {
  await page.setViewportSize({ width: 390, height: 844 })
  await page.goto('./')
  await page.getByRole('button', { name: 'Open navigation' }).click()
  const close = page.getByRole('button', { name: 'Close navigation' })
  await expect(close).toBeFocused()
  await checkAccessibility(page, 'drawer')
  await close.click()
  await page.getByRole('button', { name: 'Enlarge recording' }).click()
  await expect(page.getByRole('dialog', { name: 'Completions' })).toBeVisible()
  await checkAccessibility(page, 'recording')
})
