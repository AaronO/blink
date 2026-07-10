/*-*- mode:c;indent-tabs-mode:nil;c-basic-offset:2;tab-width:8;coding:utf-8 -*-│
│ vi: set et ft=c ts=2 sts=2 sw=2 fenc=utf-8                               :vi │
╞══════════════════════════════════════════════════════════════════════════════╡
│ Unix98 pseudo-terminals (ptmx/pts) for the OWC blink-on-wasm build.          │
│                                                                              │
│ See blink/owcpty.h for the architecture overview. This file owns the pair    │
│ registry, the byte queues and the minimal-but-correct line discipline; the   │
│ syscall glue (open interception, ioctls, poll probes, scheduler parking)     │
│ lives in open.c / ioctl.c / syscall.c / owcsched.c.                          │
╚─────────────────────────────────────────────────────────────────────────────*/
#include "blink/owcpty.h"

#ifdef OWC_WASM
#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include "blink/endian.h"
#include "blink/errno.h"
#include "blink/linux.h"
// keeps POLLIN/POLLHUP/O_* Linux-shaped, matching every caller (they all
// include machine.h -> owc.h); wasi-libc's raw constants differ.
#include "blink/owc.h"
#include "blink/owcsched.h"

static struct OwcPty *g_owc_ptys;
static struct OwcPtyFd *g_owc_pty_fds;
static int g_owc_pty_next_key = OWC_PTY_KEY_BASE;

////////////////////////////////////////////////////////////////////////////////
// byte queues

static size_t PtyBufSpace(const struct OwcPtyBuf *b) {
  return b->len >= OWC_PTY_BUF_CAP ? 0 : OWC_PTY_BUF_CAP - b->len;
}

static int PtyBufPush(struct OwcPtyBuf *b, const u8 *p, size_t n) {
  u8 *q;
  size_t cap;
  if (!n) return 0;
  if (b->len + n > b->cap) {
    cap = b->cap ? b->cap : 256;
    while (cap < b->len + n) cap *= 2;
    if (!(q = (u8 *)realloc(b->p, cap))) return -1;
    b->p = q;
    b->cap = cap;
  }
  memcpy(b->p + b->len, p, n);
  b->len += n;
  return 0;
}

static size_t PtyBufPop(struct OwcPtyBuf *b, u8 *out, size_t n) {
  if (n > b->len) n = b->len;
  if (out) memcpy(out, b->p, n);
  memmove(b->p, b->p + n, b->len - n);
  b->len -= n;
  return n;
}

static void PtyBufClear(struct OwcPtyBuf *b) {
  b->len = 0;
}

static void PtyBufFree(struct OwcPtyBuf *b) {
  free(b->p);
  memset(b, 0, sizeof(*b));
}

////////////////////////////////////////////////////////////////////////////////
// canonical records

static int PtyPushRec(struct OwcPty *pty, size_t len) {
  size_t *q;
  int cap;
  if (pty->nrecs == pty->caprecs) {
    cap = pty->caprecs ? pty->caprecs * 2 : 16;
    if (!(q = (size_t *)realloc(pty->recs, cap * sizeof(*q)))) return -1;
    pty->recs = q;
    pty->caprecs = cap;
  }
  pty->recs[pty->nrecs++] = len;
  return 0;
}

static void PtyPopRec(struct OwcPty *pty) {
  if (pty->nrecs) {
    memmove(pty->recs, pty->recs + 1, (pty->nrecs - 1) * sizeof(*pty->recs));
    --pty->nrecs;
  }
}

static void PtyClearRecs(struct OwcPty *pty) {
  pty->nrecs = 0;
}

////////////////////////////////////////////////////////////////////////////////
// termios helpers

static u32 PtyIflag(const struct OwcPty *pty) {
  return Read32(pty->termios.iflag);
}

static u32 PtyOflag(const struct OwcPty *pty) {
  return Read32(pty->termios.oflag);
}

