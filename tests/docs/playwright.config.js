const { defineConfig } = require('@playwright/test')

const baseURL = 'http://127.0.0.1:4173/cjsh/'

module.exports = defineConfig({
  webServer: {
    command: 'node serve.js',
    url: baseURL,
  },
  workers: 2,
  timeout: 90_000,
  updateSnapshots: 'none',
  forbidOnly: !!process.env.CI,
  reporter: 'list',
  use: {
    baseURL,
    viewport: { width: 1440, height: 900 },
    reducedMotion: 'reduce',
    trace: 'retain-on-failure',
    screenshot: 'only-on-failure',
  },
  projects: [
    { name: 'chromium', use: { browserName: 'chromium' } },
    ...['firefox', 'webkit'].map(browserName => ({
      name: browserName, use: { browserName }, testMatch: 'interactions.spec.js',
    })),
  ],
  snapshotPathTemplate: '{testDir}/screenshots/{arg}{ext}',
  expect: {
    timeout: 15_000,
    // Reduced motion pauses the embedded recording on its poster frame.
    toHaveScreenshot: { animations: 'allow', maxDiffPixelRatio: 0.001 },
  },
})
