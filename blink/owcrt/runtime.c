#include "blink/owc.h"

#ifdef OWC_WASM
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <locale.h>
#include <math.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/time.h>
#include <sys/times.h>
#include <time.h>
#include <unistd.h>

#undef stdin
#undef stdout
#undef stderr
#undef lseek

extern char **environ;
extern char *__owc_cwd;
extern unsigned char __heap_base;

_Thread_local int errno;
static void (*g_atexit[32])(void);
static int g_atexitn;
static uintptr_t g_brk;

static unsigned char g_stdin_file;
static unsigned char g_stdout_file;
static unsigned char g_stderr_file;
FILE *const stdin = (FILE *)&g_stdin_file;
FILE *const stdout = (FILE *)&g_stdout_file;
FILE *const stderr = (FILE *)&g_stderr_file;

struct __clockid {
  int id;
};

const struct __clockid _CLOCK_MONOTONIC = {1};
const struct __clockid _CLOCK_REALTIME = {0};

static int OwcClockId(clockid_t id) {
  if (id == CLOCK_REALTIME) return 0;
  if (id == CLOCK_MONOTONIC) return 1;
  return (int)(intptr_t)id;
}

int *__errno_location(void) {
  return &errno;
}

int *__h_errno_location(void) {
  static int h_errno;
  return &h_errno;
}

void *sbrk(intptr_t inc) {
  if (!g_brk) g_brk = ((uintptr_t)&__heap_base + 15u) & ~(uintptr_t)15u;
  uintptr_t old = g_brk;
  if (!inc) return (void *)old;
  uintptr_t next = old + inc;
  if (inc < 0 && next > old) {
    errno = EINVAL;
    return (void *)-1;
  }
  if (inc > 0 && next < old) {
    errno = ENOMEM;
    return (void *)-1;
  }
  uintptr_t memsz = (uintptr_t)__builtin_wasm_memory_size(0) << 16;
  if (next > memsz) {
    uintptr_t need = next - memsz;
    uintptr_t pages = (need + 65535u) >> 16;
    if (__builtin_wasm_memory_grow(0, pages) == (size_t)-1) {
      errno = ENOMEM;
      return (void *)-1;
    }
  }
  g_brk = next;
  return (void *)old;
}

int atexit(void (*fn)(void)) {
  if (g_atexitn == (int)(sizeof(g_atexit) / sizeof(g_atexit[0]))) {
    errno = ENOMEM;
    return -1;
  }
  g_atexit[g_atexitn++] = fn;
  return 0;
}

void _Exit(int code) {
  OwcImportExit(code);
}

void _exit(int code) {
  OwcImportExit(code);
}

void exit(int code) {
  while (g_atexitn) {
    void (*fn)(void) = g_atexit[--g_atexitn];
    if (fn) fn();
  }
  OwcImportExit(code);
}

void abort(void) {
  OwcImportExit(134);
}

void __SIG_ERR(int sig) {
  (void)sig;
}

void __SIG_IGN(int sig) {
  (void)sig;
}

void (*signal(int sig, void (*func)(int)))(int) {
  (void)sig;
  (void)func;
  return SIG_DFL;
}

int raise(int sig) {
  if (sig == SIGABRT) abort();
  errno = ENOSYS;
  return -1;
}

char *getenv(const char *name) {
  size_t n;
  char **p;
  if (!name || !environ) return 0;
  n = strlen(name);
  for (p = environ; *p; ++p) {
    if (!strncmp(*p, name, n) && (*p)[n] == '=') return *p + n + 1;
  }
  return 0;
}

int setenv(const char *name, const char *value, int overwrite) {
  (void)name;
  (void)value;
  (void)overwrite;
  errno = ENOSYS;
  return -1;
}

int unsetenv(const char *name) {
  (void)name;
  errno = ENOSYS;
  return -1;
}