static u32 PtyLflag(const struct OwcPty *pty) {
  return Read32(pty->termios.lflag);
}

static u8 PtyCc(const struct OwcPty *pty, int i) {
  return 0 <= i && i < NCCS_LINUX ? pty->termios.cc[i] : 0;
}

static bool PtyCanon(const struct OwcPty *pty) {
  return !!(PtyLflag(pty) & ICANON_LINUX);
}

static void PtyDefaultTermios(struct termios_linux *t) {
  memset(t, 0, sizeof(*t));
  Write32(t->iflag, ICRNL_LINUX | IXON_LINUX);
  Write32(t->oflag, OPOST_LINUX | ONLCR_LINUX);
  Write32(t->cflag, B38400_LINUX | CS8_LINUX | CREAD_LINUX | HUPCL_LINUX);
  Write32(t->lflag, ISIG_LINUX | ICANON_LINUX | ECHO_LINUX | ECHOE_LINUX |
                        ECHOK_LINUX | ECHOCTL_LINUX | IEXTEN_LINUX);
  t->cc[VINTR_LINUX] = 3;     // ^C
  t->cc[VQUIT_LINUX] = 28;    // ^\ .
  t->cc[VERASE_LINUX] = 127;  // DEL
  t->cc[VKILL_LINUX] = 21;    // ^U
  t->cc[VEOF_LINUX] = 4;      // ^D
  t->cc[VTIME_LINUX] = 0;
  t->cc[VMIN_LINUX] = 1;
  t->cc[VSTART_LINUX] = 17;  // ^Q
  t->cc[VSTOP_LINUX] = 19;   // ^S
  t->cc[VSUSP_LINUX] = 26;   // ^Z
}

////////////////////////////////////////////////////////////////////////////////
// registry

struct OwcPty *OwcPtyFindUnit(int unit) {
  struct OwcPty *p;
  for (p = g_owc_ptys; p; p = p->next) {
    if (p->unit == unit) return p;
  }
  return 0;
}

struct OwcPty *OwcPtyFindSession(int sid) {
  struct OwcPty *p;
  if (sid <= 0) return 0;
  for (p = g_owc_ptys; p; p = p->next) {
    if (p->sid == sid) return p;
  }
  return 0;
}

struct OwcPtyFd *OwcPtyFindKey(int key) {
  struct OwcPtyFd *f;
  for (f = g_owc_pty_fds; f; f = f->next) {
    if (f->key == key) return f;
  }
  return 0;
}

static struct OwcPtyFd *PtyNewFd(struct OwcPty *pty, bool master) {
  struct OwcPtyFd *f;
  if (!(f = (struct OwcPtyFd *)calloc(1, sizeof(*f)))) return 0;
  f->key = g_owc_pty_next_key++;
  f->master = master;
  f->pty = pty;
  f->next = g_owc_pty_fds;
  g_owc_pty_fds = f;
  ++pty->refs;
  if (master) {
    ++pty->master_opens;
  } else {
    ++pty->slave_opens;
    pty->slave_ever_opened = true;
  }
  return f;
}

struct OwcPtyFd *OwcPtyOpenMaster(void) {
  int unit;
  struct OwcPty *pty;
  struct OwcPtyFd *f;
  for (unit = 0; OwcPtyFindUnit(unit); ++unit) {
  }
  if (!(pty = (struct OwcPty *)calloc(1, sizeof(*pty)))) return 0;
  pty->unit = unit;
  pty->locked = true;
  PtyDefaultTermios(&pty->termios);
  pty->next = g_owc_ptys;
  g_owc_ptys = pty;
  if (!(f = PtyNewFd(pty, true))) {
    g_owc_ptys = pty->next;
    free(pty);
    return 0;
  }
  return f;
}

struct OwcPtyFd *OwcPtyOpenSlaveOf(struct OwcPty *pty) {
  if (!pty->master_opens) return 0;
  return PtyNewFd(pty, false);
}

