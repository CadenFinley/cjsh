const form = document.querySelector(".playground")
const command = form.querySelector("input")
const run = form.querySelector("[type=submit]")
const output = form.querySelector("pre")
const status = form.querySelector("output")

// Each invocation gets fresh memory, literal arguments, and a write-only console.
async function execute(module, args) {
  const encoder = new TextEncoder()
  const argv = ["cjsh", ...args].map(arg => encoder.encode(arg + "\0"))
  const bytes = []
  const exit = {}
  let memory
  const write = (at, value) => new DataView(memory.buffer).setUint32(at, value, true)
  const wasi = {
    args_sizes_get(count, size) {
      write(count, argv.length)
      write(size, argv.reduce((sum, arg) => sum + arg.length, 0))
      return 0
    },
    args_get(table, buffer) {
      for (const arg of argv) {
        write(table, buffer)
        new Uint8Array(memory.buffer).set(arg, buffer)
        buffer += arg.length
        table += 4
      }
      return 0
    },
    environ_sizes_get(count, size) {
      write(count, 0)
      write(size, 0)
      return 0
    },
    environ_get: () => 0,
    fd_close: () => 0,
    fd_fdstat_get: () => 8,
    fd_read: () => 8,
    fd_seek: () => 8,
    fd_write(fd, vectors, count, written) {
      if (fd !== 1 && fd !== 2) return 8
      const view = new DataView(memory.buffer)
      const start = bytes.length
      for (let i = 0; i < count; i++, vectors += 8) {
        const pointer = view.getUint32(vectors, true)
        const length = view.getUint32(vectors + 4, true)
        bytes.push(...new Uint8Array(memory.buffer, pointer, length))
      }
      write(written, bytes.length - start)
      return 0
    },
    proc_exit(code) {
      exit.code = code
      throw exit
    }
  }
  const instance = await WebAssembly.instantiate(module, { wasi_snapshot_preview1: wasi })
  memory = instance.exports.memory
  try {
    instance.exports._start()
  } catch (error) {
    if (error !== exit) throw error
  }
  output.textContent = new TextDecoder().decode(Uint8Array.from(bytes))
  status.value = "Exit status " + (exit.code ?? 0)
}

for (const example of form.querySelectorAll(".examples button")) {
  example.addEventListener("click", () => {
    command.value = example.textContent
    command.focus()
    if (!run.disabled) form.requestSubmit()
  })
}

form.addEventListener("submit", async event => {
  event.preventDefault()
  if (run.disabled) return
  output.textContent = ""
  const args = []
  const line = command.value.trim()
  const word = /(?:'([^']*)'|"([^"]*)"|([^\s'"|;&<>]+))(?:\s+|$)/y
  while (word.lastIndex < line.length) {
    const match = word.exec(line)
    if (!match) {
      status.value = "Use separate words or quoted arguments. Run pipelines in a local shell."
      return
    }
    args.push(match[1] ?? match[2] ?? match[3])
  }
  if (!["echo", "true", "false"].includes(args[0])) {
    status.value = "Choose echo, true, or false."
    return
  }
  run.disabled = true
  try {
    await execute(module, args)
  } catch {
    status.value = "The builtin failed to run. Reload the page to try again."
  } finally {
    run.disabled = false
  }
})

let module
try {
  const response = await fetch(form.dataset.module)
  if (!response.ok) throw new Error(response.statusText)
  module = await WebAssembly.compile(await response.arrayBuffer())
  run.disabled = false
  form.requestSubmit()
} catch {
  status.value = "Cannot load the playground. Check your connection and browser support for WebAssembly."
}
