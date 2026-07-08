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

#include "blink/owcrt/dlmalloc.inc"

#endif /* OWC_WASM */