struct OwcPtyFd *OwcPtyOpenSlave(int unit, int *err) {
  struct OwcPty *pty;
  struct OwcPtyFd *f;
  *err = -ENOENT_LINUX;
  if (!(pty = OwcPtyFindUnit(unit))) return 0;
  // Linux: the pts node vanishes once the master is gone, and opening a
  // still-locked slave fails with EIO.
  if (!pty->master_opens) return 0;
  if (pty->locked) {
    *err = -EIO_LINUX;
    return 0;
  }
  if (!(f = PtyNewFd(pty, false))) {
    *err = -ENOMEM_LINUX;
    return 0;
  }
  return f;
}

static void PtyFree(struct OwcPty *pty) {
  struct OwcPty **p;
  for (p = &g_owc_ptys; *p; p = &(*p)->next) {
    if (*p == pty) {
      *p = pty->next;
      break;
    }
  }
  PtyBufFree(&pty->out);
  PtyBufFree(&pty->cooked);
  PtyBufFree(&pty->line);
  free(pty->recs);
  free(pty);
}

// FdCb close: called by CloseFd() exactly once per registry entry, when
// the last dup/fork reference to the open goes away.
static int OwcPtyCloseCb(int key) {
  struct OwcPtyFd **p, *f;
  struct OwcPty *pty;
  for (p = &g_owc_pty_fds; (f = *p); p = &f->next) {
    if (f->key == key) break;
  }
  if (!f) return ebadf();
  *p = f->next;
  pty = f->pty;
  if (f->master) {
    if (!--pty->master_opens) {
      // hangup: the session loses its terminal
      OwcPtySignalFg(pty, SIGHUP_LINUX);
    }
  } else {
    --pty->slave_opens;
  }
  if (!--pty->refs) PtyFree(pty);
  free(f);
  return 0;
}

////////////////////////////////////////////////////////////////////////////////
// line discipline

void OwcPtySignalFg(struct OwcPty *pty, int sig) {
  int pgrp = pty->fgpgrp > 0 ? pty->fgpgrp : pty->sid;
  if (pgrp > 0 && OwcSchedIsActive()) {
    OwcSchedSignalPgrp(pgrp, sig);
  }
}

// slave->master byte, applying OPOST. best effort: returns 0 if it fit.
static int PtyOutputByte(struct OwcPty *pty, u8 c) {
  static const u8 kCrLf[2] = {'\r', '\n'};
  if ((PtyOflag(pty) & (OPOST_LINUX | ONLCR_LINUX)) ==
          (OPOST_LINUX | ONLCR_LINUX) &&
      c == '\n') {
    return PtyBufPush(&pty->out, kCrLf, 2);
  }
  return PtyBufPush(&pty->out, &c, 1);
}

// echo of an input byte (runs through output processing; drops if full)
static void PtyEcho(struct OwcPty *pty, u8 c) {
  u32 lflag = PtyLflag(pty);
  u8 caret[2];
  if (!(lflag & ECHO_LINUX)) return;
  if (PtyBufSpace(&pty->out) < 2) return;
  if (c < 32 && c != '\n' && c != '\t' && (lflag & ECHOCTL_LINUX)) {
    caret[0] = '^';
    caret[1] = c + 64;
    PtyBufPush(&pty->out, caret, 2);
    return;
  }
  PtyOutputByte(pty, c);
}

static void PtyEchoErase(struct OwcPty *pty) {
  static const u8 kBs[3] = {'\b', ' ', '\b'};
  if (PtyLflag(pty) & ECHO_LINUX) PtyBufPush(&pty->out, kBs, 3);
}

// commits the partial line (plus optional terminator) as a slave-readable
// canonical record.
static int PtyCommitLine(struct OwcPty *pty) {
  size_t n = pty->line.len;
  if (PtyBufPush(&pty->cooked, pty->line.p, n) == -1) return -1;
  if (PtyPushRec(pty, n) == -1) return -1;
  PtyBufClear(&pty->line);
  return 0;
}

