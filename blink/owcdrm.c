/*-*- mode:c;indent-tabs-mode:nil;c-basic-offset:2;tab-width:8;coding:utf-8 -*-│
│ vi: set et ft=c ts=2 sts=2 sw=2 fenc=utf-8                               :vi │
╞══════════════════════════════════════════════════════════════════════════════╡
│ Virtual /dev/dri/renderD128 (virtio-gpu DRM) for the OWC blink-on-wasm build.│
│                                                                              │
│ See blink/owcdrm.h for the architecture overview. This file owns the device  │
│ registry, the buffer-object table, and the generic ioctl marshalling that    │
│ forwards virtio-gpu ioctls to the TS host over owc.drm_ioctl(). The syscall   │
│ glue (open interception, fd install, fstat, mmap redirection) lives in       │
│ open.c / ioctl.c / syscall.c, mirroring the owcpty.* split.                   │
╚─────────────────────────────────────────────────────────────────────────────*/
#include "blink/owcdrm.h"

#ifdef OWC_WASM
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>

#include "blink/assert.h"
#include "blink/endian.h"
#include "blink/errno.h"
#include "blink/fds.h"
#include "blink/hostfs.h"
#include "blink/machine.h"
#include "blink/macros.h"
#include "blink/owc.h"
#include "blink/owcshm.h"
#include "blink/thread.h"
#include "blink/syscall.h"
#include "blink/vfs.h"

#define OWC_DRM_REFRESH_CHUNK 65536

static struct OwcDrmFd *g_owc_drms;
static int g_owc_drm_next_key = OWC_DRM_KEY_BASE;

////////////////////////////////////////////////////////////////////////////////
// registry

bool OwcDrmIsRenderPath(const char *path) {
  return path && !strcmp(path, "/dev/dri/renderD128");
}

struct OwcDrmFd *OwcDrmFindKey(int key) {
  struct OwcDrmFd *drm;
  for (drm = g_owc_drms; drm; drm = drm->next) {
    if (drm->key == key) return drm;
  }
  return 0;
}

struct OwcDrmFd *OwcDrmOpenDevice(void) {
  i32 dev;
  struct OwcDrmFd *drm;
  if ((dev = OwcImportDrmOpen()) < 0) {
    errno = -dev;
    return 0;
  }
  if (!(drm = (struct OwcDrmFd *)calloc(1, sizeof(*drm)))) {
    OwcImportDrmClose(dev);
    errno = ENOMEM;
    return 0;
  }
  drm->dev = dev;
  drm->refs = 1;
  drm->key = g_owc_drm_next_key++;
  if (g_owc_drm_next_key < OWC_DRM_KEY_BASE) g_owc_drm_next_key = OWC_DRM_KEY_BASE;
  drm->next = g_owc_drms;
  g_owc_drms = drm;
  return drm;
}

static void OwcDrmFreeBos(struct OwcDrmFd *drm) {
  struct OwcDrmBo *bo, *next;
  for (bo = drm->bos; bo; bo = next) {
    next = bo->next;
    if (bo->backing_fd >= 0) VfsClose(bo->backing_fd);
    free(bo);
  }
  drm->bos = 0;
}

// FdCb.close: fires exactly once per device (CloseFd only invokes cb->close
// on the last open-file-description reference; see fds.c).
static int OwcDrmCloseCb(int key) {
  struct OwcDrmFd **p, *drm;
  for (p = &g_owc_drms; (drm = *p); p = &drm->next) {
    if (drm->key != key) continue;
    if (--drm->refs > 0) return 0;
    *p = drm->next;
    OwcDrmFreeBos(drm);
    OwcImportDrmClose(drm->dev);
    free(drm);
    return 0;
  }
  return ebadf();
}

static struct OwcDrmBo *OwcDrmFindBoByOffset(struct OwcDrmFd *drm, u64 offset) {
  struct OwcDrmBo *bo;
  if (!offset) return 0;
  for (bo = drm->bos; bo; bo = bo->next) {
    if (bo->map_offset == offset) return bo;
  }
  return 0;
}

