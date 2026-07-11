/*-*- mode:c;indent-tabs-mode:nil;c-basic-offset:2;tab-width:8;coding:utf-8 -*-│
│ vi: set et ft=c ts=2 sts=2 sw=2 fenc=utf-8                               :vi │
╞══════════════════════════════════════════════════════════════════════════════╡
│ Copyright 2022 Justine Alexandra Roberts Tunney                              │
│                                                                              │
│ Permission to use, copy, modify, and/or distribute this software for         │
│ any purpose with or without fee is hereby granted, provided that the         │
│ above copyright notice and this permission notice appear in all copies.      │
│                                                                              │
│ THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL                │
│ WARRANTIES WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED                │
│ WARRANTIES OF MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE             │
│ AUTHOR BE LIABLE FOR ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL         │
│ DAMAGES OR ANY DAMAGES WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR        │
│ PROFITS, WHETHER IN AN ACTION OF CONTRACT, NEGLIGENCE OR OTHER               │
│ TORTIOUS ACTION, ARISING OUT OF OR IN CONNECTION WITH THE USE OR             │
│ PERFORMANCE OF THIS SOFTWARE.                                                │
╚─────────────────────────────────────────────────────────────────────────────*/
#include "blink/map.h"

#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "blink/assert.h"
#include "blink/bitscan.h"
#include "blink/bus.h"
#include "blink/debug.h"
#include "blink/log.h"
#include "blink/macros.h"
#include "blink/tunables.h"
#include "blink/types.h"
#include "blink/util.h"
#include "blink/vfs.h"

static long GetSystemPageSize(void) {
#if defined(__EMSCRIPTEN__) || defined(OWC_WASM)
  // "pages" in Emscripten only refer to the granularity the memory
  // buffer can be grown at but does not affect functions like mmap
  return 4096;
#else
  long z;
#ifdef _SC_GRANSIZE
  unassert((z = sysconf(_SC_GRANSIZE)) > 0);
#else
  unassert((z = sysconf(_SC_PAGESIZE)) > 0);
#endif
  unassert(IS2POW(z));
  return MAX(4096, z);
#endif
}

#ifdef OWC_WASM

#define OWC_MMAP_SLAB_SIZE (64 * 1024 * 1024)

struct OwcMmapSlab {
  uintptr_t a;
  uintptr_t b;
  struct OwcMmapSlab *next;
};

struct OwcMmapRange {
  uintptr_t a;
  uintptr_t b;
  struct OwcMmapRange *next;
};

static struct OwcMmapSlab *g_owc_mmap_slabs;
static struct OwcMmapRange *g_owc_mmap_ranges;

static size_t OwcMmapPageSize(void) {
  return FLAG_pagesize ? FLAG_pagesize : 4096;
}

static bool OwcMmapRoundSize(size_t length, size_t *rounded) {
  size_t pagesize;
  if (!length) {
    errno = EINVAL;
    return false;
  }
  pagesize = OwcMmapPageSize();
  if (length > SIZE_MAX - (pagesize - 1)) {
    errno = ENOMEM;
    return false;
  }
  *rounded = ROUNDUP(length, pagesize);
  return true;
}

static bool OwcMmapRangeEnd(uintptr_t a, size_t length, uintptr_t *b) {
  if (a > UINTPTR_MAX - length) {
    errno = ENOMEM;
    return false;
  }
  *b = a + length;
  return true;
}

static struct OwcMmapRange *OwcMmapNewRange(uintptr_t a, uintptr_t b) {
  struct OwcMmapRange *r;
  if (!(r = (struct OwcMmapRange *)malloc(sizeof(*r)))) {
    errno = ENOMEM;
    return 0;
  }
  r->a = a;
  r->b = b;
  r->next = 0;
  return r;
}

static bool OwcMmapRangeOverlaps(uintptr_t a, uintptr_t b) {
  struct OwcMmapRange *r;
  for (r = g_owc_mmap_ranges; r; r = r->next) {
    if (r->b <= a) continue;
    if (b <= r->a) break;
    return true;
  }
  return false;
}

static bool OwcMmapRangeInSlab(uintptr_t a, uintptr_t b) {
  struct OwcMmapSlab *s;
  for (s = g_owc_mmap_slabs; s; s = s->next) {
    if (s->a <= a && b <= s->b) return true;
  }
  return false;
}