// master-side write == terminal input. returns bytes consumed, or -1 with
// host errno (EAGAIN when nothing could be queued).
static ssize_t PtyMasterWrite(struct OwcPty *pty, const u8 *p, size_t n) {
  size_t i;
  u8 c;
  u32 iflag, lflag;
  for (i = 0; i < n; ++i) {
    iflag = PtyIflag(pty);
    lflag = PtyLflag(pty);
    if (pty->cooked.len + pty->line.len >= OWC_PTY_BUF_CAP) break;
    c = p[i];
    if (c == '\r' && (iflag & IGNCR_LINUX)) continue;
    if (c == '\r' && (iflag & ICRNL_LINUX)) c = '\n';
    else if (c == '\n' && (iflag & INLCR_LINUX)) c = '\r';
    if (lflag & ISIG_LINUX) {
      int sig = 0;
      if (c && c == PtyCc(pty, VINTR_LINUX)) sig = SIGINT_LINUX;
      else if (c && c == PtyCc(pty, VQUIT_LINUX)) sig = SIGQUIT_LINUX;
      else if (c && c == PtyCc(pty, VSUSP_LINUX)) sig = SIGTSTP_LINUX;
      if (sig) {
        PtyEcho(pty, c);
        if (!(lflag & NOFLSH_LINUX)) {
          PtyBufClear(&pty->line);
        }
        OwcPtySignalFg(pty, sig);
        continue;
      }
    }
    if (lflag & ICANON_LINUX) {
      if (c && c == PtyCc(pty, VERASE_LINUX)) {
        if (pty->line.len) {
          --pty->line.len;
          PtyEchoErase(pty);
        }
        continue;
      }
      if (c && c == PtyCc(pty, VKILL_LINUX)) {
        while (pty->line.len) {
          --pty->line.len;
          PtyEchoErase(pty);
        }
        continue;
      }
      if (c && c == PtyCc(pty, VEOF_LINUX)) {
        // flush without the EOF char; empty line -> EOF mark (read()==0)
        if (PtyCommitLine(pty) == -1) break;
        continue;
      }
      if (c == '\n' || (c && c == PtyCc(pty, VEOL_LINUX))) {
        if (PtyBufPush(&pty->line, &c, 1) == -1) break;
        PtyEcho(pty, c);
        if (PtyCommitLine(pty) == -1) break;
        continue;
      }
      if (PtyBufPush(&pty->line, &c, 1) == -1) break;
      PtyEcho(pty, c);
    } else {
      if (PtyBufPush(&pty->cooked, &c, 1) == -1) break;
      PtyEcho(pty, c);
    }
  }
  if (!i && n) {
    errno = EAGAIN;
    return -1;
  }
  return i;
}

// slave-side write == program output. returns bytes consumed or -1/errno.
static ssize_t PtySlaveWrite(struct OwcPty *pty, const u8 *p, size_t n) {
  size_t i;
  if (!pty->master_opens) {
    errno = EIO;
    return -1;
  }
  for (i = 0; i < n; ++i) {
    if (PtyBufSpace(&pty->out) < 2) break;  // worst case \n -> \r\n
    if (PtyOutputByte(pty, p[i]) == -1) break;
  }
  if (!i && n) {
    errno = EAGAIN;
    return -1;
  }
  return i;
}

static ssize_t PtyMasterRead(struct OwcPty *pty, u8 *p, size_t n) {
  if (pty->out.len) return PtyBufPop(&pty->out, p, n);
  if (pty->slave_ever_opened && !pty->slave_opens) {
    errno = EIO;
    return -1;
  }
  errno = EAGAIN;
  return -1;
}