char *getcwd(char *buf, size_t size) {
  size_t n;
  if (!__owc_cwd) __owc_cwd = strdup("/");
  n = strlen(__owc_cwd) + 1;
  if (!buf) {
    buf = malloc(n);
    if (!buf) return 0;
    size = n;
  }
  if (size < n) {
    errno = ERANGE;
    return 0;
  }
  memcpy(buf, __owc_cwd, n);
  return buf;
}

int chdir(const char *path) {
  char *p;
  if (!path || path[0] != '/') {
    errno = EINVAL;
    return -1;
  }
  p = strdup(path);
  if (!p) return -1;
  free(__owc_cwd);
  __owc_cwd = p;
  return 0;
}

int clock_gettime(clockid_t id, struct timespec *ts) {
  int64_t ns;
  if (!ts) {
    errno = EFAULT;
    return -1;
  }
  ns = OwcImportClockNs(OwcClockId(id));
  if (ns < 0) return OwcErrno(ns);
  ts->tv_sec = ns / 1000000000;
  ts->tv_nsec = ns % 1000000000;
  return 0;
}

int clock_getres(clockid_t id, struct timespec *ts) {
  (void)id;
  if (ts) {
    ts->tv_sec = 0;
    ts->tv_nsec = 1;
  }
  return 0;
}

clock_t clock(void) {
  struct timespec ts;
  if (clock_gettime(CLOCK_MONOTONIC, &ts) == -1) return (clock_t)-1;
  return (clock_t)(ts.tv_sec * CLOCKS_PER_SEC +
                   ts.tv_nsec / (1000000000 / CLOCKS_PER_SEC));
}

time_t time(time_t *t) {
  struct timespec ts;
  if (clock_gettime(CLOCK_REALTIME, &ts) == -1) return (time_t)-1;
  if (t) *t = ts.tv_sec;
  return ts.tv_sec;
}

int gettimeofday(struct timeval *tv, void *tz) {
  struct timespec ts;
  (void)tz;
  if (clock_gettime(CLOCK_REALTIME, &ts) == -1) return -1;
  if (tv) {
    tv->tv_sec = ts.tv_sec;
    tv->tv_usec = ts.tv_nsec / 1000;
  }
  return 0;
}

int nanosleep(const struct timespec *req, struct timespec *rem) {
  (void)req;
  if (rem) {
    rem->tv_sec = 0;
    rem->tv_nsec = 0;
  }
  return OwcReturn(OwcImportSchedYield());
}

int usleep(useconds_t usec) {
  (void)usec;
  return OwcReturn(OwcImportSchedYield());
}

int sched_yield(void) {
  return OwcReturn(OwcImportSchedYield());
}

long sysconf(int name) {
  switch (name) {
#ifdef _SC_PAGESIZE
    case _SC_PAGESIZE:
#endif
#if defined(_SC_PAGE_SIZE) && \
    (!defined(_SC_PAGESIZE) || _SC_PAGE_SIZE != _SC_PAGESIZE)
    case _SC_PAGE_SIZE:
#endif
      return 4096;
#ifdef _SC_GRANSIZE
    case _SC_GRANSIZE:
      return 65536;
#endif
#ifdef _SC_CLK_TCK
    case _SC_CLK_TCK:
      return 100;
#endif
#ifdef _SC_IOV_MAX
    case _SC_IOV_MAX:
      return 1024;
#endif
#ifdef _SC_SYMLOOP_MAX
    case _SC_SYMLOOP_MAX:
      return 40;
#endif
#ifdef _SC_NPROCESSORS_ONLN
    case _SC_NPROCESSORS_ONLN:
      return 1;
#endif
#ifdef _SC_NGROUPS_MAX
    case _SC_NGROUPS_MAX:
      return 32;
#endif
    default:
      errno = EINVAL;
      return -1;
  }
}

int getentropy(void *buf, size_t len) {
  if (len > 256) {
    errno = EIO;
    return -1;
  }
  return OwcReturn(OwcImportRandomGet(buf, len));
}

ssize_t getrandom(void *buf, size_t len, unsigned flags) {
  (void)flags;
  if (OwcImportRandomGet(buf, len) < 0) return -1;
  return len;
}