static struct OwcDrmBo *OwcDrmFindBoByHandle(struct OwcDrmFd *drm, u32 handle) {
  struct OwcDrmBo *bo;
  for (bo = drm->bos; bo; bo = bo->next) {
    if (bo->handle == handle) return bo;
  }
  return 0;
}

////////////////////////////////////////////////////////////////////////////////
// FdCb stubs (drm fds are never read/written or poll-readable, and are not
// terminals; the tc* stubs exist only to satisfy SysIoctl's unconditional
// callback fetch — real drm ioctls dispatch through OwcDrmIoctl first).

static ssize_t OwcDrmReadvCb(int fildes, const struct iovec *iov, int iovcnt) {
  (void)fildes, (void)iov, (void)iovcnt;
  return einval();
}
static ssize_t OwcDrmWritevCb(int fildes, const struct iovec *iov, int iovcnt) {
  (void)fildes, (void)iov, (void)iovcnt;
  return einval();
}
static int OwcDrmPollCb(struct pollfd *fds, nfds_t nfds, int timeout) {
  (void)fds, (void)nfds, (void)timeout;
  return 0;  // never signals readable/writable in v1
}
static int OwcDrmTcgetattrCb(int fildes, struct termios *t) {
  (void)fildes, (void)t;
  return einval();
}
static int OwcDrmTcsetattrCb(int fildes, int act, const struct termios *t) {
  (void)fildes, (void)act, (void)t;
  return einval();
}
static int OwcDrmTcgetwinsizeCb(int fildes, struct winsize *w) {
  (void)fildes, (void)w;
  return einval();
}
static int OwcDrmTcsetwinsizeCb(int fildes, const struct winsize *w) {
  (void)fildes, (void)w;
  return einval();
}

const struct FdCb kFdCbOwcDrm = {
    .close = OwcDrmCloseCb,
    .readv = OwcDrmReadvCb,
    .writev = OwcDrmWritevCb,
    .poll = OwcDrmPollCb,
    .tcgetattr = OwcDrmTcgetattrCb,
    .tcsetattr = OwcDrmTcsetattrCb,
    .tcgetwinsize = OwcDrmTcgetwinsizeCb,
    .tcsetwinsize = OwcDrmTcsetwinsizeCb,
};

////////////////////////////////////////////////////////////////////////////////
// mmap support (SysMmapImpl)

static struct OwcDrmFd *OwcDrmFromFildes(struct Machine *m, int fildes) {
  int key = -1;
  struct Fd *fd;
  LOCK(&m->system->fds.lock);
  if ((fd = GetFd(&m->system->fds, fildes)) && OwcDrmIsCb(fd->cb)) {
    key = fd->fildes;
  }
  UNLOCK(&m->system->fds.lock);
  return key < 0 ? 0 : OwcDrmFindKey(key);
}

int OwcDrmMmapBacking(struct Machine *m, int fildes, i64 offset) {
  struct OwcDrmFd *drm;
  struct OwcDrmBo *bo;
  if (!(drm = OwcDrmFromFildes(m, fildes))) return -1;
  if (!(bo = OwcDrmFindBoByOffset(drm, (u64)offset))) return -1;
  return bo->backing_fd;
}

void OwcDrmRecordMapping(struct Machine *m, int fildes, i64 offset, i64 virt,
                         i64 size) {
  struct OwcDrmFd *drm;
  struct OwcDrmBo *bo;
  if (!(drm = OwcDrmFromFildes(m, fildes))) return;
  if (!(bo = OwcDrmFindBoByOffset(drm, (u64)offset))) return;
  bo->virt = virt;
  bo->map_size = size;
}