// Inserts [r->a, r->b) into the sorted disjoint range list, coalescing
// with abutting neighbors. Coalescing cannot change any placement decision:
//
//   - OwcMmapRangeOverlaps depends only on the union of allocated bytes,
//     which merging adjacent ranges leaves unchanged.
//   - OwcMmapFindFree scans the gaps between ranges; the boundary between
//     two abutting ranges is a zero-length gap that can never satisfy
//     `length <= r->a - cursor` (length >= pagesize > 0), so removing it by
//     merging leaves the set of choosable gaps — and thus first-fit
//     placement — byte-identical.
//   - OwcMmapRemoveRanges operates by byte-set intersection and already
//     splits ranges on interior removal, so unmapping part of a merged
//     range yields the same surviving byte-set as before.
//
// Without coalescing, a guest that mmaps one page at a time grows the list
// by one node per call and every insert/choose walks it: O(n^2) overall
// (the "bun --version" 77%-of-wall mmap storm). With coalescing, n is
// bounded by the number of DISJOINT allocated regions, which stays small
// because sequential first-fit allocations abut their predecessor.
static void OwcMmapInsertRange(struct OwcMmapRange *r) {
  struct OwcMmapRange **p;
  struct OwcMmapRange *prev, *next;
  prev = 0;
  for (p = &g_owc_mmap_ranges; *p && (*p)->a < r->a; p = &(*p)->next) {
    prev = *p;
  }
  unassert(!*p || r->b <= (*p)->a);
  unassert(!prev || prev->b <= r->a);
  if (prev && prev->b == r->a) {
    prev->b = r->b;
    free(r);
    r = prev;
  } else {
    r->next = *p;
    *p = r;
  }
  if ((next = r->next) && r->b == next->a) {
    r->b = next->b;
    r->next = next->next;
    free(next);
  }
}

static void OwcMmapRemoveRanges(uintptr_t a, uintptr_t b) {
  struct OwcMmapRange **p;
  struct OwcMmapRange *r, *tail;
  p = &g_owc_mmap_ranges;
  while ((r = *p)) {
    if (r->b <= a) {
      p = &r->next;
      continue;
    }
    if (b <= r->a) break;
    if (r->a < a && b < r->b) {
      unassert((tail = OwcMmapNewRange(b, r->b)));
      tail->next = r->next;
      r->b = a;
      r->next = tail;
      break;
    } else if (r->a < a) {
      r->b = a;
      p = &r->next;
    } else if (b < r->b) {
      r->a = b;
      break;
    } else {
      *p = r->next;
      free(r);
    }
  }
}

static void *OwcMmapFindFree(size_t length) {
  uintptr_t cursor;
  struct OwcMmapSlab *s;
  struct OwcMmapRange *r;
  for (s = g_owc_mmap_slabs; s; s = s->next) {
    cursor = s->a;
    for (r = g_owc_mmap_ranges; r; r = r->next) {
      if (r->b <= s->a) continue;
      if (r->a >= s->b) break;
      if (cursor <= r->a && length <= r->a - cursor) {
        return (void *)cursor;
      }
      if (cursor < r->b) cursor = r->b;
    }
    if (cursor <= s->b && length <= s->b - cursor) {
      return (void *)cursor;
    }
  }
  return 0;
}

static int OwcMmapAddSlab(size_t length) {
  void *mem;
  size_t size, pagesize;
  struct OwcMmapSlab **p, *s;
  pagesize = OwcMmapPageSize();
  size = MAX(length, OWC_MMAP_SLAB_SIZE);
  if (size > SIZE_MAX - (pagesize - 1)) {
    errno = ENOMEM;
    return -1;
  }
  size = ROUNDUP(size, pagesize);
  if (posix_memalign(&mem, pagesize, size)) {
    errno = ENOMEM;
    return -1;
  }
  if (!(s = (struct OwcMmapSlab *)malloc(sizeof(*s)))) {
    free(mem);
    errno = ENOMEM;
    return -1;
  }
  s->a = (uintptr_t)mem;
  s->b = s->a + size;
  s->next = 0;
  for (p = &g_owc_mmap_slabs; *p && (*p)->a < s->a; p = &(*p)->next) {
  }
  s->next = *p;
  *p = s;
  return 0;
}