static ssize_t PtySlaveRead(struct OwcPty *pty, u8 *p, size_t n) {
  size_t take;
  if (PtyCanon(pty)) {
    if (!pty->nrecs) {
      if (!pty->master_opens) return 0;  // hangup == EOF
      errno = EAGAIN;
      return -1;
    }
    if (!pty->recs[0]) {  // VEOF mark
      PtyPopRec(pty);
      return 0;
    }
    take = pty->recs[0] < n ? pty->recs[0] : n;
    take = PtyBufPop(&pty->cooked, p, take);
    pty->recs[0] -= take;
    if (!pty->recs[0]) PtyPopRec(pty);
    return take;
  }
  PtyClearRecs(pty);  // record boundaries are meaningless in raw mode
  if (!pty->cooked.len) {
    if (!pty->master_opens) return 0;
    errno = EAGAIN;
    return -1;
  }
  return PtyBufPop(&pty->cooked, p, n);
}

////////////////////////////////////////////////////////////////////////////////
// endpoint api

ssize_t OwcPtyEndpointWrite(struct OwcPtyFd *pfd, const void *buf, size_t len) {
  return pfd->master ? PtyMasterWrite(pfd->pty, (const u8 *)buf, len)
                     : PtySlaveWrite(pfd->pty, (const u8 *)buf, len);
}

ssize_t OwcPtyEndpointRead(struct OwcPtyFd *pfd, void *buf, size_t len) {
  return pfd->master ? PtyMasterRead(pfd->pty, (u8 *)buf, len)
                     : PtySlaveRead(pfd->pty, (u8 *)buf, len);
}

short OwcPtyEndpointPoll(struct OwcPtyFd *pfd, short events) {
  short re = 0;
  struct OwcPty *pty = pfd->pty;
  if (pfd->master) {
    if (pty->out.len) re |= POLLIN;
    if (pty->slave_ever_opened && !pty->slave_opens) re |= POLLHUP | POLLIN;
    if (pty->cooked.len + pty->line.len < OWC_PTY_BUF_CAP) re |= POLLOUT;
  } else {
    if (PtyCanon(pty) ? pty->nrecs > 0 : pty->cooked.len > 0) re |= POLLIN;
    if (!pty->master_opens) re |= POLLHUP | POLLIN;  // EOF is readable
    if (pty->master_opens && PtyBufSpace(&pty->out) >= 2) re |= POLLOUT;
  }
  return re & (events | POLLHUP | POLLERR);
}

////////////////////////////////////////////////////////////////////////////////
// ioctl support

void OwcPtySetTermios(struct OwcPty *pty, const struct termios_linux *tio,
                      bool flush_input) {
  bool was_canon = PtyCanon(pty);
  memcpy(&pty->termios, tio, sizeof(pty->termios));
  if (flush_input) {
    PtyBufClear(&pty->cooked);
    PtyBufClear(&pty->line);
    PtyClearRecs(pty);
    return;
  }
  if (was_canon && !PtyCanon(pty)) {
    // canonical -> raw: the partial line becomes immediately readable and
    // record boundaries stop mattering.
    PtyBufPush(&pty->cooked, pty->line.p, pty->line.len);
    PtyBufClear(&pty->line);
    PtyClearRecs(pty);
  } else if (!was_canon && PtyCanon(pty)) {
    // raw -> canonical: treat whatever is pending as one record.
    PtyClearRecs(pty);
    if (pty->cooked.len) PtyPushRec(pty, pty->cooked.len);
  }
}

void OwcPtySetWinsize(struct OwcPty *pty, const struct winsize_linux *ws) {
  if (memcmp(&pty->winsize, ws, sizeof(*ws))) {
    memcpy(&pty->winsize, ws, sizeof(pty->winsize));
    OwcPtySignalFg(pty, SIGWINCH_LINUX);
  }
}

void OwcPtyFlushQueue(struct OwcPty *pty, int queue) {
  if (queue == TCIFLUSH_LINUX || queue == TCIOFLUSH_LINUX) {
    PtyBufClear(&pty->cooked);
    PtyBufClear(&pty->line);
    PtyClearRecs(pty);
  }
  if (queue == TCOFLUSH_LINUX || queue == TCIOFLUSH_LINUX) {
    PtyBufClear(&pty->out);
  }
}