uint32_t arc4random(void) {
  uint32_t x = 0;
  (void)OwcImportRandomGet(&x, sizeof(x));
  return x;
}

void arc4random_buf(void *buf, size_t len) {
  (void)OwcImportRandomGet(buf, len);
}

static bool IsLeap(int y) {
  return !(y % 4) && ((y % 100) || !(y % 400));
}

static int DaysBeforeYear(int y) {
  int z = y - 1;
  return 365 * z + z / 4 - z / 100 + z / 400;
}

static int DaysBeforeMonth(int y, int m) {
  static const int kDays[12] = {0, 31, 59, 90, 120, 151,
                                181, 212, 243, 273, 304, 334};
  return kDays[m] + (m > 1 && IsLeap(y));
}

struct tm *gmtime_r(const time_t *timep, struct tm *tm) {
  int y, m;
  int64_t t = *timep;
  int64_t days = t / 86400;
  int64_t rem = t % 86400;
  if (rem < 0) {
    rem += 86400;
    --days;
  }
  days += 719163;
  tm->tm_hour = rem / 3600;
  tm->tm_min = rem / 60 % 60;
  tm->tm_sec = rem % 60;
  tm->tm_wday = (days + 1) % 7;
  if (tm->tm_wday < 0) tm->tm_wday += 7;
  for (y = 1970; days >= DaysBeforeYear(y + 1); ++y) {}
  while (days < DaysBeforeYear(y)) --y;
  tm->tm_yday = days - DaysBeforeYear(y);
  for (m = 0; m < 11 && tm->tm_yday >= DaysBeforeMonth(y, m + 1); ++m) {}
  tm->tm_year = y - 1900;
  tm->tm_mon = m;
  tm->tm_mday = tm->tm_yday - DaysBeforeMonth(y, m) + 1;
  tm->tm_isdst = 0;
  return tm;
}

struct tm *localtime_r(const time_t *timep, struct tm *tm) {
  return gmtime_r(timep, tm);
}

struct tm *gmtime(const time_t *timep) {
  static struct tm tm;
  return gmtime_r(timep, &tm);
}

struct tm *localtime(const time_t *timep) {
  static struct tm tm;
  return localtime_r(timep, &tm);
}

double difftime(time_t a, time_t b) {
  return (double)(a - b);
}

char *strerror(int e) {
  switch (e) {
    case 0:
      return "No error";
    case EPERM:
      return "Operation not permitted";
    case ENOENT:
      return "No such file or directory";
    case EIO:
      return "I/O error";
    case EBADF:
      return "Bad file descriptor";
    case EAGAIN:
      return "Resource temporarily unavailable";
    case ENOMEM:
      return "Out of memory";
    case EACCES:
      return "Permission denied";
    case EEXIST:
      return "File exists";
    case ENOTDIR:
      return "Not a directory";
    case EISDIR:
      return "Is a directory";
    case EINVAL:
      return "Invalid argument";
    case ENOSYS:
      return "Function not implemented";
    case ERANGE:
      return "Result too large";
    default:
      return "Error";
  }
}

void perror(const char *s) {
  if (s && *s) {
    write(2, s, strlen(s));
    write(2, ": ", 2);
  }
  write(2, strerror(errno), strlen(strerror(errno)));
  write(2, "\n", 1);
}

char *setlocale(int category, const char *locale) {
  (void)category;
  if (locale && strcmp(locale, "") && strcmp(locale, "C") &&
      strcmp(locale, "POSIX") && strcmp(locale, "C.UTF-8")) {
    return 0;
  }
  return "C.UTF-8";
}

int isatty(int fd) {
  int rc = OwcImportIsatty(fd);
  if (rc < 0) return OwcErrno(rc);
  return rc;
}

int open(const char *path, int flags, ...) {
  int mode = 0;
  va_list va;
  if (flags & O_CREAT) {
    va_start(va, flags);
    mode = va_arg(va, int);
    va_end(va);
  }
  return OwcOpen(path, flags, mode);
}

