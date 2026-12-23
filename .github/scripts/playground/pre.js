// This code runs in the playground worker before cjsh starts.
// The page sends input bytes and terminal sizes. The worker sends output bytes.
const input = []  // bytes that read() can take. null marks the end of input.
const line = []   // bytes of the line that the user edits in canonical mode
let size = location.hash.slice(1).split('x').map(Number)  // rows, then columns
let termios

const send = bytes => postMessage(new Uint8Array(bytes))

Module.thisProgram = 'cjsh'  // the name in error messages
Module.preRun = () => {
  termios = TTY.default_tty_ops.ioctl_tcgets()
  Object.assign(TTY.default_tty_ops, {
    get_char: () => input.length ? input.shift() : undefined,
    ioctl_tcgets: () => termios,
    ioctl_tcsets(tty, action, data) {
      termios = data
      return 0
    },
    ioctl_tiocgwinsz: () => size,
  })
  // Standard error uses a second terminal device.
  Object.assign(TTY.default_tty1_ops, TTY.default_tty_ops)
  Object.assign(TTY.stream_ops, {
    poll: () => (input.length ? 1 : 0) | 4,  // POLLIN, POLLOUT
    write(stream, buffer, offset, length) {
      const bytes = []
      for (const byte of buffer.subarray(offset, offset + length)) {
        if (byte === 10 && (termios.c_oflag & 5) === 5) bytes.push(13)  // OPOST and ONLCR
        bytes.push(byte)
      }
      send(bytes)
      return length
    },
    ioctl(stream, request, argument) {
      if (request !== 0x541B) throw new FS.ErrnoError(25)  // not FIONREAD: ENOTTY
      HEAP32[argument >> 2] = input.length
      return 0
    },
  })
  ENV.TERM = 'xterm-256color'
  ENV.COLORTERM = 'truecolor'
  FS.chdir('/home/web_user')
}
// A null message reports that the shell stopped. The worker then ignores the page.
Module.onExit = Module.onAbort = () => {
  termios = undefined
  postMessage(null)
}

onmessage = ({ data }) => {
  if (!termios) return
  if (data.size) {
    size = data.size
    _raise(28)  // SIGWINCH
    return
  }
  for (let byte of data) {
    if (byte === 13 && termios.c_iflag & 0x100) byte = 10  // ICRNL
    if (!(termios.c_lflag & 2)) {  // not ICANON: the line editor is active
      input.push(byte)
      continue
    }
    // shortcut: canonical mode has only erase, end of input and echo. Add signals if `read` needs Ctrl-C.
    const echo = termios.c_lflag & 8 ? send : () => {}
    if (byte === 127) {
      let erased
      do erased = line.pop()
      while ((erased & 0xC0) === 0x80)  // also remove the UTF-8 continuation bytes
      if (erased !== undefined) echo([8, 32, 8])
    } else if (byte === 4) {
      input.push(...(line.length ? line.splice(0) : [null]))
    } else if (byte === 10) {
      echo([13, 10])
      input.push(...line.splice(0), 10)
    } else if (byte >= 32 || byte === 9) {
      line.push(byte)
      echo([byte])
    }
  }
  if (input.length) FS.lookupPath('/dev/tty').node.notifyListeners(1)  // POLLIN
}
