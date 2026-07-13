#include "blink/owc.h"

#ifdef OWC_WASM
#include <limits.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/times.h>

#include "blink/endian.h"
#include "blink/linux.h"
#include "blink/machine.h"
#include "blink/macros.h"

#define OWC_STAT_SIZE 128

static pid_t g_owc_sid;
static pid_t g_owc_pgrp;
static pid_t g_owc_tty_pgrp;
static mode_t g_owc_umask;
static bool g_owc_tty_termios_init;
static struct termios g_owc_tty_termios;

static int OwcLen(const char *s) {
  return s ? strlen(s) : 0;
}

static const char *OwcDevfsPath(const char *path, char buf[PATH_MAX]) {
  int len;
  if (!path) return path;
  if (!strcmp(path, "/null")) return "/dev/null";
  if (!strcmp(path, "/zero")) return "/dev/zero";
  if (!strcmp(path, "/random")) return "/dev/random";
  if (!strcmp(path, "/urandom")) return "/dev/urandom";
  if (!strcmp(path, "/tty")) return "/dev/tty";
  if (!strcmp(path, "/console")) return "/dev/console";
  if (!strcmp(path, "/stdin")) return "/dev/stdin";
  if (!strcmp(path, "/stdout")) return "/dev/stdout";
  if (!strcmp(path, "/stderr")) return "/dev/stderr";
  if (!strcmp(path, "/fd")) return "/dev/fd";
  if (!strncmp(path, "/fd/", 4)) {
    len = OwcLen(path);
    if (len + 4 < PATH_MAX) {
      memcpy(buf, "/dev", 4);
      memcpy(buf + 4, path, len + 1);
      return buf;
    }
  }
  return path;
}

static pid_t OwcPositivePid(void) {
  pid_t pid;
  pid = OwcImportGetpid();
  return pid > 0 ? pid : 1;
}

static void OwcInitSession(void) {
  pid_t pid;
  pid = OwcPositivePid();
  if (g_owc_sid <= 0) g_owc_sid = pid;
  if (g_owc_pgrp <= 0) g_owc_pgrp = pid;
  if (g_owc_tty_pgrp <= 0) g_owc_tty_pgrp = g_owc_pgrp;
}

static void OwcSetCc(int idx, unsigned char ch) {
  if (0 <= idx && idx < (int)ARRAYLEN(g_owc_tty_termios.c_cc)) {
    g_owc_tty_termios.c_cc[idx] = ch;
  }
}

static void OwcInitTtyTermios(void) {
  if (g_owc_tty_termios_init) return;
  memset(&g_owc_tty_termios, 0, sizeof(g_owc_tty_termios));
  g_owc_tty_termios.c_iflag = ICRNL | IXON;
  g_owc_tty_termios.c_oflag = OPOST;
#ifdef ONLCR
  g_owc_tty_termios.c_oflag |= ONLCR;
#endif
  g_owc_tty_termios.c_cflag = CREAD | CS8;
  g_owc_tty_termios.c_lflag = ICANON | ECHO | ISIG | IEXTEN;
  OwcSetCc(VINTR, 3);
  OwcSetCc(VQUIT, 28);
  OwcSetCc(VERASE, 0x7f);
  OwcSetCc(VKILL, 21);
  OwcSetCc(VEOF, 4);
  OwcSetCc(VTIME, 0);
  OwcSetCc(VMIN, 1);
  OwcSetCc(VSTART, 17);
  OwcSetCc(VSTOP, 19);
  OwcSetCc(VSUSP, 26);
  OwcSetCc(VEOL, 0);
#ifdef VREPRINT
  OwcSetCc(VREPRINT, 18);
#endif
#ifdef VWERASE
  OwcSetCc(VWERASE, 23);
#endif
#ifdef VLNEXT
  OwcSetCc(VLNEXT, 22);
#endif
#ifdef VDISCARD
  OwcSetCc(VDISCARD, 15);
#endif
#ifdef VEOL2
  OwcSetCc(VEOL2, 0);
#endif
  g_owc_tty_termios_init = true;
}

// ── Canonical-mode tty line discipline ─────────────────────────────────
//
// The host delivers raw keystrokes with no buffering and no echo; every
// termios consumer that "worked" (busybox ash, readline, reline) sets raw
// mode and edits/echoes itself. Plain-fgets programs (LuaJIT's REPL) rely
// on the kernel line discipline: ICRNL translation, ECHO, VERASE editing,
// and line-at-a-time delivery. This implements that between the host byte
// source and guest tty reads. State is global, matching g_owc_tty_termios
// (one shared controlling terminal per wasm instance).

#define OWC_LDISC_BUF_MAX 4096
#define OWC_LDISC_SEG_MAX 32

// Completed input awaiting delivery, split into read-boundary segments
// (one per newline-terminated line or VEOF flush).
static char g_owc_ldisc_cooked[OWC_LDISC_BUF_MAX];
static size_t g_owc_ldisc_cooked_len;
static size_t g_owc_ldisc_seg[OWC_LDISC_SEG_MAX];
static int g_owc_ldisc_seg_count;
static char g_owc_ldisc_edit[OWC_LDISC_BUF_MAX];  // line under edit
static size_t g_owc_ldisc_edit_len;
static bool g_owc_ldisc_eof;  // VEOF at line start: deliver one EOF

static void OwcLdiscEcho(int fd, const char *s, size_t n) {
  // Echo goes to the tty output; host fd 0 is not writable.
  OwcWrite(fd == 0 ? 1 : fd, s, n);
}

static void OwcLdiscFlushEdit(void) {
  size_t room = sizeof(g_owc_ldisc_cooked) - g_owc_ldisc_cooked_len;
  size_t n = MIN(room, g_owc_ldisc_edit_len);
  if (!n && g_owc_ldisc_edit_len) return;  // full: drop like a real ldisc
  memcpy(g_owc_ldisc_cooked + g_owc_ldisc_cooked_len, g_owc_ldisc_edit, n);
  g_owc_ldisc_cooked_len += n;
  g_owc_ldisc_edit_len = 0;
  if (g_owc_ldisc_seg_count < OWC_LDISC_SEG_MAX) {
    g_owc_ldisc_seg[g_owc_ldisc_seg_count++] = n;
  } else {
    // Segment ring full: merge into the last boundary (degraded, safe).
    g_owc_ldisc_seg[OWC_LDISC_SEG_MAX - 1] += n;
  }
}

static ssize_t OwcLdiscDeliver(void *buf, size_t size) {
  size_t n = MIN(size, g_owc_ldisc_seg[0]);
  memcpy(buf, g_owc_ldisc_cooked, n);
  memmove(g_owc_ldisc_cooked, g_owc_ldisc_cooked + n,
          g_owc_ldisc_cooked_len - n);
  g_owc_ldisc_cooked_len -= n;
  if (!(g_owc_ldisc_seg[0] -= n)) {
    memmove(g_owc_ldisc_seg, g_owc_ldisc_seg + 1,
            (--g_owc_ldisc_seg_count) * sizeof(g_owc_ldisc_seg[0]));
  }
  return n;
}