int close(int fd) {
  return OwcClose(fd);
}

ssize_t read(int fd, void *buf, size_t len) {
  return OwcRead(fd, buf, len);
}

off_t lseek(int fd, off_t off, int whence) {
  return OwcSeek(fd, off, whence);
}

ssize_t pread(int fd, void *buf, size_t len, off_t off) {
  return OwcPread(fd, buf, len, off);
}

ssize_t pwrite(int fd, const void *buf, size_t len, off_t off) {
  return OwcPwrite(fd, buf, len, off);
}

int fsync(int fd) {
  return OwcFsync(fd);
}

int fdatasync(int fd) {
  return OwcFsync(fd);
}

int ftruncate(int fd, off_t len) {
  return OwcFtruncate(fd, len);
}

int stat(const char *path, struct stat *st) {
  return OwcStatPath(path, st, true);
}

int lstat(const char *path, struct stat *st) {
  return OwcStatPath(path, st, false);
}

int fstat(int fd, struct stat *st) {
  return OwcFstat(fd, st);
}

static void OwcStatvfsFill(struct statvfs *buf) {
  memset(buf, 0, sizeof(*buf));
  buf->f_bsize = 4096;
  buf->f_frsize = 4096;
  buf->f_blocks = 1024 * 1024;
  buf->f_bfree = 512 * 1024;
  buf->f_bavail = 512 * 1024;
  buf->f_files = 1024 * 1024;
  buf->f_ffree = 512 * 1024;
  buf->f_favail = 512 * 1024;
  buf->f_namemax = 255;
}

int statvfs(const char *path, struct statvfs *buf) {
  struct stat st;
  if (stat(path, &st) == -1) return -1;
  OwcStatvfsFill(buf);
  return 0;
}

int fstatvfs(int fd, struct statvfs *buf) {
  struct stat st;
  if (fstat(fd, &st) == -1) return -1;
  OwcStatvfsFill(buf);
  return 0;
}

int access(const char *path, int amode) {
  return OwcAccess(path, amode);
}

int chmod(const char *path, mode_t mode) {
  return OwcChmod(path, mode);
}

int fchmod(int fd, mode_t mode) {
  return OwcFchmod(fd, mode);
}

int mkdir(const char *path, mode_t mode) {
  return OwcMkdir(path, mode);
}

int rmdir(const char *path) {
  return OwcRmdir(path);
}

int unlink(const char *path) {
  return OwcUnlink(path);
}

int rename(const char *from, const char *to) {
  return OwcRename(from, to);
}

int link(const char *from, const char *to) {
  return OwcLink(from, to);
}

int symlink(const char *target, const char *linkpath) {
  return OwcSymlink(target, linkpath);
}

ssize_t readlink(const char *path, char *buf, size_t buflen) {
  return OwcReadlink(path, buf, buflen);
}

int dup(int fd) {
  return OwcDup(fd);
}

int dup2(int oldfd, int newfd) {
  return OwcDup2(oldfd, newfd);
}

int pipe(int fds[2]) {
  return OwcPipe(fds);
}

int poll(struct pollfd *fds, nfds_t nfds, int timeout) {
  return OwcPoll(fds, nfds, timeout);
}

int tcgetattr(int fd, struct termios *termios) {
  (void)fd;
  if (termios) memset(termios, 0, sizeof(*termios));
  return 0;
}

int tcsetattr(int fd, int optional_actions, const struct termios *termios) {
  (void)fd;
  (void)optional_actions;
  (void)termios;
  return 0;
}

int tcflush(int fd, int queue_selector) {
  (void)fd;
  (void)queue_selector;
  return 0;
}

int tcdrain(int fd) {
  (void)fd;
  return 0;
}

int tcsendbreak(int fd, int duration) {
  (void)fd;
  (void)duration;
  return 0;
}

int tcflow(int fd, int action) {
  (void)fd;
  (void)action;
  return 0;
}

