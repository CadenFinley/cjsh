import { Terminal } from "./playground/xterm.mjs"
import { FitAddon } from "./playground/addon-fit.mjs"

const playground = document.querySelector(".playground")
const screen = playground.querySelector(".screen")
const status = playground.querySelector("output")
const encoder = new TextEncoder()

// xterm.js measures the font once, so load the font first.
await document.fonts.load('13px "Geist Mono"')
const terminal = new Terminal({
  fontFamily: '"Geist Mono", monospace',
  fontSize: 13,
  cursorBlink: !matchMedia("(prefers-reduced-motion: reduce)").matches,
  minimumContrastRatio: 4.5,
  screenReaderMode: true,
  theme: { background: "#151517", foreground: "#fafafa", cursor: "#90a5ff" },
})
const fit = new FitAddon()
terminal.loadAddon(fit)
terminal.open(screen)
fit.fit()

let worker
function start() {
  worker?.terminate()
  terminal.reset()
  status.value = "Loading cjsh…"
  // The worker owns the shell, so a busy loop cannot freeze the page.
  worker = new Worker(playground.dataset.worker + "#" + terminal.rows + "x" + terminal.cols)
  worker.onmessage = ({ data }) => {
    if (!data) {
      status.value = "cjsh stopped. Select Restart to start a new session."
      return
    }
    status.value = "cjsh runs in this page. It cannot start programs or pipelines."
    terminal.write(data)
  }
  worker.onerror = () => {
    status.value = "The playground stopped with an error. Select Restart. If it does not load, check your connection and browser support for WebAssembly."
  }
}

terminal.onData(text => worker.postMessage(encoder.encode(text)))
terminal.onResize(({ rows, cols }) => worker.postMessage({ size: [rows, cols] }))
new ResizeObserver(() => fit.fit()).observe(screen)
playground.querySelector("button").addEventListener("click", () => {
  start()
  terminal.focus()
})
start()
