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
#include "blink/pml4t.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "blink/bus.h"
#include "blink/endian.h"
#include "blink/macros.h"

struct ProcMapsMaker {
  size_t want;
  size_t line;
  i64 start;
  u64 flags;
  char *buf;
  size_t size;
  bool active;
  bool found;
};

static i64 ProcMapsAddress(u16 a[4]) {
  u64 x = a[0];
  x = (x << 9) | a[1];
  x = (x << 9) | a[2];
  x = (x << 9) | a[3];
  return x << 12;
}

static void ProcMapsEnd(struct Machine *m, struct ProcMapsMaker *u, i64 end) {
  struct FileMap *fm;
  u64 offset = 0;
  const char *path = "";
  if (u->line++ == u->want) {
    if ((fm = GetFileMap(m->system, u->start))) {
      offset = fm->offset + u->start - fm->virt;
      path = fm->path;
    }
    snprintf(u->buf, u->size,
             "%08" PRIx64 "-%08" PRIx64 " %c%c%cp %08" PRIx64
             " 00:00 0%s%s\n",
             (u64)u->start, (u64)end,
             (u->flags & PAGE_U) ? 'r' : '-',
             (u->flags & PAGE_RW) ? 'w' : '-',
             (u->flags & PAGE_XD) ? '-' : 'x', offset,
             *path ? " " : "", path);
    u->found = true;
  }
  u->active = false;
}

static void ProcMapsPage(struct Machine *m, struct ProcMapsMaker *u, u64 entry,
                         u16 a[4], int pages) {
  i64 addr = ProcMapsAddress(a);
  u64 flags = entry & (PAGE_U | PAGE_RW | PAGE_XD | PAGE_FILE);
  struct FileMap *fm = GetFileMap(m->system, addr);
  struct FileMap *oldfm = u->active ? GetFileMap(m->system, u->start) : 0;
  if (u->active && (u->flags != flags || fm != oldfm)) ProcMapsEnd(m, u, addr);
  if (!u->active) {
    u->active = true;
    u->start = addr;
    u->flags = flags;
  }
  (void)pages;
}

int FormatProcMapsLine(struct Machine *m, size_t line, char *buf, size_t size) {
  u8 *pd[4];
  u64 entry;
  u16 i, a[4];
  u16 range[][2] = {{256, 512}, {0, 256}};
  struct ProcMapsMaker u = {.want = line, .buf = buf, .size = size};
  if (!size || !m || m->metal || m->mode.omode != XED_MODE_LONG ||
      !m->system->cr3) return 0;
  buf[0] = 0;
  pd[0] = GetPageAddress(m->system, m->system->cr3, true);
  for (i = 0; i < ARRAYLEN(range) && !u.found; ++i) {
    a[0] = range[i][0];
    do {
      a[1] = a[2] = a[3] = 0;
      entry = LoadPte(pd[0] + a[0] * 8);
      if (!(entry & PAGE_V)) {
        if (u.active) ProcMapsEnd(m, &u, ProcMapsAddress(a));
      } else if (entry & PAGE_PS) {
        ProcMapsPage(m, &u, entry, a, 1 << 27);
      } else {
        pd[1] = GetPageAddress(m->system, entry, false);
        do {
          a[2] = a[3] = 0;
          entry = LoadPte(pd[1] + a[1] * 8);
          if (!(entry & PAGE_V)) {
            if (u.active) ProcMapsEnd(m, &u, ProcMapsAddress(a));
          } else if (entry & PAGE_PS) {
            ProcMapsPage(m, &u, entry, a, 1 << 18);
          } else {
            pd[2] = GetPageAddress(m->system, entry, false);
            do {
              a[3] = 0;
              entry = LoadPte(pd[2] + a[2] * 8);
              if (!(entry & PAGE_V)) {
                if (u.active) ProcMapsEnd(m, &u, ProcMapsAddress(a));
              } else if (entry & PAGE_PS) {
                ProcMapsPage(m, &u, entry, a, 1 << 9);
              } else {
                pd[3] = GetPageAddress(m->system, entry, false);
                do {
                  entry = LoadPte(pd[3] + a[3] * 8);
                  if (!(entry & PAGE_V)) {
                    if (u.active) ProcMapsEnd(m, &u, ProcMapsAddress(a));
                  } else {
                    ProcMapsPage(m, &u, entry, a, 1);
                  }
                } while (!u.found && ++a[3] != 512);
              }
            } while (!u.found && ++a[2] != 512);
          }
        } while (!u.found && ++a[1] != 512);
      }
    } while (!u.found && ++a[0] != range[i][1]);
  }
  if (u.active && !u.found) ProcMapsEnd(m, &u, 0x800000000000);
  return u.found ? (int)strlen(buf) : 0;
}

#include <stdlib.h>

#include "blink/machine.h"
#include "blink/x86.h"

static void AppendContiguousMemoryRange(struct ContiguousMemoryRanges *ranges,
                                        i64 a, i64 b) {
  ranges->p = (struct ContiguousMemoryRange *)realloc(
      ranges->p, ++ranges->i * sizeof(*ranges->p));
  ranges->p[ranges->i - 1].a = a;
  ranges->p[ranges->i - 1].b = b;
}

static void FindContiguousMemoryRangesImpl(
    struct Machine *m, struct ContiguousMemoryRanges *ranges, i64 addr,
    unsigned level, u64 pt, i64 a, i64 b) {
  u64 entry;
  i64 i, page;
  for (i = a; i < b; ++i) {
    entry = Load64(GetPageAddress(m->system, pt, level == 39) + i * 8);
    if (!(entry & PAGE_V)) continue;
    page = (addr | i << level) << 16 >> 16;
    if (level == 12) {
      if (ranges->i && page == ranges->p[ranges->i - 1].b) {
        ranges->p[ranges->i - 1].b += 4096;
      } else {
        AppendContiguousMemoryRange(ranges, page, page + 4096);
      }
    } else {
      FindContiguousMemoryRangesImpl(m, ranges, page, level - 9, entry, 0, 512);
    }
  }
}

int FindContiguousMemoryRanges(struct Machine *m,
                               struct ContiguousMemoryRanges *ranges) {
  u64 cr3;
  ranges->i = 0;
  if (m->mode.omode == XED_MODE_LONG) {
    cr3 = m->system->cr3;
    FindContiguousMemoryRangesImpl(m, ranges, 0, 39, cr3, 256, 512);
    FindContiguousMemoryRangesImpl(m, ranges, 0, 39, cr3, 0, 256);
  } else {
    AppendContiguousMemoryRange(ranges, 0, kRealSize);
  }
  return 0;
}
