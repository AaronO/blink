#include "blink/owc.h"

#ifdef OWC_WASM
#include <stddef.h>
#include <stdint.h>
#include <unistd.h>

/*
 * dlmalloc is self-contained. For OWC, keep it single-threaded and backed only
 * by the runtime's wasm-memory sbrk() so no mmap-shaped imports can appear.
 */
#define HAVE_MMAP 0
#define HAVE_MREMAP 0
#define HAVE_MORECORE 1
#define MORECORE sbrk
#define MORECORE_CONTIGUOUS 1
#define USE_LOCKS 0
#define NO_MALLINFO 1
#define NO_MALLOC_STATS 1
#define MALLOC_ALIGNMENT ((size_t)16U)
#define ABORT abort()

// OWC_OOB_INSTR (task #33): opt-in dlmalloc self-checking builds. FOOTERS
// stamps+verifies a per-chunk magic on free (catches overflows/bad frees);
// DEBUG enables dlmalloc's do_check_* invariant walks with its own
// assert-that-ABORTs (independent of NDEBUG). Both change chunk layout /
// cost, so they are compile-time only: build with
//   gmake MODE=owc-wasm CPPFLAGS+=' -DOWC_DLMALLOC_CHECKS'
// or edit config.mk. Diagnostic for guest pages aliasing live dlmalloc
// chunks (HostPage nodes) — see task #33.
#ifdef OWC_DLMALLOC_CHECKS
#define FOOTERS 1
#define DEBUG 1
#endif

#include "blink/owcrt/dlmalloc.inc"

#endif /* OWC_WASM */