pid_t tcgetsid(int fd) {
  (void)fd;
  return 1;
}

pid_t tcgetpgrp(int fd) {
  (void)fd;
  return 1;
}

int tcsetpgrp(int fd, pid_t pgrp) {
  (void)fd;
  (void)pgrp;
  return 0;
}

int ioctl(int fd, unsigned long request, ...) {
  va_list va;
  void *arg;
  va_start(va, request);
  arg = va_arg(va, void *);
  va_end(va);
  if (request == TIOCGWINSZ) return OwcTtyWinsize(fd, arg);
  errno = ENOTTY;
  return -1;
}

int remove(const char *path) {
  return unlink(path);
}

int mkfifo(const char *path, mode_t mode) {
  (void)path;
  (void)mode;
  errno = ENOSYS;
  return -1;
}

int posix_spawn(void) {
  errno = ENOSYS;
  return -1;
}

int system(const char *command) {
  (void)command;
  errno = ENOSYS;
  return -1;
}

int fflush(FILE *f) {
  (void)f;
  return 0;
}

int fclose(FILE *f) {
  (void)f;
  return 0;
}

FILE *fopen(const char *path, const char *mode) {
  (void)path;
  (void)mode;
  errno = ENOSYS;
  return 0;
}

size_t fwrite(const void *ptr, size_t size, size_t nmemb, FILE *f) {
  int fd = f == stderr ? 2 : 1;
  size_t bytes = size * nmemb;
  ssize_t rc = write(fd, ptr, bytes);
  return rc < 0 ? 0 : (size ? (size_t)rc / size : 0);
}

size_t fread(void *ptr, size_t size, size_t nmemb, FILE *f) {
  (void)f;
  size_t bytes = size * nmemb;
  ssize_t rc = read(0, ptr, bytes);
  return rc < 0 ? 0 : (size ? (size_t)rc / size : 0);
}

int fputc(int c, FILE *f) {
  unsigned char ch = c;
  return fwrite(&ch, 1, 1, f) == 1 ? ch : EOF;
}

int putchar(int c) {
  return fputc(c, stdout);
}

int fputs(const char *s, FILE *f) {
  size_t n = strlen(s);
  return fwrite(s, 1, n, f) == n ? (int)n : EOF;
}

int puts(const char *s) {
  if (fputs(s, stdout) == EOF) return EOF;
  return fputc('\n', stdout);
}

int fgetc(FILE *f) {
  unsigned char ch;
  (void)f;
  return read(0, &ch, 1) == 1 ? ch : EOF;
}

int getchar(void) {
  return fgetc(stdin);
}

int getc(FILE *f) {
  return fgetc(f);
}

int ungetc(int c, FILE *f) {
  (void)c;
  (void)f;
  return EOF;
}

int feof(FILE *f) {
  (void)f;
  return 0;
}

int ferror(FILE *f) {
  (void)f;
  return 0;
}

void clearerr(FILE *f) {
  (void)f;
}

int fseek(FILE *f, long off, int whence) {
  (void)f;
  return lseek(0, off, whence) == -1 ? -1 : 0;
}

long ftell(FILE *f) {
  (void)f;
  return lseek(0, 0, SEEK_CUR);
}

void rewind(FILE *f) {
  (void)fseek(f, 0, SEEK_SET);
}

char *fgets(char *s, int size, FILE *f) {
  int i = 0;
  if (size <= 0) return 0;
  while (i + 1 < size) {
    int c = fgetc(f);
    if (c == EOF) break;
    s[i++] = c;
    if (c == '\n') break;
  }
  if (!i) return 0;
  s[i] = 0;
  return s;
}

int setvbuf(FILE *f, char *buf, int mode, size_t size) {
  (void)f;
  (void)buf;
  (void)mode;
  (void)size;
  return 0;
}

void setbuf(FILE *f, char *buf) {
  (void)setvbuf(f, buf, _IONBF, 0);
}