static void OwcLdiscInput(int fd, const char *data, size_t size) {
  size_t i;
  bool echo = !!(g_owc_tty_termios.c_lflag & ECHO);
  for (i = 0; i < size; ++i) {
    char c = data[i];
    if (c == '\r' && (g_owc_tty_termios.c_iflag & IGNCR)) continue;
    if (c == '\r' && (g_owc_tty_termios.c_iflag & ICRNL)) c = '\n';
    else if (c == '\n' && (g_owc_tty_termios.c_iflag & INLCR)) c = '\r';
    if ((unsigned char)c == g_owc_tty_termios.c_cc[VERASE]) {
      if (g_owc_ldisc_edit_len) {
        --g_owc_ldisc_edit_len;
        if (echo) OwcLdiscEcho(fd, "\b \b", 3);
      }
      continue;
    }
    if ((unsigned char)c == g_owc_tty_termios.c_cc[VKILL]) {
      while (g_owc_ldisc_edit_len) {
        --g_owc_ldisc_edit_len;
        if (echo) OwcLdiscEcho(fd, "\b \b", 3);
      }
      continue;
    }
    if (g_owc_tty_termios.c_cc[VEOF] &&
        (unsigned char)c == g_owc_tty_termios.c_cc[VEOF]) {
      if (g_owc_ldisc_edit_len) {
        OwcLdiscFlushEdit();  // deliver partial line, no newline
      } else {
        g_owc_ldisc_eof = true;
      }
      continue;
    }
    if (c == '\n') {
      if (g_owc_ldisc_edit_len < sizeof(g_owc_ldisc_edit)) {
        g_owc_ldisc_edit[g_owc_ldisc_edit_len++] = c;
      }
      if (echo || (g_owc_tty_termios.c_lflag & ECHONL)) {
        OwcLdiscEcho(fd, "\n", 1);
      }
      OwcLdiscFlushEdit();
      continue;
    }
    if (g_owc_ldisc_edit_len < sizeof(g_owc_ldisc_edit) - 1) {
      g_owc_ldisc_edit[g_owc_ldisc_edit_len++] = c;
      // Echo printable bytes (and tab); control bytes stay invisible.
      if (echo && ((unsigned char)c >= 0x20 || c == '\t')) {
        OwcLdiscEcho(fd, &c, 1);
      }
    }
  }
}

bool OwcTtyLdiscApplies(int fd) {
  // Gate strictly on the host's isatty answer: docker run without -t and
  // piped/harness stdin report non-tty and keep raw byte semantics.
  int savederr = errno;
  int rc = OwcImportIsatty(fd);
  errno = savederr;
  if (rc <= 0) return false;
  OwcInitTtyTermios();
  return true;
}

ssize_t OwcTtyLdiscRead(int fd, void *buf, size_t size) {
  char tmp[256];
  ssize_t rc;
  if (!size) return 0;
  for (;;) {
    // Deliver pending cooked segments first (at most one per read) so a
    // canonical→raw mode switch never loses typed-ahead lines.
    if (g_owc_ldisc_seg_count) return OwcLdiscDeliver(buf, size);
    if (g_owc_ldisc_eof) {
      g_owc_ldisc_eof = false;
      return 0;
    }
    if (!(g_owc_tty_termios.c_lflag & ICANON)) {
      if (g_owc_ldisc_edit_len) {
        OwcLdiscFlushEdit();  // mode-switch remnant becomes readable
        continue;
      }
      // Raw mode: byte-for-byte passthrough (the pre-ldisc behavior),
      // honoring ECHO for the rare raw+echo configuration.
      rc = OwcRead(fd, buf, size);
      if (rc > 0 && (g_owc_tty_termios.c_lflag & ECHO)) {
        OwcLdiscEcho(fd, (const char *)buf, rc);
      }
      return rc;
    }
    rc = OwcRead(fd, tmp, sizeof(tmp));
    if (rc < 0) return rc;  // EAGAIN propagates: caller parks and retries
    if (rc == 0) {
      if (g_owc_ldisc_edit_len) {
        OwcLdiscFlushEdit();
        continue;  // deliver what was typed before hangup
      }
      return 0;
    }
    OwcLdiscInput(fd, tmp, (size_t)rc);
  }
}

int OwcTtyIsatty(int fd) {
  int rc;
  rc = OwcImportIsatty(fd);
  if (rc < 0) return OwcErrno(rc);
  // OWC stdio fds are pseudo-tty endpoints even in a non-pty Node harness.
  if (rc || (0 <= fd && fd <= 2)) return 1;
  errno = ENOTTY;
  return 0;
}

int OwcTtyGetattr(int fd, struct termios *termios) {
  int rc;
  if (!termios) {
    errno = EFAULT;
    return -1;
  }
  if ((rc = OwcTtyIsatty(fd)) <= 0) return -1;
  OwcInitTtyTermios();
  *termios = g_owc_tty_termios;
  return 0;
}

int OwcTtySetattr(int fd, int optional_actions,
                  const struct termios *termios) {
  int rc;
  (void)optional_actions;
  if (!termios) {
    errno = EFAULT;
    return -1;
  }
  if ((rc = OwcTtyIsatty(fd)) <= 0) return -1;
  OwcInitTtyTermios();
  g_owc_tty_termios = *termios;
  return 0;
}

pid_t OwcTtyGetsid(int fd) {
  int rc;
  if ((rc = OwcTtyIsatty(fd)) <= 0) return -1;
  OwcInitSession();
  return g_owc_sid;
}

pid_t OwcTtyGetpgrp(int fd) {
  int rc;
  if ((rc = OwcTtyIsatty(fd)) <= 0) return -1;
  OwcInitSession();
  return g_owc_tty_pgrp > 0 ? g_owc_tty_pgrp : g_owc_pgrp;
}

int OwcTtySetpgrp(int fd, pid_t pgrp) {
  int rc;
  if ((rc = OwcTtyIsatty(fd)) <= 0) return -1;
  OwcInitSession();
  g_owc_tty_pgrp = pgrp > 0 ? pgrp : g_owc_pgrp;
  return 0;
}

int OwcTtyCtty(int fd) {
  int rc;
  if ((rc = OwcTtyIsatty(fd)) <= 0) return -1;
  OwcInitSession();
  return 0;
}

pid_t OwcTtyForegroundPgrp(void) {
  return g_owc_tty_pgrp > 0 ? g_owc_tty_pgrp : 0;
}

uint64_t OwcPendingSignals(void) {
  return (uint64_t)OwcImportPendingSignals();
}

int gethostname(char *name, size_t len) {
  static const char kHost[] = "owc";
  if (len) {
    strncpy(name, kHost, len);
    name[len - 1] = '\0';
  }
  return 0;
}

