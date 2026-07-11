#ifndef BLINK_OWCDRM_H_
#define BLINK_OWCDRM_H_
#include "blink/builtin.h"

#ifdef OWC_WASM
#include <stdbool.h>

#include "blink/fds.h"
#include "blink/types.h"

struct Machine;

// Virtual /dev/dri/renderD128 (virtio-gpu DRM render node) for the OWC
// blink-on-wasm build. Opening the render node calls owc.drm_open() to get
// a host device handle and installs a dedicated FdCb (kFdCbOwcDrm); every
// virtio-gpu ioctl is forwarded to owc.drm_ioctl() where the TS host
// implements all GPU semantics. The engine here (registry, buffer-object
// table, generic ioctl marshalling) mirrors owcpty.*; the syscall glue
// (open interception, install, fstat) lives in syscall.c and the ioctl
// dispatch in ioctl.c, exactly like the pty path.
//
// Buffer objects are VFS-file backed (the TS host writes files under
// /tmp/.owc-gpu/). DRM_IOCTL_VIRTGPU_MAP returns a synthetic mmap offset;
// mmap() on the DRM fd at that offset is redirected (SysMmapImpl) to a
// MAP_SHARED mapping of the backing file, riding the owcshm tracking so
// guest stores reach the file. Guest->host coherence: TRANSFER_TO_HOST and
// EXECBUFFER flush tracked ranges first. Host->guest coherence:
// TRANSFER_FROM_HOST preads the backing file back into the guest mapping.

// ---- Linux asm-generic/ioctl.h encoding (not defined elsewhere in blink) ----
#define OWC_IOC_NRBITS    8
#define OWC_IOC_TYPEBITS  8
#define OWC_IOC_SIZEBITS  14
#define OWC_IOC_DIRBITS   2
#define OWC_IOC_NRSHIFT   0
#define OWC_IOC_TYPESHIFT (OWC_IOC_NRSHIFT + OWC_IOC_NRBITS)
#define OWC_IOC_SIZESHIFT (OWC_IOC_TYPESHIFT + OWC_IOC_TYPEBITS)
#define OWC_IOC_DIRSHIFT  (OWC_IOC_SIZESHIFT + OWC_IOC_SIZEBITS)
#define OWC_IOC_NR(x)   (((u32)(x) >> OWC_IOC_NRSHIFT) & ((1u << OWC_IOC_NRBITS) - 1))
#define OWC_IOC_TYPE(x) (((u32)(x) >> OWC_IOC_TYPESHIFT) & ((1u << OWC_IOC_TYPEBITS) - 1))
#define OWC_IOC_SIZE(x) (((u32)(x) >> OWC_IOC_SIZESHIFT) & ((1u << OWC_IOC_SIZEBITS) - 1))
#define OWC_IOC_DIR(x)  (((u32)(x) >> OWC_IOC_DIRSHIFT) & ((1u << OWC_IOC_DIRBITS) - 1))
#define OWC_IOC_NONE  0u
#define OWC_IOC_WRITE 1u  // guest -> host (userspace writes the arg)
#define OWC_IOC_READ  2u  // host -> guest (userspace reads the arg back)

// ---- DRM ioctl type + command numbers (uapi drm.h / virtgpu_drm.h) ----
#define OWC_DRM_IOCTL_TYPE   0x64  // 'd'
#define OWC_DRM_COMMAND_BASE 0x40
// generic drm.h
#define OWC_DRM_NR_VERSION            0x00
#define OWC_DRM_NR_GEM_CLOSE          0x09
#define OWC_DRM_NR_GET_CAP            0x0c
#define OWC_DRM_NR_SET_CLIENT_CAP     0x0d
#define OWC_DRM_NR_PRIME_HANDLE_TO_FD 0x2d
#define OWC_DRM_NR_PRIME_FD_TO_HANDLE 0x2e
#define OWC_DRM_CLOEXEC               0x01
// virtgpu (DRM_COMMAND_BASE + n)
#define OWC_VIRTGPU_NR_MAP                (OWC_DRM_COMMAND_BASE + 0x01)
#define OWC_VIRTGPU_NR_EXECBUFFER         (OWC_DRM_COMMAND_BASE + 0x02)
#define OWC_VIRTGPU_NR_GETPARAM           (OWC_DRM_COMMAND_BASE + 0x03)
#define OWC_VIRTGPU_NR_RESOURCE_CREATE    (OWC_DRM_COMMAND_BASE + 0x04)
#define OWC_VIRTGPU_NR_RESOURCE_INFO      (OWC_DRM_COMMAND_BASE + 0x05)
#define OWC_VIRTGPU_NR_TRANSFER_FROM_HOST (OWC_DRM_COMMAND_BASE + 0x06)
#define OWC_VIRTGPU_NR_TRANSFER_TO_HOST   (OWC_DRM_COMMAND_BASE + 0x07)
#define OWC_VIRTGPU_NR_WAIT               (OWC_DRM_COMMAND_BASE + 0x08)
#define OWC_VIRTGPU_NR_GET_CAPS           (OWC_DRM_COMMAND_BASE + 0x09)
#define OWC_VIRTGPU_NR_RESOURCE_CREATE_BLOB (OWC_DRM_COMMAND_BASE + 0x0a)
#define OWC_VIRTGPU_NR_CONTEXT_INIT       (OWC_DRM_COMMAND_BASE + 0x0b)

