const { test, expect } = require('@playwright/test')

test.afterEach(async ({ page }) => {
  expect(await page.pageErrors()).toEqual([])
})

for (const width of [1440, 390]) {
  test.describe(width + 'px', () => {
    test.use({ viewport: { width, height: 850 } })

    test('search closes on Escape and outside clicks, then opens a result', async ({ page }) => {
      await page.goto('./')
      const input = page.locator('.md-search__input')
      const toggle = page.locator('#__search')
      const opener = width === 390 ? page.getByRole('button', { name: 'Search documentation' }) : input
      async function open() {
        await opener.click()
        await expect(toggle).toBeChecked()
        await expect(input).toBeFocused()
      }
      await open()
      await input.press('Escape')
      await expect(toggle).not.toBeChecked()
      for (const value of ['', 'noSuchCjshCommand']) {
        await open()
        await input.pressSequentially(value)
        await page.mouse.click(100, 470)
        await expect(toggle).not.toBeChecked()
        await expect(input).not.toBeFocused()
      }

      const result = page.locator('.md-search-result a[href*="cjshopt/"][href$="#completion-preview"]:visible').first()
      async function findSetting() {
        await open()
        // Material searches on keyup. Enter the last character with the keyboard.
        await input.fill('completion-previe')
        await input.press('w')
        await expect(result).toBeVisible()
      }
      await findSetting()
      if (width === 1440) {
        await page.mouse.click(100, 470)
        await expect(toggle).not.toBeChecked()
        await findSetting()
      }
      await result.click()
      await expect(page.locator('#completion-preview')).toBeInViewport()
      await expect(toggle).not.toBeChecked()
    })

    test('release link, release index and persistent back to top', async ({ page }) => {
      await page.goto('./')
      const release = page.locator('header .release')
      const version = (await release.innerText()).slice(1)
      await release.click()
      await expect(page.locator('.changelog h2:target')).toContainText(version)
      await page.locator('.release-index summary').click()
      await page.locator('.release-index a').last().click()
      await expect(page.locator('.changelog h2').last()).toHaveAttribute('id', new URL(page.url()).hash.slice(1))
      const top = page.getByRole('button', { name: 'Back to top' })
      for (const y of [0, 849, 850, 2400, 1700, 2700]) {
        await page.evaluate(y => window.scrollTo({ top: y, behavior: 'instant' }), y)
        await expect(top).toBeVisible({ visible: y >= 850 })
      }
      await top.click()
      await expect(top).toBeHidden()
      await expect(page.locator('.wordmark')).toBeFocused()
      await expect.poll(() => page.evaluate(() => scrollY)).toBe(0)
    })

    test('theme choice survives reload and both themes fit the viewport', async ({ page }) => {
      await page.goto('./')
      await expect(page.locator('body')).toHaveAttribute('data-md-color-scheme', 'slate')
      for (const scheme of ['default', 'slate']) {
        await page.locator('.md-header__option label:visible').click()
        await expect(page.locator('body')).toHaveAttribute('data-md-color-scheme', scheme)
        await page.reload()
        await expect(page.locator('body')).toHaveAttribute('data-md-color-scheme', scheme)
        expect(await page.evaluate(() => document.documentElement.scrollWidth)).toBeLessThanOrEqual(width)
      }
    })
  })
}

test('keyboard navigation opens and closes the mobile drawer and follows a link', async ({ page }) => {
  await page.setViewportSize({ width: 320, height: 600 })
  await page.goto('./')
  const opener = page.getByRole('button', { name: 'Open navigation' })
  const close = page.getByRole('button', { name: 'Close navigation' })
  await opener.press('Enter')
  await expect(close).toBeFocused()
  await close.press('Enter')
  await expect(opener).toBeFocused()
  await opener.click()
  await page.locator('.manual').getByText('Changelog').click()
  await expect(page.locator('.changelog h1')).toBeVisible()
})

test('installation tabs show the correct package and source commands', async ({ page }) => {
  await page.goto('./')
  const commands = page.locator('.tabbed-block:visible pre')
  await expect(commands).toContainText('brew install cjshell/tap/cjsh')
  await page.locator('.tabbed-labels').getByText('Arch Linux').click()
  await expect(commands).toHaveText('yay -S cjsh-bin')
  await expect(page.locator('.tabbed-block:visible p')).toContainText('yay -S cjsh')
  await page.locator('.tabbed-labels').getByText('From source').click()
  await expect(commands).toContainText('git clone https://github.com/cjshell/cjsh')
  await expect(commands).toContainText('cmake --build --preset release')
})

