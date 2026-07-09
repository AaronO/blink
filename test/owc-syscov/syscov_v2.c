#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <unistd.h>

#ifndef SYS_statx
#define SYS_statx 332
#endif
#ifndef SYS_membarrier
#define SYS_membarrier 324
#endif
#ifndef SYS_copy_file_range
#define SYS_copy_file_range 326
#endif
#ifndef SYS_fallocate
#define SYS_fallocate 285
#endif
#ifndef SYS_sched_getaffinity
#define SYS_sched_getaffinity 204
#endif
#ifndef SYS_mremap
#define SYS_mremap 25
#endif

#ifndef MREMAP_MAYMOVE
#define MREMAP_MAYMOVE 1
#endif

#ifndef AT_FDCWD
#define AT_FDCWD -100
#endif

#ifndef STATX_BASIC_STATS
#define STATX_BASIC_STATS 0x000007ffU
#endif
#define MEMBARRIER_CMD_QUERY 0

struct statx_timestamp_probe {
  int64_t tv_sec;
  uint32_t tv_nsec;
  int32_t __reserved;
};

struct statx_probe {
  uint32_t stx_mask;
  uint32_t stx_blksize;
  uint64_t stx_attributes;
  uint32_t stx_nlink;
  uint32_t stx_uid;
  uint32_t stx_gid;
  uint16_t stx_mode;
  uint16_t __spare0[1];
  uint64_t stx_ino;
  uint64_t stx_size;
  uint64_t stx_blocks;
  uint64_t stx_attributes_mask;
  struct statx_timestamp_probe stx_atime;
  struct statx_timestamp_probe stx_btime;
  struct statx_timestamp_probe stx_ctime;
  struct statx_timestamp_probe stx_mtime;
  uint32_t stx_rdev_major;
  uint32_t stx_rdev_minor;
  uint32_t stx_dev_major;
  uint32_t stx_dev_minor;
  uint64_t stx_mnt_id;
  uint32_t stx_dio_mem_align;
  uint32_t stx_dio_offset_align;
  uint64_t __spare3[12];
};

static int fail_errno(const char *what) {
  fprintf(stderr, "%s failed errno=%d %s\n", what, errno, strerror(errno));
  return 1;
}

static int fail_msg(const char *what) {
  fprintf(stderr, "%s\n", what);
  return 1;
}

static int write_all(int fd, const char *s) {
  size_t n = strlen(s);
  ssize_t rc = write(fd, s, n);
  if (rc < 0) return fail_errno("write");
  if ((size_t)rc != n) return fail_msg("short write");
  return 0;
}

static int test_statx(void) {
  const char *path = "/syscov_statx.txt";
  struct stat st;
  struct statx_probe sx;
  int fd = open(path, O_CREAT | O_TRUNC | O_RDWR, 0644);
  if (fd == -1) return fail_errno("open statx");
  if (write_all(fd, "statx-data")) return 1;
  close(fd);
  if (fstatat(AT_FDCWD, path, &st, 0) == -1) return fail_errno("fstatat");
  memset(&sx, 0, sizeof(sx));
  if (syscall(SYS_statx, AT_FDCWD, path, 0, STATX_BASIC_STATS, &sx) == -1) {
    return fail_errno("statx");
  }
  if ((sx.stx_mask & STATX_BASIC_STATS) != STATX_BASIC_STATS) {
    return fail_msg("statx mask missing basic stats");
  }
  if (sx.stx_mode != (st.st_mode & 0177777) ||
      sx.stx_size != (uint64_t)st.st_size ||
      sx.stx_ino != (uint64_t)st.st_ino) {
    fprintf(stderr,
            "statx mismatch mode=%o/%o size=%llu/%llu ino=%llu/%llu\n",
            sx.stx_mode, st.st_mode & 0177777,
            (unsigned long long)sx.stx_size, (unsigned long long)st.st_size,
            (unsigned long long)sx.stx_ino, (unsigned long long)st.st_ino);
    return 1;
  }
  return 0;
}

static int test_membarrier(void) {
  long mask = syscall(SYS_membarrier, MEMBARRIER_CMD_QUERY, 0, 0);
  if (mask == -1) return fail_errno("membarrier QUERY");
  if (!(mask & 1)) return fail_msg("membarrier mask missing GLOBAL");
  return 0;
}