// DRM_IOCTL_VERSION reply strings (drmGetVersion / Mesa loader driver match).
#define OWC_DRM_DRIVER_NAME "virtio_gpu"
#define OWC_DRM_DRIVER_DATE "0"
#define OWC_DRM_DRIVER_DESC "virtio GPU"
#define OWC_DRM_VERSION_MAJOR 0
#define OWC_DRM_VERSION_MINOR 0  // 0 => no sync_file fences; Mesa uses WAIT-based fencing
#define OWC_DRM_VERSION_PATCH 1

// render node char device (fstat rdev): major 226, minor 128.
#define OWC_DRM_RENDER_MAJOR 226
#define OWC_DRM_RENDER_MINOR 128

// Keys stored in struct Fd::fildes; a dedicated range like OWC_PTY_KEY_BASE,
// looked up only in the drm registry and gated by fd->cb == &kFdCbOwcDrm.
#define OWC_DRM_KEY_BASE 0x50000000

// aux buffer size for the VIRTGPU_MAP reply: [u64 size][path bytes][NUL].
#define OWC_DRM_MAP_AUX_SIZE 256

struct OwcDrmBo {
  u32 handle;       // GEM handle
  u64 map_offset;   // synthetic mmap offset from VIRTGPU_MAP (0 = none yet)
  i64 size;         // backing file size (from MAP aux)
  int backing_fd;   // VFS fd of the backing file (O_RDWR), or -1
  i64 virt;         // guest VA of the active mapping (0 = unmapped)
  i64 map_size;     // length of the active mapping
  struct OwcDrmBo *next;
};

struct OwcDrmFd {
  int key;      // stored in struct Fd::fildes
  int refs;     // live installs (1; dup/fork share via ofd, close fires once)
  i32 dev;      // host device handle from owc.drm_open()
  struct OwcDrmBo *bos;
  struct OwcDrmFd *next;
};

extern const struct FdCb kFdCbOwcDrm;

static inline bool OwcDrmIsCb(const struct FdCb *cb) {
  return cb == &kFdCbOwcDrm;
}

// exactly "/dev/dri/renderD128" (card0 is intentionally NOT claimed).
bool OwcDrmIsRenderPath(const char *path);

// Opens the host device (owc.drm_open) and creates a registry entry.
// Returns NULL and sets errno (Linux-shaped) on failure.
struct OwcDrmFd *OwcDrmOpenDevice(void);
struct OwcDrmFd *OwcDrmFindKey(int key);

// ioctl entry point (called from ioctl.c SysIoctl for drm fds).
int OwcDrmIoctl(struct Machine *m, struct Fd *fd, u64 request, i64 addr);

// mmap support (SysMmapImpl). Given a guest drm fd and the mmap `offset`
// returned by VIRTGPU_MAP, returns the backing VFS fd (>= 0) or -1 when the
// fd is not a drm fd / the offset is unknown.
int OwcDrmMmapBacking(struct Machine *m, int fildes, i64 offset);
// Records the active guest mapping for the bo at `offset` (for readback).
void OwcDrmRecordMapping(struct Machine *m, int fildes, i64 offset, i64 virt,
                         i64 size);

#endif /* OWC_WASM */
#endif /* BLINK_OWCDRM_H_ */
