// memfd_create + MAP_SHARED write-back acceptance test for the OWC build.
//
// Exercises the exact sequence a libwayland shm client performs:
//   memfd_create -> (F_ADD_SEALS) -> posix_fallocate/ftruncate ->
//   mmap(MAP_SHARED) -> close(fd) -> draw -> socket write (commit)
// and then verifies, through an INDEPENDENT open of the /tmp/.owc-shm file
// by path, that the guest's pixel writes reached the file at each of
// the three flush boundaries: socket send, msync, munmap.
//
// Build: zig cc -target x86_64-linux-musl -static -Os memfd_shm.c -o memfd_shm
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#define POOL_SIZE (256 * 1024)

static int fail_errno(const char *what) {
  fprintf(stderr, "FAIL: %s errno=%d %s\n", what, errno, strerror(errno));
  return 1;
}

static int fail_msg(const char *what) {
  fprintf(stderr, "FAIL: %s\n", what);
  return 1;
}

// The memfd backing file lives at /tmp/.owc-shm/memfd:<name>.<pid>.<counter>;
// find it by prefix scan since the counter isn't observable.
static int find_backing_path(const char *name, char *out, size_t outlen) {
  DIR *d;
  struct dirent *e;
  char prefix[128];
  snprintf(prefix, sizeof(prefix), "memfd:%s.%d.", name, (int)getpid());
  if (!(d = opendir("/tmp/.owc-shm"))) return -1;
  while ((e = readdir(d))) {
    if (!strncmp(e->d_name, prefix, strlen(prefix))) {
      snprintf(out, outlen, "/tmp/.owc-shm/%s", e->d_name);
      closedir(d);
      return 0;
    }
  }
  closedir(d);
  return -1;
}

// Reads the file fresh by path and checks byte `at` equals `want`.
static int check_file_byte(const char *path, off_t at, unsigned char want,
                           const char *ctx) {
  int fd;
  unsigned char got;
  if ((fd = open(path, O_RDONLY)) == -1) return fail_errno("open backing");
  if (pread(fd, &got, 1, at) != 1) {
    close(fd);
    return fail_errno("pread backing");
  }
  close(fd);
  if (got != want) {
    fprintf(stderr, "FAIL: %s: file[%ld]=0x%02x want 0x%02x\n", ctx, (long)at,
            got, want);
    return 1;
  }
  return 0;
}

// Builds a connected loopback socket pair in one process (listener
// backlog completes the handshake before accept). AF_INET rather than
// AF_UNIX only because the node test harness backs sockets with TCP;
// the flush hook under test sits in HostfsSendmsg, which every socket
// family funnels through.
static int make_socket_pair(int *a, int *b) {
  int srv, cli, acc;
  struct sockaddr_in addr;
  if ((srv = socket(AF_INET, SOCK_STREAM, 0)) == -1) return -1;
  memset(&addr, 0, sizeof(addr));
  addr.sin_family = AF_INET;
  addr.sin_port = htons(31099);
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  if (bind(srv, (struct sockaddr *)&addr, sizeof(addr)) == -1) return -1;
  if (listen(srv, 1) == -1) return -1;
  if ((cli = socket(AF_INET, SOCK_STREAM, 0)) == -1) return -1;
  if (connect(cli, (struct sockaddr *)&addr, sizeof(addr)) == -1) return -1;
  if ((acc = accept(srv, 0, 0)) == -1) return -1;
  close(srv);
  *a = cli;
  *b = acc;
  return 0;
}

int main(void) {
  int fd, sv[2];
  struct stat st;
  unsigned char *pool;
  char path[256];
  char byte = 'x';

  // --- memfd_create flag validation ---
  if (memfd_create("bogus", 0x4000) != -1 || errno != EINVAL)
    return fail_msg("memfd_create with junk flags should EINVAL");
  if ((fd = memfd_create("wl-pool", MFD_CLOEXEC | MFD_ALLOW_SEALING)) == -1)
    return fail_errno("memfd_create");
  if (fcntl(fd, F_GETFD) < 0 || !(fcntl(fd, F_GETFD) & FD_CLOEXEC))
    return fail_msg("MFD_CLOEXEC not applied");

  // --- sealing is accept-and-ignore (weston checks the return) ---
  if (fcntl(fd, F_ADD_SEALS, F_SEAL_SHRINK) != 0)
    return fail_errno("fcntl(F_ADD_SEALS)");
  if (fcntl(fd, F_GET_SEALS) < 0) return fail_errno("fcntl(F_GET_SEALS)");

  // --- pool sizing: fallocate (weston) and ftruncate (pool resize) ---
  if (posix_fallocate(fd, 0, POOL_SIZE) != 0)
    return fail_errno("posix_fallocate");
  if (fstat(fd, &st) == -1) return fail_errno("fstat");
  if (st.st_size != POOL_SIZE) return fail_msg("fallocate didn't size file");
  if (ftruncate(fd, POOL_SIZE) == -1) return fail_errno("ftruncate");

  if (find_backing_path("wl-pool", path, sizeof(path)) == -1)
    return fail_msg("backing file not found under /tmp/.owc-shm");
  printf("backing file: %s\n", path);

  // --- map shared, then close the fd like weston does ---
  pool = mmap(0, POOL_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  if (pool == MAP_FAILED) return fail_errno("mmap");
  if (close(fd) == -1) return fail_errno("close");

  // --- boundary 1: socket send flushes guest writes to the file ---
  pool[0] = 0xAA;
  pool[POOL_SIZE - 1] = 0xBB;
  if (make_socket_pair(&sv[0], &sv[1]) == -1)
    return fail_errno("make_socket_pair");
  if (write(sv[0], &byte, 1) != 1) return fail_errno("socket write");
  if (check_file_byte(path, 0, 0xAA, "after socket send")) return 1;
  if (check_file_byte(path, POOL_SIZE - 1, 0xBB, "after socket send")) return 1;
  fprintf(stderr, "step: socket-send flush verified\n");
  close(sv[0]);
  close(sv[1]);

  // --- boundary 2: msync ---
  pool[1] = 0xCC;
  if (msync(pool, POOL_SIZE, MS_SYNC) == -1) return fail_errno("msync");
  if (check_file_byte(path, 1, 0xCC, "after msync")) return 1;
  fprintf(stderr, "step: msync flush verified\n");

  // --- boundary 3: munmap ---
  pool[2] = 0xDD;
  if (munmap(pool, POOL_SIZE) == -1) return fail_errno("munmap");
  if (check_file_byte(path, 2, 0xDD, "after munmap")) return 1;
  fprintf(stderr, "step: munmap flush verified\n");

  printf("PASS\n");
  return 0;
}