int getrusage(int who, struct rusage *usage) {
  if (usage) memset(usage, 0, sizeof(*usage));
  return 0;
}

clock_t times(struct tms *buf) {
  if (buf) memset(buf, 0, sizeof(*buf));
  return 0;
}

int cfsetispeed(struct termios *tp, speed_t speed) {
  return 0;
}

int cfsetospeed(struct termios *tp, speed_t speed) {
  return 0;
}

speed_t cfgetospeed(const struct termios *tp) {
  return B38400;
}

int fcntl(int fd, int cmd, ...) {
  int arg = 0;
  va_list va;
  va_start(va, cmd);
  switch (cmd) {
    case F_DUPFD:
    case F_DUPFD_CLOEXEC:
    case F_SETFD:
    case F_SETFL:
      arg = va_arg(va, int);
      break;
    default:
      break;
  }
  va_end(va);
  return OwcFcntl(fd, cmd, arg);
}

ssize_t write(int fd, const void *buf, size_t len) {
  return OwcWrite(fd, buf, len);
}

int OwcErrno(int64_t rc) {
  if (rc < 0) {
    errno = (int)-rc;
    return -1;
  }
  return (int)rc;
}

int OwcReturn(int64_t rc) {
  return OwcErrno(rc);
}

ssize_t OwcReturnSsize(int64_t rc) {
  if (rc < 0) {
    errno = (int)-rc;
    return -1;
  }
  return (ssize_t)rc;
}

int64_t OwcReturnI64(int64_t rc) {
  if (rc < 0) {
    errno = (int)-rc;
    return -1;
  }
  return rc;
}

void OwcStatToHost(struct stat *st, const u8 *buf) {
  memset(st, 0, sizeof(*st));
  st->st_dev = Read64(buf + 0);
  st->st_ino = Read64(buf + 8);
  st->st_mode = Read32(buf + 16);
  st->st_nlink = Read32(buf + 20);
  st->st_uid = Read32(buf + 24);
  st->st_gid = Read32(buf + 28);
  st->st_rdev = Read64(buf + 32);
  st->st_size = Read64(buf + 40);
  st->st_blksize = Read64(buf + 48);
  st->st_blocks = Read64(buf + 56);
  st->st_atim.tv_sec = Read64(buf + 64);
  st->st_atim.tv_nsec = Read32(buf + 72);
  st->st_mtim.tv_sec = Read64(buf + 80);
  st->st_mtim.tv_nsec = Read32(buf + 88);
  st->st_ctim.tv_sec = Read64(buf + 96);
  st->st_ctim.tv_nsec = Read32(buf + 104);
}

int OwcStatPath(const char *path, struct stat *st, bool follow) {
  u8 buf[OWC_STAT_SIZE];
  char pathbuf[PATH_MAX];
  const char *hostpath = OwcDevfsPath(path, pathbuf);
  int rc = follow ? OwcImportStat(hostpath, OwcLen(hostpath), buf)
                  : OwcImportLstat(hostpath, OwcLen(hostpath), buf);
  if (rc < 0) return OwcErrno(rc);
  OwcStatToHost(st, buf);
  return 0;
}

int OwcFstat(int fd, struct stat *st) {
  u8 buf[OWC_STAT_SIZE];
  int rc = OwcImportFstat(fd, buf);
  if (rc < 0) return OwcErrno(rc);
  OwcStatToHost(st, buf);
  return 0;
}

int OwcOpen(const char *path, int flags, int mode) {
  char pathbuf[PATH_MAX];
  const char *hostpath = OwcDevfsPath(path, pathbuf);
  if (flags & O_CREAT) mode &= ~g_owc_umask;
  return OwcReturn(OwcImportOpen(hostpath, OwcLen(hostpath), flags, mode));
}

int OwcClose(int fd) {
  return OwcReturn(OwcImportClose(fd));
}

ssize_t OwcRead(int fd, void *buf, size_t len) {
  return OwcReturnSsize(OwcImportRead(fd, buf, len));
}

ssize_t OwcWrite(int fd, const void *buf, size_t len) {
  return OwcReturnSsize(OwcImportWrite(fd, buf, len));
}

// OWC_TRACE_MISSING=1: report unimplemented syscalls / fcntl cmds on
// stderr; =2 additionally reports EVERY failing syscall (nr + errno).
// The wasm build compiles LOGF out (NDEBUG), so without this the only
// symptom of a missing kernel surface is a mysterious guest errno.
static int OwcTraceLevel(void) {
  static int lvl = -1;
  if (lvl == -1) {
    const char *s = getenv("OWC_TRACE_MISSING");
    lvl = s ? atoi(s) : 0;
    if (lvl < 0) lvl = 0;
  }
  return lvl;
}

void OwcTraceMissing(const char *what, int64_t value) {
  char msg[80];
  int n, saved = errno;
  if (OwcTraceLevel() < 1) return;
  n = snprintf(msg, sizeof(msg), "[owc] missing %s 0x%llx (%lld)\n", what,
               (unsigned long long)value, (long long)value);
  if (n > 0) OwcWrite(2, msg, (size_t)n < sizeof(msg) ? (size_t)n : sizeof(msg) - 1);
  errno = saved;
}

void OwcTraceSyscallFail(int64_t nr, int64_t arg0, int64_t arg1, int err) {
  char msg[120];
  int n, saved = errno;
  if (OwcTraceLevel() < 2) return;
  n = snprintf(msg, sizeof(msg),
               "[owc] syscall 0x%llx(0x%llx, 0x%llx) failed errno=%d\n",
               (unsigned long long)nr, (unsigned long long)arg0,
               (unsigned long long)arg1, err);
  if (n > 0) OwcWrite(2, msg, (size_t)n < sizeof(msg) ? (size_t)n : sizeof(msg) - 1);
  errno = saved;
}

// Level 3: every syscall with args and result (grep fodder for fd-lineage
// bugs). One line per syscall on stderr — only for debugging runs.
void OwcTraceSyscallAll(int64_t nr, int64_t arg0, int64_t arg1, int64_t ret) {
  char msg[120];
  int n, saved = errno;
  if (OwcTraceLevel() < 3) return;
  n = snprintf(msg, sizeof(msg),
               "[owc] sys 0x%llx(0x%llx, 0x%llx) = %lld\n",
               (unsigned long long)nr, (unsigned long long)arg0,
               (unsigned long long)arg1, (long long)ret);
  if (n > 0) OwcWrite(2, msg, (size_t)n < sizeof(msg) ? (size_t)n : sizeof(msg) - 1);
  errno = saved;
}

ssize_t OwcPread(int fd, void *buf, size_t len, off_t off) {
  return OwcReturnSsize(OwcImportPread(fd, buf, len, off));
}

