#ifndef BLINK_OWCPTY_H_
#define BLINK_OWCPTY_H_
#include "blink/builtin.h"

#ifdef OWC_WASM
#include <poll.h>
#include <stdbool.h>
#include <stddef.h>
#include <sys/uio.h>

#include "blink/fds.h"
#include "blink/linux.h"
#include "blink/types.h"

// Unix98 pseudo-terminal pairs for the OWC (blink-on-wasm) build.
//
// A pair is created when a guest opens /dev/ptmx; the slave side appears
// as /dev/pts/<unit> once TIOCSPTLCK unlocks it. Both ends are plumbed
// through blink's struct Fd machinery with a dedicated FdCb (kFdCbOwcPty):
// each *open* allocates a registry entry keyed by a globally unique token
// stored in fd->fildes, so dup()/dup2()/fork()/exec() — which all go
// through ShareFd() and preserve fd->fildes + fd->cb + owc_refcount —
// share the same endpoint, and CloseFd() calls kFdCbOwcPty.close(key)
// exactly once when the last reference goes away. Keys start at
// OWC_PTY_KEY_BASE, far above any guest fd number or VFS fd, so they can
// never alias another subsystem's descriptor space (unlike the synthetic
// eventfd/epoll fds, whose keys are guest fd numbers and can collide
// across fork()ed Systems).
//
// The line discipline is intentionally minimal but correct for the
// terminal-emulator bring-up path (foot/havoc set raw mode early):
// ICANON line buffering with VERASE/VKILL/VEOF, ECHO, ISIG (VINTR/VQUIT/
// VSUSP -> signal to the foreground process group), ICRNL on input and
// OPOST+ONLCR on output. VMIN/VTIME are approximated: a blocking read
// returns as soon as >=1 byte (raw) or one complete line (canonical) is
// available.

#define OWC_PTY_KEY_BASE 0x40000000
#define OWC_PTY_BUF_CAP  65536

struct OwcPtyBuf {
  u8 *p;
  size_t len;
  size_t cap;
};

struct OwcPty {
  int unit;               // /dev/pts/<unit>
  int refs;               // live registry entries (endpoints)
  int master_opens;       // endpoints on the master side
  int slave_opens;        // endpoints on the slave side
  bool slave_ever_opened;
  bool locked;            // TIOCSPTLCK state (starts locked, like Linux)
  int sid;                // controlling session id (0 = none)
  int fgpgrp;             // foreground process group (0 = none)
  struct termios_linux termios;  // guest-format; one per pair (slave ldisc)
  struct winsize_linux winsize;
  struct OwcPtyBuf out;     // slave -> master (post-OPOST, incl. echo)
  struct OwcPtyBuf cooked;  // ldisc-complete input, readable by the slave
  struct OwcPtyBuf line;    // canonical partial line (not yet readable)
  // canonical record lengths inside `cooked`: a slave read stops at a
  // record boundary; a zero-length record is an EOF mark (VEOF).
  size_t *recs;
  int nrecs;
  int caprecs;
  struct OwcPty *next;
};

// registry entry: one per successful open() of either end.
struct OwcPtyFd {
  int key;  // stored in struct Fd::fildes
  bool master;
  struct OwcPty *pty;
  struct OwcPtyFd *next;
};

// FdCb installed on every pty fd. readv/writev/poll/close receive the
// registry key (fd->fildes).
extern const struct FdCb kFdCbOwcPty;

static inline bool OwcPtyIsCb(const struct FdCb *cb) {
  return cb == &kFdCbOwcPty;
}

// open/close (registry level)
struct OwcPtyFd *OwcPtyOpenMaster(void);
// opens the slave of pts unit `unit`; on failure returns NULL and sets
// *err to a NEGATIVE linux errno (-ENOENT_LINUX, -EIO_LINUX).
struct OwcPtyFd *OwcPtyOpenSlave(int unit, int *err);
struct OwcPtyFd *OwcPtyFindKey(int key);
// pty whose controlling session is `sid` (for /dev/tty), or NULL.
struct OwcPty *OwcPtyFindSession(int sid);
struct OwcPty *OwcPtyFindUnit(int unit);
// opens the slave of an already-resolved pair (for /dev/tty).
struct OwcPtyFd *OwcPtyOpenSlaveOf(struct OwcPty *pty);

// io on an endpoint; return bytes or -1 with HOST errno (EAGAIN, EIO).
ssize_t OwcPtyEndpointWrite(struct OwcPtyFd *pfd, const void *buf, size_t len);
ssize_t OwcPtyEndpointRead(struct OwcPtyFd *pfd, void *buf, size_t len);
// zero-timeout readiness probe; returns host POLLIN/POLLOUT/POLLHUP bits.
short OwcPtyEndpointPoll(struct OwcPtyFd *pfd, short events);

// ioctl support
void OwcPtySetTermios(struct OwcPty *pty, const struct termios_linux *tio,
                      bool flush_input);
void OwcPtySetWinsize(struct OwcPty *pty, const struct winsize_linux *ws);
void OwcPtyFlushQueue(struct OwcPty *pty, int queue);  // TCIFLUSH_LINUX etc
int OwcPtyInputReadable(struct OwcPty *pty);           // FIONREAD (slave)
void OwcPtySignalFg(struct OwcPty *pty, int sig);

#endif /* OWC_WASM */
#endif /* BLINK_OWCPTY_H_ */