// host -> guest coherence: pread the backing file back into the bo's active
// guest mapping after TRANSFER_FROM_HOST. v1 refreshes the whole mapping.
static void OwcDrmRefreshBo(struct Machine *m, struct OwcDrmFd *drm, u32 handle) {
  struct OwcDrmBo *bo;
  char *buf;
  i64 off, n, tot;
  ssize_t got;
  if (!(bo = OwcDrmFindBoByHandle(drm, handle))) return;
  if (!bo->virt || bo->backing_fd < 0) return;
  tot = bo->map_size > 0 ? bo->map_size : bo->size;
  if (tot <= 0) return;
  if (!(buf = (char *)malloc(MIN(tot, (i64)OWC_DRM_REFRESH_CHUNK)))) return;
  for (off = 0; off < tot; off += n) {
    n = MIN(tot - off, (i64)OWC_DRM_REFRESH_CHUNK);
    got = VfsPread(bo->backing_fd, buf, (size_t)n, (off_t)off);
    if (got <= 0) break;
    if (CopyToUserWrite(m, bo->virt + off, buf, (u64)got) == -1) break;
    if (got < n) break;
  }
  free(buf);
}

////////////////////////////////////////////////////////////////////////////////
// ioctl special cases

// DRM_IOCTL_VERSION: fully served in C (three guest string pointers). The
// two-call protocol: the first call (null ptrs) returns the required lengths;
// the second (with buffers) copies the strings.
static int OwcDrmVerStr(struct Machine *m, u64 ptr, u64 caplen, const char *s,
                        u8 *lenfield) {
  size_t L = strlen(s);
  Write64(lenfield, (u64)L);
  if (ptr && caplen) {
    size_t n = caplen < L ? (size_t)caplen : L;
    if (n && CopyToUserWrite(m, (i64)ptr, (void *)s, (u64)n) == -1) return -1;
  }
  return 0;
}

static int OwcDrmVersion(struct Machine *m, i64 addr, u32 size) {
  u8 buf[64];
  u64 nptr, dptr, sptr, nlen, dlen, slen;
  if (size < 64) return einval();
  if (size > sizeof(buf)) size = sizeof(buf);
  memset(buf, 0, sizeof(buf));
  if (CopyFromUserRead(m, buf, addr, size) == -1) return -1;
  nlen = Read64(buf + 16); nptr = Read64(buf + 24);
  dlen = Read64(buf + 32); dptr = Read64(buf + 40);
  slen = Read64(buf + 48); sptr = Read64(buf + 56);
  Write32(buf + 0, OWC_DRM_VERSION_MAJOR);
  Write32(buf + 4, OWC_DRM_VERSION_MINOR);
  Write32(buf + 8, OWC_DRM_VERSION_PATCH);
  if (OwcDrmVerStr(m, nptr, nlen, OWC_DRM_DRIVER_NAME, buf + 16) == -1) return -1;
  if (OwcDrmVerStr(m, dptr, dlen, OWC_DRM_DRIVER_DATE, buf + 32) == -1) return -1;
  if (OwcDrmVerStr(m, sptr, slen, OWC_DRM_DRIVER_DESC, buf + 48) == -1) return -1;
  return CopyToUserWrite(m, addr, buf, size);
}

// DRM_IOCTL_VIRTGPU_GET_CAPS: struct { u32 cap_set_id; u32 cap_set_ver;
// u64 addr; u32 size; u32 pad; }. `addr` is a guest VA where the caps blob is
// written; forward the struct and hand the host a `size`-byte aux to fill.
static int OwcDrmGetCaps(struct Machine *m, struct OwcDrmFd *drm, u64 request,
                         i64 addr, u32 size) {
  u8 arg[24];
  u8 *aux = 0;
  u64 capsva;
  u32 capssize;
  int rc;
  if (size < 24) return einval();
  if (size > sizeof(arg)) size = sizeof(arg);
  if (CopyFromUserRead(m, arg, addr, size) == -1) return -1;
  capsva = Read64(arg + 8);
  capssize = Read32(arg + 16);
  if (capssize) {
    if (!(aux = (u8 *)calloc(1, capssize))) return enomem();
  }
  rc = OwcReturn(OwcImportDrmIoctl(drm->dev, (int64_t)request, arg, (int32_t)size,
                                   aux, (int32_t)capssize));
  if (rc != -1 && capssize && capsva) {
    if (CopyToUserWrite(m, (i64)capsva, aux, capssize) == -1) rc = -1;
  }
  if (rc != -1) {
    if (CopyToUserWrite(m, addr, arg, size) == -1) rc = -1;
  }
  free(aux);
  return rc;
}