ssize_t OwcPwrite(int fd, const void *buf, size_t len, off_t off) {
  return OwcReturnSsize(OwcImportPwrite(fd, buf, len, off));
}

off_t OwcSeek(int fd, off_t off, int whence) {
  return OwcReturnI64(OwcImportLseek(fd, off, whence));
}

int OwcFsync(int fd) {
  return OwcReturn(OwcImportFsync(fd));
}

int OwcFtruncate(int fd, off_t len) {
  return OwcReturn(OwcImportFtruncate(fd, len));
}

int OwcMkdir(const char *path, mode_t mode) {
  mode &= ~g_owc_umask;
  return OwcReturn(OwcImportMkdir(path, OwcLen(path), mode));
}

int OwcRmdir(const char *path) {
  return OwcReturn(OwcImportRmdir(path, OwcLen(path)));
}

int OwcUnlink(const char *path) {
  return OwcReturn(OwcImportUnlink(path, OwcLen(path)));
}

int OwcRename(const char *from, const char *to) {
  return OwcReturn(OwcImportRename(from, OwcLen(from), to, OwcLen(to)));
}

int OwcLink(const char *from, const char *to) {
  return OwcReturn(OwcImportLink(from, OwcLen(from), to, OwcLen(to)));
}

int OwcSymlink(const char *target, const char *linkpath) {
  return OwcReturn(
      OwcImportSymlink(target, OwcLen(target), linkpath, OwcLen(linkpath)));
}

ssize_t OwcReadlink(const char *path, char *buf, size_t buflen) {
  char pathbuf[PATH_MAX];
  const char *hostpath = OwcDevfsPath(path, pathbuf);
  return OwcReturnSsize(
      OwcImportReadlink(hostpath, OwcLen(hostpath), buf, buflen));
}

int OwcAccess(const char *path, int amode) {
  char pathbuf[PATH_MAX];
  const char *hostpath = OwcDevfsPath(path, pathbuf);
  return OwcReturn(OwcImportAccess(hostpath, OwcLen(hostpath), amode));
}

int OwcChmod(const char *path, mode_t mode) {
  return OwcReturn(OwcImportChmod(path, OwcLen(path), mode));
}

int OwcFchmod(int fd, mode_t mode) {
  return OwcReturn(OwcImportFchmod(fd, mode));
}

int OwcUtimens(const char *path, const struct timespec times[2], int flags) {
  int64_t at_sec = 0;
  int32_t at_nsec = 0;
  int64_t mt_sec = 0;
  int32_t mt_nsec = 0;
  if (times) {
    at_sec = times[0].tv_sec;
    at_nsec = times[0].tv_nsec;
    mt_sec = times[1].tv_sec;
    mt_nsec = times[1].tv_nsec;
  }
  return OwcReturn(OwcImportUtimens(path, OwcLen(path), at_sec, at_nsec,
                                    mt_sec, mt_nsec, flags));
}

int OwcDup(int fd) {
  return OwcReturn(OwcImportDup(fd));
}

int OwcDup2(int oldfd, int newfd) {
  return OwcReturn(OwcImportDup2(oldfd, newfd));
}

int OwcPipe(int fds[2]) {
  u8 out[8];
  int rc = OwcImportPipe(out);
  if (rc < 0) return OwcErrno(rc);
  fds[0] = Read32(out);
  fds[1] = Read32(out + 4);
  return 0;
}

int OwcFcntl(int fd, int cmd, int arg) {
  return OwcReturn(OwcImportFcntl(fd, cmd, arg));
}

int OwcPoll(struct pollfd *fds, nfds_t nfds, int timeout) {
  return OwcReturn(OwcImportPoll(fds, nfds, timeout));
}

int OwcReadinessEpoch(void) {
  return OwcImportReadinessEpoch();
}

int OwcIdleWait(int expected_epoch, int max_ms) {
  if (max_ms <= 0) return 0;
  return OwcReturn(OwcImportIdleWait(expected_epoch, max_ms));
}

int OwcTtyWinsize(int fd, struct winsize *ws) {
  u8 out[4];
  int rc;
  if (!ws) {
    errno = EFAULT;
    return -1;
  }
  if ((rc = OwcTtyIsatty(fd)) <= 0) return -1;
  rc = OwcImportTtyWinsize(fd, out);
  if (rc < 0) return OwcErrno(rc);
  memset(ws, 0, sizeof(*ws));
  ws->ws_row = Read16(out);
  ws->ws_col = Read16(out + 2);
  return 0;
}

int OwcReadDirJson(const char *path, char **out) {
  int rc;
  int cap = 4096;
  char *buf = 0;
  for (;;) {
    char *newbuf = realloc(buf, cap + 1);
    if (!newbuf) {
      free(buf);
      errno = ENOMEM;
      return -1;
    }
    buf = newbuf;
    rc = OwcImportReaddir(path, OwcLen(path), buf, cap);
    if (rc >= 0) {
      buf[rc] = 0;
      *out = buf;
      return rc;
    }
    if (-rc != ERANGE) {
      free(buf);
      return OwcErrno(rc);
    }
    cap *= 2;
  }
}

static int OwcJsonString(char *json, size_t *pos, char *dst, size_t cap) {
  size_t n = 0;
  if (json[*pos] != '"') return -1;
  ++*pos;
  while (json[*pos] && json[*pos] != '"') {
    unsigned char c = json[(*pos)++];
    if (c == '\\') {
      c = json[(*pos)++];
      switch (c) {
        case '"':
        case '\\':
        case '/':
          break;
        case 'b':
          c = '\b';
          break;
        case 'f':
          c = '\f';
          break;
        case 'n':
          c = '\n';
          break;
        case 'r':
          c = '\r';
          break;
        case 't':
          c = '\t';
          break;
        default:
          return -1;
      }
    }
    if (n + 1 < cap) dst[n++] = c;
  }
  if (json[*pos] != '"') return -1;
  ++*pos;
  dst[n] = 0;
  return 0;
}

static void OwcJsonWs(char *json, size_t *pos) {
  while (json[*pos] == ' ' || json[*pos] == '\n' || json[*pos] == '\r' ||
         json[*pos] == '\t') {
    ++*pos;
  }
}