int OwcPtyInputReadable(struct OwcPty *pty) {
  size_t n = 0;
  int i;
  if (PtyCanon(pty)) {
    for (i = 0; i < pty->nrecs; ++i) n += pty->recs[i];
  } else {
    n = pty->cooked.len;
  }
  return n > 0x7fffffff ? 0x7fffffff : (int)n;
}

////////////////////////////////////////////////////////////////////////////////
// FdCb plumbing (receives the registry key via fd->fildes)

static ssize_t OwcPtyReadvCb(int key, const struct iovec *iov, int iovcnt) {
  int i;
  ssize_t rc;
  size_t total = 0;
  struct OwcPtyFd *pfd;
  if (!(pfd = OwcPtyFindKey(key))) {
    errno = EBADF;
    return -1;
  }
  for (i = 0; i < iovcnt; ++i) {
    if (!iov[i].iov_len) continue;
    rc = OwcPtyEndpointRead(pfd, iov[i].iov_base, iov[i].iov_len);
    if (rc < 0) return total ? (ssize_t)total : rc;
    total += rc;
    // stop at EOF, a canonical record boundary, or queue drain
    if ((size_t)rc < iov[i].iov_len) break;
    if (pfd->master ? !pfd->pty->out.len : true) break;
  }
  return total;
}

static ssize_t OwcPtyWritevCb(int key, const struct iovec *iov, int iovcnt) {
  int i;
  ssize_t rc;
  size_t total = 0;
  struct OwcPtyFd *pfd;
  if (!(pfd = OwcPtyFindKey(key))) {
    errno = EBADF;
    return -1;
  }
  for (i = 0; i < iovcnt; ++i) {
    if (!iov[i].iov_len) continue;
    rc = OwcPtyEndpointWrite(pfd, iov[i].iov_base, iov[i].iov_len);
    if (rc < 0) return total ? (ssize_t)total : rc;
    total += rc;
    if ((size_t)rc < iov[i].iov_len) break;
  }
  return total;
}

static int OwcPtyPollCb(struct pollfd *fds, nfds_t nfds, int timeout) {
  short re;
  struct OwcPtyFd *pfd;
  (void)timeout;
  if (nfds != 1) return einval();
  if (!(pfd = OwcPtyFindKey(fds[0].fd))) {
    fds[0].revents = POLLNVAL;
    return 1;
  }
  re = OwcPtyEndpointPoll(pfd, fds[0].events);
  fds[0].revents = re;
  return re ? 1 : 0;
}

// SysIoctl dispatches pty fds before ever calling through the cb, but the
// unasserts in SysIoctl require non-null members.
static int OwcPtyTcgetattrCb(int key, struct termios *tio) {
  (void)key;
  (void)tio;
  errno = ENOTSUP;
  return -1;
}

static int OwcPtyTcsetattrCb(int key, int actions, const struct termios *tio) {
  (void)key;
  (void)actions;
  (void)tio;
  errno = ENOTSUP;
  return -1;
}

static int OwcPtyTcgetwinsizeCb(int key, struct winsize *ws) {
  (void)key;
  (void)ws;
  errno = ENOTSUP;
  return -1;
}

static int OwcPtyTcsetwinsizeCb(int key, const struct winsize *ws) {
  (void)key;
  (void)ws;
  errno = ENOTSUP;
  return -1;
}

const struct FdCb kFdCbOwcPty = {
    .close = OwcPtyCloseCb,
    .readv = OwcPtyReadvCb,
    .writev = OwcPtyWritevCb,
    .poll = OwcPtyPollCb,
    .tcgetattr = OwcPtyTcgetattrCb,
    .tcsetattr = OwcPtyTcsetattrCb,
    .tcgetwinsize = OwcPtyTcgetwinsizeCb,
    .tcsetwinsize = OwcPtyTcsetwinsizeCb,
};

#endif /* OWC_WASM */