// drm_virtgpu_getparam.value is a guest pointer, not an inline result. The TS
// host intentionally returns the u64 value in the scratch struct's second
// word; copy that word through the saved guest pointer before restoring the
// original ABI struct. Real Mesa relies on this for capset/context discovery.
static int OwcDrmGetparam(struct Machine *m, struct OwcDrmFd *drm, u64 request,
                          i64 addr, u32 size) {
  u8 arg[16];
  u64 valueva;
  int rc;
  if (size < sizeof(arg)) return einval();
  if (CopyFromUserRead(m, arg, addr, sizeof(arg)) == -1) return -1;
  valueva = Read64(arg + 8);
  rc = OwcReturn(OwcImportDrmIoctl(drm->dev, (int64_t)request, arg,
                                   sizeof(arg), 0, 0));
  if (rc == -1) return -1;
  if (!valueva) return efault();
  return CopyToUserWrite(m, (i64)valueva, arg + 8, 8);
}

// DRM_IOCTL_VIRTGPU_EXECBUFFER: linearize the command buffer and the
// bo-handle array into ONE aux buffer [cmd bytes][bo u32s], and rewrite the
// struct's command/bo_handles fields to aux-relative offsets so the host
// never touches guest VAs.
static int OwcDrmExecbuffer(struct Machine *m, struct OwcDrmFd *drm, u64 request,
                            i64 addr, u32 size) {
  u8 *arg, *aux = 0;
  u32 cmdsize, numbo;
  u64 cmdva, bova;
  i64 auxlen;
  int rc;
  if (size < 28) return einval();
  if (!(arg = (u8 *)malloc(size))) return enomem();
  if (CopyFromUserRead(m, arg, addr, size) == -1) { free(arg); return -1; }
  cmdsize = Read32(arg + 4);
  cmdva = Read64(arg + 8);
  bova = Read64(arg + 16);
  numbo = Read32(arg + 24);
  auxlen = (i64)cmdsize + (i64)numbo * 4;
  if (auxlen > 0) {
    if (!(aux = (u8 *)malloc((size_t)auxlen))) { free(arg); return enomem(); }
    if (cmdsize && CopyFromUserRead(m, aux, (i64)cmdva, cmdsize) == -1) {
      free(aux); free(arg); return -1;
    }
    if (numbo && CopyFromUserRead(m, aux + cmdsize, (i64)bova, numbo * 4) == -1) {
      free(aux); free(arg); return -1;
    }
  }
  Write64(arg + 8, 0);            // command -> aux offset 0
  Write64(arg + 16, cmdsize);     // bo_handles -> aux offset cmdsize
  rc = OwcReturn(OwcImportDrmIoctl(drm->dev, (int64_t)request, arg, (int32_t)size,
                                   aux, (int32_t)auxlen));
  if (rc != -1 && (OWC_IOC_DIR(request) & OWC_IOC_READ)) {
    Write64(arg + 8, cmdva);      // restore guest VAs for the round-trip
    Write64(arg + 16, bova);
    if (CopyToUserWrite(m, addr, arg, size) == -1) rc = -1;
  }
  free(aux);
  free(arg);
  return rc;
}