int OwcDirentNext(char *json, size_t *pos, struct dirent *ent) {
  int type = DT_UNKNOWN_LINUX;
  char name[256];
  OwcJsonWs(json, pos);
  if (json[*pos] == '[') ++*pos;
  OwcJsonWs(json, pos);
  if (json[*pos] == ']') return 0;
  if (json[*pos] == ',') ++*pos;
  OwcJsonWs(json, pos);
  if (json[*pos] != '{') return -1;
  ++*pos;
  name[0] = 0;
  for (;;) {
    char key[16];
    OwcJsonWs(json, pos);
    if (json[*pos] == '}') {
      ++*pos;
      break;
    }
    if (OwcJsonString(json, pos, key, sizeof(key)) == -1) return -1;
    OwcJsonWs(json, pos);
    if (json[(*pos)++] != ':') return -1;
    OwcJsonWs(json, pos);
    if (!strcmp(key, "name")) {
      if (OwcJsonString(json, pos, name, sizeof(name)) == -1) return -1;
    } else if (!strcmp(key, "type")) {
      type = 0;
      while ('0' <= json[*pos] && json[*pos] <= '9') {
        type = type * 10 + json[(*pos)++] - '0';
      }
    } else if (json[*pos] == '"') {
      char ignored[16];
      if (OwcJsonString(json, pos, ignored, sizeof(ignored)) == -1) return -1;
    } else {
      while (json[*pos] && json[*pos] != ',' && json[*pos] != '}') ++*pos;
    }
    OwcJsonWs(json, pos);
    if (json[*pos] == ',') ++*pos;
  }
  memset(ent, 0, sizeof(*ent));
  ent->d_ino = 1;
  ent->d_type = type;
  strncpy(ent->d_name, name, OWC_DIRENT_NAME_MAX);
  ent->d_name[OWC_DIRENT_NAME_MAX] = 0;
  return 1;
}

struct OwcJsonBuf {
  char *p;
  size_t n;
  size_t c;
};

static int OwcJsonReserve(struct OwcJsonBuf *b, size_t need) {
  char *p;
  size_t c;
  if (need <= b->c) return 0;
  c = b->c ? b->c : 64;
  while (c < need) c *= 2;
  if (!(p = realloc(b->p, c))) {
    errno = ENOMEM;
    return -1;
  }
  b->p = p;
  b->c = c;
  return 0;
}

static int OwcJsonPut(struct OwcJsonBuf *b, const char *s, size_t n) {
  if (OwcJsonReserve(b, b->n + n + 1) == -1) return -1;
  memcpy(b->p + b->n, s, n);
  b->n += n;
  b->p[b->n] = 0;
  return 0;
}

static int OwcJsonPutc(struct OwcJsonBuf *b, char c) {
  return OwcJsonPut(b, &c, 1);
}

static int OwcJsonEmitStringN(struct OwcJsonBuf *b, const char *s, size_t n) {
  size_t i;
  char hex[7];
  static const char kHex[] = "0123456789abcdef";
  if (OwcJsonPutc(b, '"') == -1) return -1;
  for (i = 0; i < n; ++i) {
    unsigned char c = s[i];
    switch (c) {
      case '"':
        if (OwcJsonPut(b, "\\\"", 2) == -1) return -1;
        break;
      case '\\':
        if (OwcJsonPut(b, "\\\\", 2) == -1) return -1;
        break;
      case '\b':
        if (OwcJsonPut(b, "\\b", 2) == -1) return -1;
        break;
      case '\f':
        if (OwcJsonPut(b, "\\f", 2) == -1) return -1;
        break;
      case '\n':
        if (OwcJsonPut(b, "\\n", 2) == -1) return -1;
        break;
      case '\r':
        if (OwcJsonPut(b, "\\r", 2) == -1) return -1;
        break;
      case '\t':
        if (OwcJsonPut(b, "\\t", 2) == -1) return -1;
        break;
      default:
        if (c < 0x20) {
          hex[0] = '\\';
          hex[1] = 'u';
          hex[2] = '0';
          hex[3] = '0';
          hex[4] = kHex[c >> 4];
          hex[5] = kHex[c & 15];
          hex[6] = 0;
          if (OwcJsonPut(b, hex, 6) == -1) return -1;
        } else if (OwcJsonPutc(b, c) == -1) {
          return -1;
        }
        break;
    }
  }
  return OwcJsonPutc(b, '"');
}

static int OwcJsonEmitString(struct OwcJsonBuf *b, const char *s) {
  return OwcJsonEmitStringN(b, s ? s : "", s ? strlen(s) : 0);
}

static int OwcBuildArgvJson(char *const *argv, char **out) {
  int first = 1;
  struct OwcJsonBuf b = {0};
  if (OwcJsonPutc(&b, '[') == -1) goto Failed;
  if (argv) {
    while (*argv) {
      if (!first && OwcJsonPutc(&b, ',') == -1) goto Failed;
      if (OwcJsonEmitString(&b, *argv++) == -1) goto Failed;
      first = 0;
    }
  }
  if (OwcJsonPutc(&b, ']') == -1) goto Failed;
  *out = b.p;
  return 0;
Failed:
  free(b.p);
  return -1;
}

static int OwcBuildEnvJson(char *const *envp, char **out) {
  int first = 1;
  const char *eq;
  struct OwcJsonBuf b = {0};
  if (OwcJsonPutc(&b, '{') == -1) goto Failed;
  if (envp) {
    while (*envp) {
      eq = strchr(*envp, '=');
      if (!first && OwcJsonPutc(&b, ',') == -1) goto Failed;
      if (eq) {
        if (OwcJsonEmitStringN(&b, *envp, eq - *envp) == -1) goto Failed;
        if (OwcJsonPutc(&b, ':') == -1) goto Failed;
        if (OwcJsonEmitString(&b, eq + 1) == -1) goto Failed;
      } else {
        if (OwcJsonEmitString(&b, *envp) == -1) goto Failed;
        if (OwcJsonPut(&b, ":\"\"", 3) == -1) goto Failed;
      }
      ++envp;
      first = 0;
    }
  }
  if (OwcJsonPutc(&b, '}') == -1) goto Failed;
  *out = b.p;
  return 0;
Failed:
  free(b.p);
  return -1;
}

static int OwcBase64Value(int c) {
  if ('A' <= c && c <= 'Z') return c - 'A';
  if ('a' <= c && c <= 'z') return c - 'a' + 26;
  if ('0' <= c && c <= '9') return c - '0' + 52;
  if (c == '+') return 62;
  if (c == '/') return 63;
  return -1;
}

static int OwcBase64Decode(const char *s, char **out, size_t *outlen) {
  int a, b, c, d;
  char *p;
  size_t i, j, n;
  n = strlen(s);
  if (n % 4) {
    errno = EINVAL;
    return -1;
  }
  if (!(p = malloc(n / 4 * 3 + 1))) {
    errno = ENOMEM;
    return -1;
  }
  for (i = j = 0; i < n;) {
    a = OwcBase64Value(s[i++]);
    b = OwcBase64Value(s[i++]);
    c = s[i] == '=' ? -2 : OwcBase64Value(s[i]);
    ++i;
    d = s[i] == '=' ? -2 : OwcBase64Value(s[i]);
    ++i;
    if (a < 0 || b < 0 || c == -1 || d == -1 ||
        (c == -2 && d != -2) || (c == -2 && i != n) ||
        (d == -2 && i != n)) {
      free(p);
      errno = EINVAL;
      return -1;
    }
    p[j++] = a << 2 | b >> 4;
    if (c != -2) {
      p[j++] = (b & 15) << 4 | c >> 2;
      if (d != -2) p[j++] = (c & 3) << 6 | d;
    }
  }
  *out = p;
  *outlen = j;
  return 0;
}

