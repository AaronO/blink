// Verifies Linux MADV_DONTNEED semantics relied on by musl mallocng.
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>

static int CheckZero(const unsigned char *p, size_t n) {
  size_t i;
  for (i = 0; i < n; ++i) {
    if (p[i]) return 0;
  }
  return 1;
}

static int CheckByte(const unsigned char *p, size_t n, unsigned char c) {
  size_t i;
  for (i = 0; i < n; ++i) {
    if (p[i] != c) return 0;
  }
  return 1;
}

static int CheckMadviseDontneed(void) {
  long pagesize;
  size_t len;
  unsigned char *p;

  pagesize = sysconf(_SC_PAGESIZE);
  if (pagesize < 4096) return 10;
  len = (size_t)pagesize * 4;
  p = mmap(0, len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (p == MAP_FAILED) return 11;

  memset(p, 0x5a, len);
  if (madvise(p + pagesize, (size_t)pagesize * 2, MADV_DONTNEED)) return 12;
  if (!CheckByte(p, pagesize, 0x5a)) return 13;
  if (!CheckZero(p + pagesize, (size_t)pagesize * 2)) return 14;
  if (!CheckByte(p + pagesize * 3, pagesize, 0x5a)) return 15;

  p[pagesize] = 0xa5;
  if (madvise(p + pagesize, (size_t)pagesize, MADV_DONTNEED)) return 16;
  if (!CheckZero(p + pagesize, (size_t)pagesize)) return 17;

  if (munmap(p, len)) return 18;
  return 0;
}

static int CheckMunmapMmapZero(void) {
  long pagesize;
  size_t len;
  unsigned char *p, *q;

  pagesize = sysconf(_SC_PAGESIZE);
  if (pagesize < 4096) return 40;
  len = (size_t)pagesize * 3;
  p = mmap(0, len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (p == MAP_FAILED) return 41;
  memset(p, 0x33, len);
  if (munmap(p, len)) return 42;
  q = mmap(p, len, PROT_READ | PROT_WRITE,
           MAP_FIXED | MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (q != p) return 43;
  if (!CheckZero(q, len)) return 44;
  if (munmap(q, len)) return 45;
  return 0;
}

static void *RawBrk(void *addr) {
  return (void *)syscall(SYS_brk, addr);
}

static int CheckBrkDontneed(void) {
  long pagesize;
  uintptr_t oldbrk, aligned, end;
  unsigned char *base, *p, *want;

  pagesize = sysconf(_SC_PAGESIZE);
  if (pagesize < 4096) return 20;
  oldbrk = (uintptr_t)RawBrk(0);
  if (!oldbrk || oldbrk == (uintptr_t)-1) return 21;
  aligned = (oldbrk + (uintptr_t)pagesize - 1) & -(uintptr_t)pagesize;
  end = aligned + (uintptr_t)pagesize;
  if ((uintptr_t)RawBrk((void *)end) != end) return 22;
  base = (unsigned char *)aligned;
  p = (unsigned char *)end;
  want = p + (uintptr_t)pagesize * 4;
  if (RawBrk(want) != want) return 23;

  memset(base, 0x6b, (size_t)pagesize);
  memset(p, 0x7c, (size_t)pagesize * 4);
  if (madvise(p + pagesize, (size_t)pagesize * 2, MADV_DONTNEED)) return 24;
  if (!CheckByte(base, pagesize, 0x6b)) return 25;
  if (!CheckByte(p, pagesize, 0x7c)) return 26;
  if (!CheckZero(p + pagesize, (size_t)pagesize * 2)) return 27;
  if (!CheckByte(p + pagesize * 3, pagesize, 0x7c)) return 28;
  if ((uintptr_t)RawBrk((void *)oldbrk) != oldbrk) return 29;
  return 0;
}

static int ChurnAllocator(void) {
  enum { N = 128 };
  void *p[N];
  size_t i, j, n;

  memset(p, 0, sizeof(p));
  for (j = 0; j < 32; ++j) {
    for (i = 0; i < N; ++i) {
      n = 16 + ((i * 131 + j * 17) & 0x1ffff);
      p[i] = malloc(n);
      if (!p[i]) return 30;
      memset(p[i], (int)(i + j), n);
    }
    for (i = 0; i < N; i += 3) {
      n = 1 + ((i * 257 + j * 19) & 0x3ffff);
      p[i] = realloc(p[i], n);
      if (!p[i]) return 31;
      memset(p[i], (int)(i ^ j), n);
    }
    for (i = 0; i < N; i += 2) {
      free(p[i]);
      p[i] = 0;
    }
    for (i = 1; i < N; i += 2) {
      free(p[i]);
      p[i] = 0;
    }
  }
  return 0;
}

int main(void) {
  int rc;

  if ((rc = CheckMadviseDontneed())) {
    fprintf(stderr, "madvise_dontneed_test failed: %d errno=%d\n", rc, errno);
    return rc;
  }
  if ((rc = CheckMunmapMmapZero())) {
    fprintf(stderr, "munmap mmap zero failed: %d errno=%d\n", rc, errno);
    return rc;
  }
  if ((rc = CheckBrkDontneed())) {
    fprintf(stderr, "brk dontneed failed: %d errno=%d\n", rc, errno);
    return rc;
  }
  if ((rc = ChurnAllocator())) {
    fprintf(stderr, "allocator churn failed: %d errno=%d\n", rc, errno);
    return rc;
  }
  puts("madvise dontneed ok");
  return 0;
}