static void *OwcMmapChooseAddress(void *addr, size_t length) {
  void *res;
  uintptr_t a, b;
  if (addr) {
    a = (uintptr_t)addr;
    if (OwcMmapRangeEnd(a, length, &b) && OwcMmapRangeInSlab(a, b) &&
        !OwcMmapRangeOverlaps(a, b)) {
      return addr;
    }
  }
  while (!(res = OwcMmapFindFree(length))) {
    if (OwcMmapAddSlab(length) == -1) return MAP_FAILED;
  }
  return res;
}

static int OwcMmapPopulate(void *res, size_t length, int flags, int fd,
                           off_t offset) {
  size_t done;
  ssize_t got;
  if (fd != -1 && (~flags & MAP_ANONYMOUS_)) {
    done = 0;
    while (done < length) {
      got = VfsPread(fd, (char *)res + done, length - done, offset + done);
      if (got == -1) return -1;
      if (!got) break;
      done += got;
    }
    if (done < length) memset((char *)res + done, 0, length - done);
  } else {
    memset(res, 0, length);
  }
  return 0;
}

void *OwcMmapArenaMap(void *addr, size_t length, int prot, int flags, int fd,
                      off_t offset) {
  void *res;
  uintptr_t a, b;
  size_t rounded;
  struct OwcMmapRange *range;
  bool fixed, noreplace;
  (void)prot;
  if (!OwcMmapRoundSize(length, &rounded)) return MAP_FAILED;
  noreplace = false;
#ifdef MAP_FIXED_NOREPLACE
  noreplace = !!(flags & MAP_FIXED_NOREPLACE);
#endif
  fixed = !!(flags & MAP_FIXED) || noreplace;
  if (fixed) {
    if (!addr || ((uintptr_t)addr & (OwcMmapPageSize() - 1))) {
      errno = EINVAL;
      return MAP_FAILED;
    }
    a = (uintptr_t)addr;
    if (!OwcMmapRangeEnd(a, rounded, &b)) return MAP_FAILED;
    if (!OwcMmapRangeInSlab(a, b)) {
      errno = ENOMEM;
      return MAP_FAILED;
    }
    if (noreplace && OwcMmapRangeOverlaps(a, b)) {
      errno = EEXIST;
      return MAP_FAILED;
    }
    res = addr;
  } else {
    if ((res = OwcMmapChooseAddress(addr, rounded)) == MAP_FAILED) {
      return MAP_FAILED;
    }
    a = (uintptr_t)res;
    if (!OwcMmapRangeEnd(a, rounded, &b)) return MAP_FAILED;
  }
  if (!(range = OwcMmapNewRange(a, b))) return MAP_FAILED;
  if (fixed) OwcMmapRemoveRanges(a, b);
  OwcMmapInsertRange(range);
  if (OwcMmapPopulate(res, rounded, flags, fd, offset) == -1) {
    OwcMmapRemoveRanges(a, b);
    return MAP_FAILED;
  }
  return res;
}

int OwcMmapArenaUnmap(void *addr, size_t length) {
  uintptr_t a, b;
  size_t rounded;
  if (!addr) return 0;
  if (!OwcMmapRoundSize(length, &rounded)) return -1;
  a = (uintptr_t)addr;
  if (!OwcMmapRangeEnd(a, rounded, &b)) return -1;
  if (!OwcMmapRangeInSlab(a, b)) {
    free(addr);
    return 0;
  }
  OwcMmapRemoveRanges(a, b);
  return 0;
}

#endif

