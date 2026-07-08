#include "blink/owc.h"

#ifdef OWC_WASM
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/times.h>

#include "blink/endian.h"
#include "blink/linux.h"
#include "blink/macros.h"

#define OWC_STAT_SIZE 128

static int OwcLen(const char *s) {
  return s ? strlen(s) : 0;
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
  int rc = follow ? OwcImportStat(path, OwcLen(path), buf)
                  : OwcImportLstat(path, OwcLen(path), buf);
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
  return OwcReturn(OwcImportOpen(path, OwcLen(path), flags, mode));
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
  return OwcReturnSsize(
      OwcImportReadlink(path, OwcLen(path), buf, buflen));
}

int OwcAccess(const char *path, int amode) {
  return OwcReturn(OwcImportAccess(path, OwcLen(path), amode));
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

int OwcTtyWinsize(int fd, struct winsize *ws) {
  u8 out[4];
  int rc = OwcImportTtyWinsize(fd, out);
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
  errno = ENOSYS;
  return -1;
}

pid_t setsid(void) {
  errno = ENOSYS;
  return -1;
}

pid_t getpgid(pid_t pid) {
  (void)pid;
  errno = ENOSYS;
  return -1;
}

int setpgid(pid_t pid, pid_t pgid) {
  (void)pid;
  (void)pgid;
  errno = ENOSYS;
  return -1;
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
  (void)mask;
  return 0;
}

int setuid(uid_t uid) {
  (void)uid;
  errno = ENOSYS;
  return -1;
}

int setgid(gid_t gid) {
  (void)gid;
  errno = ENOSYS;
  return -1;
}

int seteuid(uid_t uid) {
  (void)uid;
  errno = ENOSYS;
  return -1;
}

int setegid(gid_t gid) {
  (void)gid;
  errno = ENOSYS;
  return -1;
}

void *__wasm_alloc(size_t n) {
  return malloc(n);
}

#endif /* OWC_WASM */
