use std::io;
use std::os::fd::{AsRawFd, FromRawFd, OwnedFd};

/// Block control signals before capture/worker startup; consume them in normal
/// Rust code through signalfd, never doing I/O/allocation from a signal handler.
pub(super) struct Signals {
    fd: OwnedFd,
    previous: libc::sigset_t,
}

impl Signals {
    pub fn new() -> io::Result<Self> {
        // SAFETY: sigset_t is a C integer bitset, initialized by sigemptyset.
        let mut mask: libc::sigset_t = unsafe { std::mem::zeroed() };
        let mut previous: libc::sigset_t = unsafe { std::mem::zeroed() };
        unsafe {
            libc::sigemptyset(&mut mask);
            for signal in [libc::SIGUSR1, libc::SIGUSR2, libc::SIGTERM, libc::SIGINT] {
                libc::sigaddset(&mut mask, signal);
            }
            let code = libc::pthread_sigmask(libc::SIG_BLOCK, &mask, &mut previous);
            if code != 0 {
                return Err(io::Error::from_raw_os_error(code));
            }
        }
        // SAFETY: -1 creates a fresh owned descriptor with the supplied live mask.
        let fd = unsafe { libc::signalfd(-1, &mask, libc::SFD_CLOEXEC | libc::SFD_NONBLOCK) };
        if fd < 0 {
            let error = io::Error::last_os_error();
            unsafe { libc::pthread_sigmask(libc::SIG_SETMASK, &previous, std::ptr::null_mut()) };
            return Err(error);
        }
        Ok(Self {
            // SAFETY: descriptor was freshly created, and ownership is transferred once.
            fd: unsafe { OwnedFd::from_raw_fd(fd) },
            previous,
        })
    }

    pub fn next(&self) -> io::Result<Option<i32>> {
        // SAFETY: signalfd_siginfo is a plain C struct and the buffer is writable.
        let mut info: libc::signalfd_siginfo = unsafe { std::mem::zeroed() };
        let count = unsafe {
            libc::read(
                self.fd.as_raw_fd(),
                (&mut info as *mut libc::signalfd_siginfo).cast(),
                size_of::<libc::signalfd_siginfo>(),
            )
        };
        if count < 0 {
            let error = io::Error::last_os_error();
            if matches!(
                error.kind(),
                io::ErrorKind::WouldBlock | io::ErrorKind::Interrupted
            ) {
                return Ok(None);
            }
            return Err(error);
        }
        if count as usize != size_of::<libc::signalfd_siginfo>() {
            return Err(io::Error::other("short signalfd read"));
        }
        Ok(Some(info.ssi_signo as i32))
    }

    pub fn wait(&self, millis: i32) -> io::Result<()> {
        let mut poll = libc::pollfd {
            fd: self.fd.as_raw_fd(),
            events: libc::POLLIN,
            revents: 0,
        };
        // SAFETY: one live pollfd and a bounded timeout.
        if unsafe { libc::poll(&mut poll, 1, millis) } < 0 {
            let error = io::Error::last_os_error();
            if error.kind() != io::ErrorKind::Interrupted {
                return Err(error);
            }
        }
        Ok(())
    }
}

impl Drop for Signals {
    fn drop(&mut self) {
        // SAFETY: restore this thread's original mask after owned workers have stopped.
        unsafe { libc::pthread_sigmask(libc::SIG_SETMASK, &self.previous, std::ptr::null_mut()) };
    }
}