static void *PortableMmap(void *addr,     //
                          size_t length,  //
                          int prot,       //
                          int flags,      //
                          int fd,         //
                          off_t offset) {
#ifndef OWC_WASM
  void *res;
#endif
#ifdef OWC_WASM
  return OwcMmapArenaMap(addr, length, prot, flags, fd, offset);
#else
#ifdef HAVE_MAP_ANONYMOUS
  res = VfsMmap(addr, length, prot, flags, fd, offset);
#else
  // MAP_ANONYMOUS isn't defined by POSIX.1
  // they do however define the unlink hack
  _Static_assert(!(MAP_ANONYMOUS_ & MAP_FIXED), "");
  _Static_assert(!(MAP_ANONYMOUS_ & MAP_SHARED), "");
  _Static_assert(!(MAP_ANONYMOUS_ & MAP_PRIVATE), "");
  int tfd;
  char path[] = "/tmp/blink.dat.XXXXXX";
  if (~flags & MAP_ANONYMOUS_) {
    res = VfsMmap(addr, length, prot, flags, fd, offset);
  } else if ((tfd = mkstemp(path)) != -1) {
    unlink(path);
    if (!ftruncate(tfd, length)) {
      res = mmap(addr, length, prot, flags & ~MAP_ANONYMOUS_, tfd, 0);
    } else {
      res = MAP_FAILED;
    }
    close(tfd);
  } else {
    res = MAP_FAILED;
  }
#endif
#ifdef MAP_FIXED_NOREPLACE
  if ((flags & MAP_FIXED_NOREPLACE) && res == MAP_FAILED &&
      errno == EOPNOTSUPP) {
    res = VfsMmap(addr, length, prot, flags & ~MAP_FIXED_NOREPLACE, fd, offset);
    if (res != addr) {
      VfsMunmap(res, length);
      res = MAP_FAILED;
      errno = EEXIST;
    }
  }
#endif
  return res;
#endif
}

static int GetBitsInAddressSpace(void) {
#if defined(__EMSCRIPTEN__) || defined(OWC_WASM)
  return 32;
#else
  int i;
  void *ptr;
  uint64_t want;
  for (i = 16; i < 40; ++i) {
    want = UINT64_C(0x8123000000000000) >> i;
    if (want > UINTPTR_MAX) continue;
    if (Msync((void *)(uintptr_t)want, 1, MS_ASYNC, "vabits") == 0 ||
        errno == EBUSY) {
      return 64 - i;
    }
    ptr = PortableMmap((void *)(uintptr_t)want, 1, PROT_READ,
                       MAP_PRIVATE | MAP_FIXED | MAP_ANONYMOUS_, -1, 0);
    if (ptr != MAP_FAILED) {
      VfsMunmap(ptr, 1);
      return 64 - i;
    }
  }
  Abort();
#endif
}

static u64 GetVirtualAddressSpace(int vabits, long pagesize) {
  u64 vaspace;
  vaspace = (u64)1 << (vabits - 1);  // 0000400000000000
  vaspace |= vaspace - 1;            // 00007fffffffffff
  vaspace &= ~(pagesize - 1);        // 00007ffffffff000
  return vaspace;
}

static u64 ScaleAddress(u64 address) {
  long pagesize;
  u64 result, vaspace;
  vaspace = FLAG_vaspace;
  pagesize = FLAG_pagesize;
  result = address;
  do result &= ~(pagesize - 1);
  while ((result & ~vaspace) && (result >>= 1));
  return result;
}

// if the guest used mmap(0, ...) to let blink decide the address,
// then the goal is to supply mmap(0, ...) to the host kernel too;
// but we can't do that on systems like rasberry pi, since they'll
// assign addresses greater than 2**47 which won't fit with x86_64
void InitMap(void) {
  FLAG_pagesize = GetSystemPageSize();
  FLAG_vabits = GetBitsInAddressSpace();
  FLAG_vaspace = GetVirtualAddressSpace(FLAG_vabits, FLAG_pagesize);
  FLAG_aslrmask = ScaleAddress(kAslrMask);
  FLAG_imagestart = ScaleAddress(kImageStart);
  FLAG_automapstart = ScaleAddress(kAutomapStart);
  FLAG_automapend = ScaleAddress(kAutomapEnd);
  FLAG_dyninterpaddr = ScaleAddress(kDynInterpAddr);
  FLAG_stacktop = ScaleAddress(kStackTop);
  // On small virtual address spaces (32-bit hosts, wasm32), ScaleAddress
  // halves kAutomapStart (0x200000000000) and kAutomapEnd (0x400000000000)
  // down by the same power of two until they fit, which collapses BOTH to
  // the same address (0x40000000 under a 0x7ffff000 vaspace). That makes
  // the automap window degenerate: SysMmapImpl's wrap check
  // (newautomap >= FLAG_automapend) fires after EVERY allocation, so the
  // per-System automap cursor remains pinned at FLAG_automapstart and each
  // anonymous mmap re-walks every existing mapping from 1 GiB up
  // (FindVirtual), turning mmap-heavy guests quadratic. Give the window a
  // real upper bound so the cursor can advance.
  if (FLAG_automapend <= FLAG_automapstart) {
    FLAG_automapend = FLAG_vaspace;
  }
}