// DRM_IOCTL_PRIME_HANDLE_TO_FD is unusual among the forwarded ioctls: the
// host writes a HOST fd-table number into drm_prime_handle.fd, while Linux
// callers expect a descriptor installed in this process's guest fd table.
// Wrap it as an anonymous hostfs/VFS descriptor so the existing dup/close and
// SCM_RIGHTS machinery can translate it back to the typed host capability.
static int OwcDrmPrimeHandleToFd(struct Machine *m, struct OwcDrmFd *drm,
                                 u64 request, i64 addr, u32 size) {
  struct VfsInfo *info = 0;
  struct Fd *fd = 0;
  u8 arg[12];
  int hostfd, vfsfd = -1, guestfd = -1, oflags;
  int rc;
  if (size < sizeof(arg)) return einval();
  if (CopyFromUserRead(m, arg, addr, sizeof(arg)) == -1) return -1;
  rc = OwcReturn(OwcImportDrmIoctl(drm->dev, (int64_t)request, arg,
                                   sizeof(arg), 0, 0));
  if (rc == -1) return -1;
  hostfd = (i32)Read32(arg + 8);
  if (hostfd < 0) return ebadf();
  if (HostfsWrapFd(hostfd, false, &info) == -1) {
    OwcClose(hostfd);
    return -1;
  }
  if ((vfsfd = VfsAddFd(info)) == -1) {
    unassert(!VfsFreeInfo(info));
    return -1;
  }
  oflags = O_RDWR |
           ((Read32(arg + 4) & OWC_DRM_CLOEXEC) ? O_CLOEXEC : 0);
  LOCK(&m->system->fds.lock);
  if ((fd = OwcAddVfsGuestFdLocked(m->system, vfsfd, oflags))) {
    guestfd = FdGuestFd(fd);
  }
  UNLOCK(&m->system->fds.lock);
  if (!fd) {
    VfsClose(vfsfd);
    return enomem();
  }
  Write32(arg + 8, (u32)guestfd);
  if (CopyToUserWrite(m, addr, arg, sizeof(arg)) == -1) {
    // The descriptor is installed exactly like Linux would install it before
    // copy_to_user; leave cleanup to the process fd table on this rare EFAULT.
    return -1;
  }
  return 0;
}

// Translate the guest/VFS fd in drm_prime_handle back to the host fd-table
// capability that PRIME_HANDLE_TO_FD originally exported, then let the TS
// device resolve it to the underlying GPU resource handle.
static int OwcDrmPrimeFdToHandle(struct Machine *m, struct OwcDrmFd *drm,
                                 u64 request, i64 addr, u32 size) {
  struct VfsInfo *info = 0;
  u8 arg[12];
  int guestfd, vfsfd, hostfd, rc;
  if (size < sizeof(arg)) return einval();
  if (CopyFromUserRead(m, arg, addr, sizeof(arg)) == -1) return -1;
  guestfd = (i32)Read32(arg + 8);
  vfsfd = OwcSysFdToVfs(m, guestfd);
  if (VfsGetFd(vfsfd, &info) == -1) return -1;
  if (!info->device || info->device->ops != &g_hostfs.ops || !info->data) {
    unassert(!VfsFreeInfo(info));
    return eopnotsupp();
  }
  hostfd = ((struct HostfsInfo *)info->data)->filefd;
  unassert(!VfsFreeInfo(info));
  if (hostfd < 0) return ebadf();
  Write32(arg + 8, (u32)hostfd);
  rc = OwcReturn(OwcImportDrmIoctl(drm->dev, (int64_t)request, arg,
                                   sizeof(arg), 0, 0));
  if (rc == -1) return -1;
  Write32(arg + 8, (u32)guestfd);
  return CopyToUserWrite(m, addr, arg, sizeof(arg));
}

// DRM_IOCTL_VIRTGPU_MAP reply handler: the host wrote the mmap offset into the
// struct (drm_virtgpu_map.offset) and the backing file into aux as
// [u64 size][path bytes][NUL]. Open the backing file and record/refresh the bo.
static void OwcDrmHandleMapReply(struct OwcDrmFd *drm, const u8 *arg,
                                 const u8 *aux) {
  struct OwcDrmBo *bo;
  u64 map_offset, bo_size;
  u32 handle;
  const char *path;
  int fd;
  map_offset = Read64(arg + 0);
  handle = Read32(arg + 8);
  bo_size = Read64(aux + 0);
  path = (const char *)(aux + 8);
  if (!map_offset || !path[0]) return;
  if ((fd = VfsOpen(AT_FDCWD, path, O_RDWR, 0)) < 0) return;
  if ((bo = OwcDrmFindBoByHandle(drm, handle))) {
    if (bo->backing_fd >= 0) VfsClose(bo->backing_fd);
  } else if ((bo = (struct OwcDrmBo *)calloc(1, sizeof(*bo)))) {
    bo->handle = handle;
    bo->backing_fd = -1;
    bo->next = drm->bos;
    drm->bos = bo;
  } else {
    VfsClose(fd);
    return;
  }
  bo->map_offset = map_offset;
  bo->size = (i64)bo_size;
  bo->backing_fd = fd;
}

