// Canonical-mode line discipline test (task #34, LuaJIT REPL deadness).
//
// Mode "canon" (default), driven with piped harness stdin
//   "helx\x7flo\rab\x04XY\rZ\x04\x04":
//   - tcgetattr reports ICANON|ECHO and ICRNL defaults
//   - read(2) delivers "hello\n" (VERASE erased the x, ICRNL mapped \r)
//   - fgets via musl stdio (readv path!) is exercised for the first line
//   - VEOF flushes "ab" as its own read boundary, then "XY\n", then "Z",
//     then a lone ^D delivers EOF
// Mode "raw" (argv[1] == "raw"), input "A\rB\x03":
//   - after tcsetattr ~(ICANON|ECHO), bytes pass through verbatim,
//     including \r and control bytes.
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>

static int fail(const char *what) {
  fprintf(stderr, "FAIL: %s (errno=%d)\n", what, errno);
  return 1;
}

static int read_expect(int fd, const char *want, size_t wantlen,
                       const char *what) {
  char buf[128];
  ssize_t rc = read(fd, buf, sizeof(buf));
  if (rc != (ssize_t)wantlen || memcmp(buf, want, wantlen) != 0) {
    fprintf(stderr, "FAIL: %s: rc=%zd want %zu\n", what, rc, wantlen);
    return 0;
  }
  return 1;
}

int main(int argc, char *argv[]) {
  struct termios tio;
  int fd = open("/dev/tty", O_RDWR);
  if (fd < 0) return fail("open /dev/tty");
  if (tcgetattr(fd, &tio)) return fail("tcgetattr");

  if (argc > 1 && !strcmp(argv[1], "raw")) {
    char buf[16];
    ssize_t rc;
    tio.c_lflag &= ~(ICANON | ECHO);
    if (tcsetattr(fd, TCSANOW, &tio)) return fail("tcsetattr raw");
    rc = read(fd, buf, sizeof(buf));
    if (rc != 4 || memcmp(buf, "A\rB\x03", 4) != 0) {
      fprintf(stderr, "FAIL: raw passthrough rc=%zd\n", rc);
      return 1;
    }
    printf("tty_canon raw ok\n");
    return 0;
  }

  if (!(tio.c_lflag & ICANON)) return fail("default ICANON");
  if (!(tio.c_lflag & ECHO)) return fail("default ECHO");
  if (!(tio.c_iflag & ICRNL)) return fail("default ICRNL");

  // First line through musl stdio (fgets -> readv), like LuaJIT's REPL.
  FILE *f = fdopen(dup(fd), "r");
  char line[64];
  if (!f || !fgets(line, sizeof(line), f)) return fail("fgets");
  if (strcmp(line, "hello\n") != 0) {
    fprintf(stderr, "FAIL: fgets got '%s'\n", line);
    return 1;
  }

  if (!read_expect(fd, "ab", 2, "VEOF partial line")) return 1;
  if (!read_expect(fd, "XY\n", 3, "second line")) return 1;
  if (!read_expect(fd, "Z", 1, "VEOF partial 2")) return 1;
  if (!read_expect(fd, "", 0, "VEOF -> EOF")) return 1;

  printf("tty_canon ok\n");
  return 0;
}