static int test_copy_file_range(void) {
  const char *src_path = "/syscov_copy_src.txt";
  const char *dst_path = "/syscov_copy_dst.txt";
  const char *payload = "copy-file-range-payload";
  char got[64];
  loff_t inoff = 0;
  loff_t outoff = 0;
  int src = open(src_path, O_CREAT | O_TRUNC | O_RDWR, 0644);
  if (src == -1) return fail_errno("open copy src");
  if (write_all(src, payload)) return 1;
  int dst = open(dst_path, O_CREAT | O_TRUNC | O_RDWR, 0644);
  if (dst == -1) return fail_errno("open copy dst");
  long copied = syscall(SYS_copy_file_range, src, &inoff, dst, &outoff,
                        strlen(payload), 0);
  if (copied == -1) return fail_errno("copy_file_range");
  if ((size_t)copied != strlen(payload)) return fail_msg("short copy");
  if (inoff != (loff_t)strlen(payload) || outoff != (loff_t)strlen(payload)) {
    return fail_msg("copy offsets not advanced");
  }
  memset(got, 0, sizeof(got));
  if (pread(dst, got, strlen(payload), 0) != (ssize_t)strlen(payload)) {
    return fail_errno("pread copied");
  }
  if (strcmp(got, payload)) return fail_msg("copied payload mismatch");
  close(src);
  close(dst);
  return 0;
}

static int test_fallocate(void) {
  const char *path = "/syscov_fallocate.bin";
  struct stat st;
  int fd = open(path, O_CREAT | O_TRUNC | O_RDWR, 0644);
  if (fd == -1) return fail_errno("open fallocate");
  if (syscall(SYS_fallocate, fd, 0, 0, 4096) == -1) {
    return fail_errno("fallocate");
  }
  if (fstat(fd, &st) == -1) return fail_errno("fstat fallocate");
  if (st.st_size < 4096) return fail_msg("fallocate did not extend");
  if (ftruncate(fd, 7) == -1) return fail_errno("ftruncate shrink");
  if (fstat(fd, &st) == -1) return fail_errno("fstat shrink");
  if (st.st_size != 7) return fail_msg("ftruncate size mismatch");
  close(fd);
  return 0;
}

static int test_memory_noops_and_mremap(void) {
  long pagesize = sysconf(_SC_PAGESIZE);
  char *p;
  char *q;
  if (pagesize <= 0) return fail_errno("sysconf page size");
  p = mmap(0, pagesize, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS,
           -1, 0);
  if (p == MAP_FAILED) return fail_errno("mmap mremap");
  strcpy(p, "mremap-payload");
  if (mlock(p, pagesize) == -1) return fail_errno("mlock");
  if (munlock(p, pagesize) == -1) return fail_errno("munlock");
  q = (char *)syscall(SYS_mremap, p, (unsigned long)pagesize,
                      (unsigned long)pagesize * 2, MREMAP_MAYMOVE);
  if (q == MAP_FAILED) return fail_errno("mremap growth");
  if (strcmp(q, "mremap-payload")) return fail_msg("mremap payload mismatch");
  q[pagesize] = 'x';
  if (munmap(q, pagesize * 2) == -1) return fail_errno("munmap mremap");
  if (mlockall(MCL_CURRENT) == -1) return fail_errno("mlockall");
  if (munlockall() == -1) return fail_errno("munlockall");
  return 0;
}

static int test_sched_getaffinity(void) {
  unsigned long mask = 0;
  long n = syscall(SYS_sched_getaffinity, 0, sizeof(mask), &mask);
  if (n == -1) return fail_errno("sched_getaffinity");
  if (n < 1 || !(mask & 1)) return fail_msg("bad affinity mask");
  return 0;
}

static int test_umask_and_fadvise(void) {
  const char *path = "/syscov_umask.txt";
  struct stat st;
  mode_t prev = umask(0027);
  int fd = open(path, O_CREAT | O_TRUNC | O_RDWR, 0666);
  mode_t got = umask(prev);
  if (fd == -1) return fail_errno("open umask");
  if (got != 0027) return fail_msg("umask did not return previous mask");
  if (fstat(fd, &st) == -1) return fail_errno("fstat umask");
  if ((st.st_mode & 0777) != 0640) return fail_msg("umask mode mismatch");
  if (posix_fadvise(fd, 0, 0, POSIX_FADV_NORMAL)) {
    return fail_msg("posix_fadvise failed");
  }
  close(fd);
  return 0;
}

int main(void) {
  if (test_statx()) return 1;
  if (test_membarrier()) return 1;
  if (test_copy_file_range()) return 1;
  if (test_fallocate()) return 1;
  if (test_memory_noops_and_mremap()) return 1;
  if (test_sched_getaffinity()) return 1;
  if (test_umask_and_fadvise()) return 1;
  puts("syscov v2 ok");
  return 0;
}