void *Mmap(void *addr,     //
           size_t length,  //
           int prot,       //
           int flags,      //
           int fd,         //
           off_t offset,   //
           const char *owner) {
  void *res;
#if LOG_MEM
  char szbuf[16];
#endif
#if defined(__NetBSD__)
  if (!(flags & MAP_SHARED)) {
    prot |= PROT_MPROTECT(PROT_EXEC | PROT_WRITE | PROT_READ);
  }
#endif
  res = PortableMmap(addr, length, prot, flags, fd, offset);
#if LOG_MEM
  FormatSize(szbuf, length, 1024);
  if (res != MAP_FAILED) {
    MEM_LOGF("%s created %s byte %smap [%p,%p) as %s flags=%#x fd=%d "
             "offset=%#" PRIx64,
             owner, szbuf, (flags & MAP_SHARED) ? "shared " : "", res,
             (u8 *)res + length, DescribeProt(prot), flags, fd, (i64)offset);
  } else {
    MEM_LOGF("%s failed to create %s map [%p,%p) as %s flags %#x: %s "
             "(system page size is %ld)",
             owner, szbuf, (u8 *)addr, (u8 *)addr + length, DescribeProt(prot),
             flags, DescribeHostErrno(errno), FLAG_pagesize);
  }
#endif
  return res;
}

int Munmap(void *addr, size_t length) {
  int rc;
#ifdef OWC_WASM
  rc = OwcMmapArenaUnmap(addr, length);
#else
  rc = VfsMunmap(addr, length);
#endif
#if LOG_MEM
  char szbuf[16];
  FormatSize(szbuf, length, 1024);
  if (!rc) {
    MEM_LOGF("unmapped %s bytes at [%p,%p)", szbuf, addr, (u8 *)addr + length);
  } else {
    MEM_LOGF("failed to unmap %s bytes at [%p,%p): %s", szbuf, addr,
             (u8 *)addr + length, DescribeHostErrno(errno));
  }
#endif
  return rc;
}

int Mprotect(void *addr,     //
             size_t length,  //
             int prot,       //
             const char *owner) {
#ifdef OWC_WASM
  int res = 0;
  (void)addr;
  (void)length;
  (void)prot;
#else
  int res = VfsMprotect(addr, length, prot);
#endif
#if LOG_MEM
  char szbuf[16];
  FormatSize(szbuf, length, 1024);
  if (res != -1) {
    MEM_LOGF("%s protected %s byte map [%p,%p) as %s", owner, szbuf, addr,
             (u8 *)addr + length, DescribeProt(prot));
  } else {
    MEM_LOGF("%s failed to protect %s byte map [%p,%p) as %s: %s", owner, szbuf,
             (u8 *)addr, (u8 *)addr + length, DescribeProt(prot),
             DescribeHostErrno(errno));
  }
#endif
  return res;
}

int Msync(void *addr,     //
          size_t length,  //
          int flags,      //
          const char *owner) {
#if defined(__FILC__)
  if (1) return 0;
#endif
#ifdef OWC_WASM
  int res = 0;
  (void)addr;
  (void)length;
  (void)flags;
#else
  int res = VfsMsync(addr, length, flags);
#endif
#if LOG_MEM
  char szbuf[16];
  FormatSize(szbuf, length, 1024);
  if (res != -1) {
    MEM_LOGF("%s synced %s byte map [%p,%p) as %#x", owner, szbuf, addr,
             (u8 *)addr + length, flags);
  } else {
    MEM_LOGF("%s failed to sync %s byte map [%p,%p) as %#x: %s", owner, szbuf,
             (u8 *)addr, (u8 *)addr + length, flags, DescribeHostErrno(errno));
  }
#endif
  return res;
}
