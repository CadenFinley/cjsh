addToLibrary({
  // POSIX poll ignores a negative descriptor. The stock pollOne reports POLLNVAL for it.
  $pollOne__deps: ['$FS'],
  $pollOne: (fd, events) => {
    var stream = FS.getStream(fd);
    if (!stream) return fd < 0 ? 0 : {{{ cDefs.POLLNVAL }}};
    var flags = stream.stream_ops?.poll?.(stream) ?? ({{{ cDefs.POLLIN }}} | {{{ cDefs.POLLOUT }}});
    return flags & (events | {{{ cDefs.POLLERR }}} | {{{ cDefs.POLLHUP }}} | {{{ cDefs.POLLNVAL }}});
  },

  // A terminal read waits for input. The stock fd_read fails with EAGAIN instead.
  // A signal from the terminal ends the wait with EINTR, as a kernel does.
  fd_read__deps: ['$SYSCALLS', '$doReadv', '$FS'],
  fd_read__async: 'auto',
  fd_read: (fd, iov, iovcnt, pnum) => {
    var read = () => {
      if (stream?.tty && Module.signalInterrupt) {
        Module.signalInterrupt = false;
        return {{{ cDefs.EINTR }}};
      }
      try {
        var num = doReadv(SYSCALLS.getStreamFromFD(fd), iov, iovcnt);
        {{{ makeSetValue('pnum', 0, 'num', SIZE_TYPE) }}};
        return 0;
      } catch (e) {
        if (e.name !== 'ErrnoError') throw e;
        return e.errno;
      }
    };
    var stream = FS.getStream(fd);
    if (!stream?.tty || stream.flags & {{{ cDefs.O_NONBLOCK }}} || Module.signalInterrupt ||
        stream.stream_ops.poll(stream) & {{{ cDefs.POLLIN }}}) {
      return read();
    }
    // The listener only resolves the promise. The read runs in a later task.
    return new Promise((resolve) => {
      var waiter = stream.node.addListener(() => {
        waiter.listeners.delete(waiter.entry);
        resolve();
      });
    }).then(read);
  },
});