void qsort(void *base, size_t nmemb, size_t size,
           int (*compar)(const void *, const void *)) {
  char tmp[256];
  char *b = base;
  if (size > sizeof(tmp)) return;
  for (size_t i = 1; i < nmemb; ++i) {
    size_t j = i;
    while (j && compar(b + (j - 1) * size, b + j * size) > 0) {
      memcpy(tmp, b + (j - 1) * size, size);
      memcpy(b + (j - 1) * size, b + j * size, size);
      memcpy(b + j * size, tmp, size);
      --j;
    }
  }
}

void *bsearch(const void *key, const void *base, size_t nmemb, size_t size,
              int (*compar)(const void *, const void *)) {
  const char *b = base;
  while (nmemb) {
    size_t i = nmemb / 2;
    int c = compar(key, b + i * size);
    if (!c) return (void *)(b + i * size);
    if (c > 0) {
      b += (i + 1) * size;
      nmemb -= i + 1;
    } else {
      nmemb = i;
    }
  }
  return 0;
}

long strtol(const char *s, char **end, int base) {
  return strtoll(s, end, base);
}

unsigned long strtoul(const char *s, char **end, int base) {
  return strtoull(s, end, base);
}

long long strtoll(const char *s, char **end, int base) {
  unsigned long long x = strtoull(s, end, base);
  while (isspace((unsigned char)*s)) ++s;
  return *s == '-' ? -(long long)x : (long long)x;
}

unsigned long long strtoull(const char *s, char **end, int base) {
  unsigned long long x = 0;
  int neg = 0;
  while (isspace((unsigned char)*s)) ++s;
  if (*s == '+' || *s == '-') neg = *s++ == '-';
  if ((base == 0 || base == 16) && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
    base = 16;
    s += 2;
  } else if (base == 0) {
    base = *s == '0' ? 8 : 10;
  }
  while (*s) {
    int c = *s;
    int d = '0' <= c && c <= '9' ? c - '0'
            : 'a' <= c && c <= 'z' ? c - 'a' + 10
            : 'A' <= c && c <= 'Z' ? c - 'A' + 10
                                    : -1;
    if (d < 0 || d >= base) break;
    x = x * base + d;
    ++s;
  }
  if (end) *end = (char *)s;
  return neg ? -x : x;
}

int atoi(const char *s) {
  return strtol(s, 0, 10);
}

double strtod(const char *s, char **end) {
  double sign = 1;
  double x = 0;
  double scale = 1;
  while (isspace((unsigned char)*s)) ++s;
  if (*s == '+' || *s == '-') sign = *s++ == '-' ? -1 : 1;
  while ('0' <= *s && *s <= '9') x = x * 10 + *s++ - '0';
  if (*s == '.') {
    ++s;
    while ('0' <= *s && *s <= '9') {
      x = x * 10 + *s++ - '0';
      scale *= 10;
    }
  }
  if (end) *end = (char *)s;
  return sign * x / scale;
}

int sscanf(const char *s, const char *fmt, ...) {
  va_list va;
  int n = 0;
  va_start(va, fmt);
  while (*fmt) {
    if (isspace((unsigned char)*fmt)) {
      while (isspace((unsigned char)*fmt)) ++fmt;
      while (isspace((unsigned char)*s)) ++s;
    } else if (*fmt == '%' && fmt[1] == 'd') {
      char *e;
      int *p = va_arg(va, int *);
      long v = strtol(s, &e, 10);
      if (e == s) break;
      *p = v;
      s = e;
      fmt += 2;
      ++n;
    } else if (*fmt == '%' && fmt[1] == 'l' && fmt[2] == 'f') {
      char *e;
      double *p = va_arg(va, double *);
      double v = strtod(s, &e);
      if (e == s) break;
      *p = v;
      s = e;
      fmt += 3;
      ++n;
    } else if (*fmt++ != *s++) {
      break;
    }
  }
  va_end(va);
  return n;
}