test('playground runs commands, reports a missing process, and restarts', async ({ page }) => {
  await page.goto('playground/')
  const screen = page.locator('.playground .xterm-rows')
  const status = page.locator('.playground output')
  async function run(command, output) {
    await page.keyboard.type(command)
    await page.keyboard.press('Enter')
    await expect(screen).toContainText(output)
  }
  await expect(status).toContainText('cjsh runs in this page')
  await page.locator('.playground .screen').click()
  await run('echo "$((6 * 7)) $(echo nested)"', '42 nested')
  await run('source hello.sh', 'Hello, WebAssembly')
  await run('echo one | cat', 'failed to create process')
  await run('nosuchcommand', 'command not found')
  await run('./hello.sh', 'failed to fork process')
  await run('read -r reply; echo "got $reply"', 'got')
  await run('answer', 'got answer')
  // The terminal edits the line that read waits for: Ctrl-U removes the line and Ctrl-W a word.
  await run('echo "r$((1 + 1))"; read -r reply; echo "edited [$reply]"', 'r2')
  await page.keyboard.type('wrong')
  await page.keyboard.press('Control+u')
  await page.keyboard.type('two words')
  await page.keyboard.press('Control+w')
  await run('right', 'edited [two right]')
  // Ctrl-C ends read. The prompt returns and the rest of the line does not run.
  await run('echo "r$((1 + 2))"; read -r reply; echo "not $((40 + 2))"', 'r3')
  await page.keyboard.press('Control+c')
  await run('echo "interrupted $((6 * 7))"', 'interrupted 42')
  await expect(screen).not.toContainText('not 42')
  // A busy loop must not stop the page from starting a new session.
  await page.keyboard.type('while true; do :; done')
  await page.keyboard.press('Enter')
  await page.getByRole('button', { name: 'Restart' }).click()
  await expect(screen).not.toContainText('nested')
  // The worker ignores keys until the new shell starts.
  await expect(screen).toContainText('Started in')
  await run('exit', 'cjsh exit')
  await expect(status).toContainText('cjsh stopped')
})

async function expectRecording(page, filename, state) {
  await expect.poll(() => page.locator('.terminal').evaluate(element => {
    const doc = element.contentDocument
    return [doc?.URL.split('/').pop(), doc?.getAnimations()[0]?.playState]
  })).toEqual([filename, state])
}

test('all eight recordings load and update their captions and guide links', async ({ page }) => {
  await page.setViewportSize({ width: 390, height: 844 })
  await page.goto('./')
  await page.getByRole('button', { name: 'Show more demos' }).click()
  const previous = page.getByRole('button', { name: 'Show earlier demos' })
  await previous.click()
  await expect(previous).toBeDisabled()
  const choices = page.locator('.demo-controls input')
  await expect(choices).toHaveCount(8)
  for (const choice of await choices.all()) {
    const { recording, guide, description } = await choice.evaluate(el => ({ ...el.dataset }))
    await choice.locator('..').click()
    await expect(choice).toBeChecked()
    await expectRecording(page, recording.split('/').pop(), 'paused')
    await expect(page.locator('.demo-info p span')).toHaveText(description)
    await expect(page.locator('.demo-info a')).toHaveAttribute('href', guide)
  }
})

test('keyboard selection and playback survive the enlarged view', async ({ page }) => {
  await page.goto('./')
  await page.getByRole('radio', { name: 'Completions' }).press('ArrowRight')
  await expectRecording(page, 'highlighting.svg', 'paused')
  await page.getByRole('button', { name: 'Play', exact: true }).click()
  await expectRecording(page, 'highlighting.svg', 'running')
  const enlarge = page.getByRole('button', { name: 'Enlarge recording' })
  await enlarge.click()
  const dialog = page.getByRole('dialog', { name: 'Syntax highlighting' })
  await expect(dialog).toBeVisible()
  await expectRecording(page, 'highlighting.svg', 'running')
  await dialog.getByRole('button', { name: 'Pause' }).click()
  await expectRecording(page, 'highlighting.svg', 'paused')
  await page.keyboard.press('Escape')
  await expect(dialog).toBeHidden()
  await expect(page.locator('.demo-frame .terminal')).toBeVisible()
  await expectRecording(page, 'highlighting.svg', 'paused')
  await enlarge.click()
  await dialog.getByRole('button', { name: 'Close demo' }).click()
  await expect(dialog).toBeHidden()
})

test.describe('normal motion', () => {
  test.use({ reducedMotion: 'no-preference' })
  test('autoplay and animated theme change', async ({ page }) => {
    await page.goto('./')
    await expectRecording(page, 'completions.svg', 'running')
    await expect(page.locator('body')).toHaveCSS('transition-property', /background-color/)
    await page.locator('.md-header__option label:visible').click()
    await expect(page.locator('body')).toHaveAttribute('data-md-color-scheme', 'default')
  })
})
