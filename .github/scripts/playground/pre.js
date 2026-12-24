// This code runs in the playground worker before cjsh starts.
// The page sends input bytes and terminal sizes. The worker sends output bytes.
const input = []  // bytes that read() can take. null marks the end of input.
const line = []   // bytes of the line that the user edits in canonical mode
const held = []   // output that waits for the start character (flow control)
let stopped = false  // the stop character holds the output
let literal = false  // the next byte follows the literal-next character
let size = location.hash.slice(1).split('x').map(Number)  // rows, then columns
let termios

const send = bytes => stopped ? held.push(...bytes) : postMessage(new Uint8Array(bytes))
// Output processing: OPOST and ONLCR put a carriage return before a newline.
const processed = byte => byte === 10 && (termios.c_oflag & 5) === 5 ? [13, 10] : [byte]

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
    // A pending terminal signal also ends a wait. The read that follows then fails with EINTR.
    poll: () => (input.length || Module.signalInterrupt ? 1 : 0) | 4,  // POLLIN, POLLOUT
    write(stream, buffer, offset, length) {
      const bytes = []
      for (const byte of buffer.subarray(offset, offset + length)) bytes.push(...processed(byte))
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

// The indexes of the control characters in c_cc. The value 0 turns a control character off.
const CC = { INTR: 0, QUIT: 1, ERASE: 2, KILL: 3, EOF: 4, START: 8, STOP: 9, SUSP: 10, EOL: 11,
             REPRINT: 12, WERASE: 14, LNEXT: 15, EOL2: 16 }
const SIGNALS = { INTR: 2, QUIT: 3, SUSP: 20 }  // SIGINT, SIGQUIT, SIGTSTP

// Echo one input byte. ECHOCTL shows a control character as a caret and a letter.
function echoByte(byte) {
  if (!(termios.c_lflag & 8)) return  // ECHO
  const control = byte < 32 && byte !== 9 && byte !== 10 || byte === 127
  send(control && termios.c_lflag & 0x200 ? [94, byte ^ 64] : [byte])
}

// Remove the last character of the line. Return false when the line is empty.
function eraseCharacter() {
  let byte
  do byte = line.pop()
  while ((byte & 0xC0) === 0x80)  // also remove the UTF-8 continuation bytes
  if (byte === undefined) return false
  if (termios.c_lflag & 8) {
    const columns = (byte < 32 && byte !== 9 || byte === 127) && termios.c_lflag & 0x200 ? 2 : 1
    for (let column = 0; column < columns; column++) send([8, 32, 8])
  }
  return true
}

// Apply the terminal input flags to one byte, as the terminal driver of a kernel does.
function receive(byte) {
  const { c_iflag: iflag, c_lflag: lflag, c_cc: cc } = termios
  const is = name => byte !== 0 && byte === cc[CC[name]]
  const canonical = lflag & 2   // ICANON
  const extended = lflag & 0x8000  // IEXTEN
  if (literal) {
    literal = false
    line.push(byte)
    echoByte(byte)
    return
  }
  if (byte === 13) {
    if (iflag & 0x80) return  // IGNCR
    if (iflag & 0x100) byte = 10  // ICRNL
  } else if (byte === 10 && iflag & 0x40) {
    byte = 13  // INLCR
  }
  if (lflag & 1) {  // ISIG
    for (const name in SIGNALS) {
      if (!is(name)) continue
      echoByte(byte)
      if (!(lflag & 0x80)) line.length = input.length = 0  // not NOFLSH: discard the input
      _raise(SIGNALS[name])
      // A signal ends a read that waits for input.
      Module.signalInterrupt = true
      return
    }
  }
  if (iflag & 0x400) {  // IXON
    if (is('STOP')) {
      stopped = true
      return
    }
    if (is('START')) {
      stopped = false
      send(held.splice(0))
      return
    }
  }
  if (!canonical) {
    input.push(byte)
    echoByte(byte)
    return
  }
  if (is('ERASE')) {
    eraseCharacter()
  } else if (is('KILL')) {
    while (eraseCharacter());
  } else if (extended && is('WERASE')) {
    while (line.at(-1) === 32) eraseCharacter()
    while (line.length && line.at(-1) !== 32) eraseCharacter()
  } else if (extended && is('REPRINT')) {
    echoByte(byte)
    if (lflag & 8) send(processed(10))
    for (const typed of line) echoByte(typed)
  } else if (extended && is('LNEXT')) {
    literal = true
  } else if (is('EOF')) {
    input.push(...(line.length ? line.splice(0) : [null]))
  } else if (byte === 10 || is('EOL') || is('EOL2')) {
    if (lflag & 0x48 && byte === 10) send(processed(10))  // ECHO or ECHONL
    else echoByte(byte)
    input.push(...line.splice(0), byte)
  } else {
    line.push(byte)
    echoByte(byte)
  }
}

onmessage = ({ data }) => {
  if (!termios) return
  if (data.size) {
    size = data.size
    _raise(28)  // SIGWINCH
    return
  }
  for (const byte of data) receive(byte)
  if (input.length || Module.signalInterrupt) FS.lookupPath('/dev/tty').node.notifyListeners(1)  // POLLIN
}