int fscanf(FILE *f, const char *fmt, ...) {
  (void)f;
  (void)fmt;
  errno = ENOSYS;
  return EOF;
}

double fabs(double x) {
  return __builtin_fabs(x);
}

float fabsf(float x) {
  return __builtin_fabsf(x);
}

long double fabsl(long double x) {
  return __builtin_fabsl(x);
}

double sqrt(double x) {
  return __builtin_sqrt(x);
}

float sqrtf(float x) {
  return __builtin_sqrtf(x);
}

double floor(double x) {
  return __builtin_floor(x);
}

double ceil(double x) {
  return __builtin_ceil(x);
}

double trunc(double x) {
  return __builtin_trunc(x);
}

double rint(double x) {
  return __builtin_rint(x);
}

double nearbyint(double x) {
  return __builtin_nearbyint(x);
}

double round(double x) {
  return __builtin_round(x);
}

double fmod(double x, double y) {
  return x - __builtin_trunc(x / y) * y;
}

double remainder(double x, double y) {
  return x - __builtin_round(x / y) * y;
}

float floorf(float x) {
  return __builtin_floorf(x);
}

float ceilf(float x) {
  return __builtin_ceilf(x);
}

float truncf(float x) {
  return __builtin_truncf(x);
}

float rintf(float x) {
  return __builtin_rintf(x);
}

float nearbyintf(float x) {
  return __builtin_nearbyintf(x);
}

float roundf(float x) {
  return __builtin_roundf(x);
}

float fmodf(float x, float y) {
  return x - __builtin_truncf(x / y) * y;
}

long double floorl(long double x) {
  return __builtin_floorl(x);
}

long double ceill(long double x) {
  return __builtin_ceill(x);
}

long double truncl(long double x) {
  return __builtin_truncl(x);
}

long double rintl(long double x) {
  return __builtin_rintl(x);
}

long double nearbyintl(long double x) {
  return __builtin_nearbyintl(x);
}

long double roundl(long double x) {
  return __builtin_roundl(x);
}

long double sqrtl(long double x) {
  return __builtin_sqrtl(x);
}

long double fmodl(long double x, long double y) {
  return x - __builtin_truncl(x / y) * y;
}

double copysign(double x, double y) {
  union {
    double f;
    uint64_t i;
  } a = {x}, b = {y};
  a.i = (a.i & 0x7fffffffffffffffULL) | (b.i & 0x8000000000000000ULL);
  return a.f;
}

float copysignf(float x, float y) {
  union {
    float f;
    uint32_t i;
  } a = {x}, b = {y};
  a.i = (a.i & 0x7fffffffU) | (b.i & 0x80000000U);
  return a.f;
}

long double copysignl(long double x, long double y) {
  return y < 0 ? -fabsl(x) : fabsl(x);
}

double ldexp(double x, int n) {
  if (n > 0) {
    while (n--) x *= 2;
  } else {
    while (n++) x *= 0.5;
  }
  return x;
}

float ldexpf(float x, int n) {
  return ldexp(x, n);
}

long double ldexpl(long double x, int n) {
  if (n > 0) {
    while (n--) x *= 2;
  } else {
    while (n++) x *= 0.5;
  }
  return x;
}

int ilogb(double x) {
  int e = 0;
  if (x == 0) return -2147483647;
  x = fabs(x);
  while (x >= 2) {
    x *= 0.5;
    ++e;
  }
  while (x < 1) {
    x *= 2;
    --e;
  }
  return e;
}

double logb(double x) {
  return ilogb(x);
}

double atan2(double y, double x) {
  const double pi = 3.14159265358979323846;
  if (x > 0) return y / (x + 0.28 * y * y / (x < 0 ? -x : x));
  if (x < 0 && y >= 0) return pi + y / (-x + 0.28 * y * y / (-x));
  if (x < 0 && y < 0) return -pi + y / (-x + 0.28 * y * y / (-x));
  if (y > 0) return pi / 2;
  if (y < 0) return -pi / 2;
  return 0;
}

#endif /* OWC_WASM */