static const char *OwcJsonKey(const char *json, const char *key) {
  size_t n;
  const char *p;
  n = strlen(key);
  for (p = json; (p = strstr(p, key)); ++p) {
    if (p > json && p[-1] == '"' && p[n] == '"' && (p = strchr(p + n, ':'))) {
      return p + 1;
    }
  }
  return 0;
}

static int OwcJsonInt(const char *json, const char *key, int *out) {
  long x;
  char *end;
  const char *p;
  if (!(p = OwcJsonKey(json, key))) {
    errno = EINVAL;
    return -1;
  }
  errno = 0;
  x = strtol(p, &end, 10);
  if (errno || end == p || x < INT_MIN || x > INT_MAX) {
    errno = EINVAL;
    return -1;
  }
  *out = x;
  return 0;
}

static int OwcJsonBase64(const char *json, const char *key, char **out,
                         size_t *outlen) {
  char *b64, *q;
  size_t n, cap;
  const char *p;
  if (!(p = OwcJsonKey(json, key))) {
    errno = EINVAL;
    return -1;
  }
  while (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t') ++p;
  if (*p++ != '"') {
    errno = EINVAL;
    return -1;
  }
  cap = 64;
  n = 0;
  if (!(b64 = malloc(cap))) {
    errno = ENOMEM;
    return -1;
  }
  while (*p && *p != '"') {
    if (*p == '\\') {
      free(b64);
      errno = EINVAL;
      return -1;
    }
    if (n + 1 >= cap) {
      cap *= 2;
      if (!(q = realloc(b64, cap))) {
        free(b64);
        errno = ENOMEM;
        return -1;
      }
      b64 = q;
    }
    b64[n++] = *p++;
  }
  if (*p != '"') {
    free(b64);
    errno = EINVAL;
    return -1;
  }
  b64[n] = 0;
  if (OwcBase64Decode(b64, out, outlen) == -1) {
    free(b64);
    return -1;
  }
  free(b64);
  return 0;
}

static int OwcParseSpawnResult(const char *json, struct OwcSpawnResult *out) {
  memset(out, 0, sizeof(*out));
  if (OwcJsonInt(json, "exitCode", &out->exit_code) == -1 ||
      OwcJsonBase64(json, "stdout", &out->stdout_data, &out->stdout_len) ==
          -1 ||
      OwcJsonBase64(json, "stderr", &out->stderr_data, &out->stderr_len) ==
          -1) {
    OwcSpawnResultFree(out);
    return -1;
  }
  return 0;
}

void OwcSpawnResultFree(struct OwcSpawnResult *r) {
  if (r) {
    free(r->stdout_data);
    free(r->stderr_data);
    memset(r, 0, sizeof(*r));
  }
}

int OwcSpawnSync(const char *cmd, char *const *argv, char *const *envp,
                 const char *cwd, struct OwcSpawnResult *out) {
  int rc;
  char *buf = 0;
  int cap = 4096;
  char *argv_json = 0;
  char *env_json = 0;
  if (!cmd || !cwd || !out) {
    errno = EINVAL;
    return -1;
  }
  if (OwcBuildArgvJson(argv, &argv_json) == -1 ||
      OwcBuildEnvJson(envp, &env_json) == -1) {
    goto Failed;
  }
  for (;;) {
    if (!(buf = malloc(cap + 1))) goto NoMemory;
    rc = OwcImportSpawnSync(cmd, OwcLen(cmd), argv_json, strlen(argv_json),
                            env_json, strlen(env_json), cwd, OwcLen(cwd), buf,
                            cap);
    if (rc >= 0) {
      buf[rc] = 0;
      rc = OwcParseSpawnResult(buf, out);
      free(buf);
      free(argv_json);
      free(env_json);
      return rc;
    }
    free(buf);
    buf = 0;
    if (-rc != ERANGE) {
      OwcErrno(rc);
      goto Failed;
    }
    if (cap >= 64 * 1024 * 1024) goto NoMemory;
    cap *= 2;
  }
NoMemory:
  errno = ENOMEM;
Failed:
  free(argv_json);
  free(env_json);
  return -1;
}

int OwcSocketOpen(int domain, int type, int protocol) {
  return OwcReturn(OwcImportSocketOpen(domain, type, protocol));
}

int OwcSocketPair(int domain, int type, int protocol, int fds[2]) {
  return OwcReturn(OwcImportSocketPair(domain, type, protocol, fds));
}

int OwcSocketConnect(int fd, const void *addr, int addrlen) {
  return OwcReturn(OwcImportSocketConnect(fd, addr, addrlen));
}

int OwcSocketBind(int fd, const void *addr, int addrlen) {
  return OwcReturn(OwcImportSocketBind(fd, addr, addrlen));
}

int OwcSocketListen(int fd, int backlog) {
  return OwcReturn(OwcImportSocketListen(fd, backlog));
}

int OwcSocketShutdown(int fd, int how) {
  return OwcReturn(OwcImportSocketShutdown(fd, how));
}

int OwcSocketAccept(int fd, void *addr, void *addrlen) {
  return OwcReturn(OwcImportSocketAccept(fd, addr, addrlen));
}

ssize_t OwcSocketSend(int fd, const void *buf, size_t len, int flags) {
  if (len > INT_MAX) len = INT_MAX;
  return OwcReturnSsize(OwcImportSocketSend(fd, buf, len, flags));
}

ssize_t OwcSocketRecv(int fd, void *buf, size_t len, int flags) {
  if (len > INT_MAX) len = INT_MAX;
  return OwcReturnSsize(OwcImportSocketRecv(fd, buf, len, flags));
}

ssize_t OwcSocketSendto(int fd, const void *buf, size_t len, int flags,
                        const void *addr, int addrlen) {
  if (len > INT_MAX) len = INT_MAX;
  return OwcReturnSsize(
      OwcImportSocketSendto(fd, buf, len, flags, addr, addrlen));
}

ssize_t OwcSocketRecvfrom(int fd, void *buf, size_t len, int flags, void *addr,
                          void *addrlen) {
  if (len > INT_MAX) len = INT_MAX;
  return OwcReturnSsize(
      OwcImportSocketRecvfrom(fd, buf, len, flags, addr, addrlen));
}

// sendmsg with SCM_RIGHTS support. `msg` is a HOST-format msghdr (musl
// cmsghdr layout); any SCM_RIGHTS payload must already contain HOST (TS
// fd-table) fds — hostfs.c translates VFS fds before calling us. msg_name
// is ignored (connected sockets only); non-SCM_RIGHTS control messages are
// rejected with EOPNOTSUPP.
ssize_t OwcSocketSendmsg(int fd, const struct msghdr *msg, int flags) {
  struct cmsghdr *cmsg;
  unsigned char *buf = NULL;
  int fds[SCM_MAX_FD_LINUX];
  size_t i, n, total = 0, off = 0;
  int nfds = 0;
  ssize_t rc;
  if (!msg) {
    errno = EFAULT;
    return -1;
  }
  for (cmsg = CMSG_FIRSTHDR((struct msghdr *)msg); cmsg;
       cmsg = CMSG_NXTHDR((struct msghdr *)msg, cmsg)) {
    if (cmsg->cmsg_level != SOL_SOCKET || cmsg->cmsg_type != SCM_RIGHTS) {
      errno = EOPNOTSUPP;
      return -1;
    }
    if (cmsg->cmsg_len < CMSG_LEN(0)) {
      errno = EINVAL;
      return -1;
    }
    n = (cmsg->cmsg_len - CMSG_LEN(0)) / sizeof(int);
    for (i = 0; i < n; ++i) {
      if (nfds >= SCM_MAX_FD_LINUX) {
        errno = EINVAL;
        return -1;
      }
      fds[nfds++] = ((const int *)CMSG_DATA(cmsg))[i];
    }
  }
  for (i = 0; i < (size_t)msg->msg_iovlen; ++i) {
    total += msg->msg_iov[i].iov_len;
  }
  if (total > INT_MAX) total = INT_MAX;
  if (total && !(buf = (unsigned char *)malloc(total))) {
    errno = ENOMEM;
    return -1;
  }
  for (i = 0; i < (size_t)msg->msg_iovlen && off < total; ++i) {
    n = MIN(msg->msg_iov[i].iov_len, total - off);
    memcpy(buf + off, msg->msg_iov[i].iov_base, n);
    off += n;
  }
  rc = OwcReturnSsize(OwcImportSocketSendmsg(fd, buf, (int32_t)off, flags,
                                             nfds ? fds : NULL, nfds));
  free(buf);
  return rc;
}

// recvmsg with SCM_RIGHTS support. Scatters received bytes into msg_iov; if
// the host delivered fds, synthesizes a single HOST-format (musl cmsghdr)
// SCM_RIGHTS block into msg->msg_control whose payload ints are HOST (TS
// fd-table) fds. msg_controllen is set to the bytes used (0 when no fds).
// The fd capacity advertised to the host is derived from msg_controllen, so
// the synthesized block always fits; fds beyond that capacity are dropped
// host-side (Linux control-truncation semantics). Callers (hostfs.c) must
// rewrite the payload into VFS fds before syscall.c's ReceiveAncillary()
// consumes it.
ssize_t OwcSocketRecvmsg(int fd, struct msghdr *msg, int flags) {
  struct cmsghdr *cmsg;
  unsigned char *buf = NULL;
  int fds[SCM_MAX_FD_LINUX];
  int32_t nfds = 0;
  size_t i, n, total = 0, off = 0, maxfds = 0, space;
  ssize_t rc;
  if (!msg) {
    errno = EFAULT;
    return -1;
  }
  if (msg->msg_control && msg->msg_controllen >= CMSG_LEN(sizeof(int))) {
    maxfds = (msg->msg_controllen - CMSG_LEN(0)) / sizeof(int);
    if (maxfds > SCM_MAX_FD_LINUX) maxfds = SCM_MAX_FD_LINUX;
  }
  for (i = 0; i < (size_t)msg->msg_iovlen; ++i) {
    total += msg->msg_iov[i].iov_len;
  }
  if (total > INT_MAX) total = INT_MAX;
  if (total && !(buf = (unsigned char *)malloc(total))) {
    errno = ENOMEM;
    return -1;
  }
  rc = OwcReturnSsize(OwcImportSocketRecvmsg(fd, buf, (int32_t)total, flags,
                                             fds, (int32_t)maxfds, &nfds));
  if (rc >= 0) {
    for (i = 0; i < (size_t)msg->msg_iovlen && off < (size_t)rc; ++i) {
      n = MIN(msg->msg_iov[i].iov_len, (size_t)rc - off);
      memcpy(msg->msg_iov[i].iov_base, buf + off, n);
      off += n;
    }
    msg->msg_flags = 0;
    if (nfds > (int32_t)maxfds) nfds = maxfds;  // defensive host clamp
    if (nfds > 0) {
      cmsg = (struct cmsghdr *)msg->msg_control;
      cmsg->cmsg_len = CMSG_LEN(nfds * sizeof(int));
      cmsg->cmsg_level = SOL_SOCKET;
      cmsg->cmsg_type = SCM_RIGHTS;
      memcpy(CMSG_DATA(cmsg), fds, nfds * sizeof(int));
      space = CMSG_SPACE(nfds * sizeof(int));
      if (space > msg->msg_controllen) space = msg->msg_controllen;
      msg->msg_controllen = space;
    } else {
      msg->msg_controllen = 0;
    }
  }
  free(buf);
  return rc;
}

int OwcSocketClose(int fd) {
  return OwcReturn(OwcImportSocketClose(fd));
}

int OwcDnsResolve(const char *name, size_t len, void *out, size_t cap) {
  if (len > INT_MAX || cap > INT_MAX) {
    errno = EINVAL;
    return -1;
  }
  return OwcReturn(OwcImportDnsResolve(name, len, out, cap));
}

int sigemptyset(sigset_t *set) {
  if (set) memset(set, 0, sizeof(*set));
  return 0;
}

int sigfillset(sigset_t *set) {
  if (set) memset(set, 0xff, sizeof(*set));
  return 0;
}

int sigaddset(sigset_t *set, int sig) {
  unsigned char *bits = (unsigned char *)set;
  if (!set || sig <= 0) {
    errno = EINVAL;
    return -1;
  }
  --sig;
  if ((size_t)(sig / 8) < sizeof(*set)) bits[sig / 8] |= 1u << (sig % 8);
  return 0;
}

int sigdelset(sigset_t *set, int sig) {
  unsigned char *bits = (unsigned char *)set;
  if (!set || sig <= 0) {
    errno = EINVAL;
    return -1;
  }
  --sig;
  if ((size_t)(sig / 8) < sizeof(*set)) bits[sig / 8] &= ~(1u << (sig % 8));
  return 0;
}

int sigismember(const sigset_t *set, int sig) {
  const unsigned char *bits = (const unsigned char *)set;
  if (!set || sig <= 0) {
    errno = EINVAL;
    return -1;
  }
  --sig;
  if ((size_t)(sig / 8) >= sizeof(*set)) return 0;
  return !!(bits[sig / 8] & (1u << (sig % 8)));
}

int sigaction(int sig, const struct sigaction *act, struct sigaction *old) {
  (void)sig;
  (void)act;
  if (old) memset(old, 0, sizeof(*old));
  return 0;
}

int sigprocmask(int how, const sigset_t *set, sigset_t *old) {
  (void)how;
  (void)set;
  if (old) memset(old, 0, sizeof(*old));
  return 0;
}

int sigsuspend(const sigset_t *set) {
  (void)set;
  errno = ENOSYS;
  return -1;
}

int kill(pid_t pid, int sig) {
  (void)pid;
  (void)sig;
  errno = ENOSYS;
  return -1;
}

uid_t getuid(void) {
  return 0;
}

uid_t geteuid(void) {
  return 0;
}

gid_t getgid(void) {
  return 0;
}

gid_t getegid(void) {
  return 0;
}

int getgroups(int size, gid_t list[]) {
  (void)size;
  (void)list;
  return 0;
}

pid_t getpid(void) {
  return OwcImportGetpid();
}

pid_t getppid(void) {
  return 1;
}

pid_t getsid(pid_t pid) {
  (void)pid;
  OwcInitSession();
  return g_owc_sid;
}

pid_t setsid(void) {
  g_owc_sid = OwcPositivePid();
  g_owc_pgrp = g_owc_sid;
  g_owc_tty_pgrp = g_owc_pgrp;
  return g_owc_sid;
}

pid_t getpgid(pid_t pid) {
  (void)pid;
  OwcInitSession();
  return g_owc_pgrp;
}

int setpgid(pid_t pid, pid_t pgid) {
  pid_t self;
  if (pid < 0 || pgid < 0) {
    errno = EINVAL;
    return -1;
  }
  OwcInitSession();
  self = OwcPositivePid();
  if (!pid) pid = self;
  if (!pgid) pgid = pid;
  if (pid == self) g_owc_pgrp = pgid;
  if (g_owc_tty_pgrp <= 0) g_owc_tty_pgrp = g_owc_pgrp;
  return 0;
}

int pause(void) {
  errno = ENOSYS;
  return -1;
}

unsigned alarm(unsigned seconds) {
  (void)seconds;
  return 0;
}

mode_t umask(mode_t mask) {
  mode_t prev = g_owc_umask;
  g_owc_umask = mask & 0777;
  return prev;
}

int setuid(uid_t uid) {
  (void)uid;
  return 0;
}

int setgid(gid_t gid) {
  (void)gid;
  return 0;
}

int seteuid(uid_t uid) {
  (void)uid;
  return 0;
}

int setegid(gid_t gid) {
  (void)gid;
  return 0;
}

void *__wasm_alloc(size_t n) {
  return malloc(n);
}

/* OWC N-API bridge. */

#if defined(__wasm__) || defined(__wasm32__) || defined(__wasm64__)
#define OWC_EXPORT(name) __attribute__((export_name(name)))
#else
#define OWC_EXPORT(name)
#endif

#define OWC_NAPI_CALLBACK_MAX_STEPS 1000000u

struct OwcNapiMachineState {
  u64 ip;
  u32 flags;
  u8 weg[16][8];
  u8 xmm[16][16];
  u8 ymmh[16][16];
  struct DescriptorCache seg[8];
  struct MachineFpu fpu;
  u32 mxcsr;
};

static void OwcNapiSnapshotMachine(struct OwcNapiMachineState *s,
                                   const struct Machine *m) {
  s->ip = m->ip;
  s->flags = m->flags;
  memcpy(s->weg, m->weg, sizeof(s->weg));
  memcpy(s->xmm, m->xmm, sizeof(s->xmm));
  memcpy(s->ymmh, m->ymmh, sizeof(s->ymmh));
  memcpy(s->seg, m->seg, sizeof(s->seg));
  memcpy(&s->fpu, &m->fpu, sizeof(s->fpu));
  s->mxcsr = m->mxcsr;
}

static void OwcNapiRestoreMachine(struct Machine *m,
                                  const struct OwcNapiMachineState *s) {
  m->ip = s->ip;
  m->flags = s->flags;
  memcpy(m->weg, s->weg, sizeof(s->weg));
  memcpy(m->xmm, s->xmm, sizeof(s->xmm));
  memcpy(m->ymmh, s->ymmh, sizeof(s->ymmh));
  memcpy(m->seg, s->seg, sizeof(s->seg));
  memcpy(&m->fpu, &s->fpu, sizeof(s->fpu));
  m->mxcsr = s->mxcsr;
  m->oplen = 0;
  m->stashaddr = 0;
  m->reserving = false;
}

OWC_EXPORT("__owc_napi_host_call")
int32_t __owc_napi_host_call(int32_t op, uintptr_t env, uint32_t argc,
                             const void *argv) {
  return OwcImportNapi(op, (int32_t)env, (int32_t)argc, argv, 0);
}

OWC_EXPORT("owc_napi_host_call")
int32_t owc_napi_host_call(int32_t op, uintptr_t env, uint32_t argc,
                           const void *argv) {
  return __owc_napi_host_call(op, env, argc, argv);
}

/*
 * Host JS may call a napi_create_function wrapper while Blink is otherwise
 * paused. This re-enters the x86-64 guest callback synchronously using the
 * SysV ABI: rdi = napi_env, rsi = napi_callback_info, rax = napi_value return.
 *
 * The callback must be pure guest computation for the MVP. It must not perform
 * operations that can block on OWC's SAB synchronization channel, because this
 * export is invoked mid-host-tick from the JS function call path.
 */
OWC_EXPORT("owc_napi_call_guest_function")
uintptr_t owc_napi_call_guest_function(uintptr_t function_ptr, uintptr_t env,
                                       uintptr_t callback_info) {
  struct Machine *m = g_machine;
  struct OwcNapiMachineState saved;
  sigjmp_buf saved_onhalt;
  uintptr_t result = 0;
  unsigned steps = 0;
  u64 sp, retaddr = 0;
  bool canhalt;
  int trap;

  if (!m || !function_ptr) return 0;
  OwcNapiSnapshotMachine(&saved, m);
  memcpy(saved_onhalt, m->onhalt, sizeof(saved_onhalt));
  canhalt = m->canhalt;

  sp = (Get64(m->sp) & ~(u64)15) - 8;
  if (CopyToUserWrite(m, sp, &retaddr, sizeof(retaddr)) == -1) {
    goto Restore;
  }

  m->ip = function_ptr;
  Put64(m->sp, sp);
  Put64(m->di, env);
  Put64(m->si, callback_info);
  m->canhalt = true;

  if (!(trap = sigsetjmp(m->onhalt, 1))) {
    while (m->ip && steps++ < OWC_NAPI_CALLBACK_MAX_STEPS) {
      ExecuteInstruction(m);
    }
    if (!m->ip) result = Get64(m->ax);
  } else {
    (void)trap;
    result = 0;
  }

Restore:
  memcpy(m->onhalt, saved_onhalt, sizeof(saved_onhalt));
  m->canhalt = canhalt;
  OwcNapiRestoreMachine(m, &saved);
  return result;
}

#undef OWC_EXPORT

#endif /* OWC_WASM */
