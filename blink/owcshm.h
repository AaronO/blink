#ifndef BLINK_OWCSHM_H_
#define BLINK_OWCSHM_H_
#include "blink/builtin.h"
#include "blink/types.h"

#ifdef OWC_WASM

struct Machine;
struct System;

// memfd_create(2) + MAP_SHARED file-mapping write-back for the OWC build.
//
// The OWC software MMU realizes file mmaps as pread-into-arena copies
// (see OwcMmapPopulate in map.c), so guest stores to a MAP_SHARED file
// mapping never reach the backing file on their own. Wayland clients
// depend on exactly that reaching-the-file behavior: they create an shm
// pool with memfd_create + ftruncate + mmap(MAP_SHARED), draw into the
// mapping, and then signal the compositor with a plain socket write (no
// msync). We restore coherence at the IPC boundaries instead: every
// writable MAP_SHARED file mapping is tracked per-System, and the
// tracked ranges are copied back to the file (via VfsPwrite on a
// private dup of the mapped fd, so guest close() doesn't invalidate it)
// right before socket sends, on msync, and on munmap/mremap-shrink.

struct OwcShmMapping {
  struct OwcShmMapping *next;
  i64 virt;    // guest address of the tracked range
  i64 size;    // length in bytes
  i64 offset;  // file offset corresponding to `virt`
  int fd;      // private VfsDup of the mapped file's fd (owned)
};

// memfd_create(2): creates a real VFS-backed file under
// OWC_MEMFD_DIR/memfd:<name>.<pid>.<counter> so the OWC kernel (and
// SCM_RIGHTS path-capability fd passing) can see it by path. The dir
// MUST live on hostfs: /dev is a blink-internal devfs mount, so files
// under /dev/shm never reach the OWC kernel VFS and their fds carry no
// host filefd for SCM_RIGHTS translation (EOPNOTSUPP from sendmsg).
#define OWC_MEMFD_DIR "/tmp/.owc-shm"
#define OWC_MEMFD_PATH_PREFIX OWC_MEMFD_DIR "/memfd:"
int SysMemfdCreate(struct Machine *, i64 nameaddr, i32 flags);

// Records a writable MAP_SHARED file mapping. Takes its own dup of
// `fildes`; best-effort (logs and skips tracking on dup failure).
void OwcShmTrackMapping(struct System *, i64 virt, i64 size, int fildes,
                        i64 offset);

// Copies every tracked range back to its file. Cheap no-op when the
// tracking list is empty.
void OwcFlushSharedMappings(struct Machine *);

// Copies the intersection of [virt, virt+size) with each tracked range
// back to its file (msync).
void OwcShmFlushRange(struct Machine *, i64 virt, i64 size);

// Flushes then untracks [virt, virt+size): removes, shrinks, or splits
// tracked ranges (munmap, mremap shrink).
void OwcShmUnmapRange(struct Machine *, i64 virt, i64 size);

// Frees the tracking list and closes the dup'd fds (FreeSystem).
// Does NOT flush: at process teardown the address space is going away
// and callers already flushed at every IPC boundary.
void OwcShmFreeAll(struct System *);

// Socket-send hook (hostfs.c): flushes the current machine's tracked
// mappings, if any. Single empty-list check when there's nothing to do.
void OwcShmMaybeFlushForSend(void);

// POSIX shm redirect: musl's shm_open/shm_unlink hardcode /dev/shm/<name>,
// but /dev is blink-internal devfs whose files never reach the OWC kernel
// VFS (their fds cannot cross SCM_RIGHTS — same reason memfds moved to
// OWC_MEMFD_DIR). Rewrites a "/dev/shm/..." path into OWC_MEMFD_DIR,
// creating the directory on first use; returns `path` unchanged otherwise.
// `buf` must hold at least OWC_SHM_REDIRECT_BUF bytes.
#define OWC_SHM_REDIRECT_BUF 300
const char *OwcShmRedirectPath(const char *path, char *buf, size_t bufsize);

#endif /* OWC_WASM */
#endif /* BLINK_OWCSHM_H_ */