// Generic path: schlep `size` bytes in, forward, copy back for READ dirs.
// VIRTGPU_MAP additionally receives an aux reply; TRANSFER_FROM_HOST refreshes
// the bo mapping afterward.
static int OwcDrmGeneric(struct Machine *m, struct OwcDrmFd *drm, u64 request,
                         i64 addr, u32 size, u32 nr) {
  u8 *arg = 0;
  u8 aux[OWC_DRM_MAP_AUX_SIZE];
  int rc;
  bool is_map = (OWC_IOC_TYPE(request) == OWC_DRM_IOCTL_TYPE &&
                 nr == OWC_VIRTGPU_NR_MAP);
  bool is_from_host = (OWC_IOC_TYPE(request) == OWC_DRM_IOCTL_TYPE &&
                       nr == OWC_VIRTGPU_NR_TRANSFER_FROM_HOST);
  if (size) {
    if (!(arg = (u8 *)malloc(size))) return enomem();
    if (CopyFromUserRead(m, arg, addr, size) == -1) { free(arg); return -1; }
  }
  if (is_map) memset(aux, 0, sizeof(aux));
  rc = OwcReturn(OwcImportDrmIoctl(drm->dev, (int64_t)request, arg, (int32_t)size,
                                   is_map ? aux : 0,
                                   is_map ? (int32_t)sizeof(aux) : 0));
  if (rc == -1) { free(arg); return -1; }
  if (size && (OWC_IOC_DIR(request) & OWC_IOC_READ)) {
    if (CopyToUserWrite(m, addr, arg, size) == -1) { free(arg); return -1; }
  }
  if (is_map && arg) OwcDrmHandleMapReply(drm, arg, aux);
  if (is_from_host && arg) OwcDrmRefreshBo(m, drm, Read32(arg + 0));
  free(arg);
  return rc;
}

int OwcDrmIoctl(struct Machine *m, struct Fd *fd, u64 request, i64 addr) {
  struct OwcDrmFd *drm;
  u32 nr, size;
  if (!(drm = OwcDrmFindKey(fd->fildes))) return ebadf();
  nr = OWC_IOC_NR(request);
  size = OWC_IOC_SIZE(request);
  if (OWC_IOC_TYPE(request) == OWC_DRM_IOCTL_TYPE) {
    if (nr == OWC_DRM_NR_VERSION) return OwcDrmVersion(m, addr, size);
    // Flush guest MAP_SHARED writes to backing files before the host reads.
    if (nr == OWC_VIRTGPU_NR_TRANSFER_TO_HOST ||
        nr == OWC_VIRTGPU_NR_EXECBUFFER) {
      OwcFlushSharedMappings(m);
    }
    if (nr == OWC_VIRTGPU_NR_GET_CAPS) return OwcDrmGetCaps(m, drm, request, addr, size);
    if (nr == OWC_VIRTGPU_NR_GETPARAM)
      return OwcDrmGetparam(m, drm, request, addr, size);
    if (nr == OWC_VIRTGPU_NR_EXECBUFFER) return OwcDrmExecbuffer(m, drm, request, addr, size);
    if (nr == OWC_DRM_NR_PRIME_HANDLE_TO_FD)
      return OwcDrmPrimeHandleToFd(m, drm, request, addr, size);
    if (nr == OWC_DRM_NR_PRIME_FD_TO_HANDLE)
      return OwcDrmPrimeFdToHandle(m, drm, request, addr, size);
  }
  return OwcDrmGeneric(m, drm, request, addr, size, nr);
}

#endif /* OWC_WASM */
