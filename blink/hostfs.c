/*-*- mode:c;indent-tabs-mode:nil;c-basic-offset:2;tab-width:8;coding:utf-8 -*-│
│ vi: set et ft=c ts=2 sts=2 sw=2 fenc=utf-8                               :vi │
╞══════════════════════════════════════════════════════════════════════════════╡
│ Copyright 2023 Trung Nguyen                                                  │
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
#include "blink/hostfs.h"

#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/types.h>

#include "blink/assert.h"
#include "blink/endian.h"
#include "blink/errno.h"
#include "blink/log.h"
#include "blink/macros.h"
#include "blink/owc.h"
#include "blink/owcshm.h"
#include "blink/syscall.h"
#include "blink/vfs.h"

#ifndef DISABLE_VFS

#ifdef OWC_WASM
static void OwcDnsFreeResponses(struct HostfsInfo *);

static int OwcHostfsUnsupported(void) {
  errno = ENOSYS;
  return -1;
}

static int OwcHostfsFstatat(int dirfd, const char *path, struct stat *st,
                            int flags) {
  (void)dirfd;
  return OwcStatPath(path, st, !(flags & AT_SYMLINK_NOFOLLOW));
}

static int OwcHostfsReadlinkat(int dirfd, const char *path, char *buf,
                               size_t buflen) {
  (void)dirfd;
  return OwcReadlink(path, buf, buflen);
}

static int OwcHostfsUnlinkat(int dirfd, const char *path, int flags) {
  (void)dirfd;
  return (flags & AT_REMOVEDIR) ? OwcRmdir(path) : OwcUnlink(path);
}

static int OwcHostfsRenameat(int olddirfd, const char *oldpath, int newdirfd,
                             const char *newpath) {
  (void)olddirfd;
  (void)newdirfd;
  return OwcRename(oldpath, newpath);
}

static int OwcHostfsLinkat(int olddirfd, const char *oldpath, int newdirfd,
                           const char *newpath, int flags) {
  (void)olddirfd;
  (void)newdirfd;
  (void)flags;
  return OwcLink(oldpath, newpath);
}

#define stat(path, st)                  OwcStatPath(path, st, true)
#define fstat(fd, st)                   OwcFstat(fd, st)
#define fstatat(fd, path, st, flags)    OwcHostfsFstatat(fd, path, st, flags)
#define openat(fd, path, flags, mode)   OwcOpen(path, flags, mode)
#define faccessat(fd, path, mode, flags) OwcAccess(path, mode)
#define mkdirat(fd, path, mode)         OwcMkdir(path, mode)
#define mkfifoat(fd, path, mode)        OwcHostfsUnsupported()
#define fchmodat(fd, path, mode, flags) OwcChmod(path, mode)
// Ownership is a no-op success, not ENOSYS: the OWC VFS is single-user
// and the guest runs as root, for whom Linux chown always succeeds.
// sqlite's WAL path depends on this — running as root it fchown()s the
// freshly created -shm file and maps failure to SQLITE_IOERR_SHMOPEN
// (codex's state DB migration died on exactly that).
#define fchownat(fd, path, uid, gid, flags) 0
#define fchown(fd, uid, gid)            0
#define ftruncate(fd, len)              OwcFtruncate(fd, len)
#define close(fd)                       OwcClose(fd)
#define linkat(ofd, oldp, nfd, newp, fl) OwcHostfsLinkat(ofd, oldp, nfd, newp, fl)
#define unlinkat(fd, path, flags)       OwcHostfsUnlinkat(fd, path, flags)
#define read(fd, buf, len)              OwcRead(fd, buf, len)
#define write(fd, buf, len)             OwcWrite(fd, buf, len)
#define pread(fd, buf, len, off)        OwcPread(fd, buf, len, off)
#define pwrite(fd, buf, len, off)       OwcPwrite(fd, buf, len, off)
#define lseek(fd, off, whence)          OwcSeek(fd, off, whence)
#define fsync(fd)                       OwcFsync(fd)
#define fdatasync(fd)                   OwcFsync(fd)
#define flock(fd, op)                   (0)
#define ioctl(fd, req, arg)             HostfsOwcIoctl(fd, req, arg)
#define dup(fd)                         OwcDup(fd)
#define poll(fds, nfds, timeout)        OwcPoll(fds, nfds, timeout)
#define readlinkat(fd, path, buf, len)  OwcHostfsReadlinkat(fd, path, buf, len)
#define renameat(ofd, oldp, nfd, newp)  OwcHostfsRenameat(ofd, oldp, nfd, newp)
#define symlinkat(target, fd, path)      OwcSymlink(target, path)
#define utimensat(fd, path, times, flags) OwcUtimens(path, times, flags)
#define futimens(fd, times)             OwcHostfsUnsupported()
#define pipe(fds)                       OwcPipe(fds)
#define socket(domain, type, protocol)  OwcHostfsUnsupported()
#define socketpair(domain, type, protocol, fds) OwcHostfsUnsupported()
#define bind(fd, addr, len)             OwcHostfsUnsupported()
#define connect(fd, addr, len)          OwcHostfsUnsupported()
#define accept(fd, addr, len)           OwcHostfsUnsupported()
#define listen(fd, backlog)             OwcHostfsUnsupported()
#define shutdown(fd, how)               OwcHostfsUnsupported()
#define recvmsg(fd, msg, flags)         OwcSocketRecvmsg(fd, msg, flags)
#define sendmsg(fd, msg, flags)         OwcSocketSendmsg(fd, msg, flags)
#define getsockopt(fd, level, name, val, len) OwcHostfsUnsupported()
#define setsockopt(fd, level, name, val, len) OwcHostfsUnsupported()
#define getsockname(fd, addr, len)      OwcHostfsUnsupported()
#define getpeername(fd, addr, len)      OwcHostfsUnsupported()
#define tcgetattr(fd, termios)          OwcHostfsUnsupported()
#define tcsetattr(fd, action, termios)  OwcHostfsUnsupported()
#define tcflush(fd, qs)                 OwcHostfsUnsupported()
#define tcdrain(fd)                     OwcHostfsUnsupported()
#define tcsendbreak(fd, duration)       OwcHostfsUnsupported()
#define tcflow(fd, action)              OwcHostfsUnsupported()
#define tcgetsid(fd)                    OwcHostfsUnsupported()
#define tcgetpgrp(fd)                   OwcHostfsUnsupported()
#define tcsetpgrp(fd, pgrp)             OwcHostfsUnsupported()
#define execve(path, argv, envp)        OwcHostfsUnsupported()

static int HostfsOwcIoctl(int fd, unsigned long request, const void *arg) {
  if (request == TIOCGWINSZ) {
    return OwcTtyWinsize(fd, (struct winsize *)arg);
  }
  errno = ENOTTY;
  return -1;
}
#endif

struct HostfsDevice {
  const char *source;
  size_t sourcelen;
};

extern struct VfsDevice g_anondevice;

static u64 HostfsHash(u64 parent, const char *data, size_t size) {
  u64 hash;
  if (data == NULL) {
    efault();
    return 0;
  }
  hash = parent;
  while (size--) {
    hash = *data++ + (hash << 6) + (hash << 16) - hash;
  }
  return hash;
}

int HostfsInit(const char *source, u64 flags, const void *data,
               struct VfsDevice **device, struct VfsMount **mount) {
  struct HostfsDevice *hostdevice;
  struct HostfsInfo *hostfsrootinfo;
  struct stat st;
  if (source == NULL) {
    return efault();
  }
  if (stat(source, &st) == -1) {
    return -1;
  }
  if (!S_ISDIR(st.st_mode)) {
    return enotdir();
  }
  hostdevice = NULL;
  hostfsrootinfo = NULL;
  *device = NULL;
  *mount = NULL;
  hostdevice = (struct HostfsDevice *)malloc(sizeof(struct HostfsDevice));
  if (hostdevice == NULL) {
    return enomem();
  }
#ifdef OWC_WASM
  // Keep the devfs prefix so ordinary directory traversal can discover
  // /dev/dri. Other provider mounts remain rooted at their device namespace;
  // prefixing /proc or /sys duplicates those paths in OWC's VFS adapter.
  hostdevice->source = strdup(!strcmp(source, "/dev") ? source : "");
#else
  hostdevice->source = realpath(source, NULL);
#endif
  if (hostdevice->source == NULL) {
    goto cleananddie;
  }
  hostdevice->sourcelen = strlen(hostdevice->source);
  if (hostdevice->source[hostdevice->sourcelen - 1] == '/') {
    hostdevice->sourcelen--;
  }
  if (VfsCreateDevice(device) == -1) {
    goto cleananddie;
  }
  (*device)->data = hostdevice;
  (*device)->ops = &g_hostfs.ops;
  *mount = (struct VfsMount *)malloc(sizeof(struct VfsMount));
  if (*mount == NULL) {
    goto cleananddie;
  }
  if (VfsCreateInfo(&(*mount)->root) == -1) {
    goto cleananddie;
  }
  unassert(!VfsAcquireDevice(*device, &(*mount)->root->device));
  if (HostfsCreateInfo(&hostfsrootinfo) == -1) {
    goto cleananddie;
  }
  (*mount)->root->data = hostfsrootinfo;
  hostfsrootinfo->mode = st.st_mode;
  (*mount)->root->mode = st.st_mode;
  (*mount)->root->ino =
      HostfsHash(st.st_dev, (const char *)&st.st_ino, sizeof(st.st_ino));
  // Weak reference.
  (*device)->root = (*mount)->root;
  VFS_LOGF("Mounted a hostfs device for \"%s\"", source);
  return 0;
cleananddie:
  if (*device) {
    unassert(!VfsFreeDevice(*device));
  } else {
    if (hostdevice) {
      free((void *)hostdevice->source);
      free(hostdevice);
    }
  }
  if (*mount) {
    if ((*mount)->root) {
      unassert(!VfsFreeInfo((*mount)->root));
    } else {
      free(hostfsrootinfo);
    }
    free(*mount);
  }
  return -1;
}

int HostfsReadmountentry(struct VfsDevice *device, char **spec, char **type,
                         char **mntops) {
  struct HostfsDevice *hostfsdevice = (struct HostfsDevice *)device->data;
  *spec = strdup(hostfsdevice->source);
  if (*spec == NULL) {
    return enomem();
  }
  *type = strdup("hostfs");
  if (*type == NULL) {
    free(*spec);
    return enomem();
  }
  *mntops = NULL;
  return 0;
}

int HostfsFreeInfo(void *info) {
  struct HostfsInfo *hostfsinfo = (struct HostfsInfo *)info;
  if (info == NULL) {
    return 0;
  }
  VFS_LOGF("HostfsFreeInfo(%p)", info);
#ifdef OWC_WASM
  free(hostfsinfo->dirjson);
  hostfsinfo->dirjson = NULL;
  free(hostfsinfo->dirent);
  hostfsinfo->dirent = NULL;
  OwcDnsFreeResponses(hostfsinfo);
#endif
  if (S_ISDIR(hostfsinfo->mode)) {
#ifdef OWC_WASM
    if (hostfsinfo->filefd != -1) {
      unassert(!close(hostfsinfo->filefd));
    }
#else
    if (hostfsinfo->dirstream) {
      unassert(!closedir(hostfsinfo->dirstream));
    } else if (hostfsinfo->filefd != -1) {
      unassert(!close(hostfsinfo->filefd));
    }
#endif
  } else if (S_ISSOCK(hostfsinfo->mode)) {
    if (hostfsinfo->filefd != -1) {
      unassert(!close(hostfsinfo->filefd));
    }
    free(hostfsinfo->socketaddr);
    free(hostfsinfo->socketpeeraddr);
  } else {
    if (hostfsinfo->filefd != -1) {
      unassert(!close(hostfsinfo->filefd));
    }
  }
  free(info);
  return 0;
}

int HostfsFreeDevice(void *device) {
  struct HostfsDevice *hostfsdevice = (struct HostfsDevice *)device;
  if (device == NULL) {
    return 0;
  }
  VFS_LOGF("HostfsFreeDevice(%p)", device);
  free((void *)hostfsdevice->source);
  free(hostfsdevice);
  return 0;
}

int HostfsCreateInfo(struct HostfsInfo **output) {
  *output = (struct HostfsInfo *)malloc(sizeof(struct HostfsInfo));
  if (!*output) {
    return 0;
  }
  (*output)->mode = 0;
  (*output)->socketfamily = 0;
  (*output)->filefd = -1;
  (*output)->dirstream = NULL;
  (*output)->socketaddr = NULL;
  (*output)->socketaddrlen = 0;
  (*output)->socketpeeraddr = NULL;
  (*output)->socketpeeraddrlen = 0;
#ifdef OWC_WASM
  (*output)->dirjson = NULL;
  (*output)->dirpos = 0;
  (*output)->sockettype = 0;
  (*output)->socketprotocol = 0;
  (*output)->owc_flags = 0;
  (*output)->socket_error = 0;
  (*output)->owc_dns = false;
  (*output)->dns_response_head = NULL;
  (*output)->dns_response_tail = NULL;
  (*output)->dirent =
      (struct dirent *)calloc(1, sizeof(struct dirent) + OWC_DIRENT_NAME_MAX + 1);
  if (!(*output)->dirent) {
    free(*output);
    *output = NULL;
    return enomem();
  }
#endif
  return 0;
}

#ifdef OWC_WASM
static int HostfsFstatOrPipe(int fd, struct stat *st) {
  if (fstat(fd, st) != -1) {
    return 0;
  }
  if (fcntl(fd, F_GETFL) == -1) {
    return -1;
  }
  memset(st, 0, sizeof(*st));
  st->st_mode = S_IFIFO | 0600;
  st->st_nlink = 1;
  st->st_blksize = 4096;
  st->st_ino = fd;
  return 0;
}

#define OWC_SOCKADDR_IN_LEN 16
// Linux sockaddr_un: u16 family + 108 path bytes. This is also the wire
// format the TS host's decodeSockAddrUnix()/encodeSockAddrUnix() speak.
#define OWC_SOCKADDR_UN_PATH_LEN 108
#define OWC_SOCKADDR_UN_LEN      (2 + OWC_SOCKADDR_UN_PATH_LEN)
#define OWC_DNS_ADDR_SIZE   17
#define OWC_DNS_MAX_ADDRS   16

#define OWC_LINUX_AF_UNIX     1
#define OWC_LINUX_AF_INET     2
#define OWC_LINUX_AF_INET6    10
#define OWC_LINUX_SOCK_STREAM 1
#define OWC_LINUX_SOCK_DGRAM  2
#define OWC_LINUX_IPPROTO_TCP 6
#define OWC_LINUX_IPPROTO_UDP 17

struct OwcDnsResponse {
  struct OwcDnsResponse *next;
  unsigned char *data;
  size_t len;
  size_t pos;
  struct sockaddr_storage peeraddr;
  socklen_t peeraddrlen;
};

static int OwcLinuxSocketFamily(int family) {
  if (family == AF_UNIX) return OWC_LINUX_AF_UNIX;
  if (family == AF_INET) return OWC_LINUX_AF_INET;
  if (family == AF_INET6) return OWC_LINUX_AF_INET6;
  return family;
}

static int OwcLinuxSocketType(int type) {
  if (type == SOCK_STREAM) return OWC_LINUX_SOCK_STREAM;
  if (type == SOCK_DGRAM) return OWC_LINUX_SOCK_DGRAM;
  return type;
}

static int OwcLinuxSocketProtocol(int protocol) {
  if (protocol == IPPROTO_TCP) return OWC_LINUX_IPPROTO_TCP;
  if (protocol == IPPROTO_UDP) return OWC_LINUX_IPPROTO_UDP;
  return protocol;
}

static void OwcDnsFreeResponses(struct HostfsInfo *hostinfo) {
  struct OwcDnsResponse *next, *r = hostinfo->dns_response_head;
  while (r) {
    next = r->next;
    free(r->data);
    free(r);
    r = next;
  }
  hostinfo->dns_response_head = NULL;
  hostinfo->dns_response_tail = NULL;
}

static int OwcDnsEnqueueResponse(struct HostfsInfo *hostinfo,
                                 unsigned char *data, size_t len,
                                 const struct sockaddr *peer,
                                 socklen_t peerlen) {
  struct OwcDnsResponse *r;
  if (!(r = (struct OwcDnsResponse *)calloc(1, sizeof(*r)))) {
    free(data);
    return enomem();
  }
  r->data = data;
  r->len = len;
  if (peer && peerlen) {
    memcpy(&r->peeraddr, peer, MIN(peerlen, sizeof(r->peeraddr)));
    r->peeraddrlen = MIN(peerlen, sizeof(r->peeraddr));
  }
  if (hostinfo->dns_response_tail) {
    hostinfo->dns_response_tail->next = r;
  } else {
    hostinfo->dns_response_head = r;
  }
  hostinfo->dns_response_tail = r;
  return 0;
}

static uint16_t OwcReadBe16(const unsigned char *p) {
  return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}

static void OwcWriteBe16(unsigned char *p, uint16_t x) {
  p[0] = (unsigned char)(x >> 8);
  p[1] = (unsigned char)x;
}

static void OwcWriteBe32(unsigned char *p, uint32_t x) {
  p[0] = (unsigned char)(x >> 24);
  p[1] = (unsigned char)(x >> 16);
  p[2] = (unsigned char)(x >> 8);
  p[3] = (unsigned char)x;
}

static uint16_t OwcNtohs(uint16_t x) {
  const unsigned char *p = (const unsigned char *)&x;
  return OwcReadBe16(p);
}

static uint32_t OwcNtohl(uint32_t x) {
  const unsigned char *p = (const unsigned char *)&x;
  return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
         ((uint32_t)p[2] << 8) | p[3];
}

static uint16_t OwcHtons(uint16_t x) {
  uint16_t y;
  unsigned char *p = (unsigned char *)&y;
  OwcWriteBe16(p, x);
  return y;
}

static uint32_t OwcHtonl(uint32_t x) {
  uint32_t y;
  unsigned char *p = (unsigned char *)&y;
  OwcWriteBe32(p, x);
  return y;
}

static bool OwcIsIpv4Mapped(const struct in6_addr *addr, uint32_t *ipv4) {
  const unsigned char *p = (const unsigned char *)addr;
  static const unsigned char prefix[12] = {0, 0, 0, 0, 0, 0, 0, 0,
                                           0, 0, 0xff, 0xff};
  if (memcmp(p, prefix, sizeof(prefix))) return false;
  *ipv4 = ((uint32_t)p[12] << 24) | ((uint32_t)p[13] << 16) |
          ((uint32_t)p[14] << 8) | p[15];
  return true;
}

static int OwcSockaddrToWire(const struct sockaddr *addr, socklen_t addrlen,
                             unsigned char out[OWC_SOCKADDR_IN_LEN]) {
  uint32_t ipv4;
  if (!addr || addrlen < sizeof(addr->sa_family)) return einval();
  memset(out, 0, OWC_SOCKADDR_IN_LEN);
  if (addr->sa_family == AF_INET) {
    const struct sockaddr_in *sin = (const struct sockaddr_in *)addr;
    if (addrlen < sizeof(*sin)) return einval();
    Write16(out + 0, OWC_LINUX_AF_INET);
    Write16(out + 2, OwcNtohs(sin->sin_port));
    Write32(out + 4, OwcNtohl(sin->sin_addr.s_addr));
    return OWC_SOCKADDR_IN_LEN;
  }
  if (addr->sa_family == AF_INET6) {
    const struct sockaddr_in6 *sin6 = (const struct sockaddr_in6 *)addr;
    if (addrlen < sizeof(*sin6)) return einval();
    if (!OwcIsIpv4Mapped(&sin6->sin6_addr, &ipv4)) {
      errno = EAFNOSUPPORT;
      return -1;
    }
    Write16(out + 0, OWC_LINUX_AF_INET);
    Write16(out + 2, OwcNtohs(sin6->sin6_port));
    Write32(out + 4, ipv4);
    return OWC_SOCKADDR_IN_LEN;
  }
  errno = EAFNOSUPPORT;
  return -1;
}

// Serializes a host sockaddr_un into the Linux-shaped wire format the TS
// host expects: u16 family (=1, little endian) + raw sun_path bytes (NUL
// terminated for pathname sockets, leading NUL for abstract ones). Writes
// the wire length (2 + path capacity actually present) to *outlen.
static int OwcSockaddrUnToWire(const struct sockaddr *addr, socklen_t addrlen,
                               unsigned char out[OWC_SOCKADDR_UN_LEN],
                               u32 *outlen) {
  const struct sockaddr_un *sun = (const struct sockaddr_un *)addr;
  size_t cap;
  if (!addr || addrlen < offsetof(struct sockaddr_un, sun_path)) {
    return einval();
  }
  cap = MIN((size_t)addrlen - offsetof(struct sockaddr_un, sun_path),
            (size_t)OWC_SOCKADDR_UN_PATH_LEN);
  memset(out, 0, OWC_SOCKADDR_UN_LEN);
  Write16(out + 0, OWC_LINUX_AF_UNIX);
  if (cap) memcpy(out + 2, sun->sun_path, cap);
  *outlen = 2 + cap;
  return 0;
}

static void OwcWireToSockaddr(const unsigned char *in, u32 inlen,
                              struct sockaddr_storage *out,
                              socklen_t *outlen) {
  struct sockaddr_in *sin = (struct sockaddr_in *)out;
  memset(out, 0, sizeof(*out));
  if (inlen >= 2 && Read16(in + 0) == OWC_LINUX_AF_UNIX) {
    struct sockaddr_un *sun = (struct sockaddr_un *)out;
    size_t cap = MIN((size_t)inlen - 2, sizeof(sun->sun_path) - 1);
    sun->sun_family = AF_UNIX;
    if (cap) memcpy(sun->sun_path, in + 2, cap);
    if (outlen) {
      *outlen = offsetof(struct sockaddr_un, sun_path) + cap + 1;
    }
    return;
  }
  sin->sin_family = AF_INET;
  sin->sin_port = inlen >= 4 ? OwcHtons(Read16(in + 2)) : 0;
  sin->sin_addr.s_addr = inlen >= 8 ? OwcHtonl(Read32(in + 4)) : 0;
  if (outlen) *outlen = sizeof(*sin);
}

static int OwcCopySockaddrOut(const struct sockaddr *src, socklen_t srclen,
                              struct sockaddr *dst, socklen_t *dstlen) {
  socklen_t n;
  if (!dst || !dstlen) return 0;
  n = MIN(*dstlen, srclen);
  memcpy(dst, src, n);
  *dstlen = srclen;
  return 0;
}

static int OwcHostfsSocketStat(struct HostfsInfo *hostinfo, struct stat *st) {
  memset(st, 0, sizeof(*st));
  st->st_mode = S_IFSOCK | 0600;
  st->st_nlink = 1;
  st->st_blksize = 4096;
  st->st_ino = hostinfo->filefd >= 0 ? hostinfo->filefd : 1;
  return 0;
}

static size_t OwcIovTotal(const struct iovec *iov, int iovcnt) {
  size_t total = 0;
  int i;
  for (i = 0; i < iovcnt; ++i) total += iov[i].iov_len;
  return total;
}

static size_t OwcCopyToIov(const unsigned char *src, size_t len,
                           const struct iovec *iov, int iovcnt) {
  size_t copied = 0;
  int i;
  for (i = 0; i < iovcnt && copied < len; ++i) {
    size_t n = MIN(iov[i].iov_len, len - copied);
    memcpy(iov[i].iov_base, src + copied, n);
    copied += n;
  }
  return copied;
}

static size_t OwcCopyFromIov(unsigned char *dst, size_t cap,
                             const struct iovec *iov, int iovcnt) {
  size_t copied = 0;
  int i;
  for (i = 0; i < iovcnt && copied < cap; ++i) {
    size_t n = MIN(iov[i].iov_len, cap - copied);
    memcpy(dst + copied, iov[i].iov_base, n);
    copied += n;
  }
  return copied;
}

static int OwcDnsParseQuestion(const unsigned char *q, size_t qlen,
                               char *name, size_t namecap, size_t *question_len,
                               uint16_t *qtype) {
  size_t i = 12;
  size_t n = 0;
  int depth = 0;
  if (qlen < 17 || !namecap) return einval();
  name[0] = 0;
  while (i < qlen) {
    unsigned char labellen = q[i++];
    if (!labellen) break;
    if ((labellen & 0xc0) || labellen > 63 || i + labellen > qlen) {
      return einval();
    }
    if (depth++) {
      if (n + 1 >= namecap) return enametoolong();
      name[n++] = '.';
    }
    if (n + labellen >= namecap) return enametoolong();
    memcpy(name + n, q + i, labellen);
    n += labellen;
    i += labellen;
  }
  if (i + 4 > qlen) return einval();
  name[n] = 0;
  *qtype = OwcReadBe16(q + i);
  *question_len = i + 4 - 12;
  return 0;
}

static int OwcDnsBuildResponse(struct HostfsInfo *hostinfo,
                               const unsigned char *query, size_t querylen,
                               const struct sockaddr *peer,
                               socklen_t peerlen) {
  uint16_t qtype;
  int rc, naddrs, answers = 0;
  size_t question_len, cap, off;
  char name[256];
  unsigned char addrs[OWC_DNS_ADDR_SIZE * OWC_DNS_MAX_ADDRS];
  unsigned char *resp;
  if (querylen < 12) return einval();
  if (OwcDnsParseQuestion(query, querylen, name, sizeof(name), &question_len,
                          &qtype) == -1) {
    return -1;
  }
  memset(addrs, 0, sizeof(addrs));
  naddrs = OwcDnsResolve(name, strlen(name), addrs, sizeof(addrs));
  if (naddrs < 0) return -1;
  if (naddrs > OWC_DNS_MAX_ADDRS) naddrs = OWC_DNS_MAX_ADDRS;
  cap = 12 + question_len + (size_t)naddrs * (2 + 2 + 2 + 4 + 2 + 16);
  if (!(resp = (unsigned char *)malloc(cap))) return enomem();
  memcpy(resp, query, 2);
  resp[2] = 0x81;
  resp[3] = 0x80;
  resp[4] = 0;
  resp[5] = 1;
  resp[6] = resp[7] = 0;
  resp[8] = resp[9] = 0;
  resp[10] = resp[11] = 0;
  memcpy(resp + 12, query + 12, question_len);
  off = 12 + question_len;
  for (int i = 0; i < naddrs; ++i) {
    unsigned char family = addrs[i * OWC_DNS_ADDR_SIZE];
    const unsigned char *addr = addrs + i * OWC_DNS_ADDR_SIZE + 1;
    uint16_t atype =
        family == OWC_LINUX_AF_INET6 ? 28
                                     : family == OWC_LINUX_AF_INET ? 1 : 0;
    uint16_t rdlen =
        family == OWC_LINUX_AF_INET6 ? 16
                                     : family == OWC_LINUX_AF_INET ? 4 : 0;
    if (!atype || qtype != atype) continue;
    resp[off++] = 0xc0;
    resp[off++] = 0x0c;
    OwcWriteBe16(resp + off, atype);
    off += 2;
    OwcWriteBe16(resp + off, 1);
    off += 2;
    OwcWriteBe32(resp + off, 60);
    off += 4;
    OwcWriteBe16(resp + off, rdlen);
    off += 2;
    memcpy(resp + off, addr, rdlen);
    off += rdlen;
    ++answers;
  }
  OwcWriteBe16(resp + 6, answers);
  rc = OwcDnsEnqueueResponse(hostinfo, resp, off, peer, peerlen);
  return rc;
}

#endif

static ssize_t HostfsGetHostPath(struct VfsInfo *info,
                                 char output[VFS_PATH_MAX]) {
  struct HostfsDevice *hostfsdevice;
  ssize_t ret = -1;
  size_t pathlen, sourcelen;
  if (info == NULL) {
    efault();
    return -1;
  }
  hostfsdevice = (struct HostfsDevice *)info->device->data;
  if ((pathlen = VfsPathBuild(info, info->device->root, true, output)) == -1) {
    return -1;
  }
  sourcelen = hostfsdevice->sourcelen;
  if (sourcelen && hostfsdevice->source[sourcelen - 1] == '/') {
    --sourcelen;
  }
  if (sourcelen && pathlen >= sourcelen &&
      !memcmp(output, hostfsdevice->source, sourcelen) &&
      (pathlen == sourcelen || output[sourcelen] == '/')) {
    return pathlen;
  }
  if (sourcelen > 1 && hostfsdevice->source[0] == '/' &&
      pathlen == sourcelen - 1 &&
      !memcmp(output, hostfsdevice->source + 1, pathlen)) {
    memcpy(output, hostfsdevice->source, sourcelen);
    output[sourcelen] = '\0';
    return sourcelen;
  }
  pathlen += sourcelen;
  if (pathlen + 1 >= VFS_PATH_MAX) {
    ret = enametoolong();
  } else {
    memmove(output + sourcelen, output, pathlen - sourcelen);
    memcpy(output, hostfsdevice->source, sourcelen);
    output[pathlen] = '\0';
    ret = pathlen;
  }
  return ret;
}

static ssize_t HostfsGetOptimalDirFdName(struct VfsInfo *dir, const char *name,
                                         int *hostfd,
                                         char hostpath[VFS_PATH_MAX]) {
#ifdef OWC_WASM
  ssize_t len1;
  size_t len2;
  if (!S_ISDIR(dir->mode)) {
    enotdir();
    return -1;
  }
  *hostfd = AT_FDCWD;
  if ((len1 = HostfsGetHostPath(dir, hostpath)) == -1) {
    return -1;
  }
  len2 = strlen(name);
  if (len2) {
    if (len1 && hostpath[len1 - 1] != '/') {
      if ((size_t)len1 + 1 + len2 >= VFS_PATH_MAX) return enametoolong();
      hostpath[len1++] = '/';
    } else if (!len1) {
      if (1 + len2 >= VFS_PATH_MAX) return enametoolong();
      hostpath[len1++] = '/';
    }
    if ((size_t)len1 + len2 >= VFS_PATH_MAX) return enametoolong();
    memcpy(hostpath + len1, name, len2 + 1);
    len1 += len2;
  }
  if (!len1) {
    memcpy(hostpath, "/", 2);
    len1 = 1;
  }
  return len1;
#else
  struct VfsInfo *currentdir;
  struct HostfsDevice *hostdevice;
  int ret = -1;
  ssize_t len1, len2;
  VFS_LOGF("HostfsGetOptimalDirFdName(%p, \"%s\", %p, %p)", dir, name, hostfd,
           hostpath);
  if (!S_ISDIR(dir->mode)) {
    enotdir();
    return -1;
  }
  currentdir = dir;
  if (!strcmp(name, "/")) {
    name = ".";
  }
  while (currentdir && currentdir->dev == dir->dev) {
    if (currentdir->data &&
        ((struct HostfsInfo *)currentdir->data)->filefd != -1) {
      *hostfd = ((struct HostfsInfo *)currentdir->data)->filefd;
      if (dir != currentdir) {
        if ((len1 = VfsPathBuild(dir, currentdir, false, hostpath)) == -1) {
          ret = -1;
        }
        len2 = strlen(name);
        if (hostpath[len1 - 1] == '/') {
          --len1;
        }
        if (len1 + 1 + len2 >= VFS_PATH_MAX) {
          ret = enametoolong();
        } else {
          hostpath[len1] = '/';
          memcpy(hostpath + len1 + 1, name, len2);
          hostpath[len1 + 1 + len2] = '\0';
          ret = len1 + 1 + len2;
        }
        break;
      } else {
        len1 = strlen(name);
        if (len1 >= VFS_PATH_MAX) {
          ret = enametoolong();
        } else {
          memcpy(hostpath, name, len1 + 1);
          ret = len1;
        }
        break;
      }
    }
    currentdir = currentdir->parent;
  }
  if (ret == -1 && (!currentdir || currentdir->dev != dir->dev)) {
    *hostfd = AT_FDCWD;
    if ((len1 = VfsPathBuild(dir, dir->device->root, true, hostpath)) == -1) {
      ret = -1;
    } else {
      len2 = strlen(name);
      hostdevice = (struct HostfsDevice *)dir->device->data;
      ret = hostdevice->sourcelen + len1 +
            // add a slash if the host path doesn't end with one
            ((len2 == 0) ? 0 : len2 + (hostpath[len1 - 1] != '/'));
      if (ret + 1 >= VFS_PATH_MAX) {
        ret = enametoolong();
      } else {
        memmove(hostpath + hostdevice->sourcelen, hostpath, len1);
        memcpy(hostpath, hostdevice->source, hostdevice->sourcelen);
        if (len2 != 0) {
          if (hostpath[hostdevice->sourcelen + len1 - 1] != '/') {
            hostpath[hostdevice->sourcelen + len1] = '/';
            ++len1;
          }
          memcpy(hostpath + hostdevice->sourcelen + len1, name, len2 + 1);
        }
        hostpath[ret] = '\0';
      }
    }
  }
  VFS_LOGF("HostfsGetOptimalDirFdName: output=\"%s\"", hostpath);
  return ret;
#endif
}

int HostfsFinddir(struct VfsInfo *parent, const char *name,
                  struct VfsInfo **output) {
  struct HostfsInfo *outputinfo;
  struct stat st;
  int hostfd;
  char hostname[VFS_PATH_MAX];
  VFS_LOGF("HostfsFinddir(%p, \"%s\", %p)", parent, name, output);
  if (parent == NULL || name == NULL || output == NULL) {
    efault();
    return -1;
  }
  if (!S_ISDIR(parent->mode)) {
    enotdir();
    return -1;
  }
  *output = NULL;
  outputinfo = NULL;
  if (HostfsGetOptimalDirFdName(parent, name, &hostfd, hostname) == -1) {
    return -1;
  }
  if (fstatat(hostfd, hostname, &st, AT_SYMLINK_NOFOLLOW) == -1) {
    VFS_LOGF("HostfsFinddir: fstatat(%d, \"%s\", %p, AT_SYMLINK_NOFOLLOW) "
             "failed (%d)",
             hostfd, hostname, &st, errno);
    goto cleananddie;
  }
  if (HostfsCreateInfo(&outputinfo) == -1) {
    goto cleananddie;
  }
  outputinfo->mode = st.st_mode;
  outputinfo->filefd = -1;
  if (VfsCreateInfo(output) == -1) {
    goto cleananddie;
  }
  (*output)->name = strdup(name);
  if ((*output)->name == NULL) {
    enomem();
    goto cleananddie;
  }
  (*output)->namelen = strlen(name);
  (*output)->data = outputinfo;
  unassert(!VfsAcquireDevice(parent->device, &(*output)->device));
  (*output)->dev = parent->dev;
  (*output)->ino =
      HostfsHash(st.st_dev, (const char *)&st.st_ino, sizeof(st.st_ino));
  (*output)->mode = st.st_mode;
  (*output)->refcount = 1;
  unassert(!VfsAcquireInfo(parent, &(*output)->parent));
  return 0;
cleananddie:
  if (*output) {
    unassert(!VfsFreeInfo(*output));
  } else {
    unassert(!HostfsFreeInfo(outputinfo));
  }
  return -1;
}

int HostfsTraverse(struct VfsInfo **dir, const char **path,
                   struct VfsInfo *root) {
  char hostpath[VFS_PATH_MAX];
  struct VfsInfo *next, *original;
  struct HostfsInfo *nexthost;
  const char *currentpath = *path, *nextpath;
  struct stat st;
  ssize_t hostpathlen, currentnamelen;
  u32 currentdev;
  int hostfd;
  VFS_LOGF("HostfsTraverse(%s, \"%s\", %p)", (*dir)->name, *path, root);
  if ((hostpathlen = HostfsGetOptimalDirFdName(*dir, "", &hostfd, hostpath)) ==
      -1) {
    return -1;
  }
  if (hostpathlen > 0 && hostpath[hostpathlen - 1] != '/') {
    if (hostpathlen + 1 >= VFS_PATH_MAX) {
      return enametoolong();
    }
    hostpath[hostpathlen] = '/';
    ++hostpathlen;
  }
  VFS_LOGF("HostfsTraverse: hostpath=\"%s\", hostfd=%d", hostpath, hostfd);
  original = *dir;
  next = NULL;
  nexthost = NULL;
  currentdev = (*dir)->dev;
  while (*currentpath) {
    while (*currentpath == '/') {
      ++currentpath;
    }
    nextpath = currentpath;
    while (*nextpath && *nextpath != '/') {
      ++nextpath;
    }
    if (nextpath == currentpath) {
      break;
    }
    if (!strcmp(currentpath, ".")) {
      currentpath = nextpath;
      continue;
    } else if (!strcmp(currentpath, "..")) {
      currentpath = nextpath;
      if (*dir == root || (*dir)->parent == NULL) {
        continue;
      }
      unassert(!VfsAcquireInfo((*dir)->parent, &next));
      unassert(!VfsFreeInfo(*dir));
      *dir = next;
      if (next->dev != currentdev) {
        *path = currentpath;
        return 0;
      }
      if (hostpathlen > 0) {
        --hostpathlen;
        while (hostpathlen > 0 && hostpath[hostpathlen - 1] != '/') {
          --hostpathlen;
        }
        hostpath[hostpathlen] = '\0';
      }
      continue;
    }
    currentnamelen = nextpath - currentpath;
    if (currentnamelen >= VFS_NAME_MAX) {
      enametoolong();
      goto cleananddie;
    }
    if (currentnamelen + hostpathlen + 1 >= VFS_PATH_MAX) {
      enametoolong();
      goto cleananddie;
    }
    memcpy(hostpath + hostpathlen, currentpath, currentnamelen);
    hostpath[hostpathlen + currentnamelen] = '\0';
    VFS_LOGF("HostfsTraverse: fstatat(%d, \"%s\", %p, AT_SYMLINK_NOFOLLOW)",
             hostfd, hostpath, &st);
    if (fstatat(hostfd, hostpath, &st, AT_SYMLINK_NOFOLLOW) == -1) {
      if (original != *dir) {
        *path = currentpath;
        return 0;
      } else {
        return enoent();
      }
    }
    hostpath[hostpathlen + currentnamelen] = '/';
    hostpath[hostpathlen + currentnamelen + 1] = '\0';
    hostpathlen += currentnamelen + 1;
    if (HostfsCreateInfo(&nexthost) == -1) {
      goto cleananddie;
    }
    nexthost->mode = st.st_mode;
    nexthost->filefd = -1;
    if (VfsCreateInfo(&next) == -1) {
      unassert(!HostfsFreeInfo(nexthost));
      goto cleananddie;
    }
    next->name = strndup(currentpath, currentnamelen);
    if (next->name == NULL) {
      unassert(!VfsFreeInfo(next));
      unassert(!HostfsFreeInfo(nexthost));
      enomem();
      goto cleananddie;
    }
    next->namelen = currentnamelen;
    next->data = nexthost;
    unassert(!VfsAcquireDevice((*dir)->device, &next->device));
    next->dev = currentdev;
    next->ino =
        HostfsHash(st.st_dev, (const char *)&st.st_ino, sizeof(st.st_ino));
    next->mode = st.st_mode;
    next->refcount = 1;
    next->parent = *dir;
    *dir = next;
    currentpath = nextpath;
    VFS_LOGF("HostfsTraverse: Changed current path to \"%s\"", currentpath);
    if (!S_ISDIR(st.st_mode)) {
      break;
    }
  }
  *path = currentpath;
  return 0;
cleananddie:
  while (original != *dir) {
    unassert(!VfsAcquireInfo((*dir)->parent, &next));
    unassert(!VfsFreeInfo(*dir));
    *dir = next;
  }
  return -1;
}

ssize_t HostfsReadlink(struct VfsInfo *info, char **output) {
  struct HostfsInfo *hostinfo;
  char *buf;
  char name[VFS_PATH_MAX];
  ssize_t len, reallen;
  int fd;
  VFS_LOGF("HostfsReadlink(%p, %p)", info, output);
  if (info == NULL || output == NULL) {
    efault();
    return -1;
  }
  if (!S_ISLNK(info->mode)) {
    einval();
    return -1;
  }
#ifdef OWC_WASM
  fd = -1;
  if (HostfsGetHostPath(info, name) == -1) {
    return -1;
  }
#else
  hostinfo = (struct HostfsInfo *)info->data;
  if (hostinfo->filefd != -1) {
    fd = hostinfo->filefd;
    name[0] = '\0';
  } else {
    fd = -1;
    if (HostfsGetHostPath(info, name) == -1) {
      return -1;
    }
  }
#endif
  len = VFS_PATH_MAX;
  buf = (char *)malloc(len);
  if (buf == NULL) {
    enomem();
    goto cleananddie;
  }
  while (true) {
    reallen = readlinkat(fd, name, buf, len);
    if (reallen == -1) {
      goto cleananddie;
    }
    if (reallen < len) {
      break;
    }
    len *= 2;
    buf = (char *)realloc(buf, len);
    if (buf == NULL) {
      enomem();
      goto cleananddie;
    }
  }
  buf[reallen] = '\0';
  *output = buf;
  if (fd != -1) {
    unassert(!close(fd));
  }
  return reallen;
cleananddie:
  if (fd != -1) {
    unassert(!close(fd));
  }
  free(buf);
  return -1;
}

int HostfsMkdir(struct VfsInfo *parent, const char *name, mode_t mode) {
  int hostfd;
  char hostname[VFS_PATH_MAX];
  VFS_LOGF("HostfsMkdir(%p, \"%s\", %d)", parent, name, mode);
  if (HostfsGetOptimalDirFdName(parent, name, &hostfd, hostname) == -1) {
    return -1;
  }
  return mkdirat(hostfd, hostname, mode);
}

int HostfsMkfifo(struct VfsInfo *parent, const char *name, mode_t mode) {
  int hostfd;
  char hostname[VFS_PATH_MAX];
  VFS_LOGF("HostfsMkfifo(%p, \"%s\", %d)", parent, name, mode);
  if (HostfsGetOptimalDirFdName(parent, name, &hostfd, hostname) == -1) {
    return -1;
  }
  return mkfifoat(hostfd, hostname, mode);
}

int HostfsOpen(struct VfsInfo *parent, const char *name, int flags, int mode,
               struct VfsInfo **output) {
  struct HostfsInfo *outputinfo;
  struct stat st;
  int hostfd;
  char hostname[VFS_PATH_MAX];
  VFS_LOGF("HostfsOpen(%p, \"%s\", %d, %d, %p)", parent, name, flags, mode,
           output);
  if (parent == NULL || name == NULL || output == NULL) {
    return efault();
  }
  if (!S_ISDIR(parent->mode)) {
    return enotdir();
  }
  *output = NULL;
  outputinfo = NULL;
  if (HostfsGetOptimalDirFdName(parent, name, &hostfd, hostname) == -1) {
    return -1;
  }
  if (HostfsCreateInfo(&outputinfo) == -1) {
    goto cleananddie;
  }
  outputinfo->filefd = openat(hostfd, hostname, flags, mode);
  VFS_LOGF("HostfsOpen: openat(%d, \"%s\", %d, %d) -> %d, %s", hostfd, hostname,
           flags, mode, outputinfo->filefd, strerror(errno));
  if (outputinfo->filefd == -1) {
    goto cleananddie;
  }
  unassert(fstat(outputinfo->filefd, &st) != -1);
  outputinfo->mode = st.st_mode;
  if (VfsCreateInfo(output) == -1) {
    goto cleananddie;
  }
  (*output)->data = outputinfo;
  (*output)->name = strdup(name);
  if ((*output)->name == NULL) {
    enomem();
    goto cleananddie;
  }
  (*output)->namelen = strlen(name);
  unassert(!VfsAcquireDevice(parent->device, &(*output)->device));
  (*output)->dev = parent->dev;
  (*output)->ino =
      HostfsHash(st.st_dev, (const char *)&st.st_ino, sizeof(st.st_ino));
  (*output)->mode = outputinfo->mode;
  (*output)->refcount = 1;
  unassert(!VfsAcquireInfo(parent, &(*output)->parent));
  return 0;
cleananddie:
  if (*output) {
    unassert(!VfsFreeInfo(*output));
  } else {
    unassert(!HostfsFreeInfo(outputinfo));
  }
  return -1;
}

int HostfsAccess(struct VfsInfo *parent, const char *name, mode_t mode,
                 int flags) {
  int hostfd;
  char hostname[VFS_PATH_MAX];
  VFS_LOGF("HostfsAccess(%p, \"%s\", %d, %d)", parent, name, mode, flags);
  if (HostfsGetOptimalDirFdName(parent, name, &hostfd, hostname) == -1) {
    return -1;
  }
  return faccessat(hostfd, hostname, mode, flags);
}

int HostfsStat(struct VfsInfo *parent, const char *name, struct stat *st,
               int flags) {
  int hostfd, ret;
  char hostname[VFS_PATH_MAX];
  VFS_LOGF("HostfsStat(%p, \"%s\", %p, %d)", parent, name, st, flags);
  if (HostfsGetOptimalDirFdName(parent, name, &hostfd, hostname) == -1) {
    return -1;
  }
  ret = fstatat(hostfd, hostname, st, flags);
  if (ret != -1) {
    st->st_ino =
        HostfsHash(st->st_dev, (const char *)&st->st_ino, sizeof(st->st_ino));
    st->st_dev = parent->dev;
  }
  return ret;
}

int HostfsFstat(struct VfsInfo *info, struct stat *st) {
  struct HostfsInfo *hostinfo;
  int ret;
  VFS_LOGF("HostfsFstat(%p, %p)", info, st);
  if (info == NULL || st == NULL) {
    return efault();
  }
  hostinfo = (struct HostfsInfo *)info->data;
#ifdef OWC_WASM
  if (S_ISSOCK(hostinfo->mode)) {
    ret = OwcHostfsSocketStat(hostinfo, st);
  } else {
    ret = HostfsFstatOrPipe(hostinfo->filefd, st);
  }
#else
  ret = fstat(hostinfo->filefd, st);
#endif
  if (ret != -1) {
    st->st_ino =
        HostfsHash(st->st_dev, (const char *)&st->st_ino, sizeof(st->st_ino));
    st->st_dev = info->dev;
  }
  return ret;
}

int HostfsChmod(struct VfsInfo *parent, const char *name, mode_t mode,
                int flags) {
  int hostfd;
  char hostname[VFS_PATH_MAX];
  VFS_LOGF("HostfsChmod(%p, \"%s\", %d)", parent, name, mode);
  if (HostfsGetOptimalDirFdName(parent, name, &hostfd, hostname) == -1) {
    return -1;
  }
  return fchmodat(hostfd, hostname, mode, flags);
}

int HostfsFchmod(struct VfsInfo *info, mode_t mode) {
  int rc;
  struct HostfsInfo *hostinfo;
  VFS_LOGF("HostfsFchmod(%p, %d)", info, mode);
  if (info == NULL) {
    return efault();
  }
  hostinfo = (struct HostfsInfo *)info->data;
  rc = fchmod(hostinfo->filefd, mode);
#ifdef OWC_WASM
  // OWC's path-capability hostfs cannot reopen an unlinked file by name,
  // although the guest's open file description remains valid. Linux permits
  // fchmod on that description; treating ENOENT as success preserves those
  // semantics (notably Hyprland's shm_open -> shm_unlink -> fchmod sequence).
  if (rc == -1 && errno == ENOENT) return 0;
#endif
  return rc;
}

int HostfsChown(struct VfsInfo *parent, const char *name, uid_t uid, gid_t gid,
                int flags) {
  int hostfd;
  char hostname[VFS_PATH_MAX];
  VFS_LOGF("HostfsChown(%p, \"%s\", %d, %d)", parent, name, uid, gid);
  if (HostfsGetOptimalDirFdName(parent, name, &hostfd, hostname) == -1) {
    return -1;
  }
  return fchownat(hostfd, hostname, uid, gid, flags);
}

int HostfsFchown(struct VfsInfo *info, uid_t uid, gid_t gid) {
  struct HostfsInfo *hostinfo;
  VFS_LOGF("HostfsFchown(%p, %d, %d)", info, uid, gid);
  if (info == NULL) {
    return efault();
  }
  hostinfo = (struct HostfsInfo *)info->data;
  return fchown(hostinfo->filefd, uid, gid);
}

int HostfsFtruncate(struct VfsInfo *info, off_t length) {
  struct HostfsInfo *hostinfo;
  VFS_LOGF("HostfsFtruncate(%p, %ld)", info, length);
  if (info == NULL) {
    return efault();
  }
  hostinfo = (struct HostfsInfo *)info->data;
  return ftruncate(hostinfo->filefd, length);
}

int HostfsClose(struct VfsInfo *info) {
  struct HostfsInfo *hostinfo;
  int ret;
  VFS_LOGF("HostfsClose(%p)", info);
  if (info == NULL) {
    return efault();
  }
  hostinfo = (struct HostfsInfo *)info->data;
#ifdef OWC_WASM
  if (S_ISSOCK(hostinfo->mode)) {
    if (hostinfo->owc_dns || hostinfo->filefd == -1) {
      ret = 0;
    } else {
      ret = OwcSocketClose(hostinfo->filefd);
    }
    hostinfo->filefd = -1;
    return ret;
  }
#endif
  ret = close(hostinfo->filefd);
  hostinfo->filefd = -1;
  return ret;
}

int HostfsLink(struct VfsInfo *oldparent, const char *oldname,
               struct VfsInfo *newparent, const char *newname, int flags) {
  int oldhostfd, newhostfd;
  char oldhostname[VFS_PATH_MAX], newhostname[VFS_PATH_MAX];
  VFS_LOGF("HostfsLink(%p, \"%s\", %p, \"%s\")", oldparent, oldname, newparent,
           newname);
  if (HostfsGetOptimalDirFdName(oldparent, oldname, &oldhostfd, oldhostname) ==
      -1) {
    return -1;
  }
  if (HostfsGetOptimalDirFdName(newparent, newname, &newhostfd, newhostname) ==
      -1) {
    return -1;
  }
  return linkat(oldhostfd, oldhostname, newhostfd, newhostname, flags);
}

int HostfsUnlink(struct VfsInfo *parent, const char *name, int flags) {
  int hostfd;
  char hostname[VFS_PATH_MAX];
  VFS_LOGF("HostfsUnlink(%p, \"%s\")", parent, name);
  if (HostfsGetOptimalDirFdName(parent, name, &hostfd, hostname) == -1) {
    return -1;
  }
  return unlinkat(hostfd, hostname, flags);
}

ssize_t HostfsRead(struct VfsInfo *info, void *buf, size_t size) {
  struct HostfsInfo *hostinfo;
  VFS_LOGF("HostfsRead(%p, %p, %ld)", info, buf, size);
  if (info == NULL || buf == NULL) {
    return efault();
  }
  hostinfo = (struct HostfsInfo *)info->data;
#ifdef OWC_WASM
  if (S_ISSOCK(hostinfo->mode)) {
    struct iovec iov;
    struct msghdr msg;
    memset(&msg, 0, sizeof(msg));
    iov.iov_base = buf;
    iov.iov_len = size;
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    return HostfsRecvmsg(info, &msg, 0);
  }
  if (OwcTtyLdiscApplies(hostinfo->filefd)) {
    return OwcTtyLdiscRead(hostinfo->filefd, buf, size);
  }
#endif
  return read(hostinfo->filefd, buf, size);
}

ssize_t HostfsWrite(struct VfsInfo *info, const void *buf, size_t size) {
  struct HostfsInfo *hostinfo;
  VFS_LOGF("HostfsWrite(%p, %p, %ld)", info, buf, size);
  if (info == NULL || buf == NULL) {
    return efault();
  }
  hostinfo = (struct HostfsInfo *)info->data;
#ifdef OWC_WASM
  if (S_ISSOCK(hostinfo->mode)) {
    struct iovec iov;
    struct msghdr msg;
    memset(&msg, 0, sizeof(msg));
    iov.iov_base = (void *)buf;
    iov.iov_len = size;
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    return HostfsSendmsg(info, &msg, 0);
  }
#endif
  return write(hostinfo->filefd, buf, size);
}

ssize_t HostfsPread(struct VfsInfo *info, void *buf, size_t size,
                    off_t offset) {
  struct HostfsInfo *hostinfo;
  VFS_LOGF("HostfsPread(%p, %p, %ld, %ld)", info, buf, size, offset);
  if (info == NULL || buf == NULL) {
    return efault();
  }
  hostinfo = (struct HostfsInfo *)info->data;
  return pread(hostinfo->filefd, buf, size, offset);
}

ssize_t HostfsPwrite(struct VfsInfo *info, const void *buf, size_t size,
                     off_t offset) {
  struct HostfsInfo *hostinfo;
  VFS_LOGF("HostfsPwrite(%p, %p, %ld, %ld)", info, buf, size, offset);
  if (info == NULL || buf == NULL) {
    return efault();
  }
  hostinfo = (struct HostfsInfo *)info->data;
  return pwrite(hostinfo->filefd, buf, size, offset);
}

ssize_t HostfsReadv(struct VfsInfo *info, const struct iovec *iov, int iovcnt) {
  struct HostfsInfo *hostinfo;
  ssize_t total = 0;
  VFS_LOGF("HostfsReadv(%p, %p, %d)", info, iov, iovcnt);
  if (info == NULL || iov == NULL) {
    return efault();
  }
  hostinfo = (struct HostfsInfo *)info->data;
#ifdef OWC_WASM
  if (S_ISSOCK(hostinfo->mode)) {
    struct msghdr msg;
    memset(&msg, 0, sizeof(msg));
    msg.msg_iov = (struct iovec *)iov;
    msg.msg_iovlen = iovcnt;
    return HostfsRecvmsg(info, &msg, 0);
  }
  if (iovcnt > 0 && OwcTtyLdiscApplies(hostinfo->filefd)) {
    // Canonical tty reads return at most one line; a short first-iovec
    // read is valid readv semantics, so never span iovecs here.
    return OwcTtyLdiscRead(hostinfo->filefd, iov[0].iov_base,
                           iov[0].iov_len);
  }
  for (int i = 0; i < iovcnt; ++i) {
    ssize_t got = read(hostinfo->filefd, iov[i].iov_base, iov[i].iov_len);
    if (got == -1) return total ? total : -1;
    total += got;
    if ((size_t)got != iov[i].iov_len) break;
  }
  return total;
#else
  return readv(hostinfo->filefd, iov, iovcnt);
#endif
}

ssize_t HostfsWritev(struct VfsInfo *info, const struct iovec *iov,
                     int iovcnt) {
  struct HostfsInfo *hostinfo;
  VFS_LOGF("HostfsWritev(%p, %p, %d)", info, iov, iovcnt);
  if (info == NULL || iov == NULL) {
    return efault();
  }
  hostinfo = (struct HostfsInfo *)info->data;
#ifdef OWC_WASM
  if (S_ISSOCK(hostinfo->mode)) {
    struct msghdr msg;
    memset(&msg, 0, sizeof(msg));
    msg.msg_iov = (struct iovec *)iov;
    msg.msg_iovlen = iovcnt;
    return HostfsSendmsg(info, &msg, 0);
  }
  if (iovcnt > 0) {
    unsigned char *buf;
    size_t size = OwcIovTotal(iov, iovcnt);
    ssize_t wrote;
    if (!size) return 0;
    if (!(buf = (unsigned char *)malloc(size))) return enomem();
    OwcCopyFromIov(buf, size, iov, iovcnt);
    wrote = write(hostinfo->filefd, buf, size);
    free(buf);
    return wrote;
  }
  return 0;
#else
  return writev(hostinfo->filefd, iov, iovcnt);
#endif
}

ssize_t HostfsPreadv(struct VfsInfo *info, const struct iovec *iov, int iovcnt,
                     off_t offset) {
  struct HostfsInfo *hostinfo;
  ssize_t total = 0;
  VFS_LOGF("HostfsPreadv(%p, %p, %d, %ld)", info, iov, iovcnt, offset);
  if (info == NULL || iov == NULL) {
    return efault();
  }
  hostinfo = (struct HostfsInfo *)info->data;
#ifdef OWC_WASM
  for (int i = 0; i < iovcnt; ++i) {
    ssize_t got =
        pread(hostinfo->filefd, iov[i].iov_base, iov[i].iov_len, offset);
    if (got == -1) return total ? total : -1;
    total += got;
    offset += got;
    if ((size_t)got != iov[i].iov_len) break;
  }
  return total;
#else
  return preadv(hostinfo->filefd, iov, iovcnt, offset);
#endif
}

ssize_t HostfsPwritev(struct VfsInfo *info, const struct iovec *iov, int iovcnt,
                      off_t offset) {
  struct HostfsInfo *hostinfo;
  ssize_t total = 0;
  VFS_LOGF("HostfsPwritev(%p, %p, %d, %ld)", info, iov, iovcnt, offset);
  if (info == NULL || iov == NULL) {
    return efault();
  }
  hostinfo = (struct HostfsInfo *)info->data;
#ifdef OWC_WASM
  for (int i = 0; i < iovcnt; ++i) {
    ssize_t wrote =
        pwrite(hostinfo->filefd, iov[i].iov_base, iov[i].iov_len, offset);
    if (wrote == -1) return total ? total : -1;
    total += wrote;
    offset += wrote;
    if ((size_t)wrote != iov[i].iov_len) break;
  }
  return total;
#else
  return pwritev(hostinfo->filefd, iov, iovcnt, offset);
#endif
}

off_t HostfsSeek(struct VfsInfo *info, off_t offset, int whence) {
  struct HostfsInfo *hostinfo;
  VFS_LOGF("HostfsLseek(%p, %ld, %d)", info, offset, whence);
  if (info == NULL) {
    return efault();
  }
  hostinfo = (struct HostfsInfo *)info->data;
  return lseek(hostinfo->filefd, offset, whence);
}

int HostfsFsync(struct VfsInfo *info) {
  struct HostfsInfo *hostinfo;
  VFS_LOGF("HostfsFsync(%p)", info);
  if (info == NULL) {
    return efault();
  }
  hostinfo = (struct HostfsInfo *)info->data;
  return fsync(hostinfo->filefd);
}

int HostfsFdatasync(struct VfsInfo *info) {
  struct HostfsInfo *hostinfo;
  VFS_LOGF("HostfsFdatasync(%p)", info);
  if (info == NULL) {
    return efault();
  }
  hostinfo = (struct HostfsInfo *)info->data;
#ifdef HAVE_FDATASYNC
  return fdatasync(hostinfo->filefd);
#else
  return fsync(hostinfo->filefd);
#endif
}

int HostfsFlock(struct VfsInfo *info, int operation) {
  struct HostfsInfo *hostinfo;
  VFS_LOGF("HostfsFlock(%p, %d)", info, operation);
  if (info == NULL) {
    return efault();
  }
  hostinfo = (struct HostfsInfo *)info->data;
  return flock(hostinfo->filefd, operation);
}

int HostfsFcntl(struct VfsInfo *info, int cmd, va_list args) {
  struct HostfsInfo *hostinfo;
  int rc;
  VFS_LOGF("HostfsFcntl(%p, %d, ...)", info, cmd);
  if (info == NULL) {
    return efault();
  }
  hostinfo = (struct HostfsInfo *)info->data;
  if (hostinfo == NULL) {
    return enoent();
  }
#ifdef OWC_WASM
  if (cmd == F_GETFD) {
    return 0;
  } else if (cmd == F_SETFD) {
    (void)va_arg(args, int);
    return 0;
  } else if (cmd == F_GETFL) {
    if (S_ISSOCK(hostinfo->mode) && hostinfo->owc_dns) {
      return hostinfo->owc_flags;
    }
    return OwcFcntl(hostinfo->filefd, F_GETFL_LINUX, 0);
  } else if (cmd == F_SETFL) {
    int flags = va_arg(args, int);
    hostinfo->owc_flags = flags;
    if (S_ISSOCK(hostinfo->mode) && hostinfo->owc_dns) return 0;
    return OwcFcntl(hostinfo->filefd, F_SETFL_LINUX, flags);
  } else {
    return einval();
  }
#else
  if (cmd == F_GETFD || cmd == F_GETFL || cmd == F_GETOWN
#ifdef F_GETSIG
      || cmd == F_GETSIG
#endif
#ifdef F_GETLEASE
      || cmd == F_GETLEASE
#endif
#ifdef F_GETPIPE_SZ
      || cmd == F_GETPIPE_SZ
#endif
#ifdef F_GET_SEALS
      || cmd == F_GET_SEALS
#endif
  ) {
    rc = fcntl(hostinfo->filefd, cmd);
  } else if (cmd == F_SETFD || cmd == F_SETFL || cmd == F_SETOWN
#ifdef F_SETSIG
             || cmd == F_SETSIG
#endif
#ifdef F_SETLEASE
             || cmd == F_SETLEASE
#endif
#ifdef F_NOTIFY
             || cmd == F_NOTIFY
#endif
#ifdef F_SETPIPE_SZ
             || cmd == F_SETPIPE_SZ
#endif
#ifdef F_ADD_SEALS
             || cmd == F_ADD_SEALS
#endif
  ) {
    rc = fcntl(hostinfo->filefd, cmd, va_arg(args, int));
  } else if (cmd == F_SETLK || cmd == F_SETLKW || cmd == F_GETLK
#ifdef F_OFD_SETLK
             || cmd == F_OFD_SETLK || cmd == F_OFD_SETLKW || cmd == F_OFD_GETLK
#endif
  ) {
    rc = fcntl(hostinfo->filefd, cmd, va_arg(args, struct flock *));
#ifdef F_GETOWN_EX
  } else if (cmd == F_GETOWN_EX || cmd == F_SETOWN_EX) {
    rc = fcntl(hostinfo->filefd, cmd, va_arg(args, struct f_owner_ex *));
#endif
#ifdef F_GET_RW_HINT
  } else if (cmd == F_GET_RW_HINT || cmd == F_SET_RW_HINT ||
             cmd == F_GET_FILE_RW_HINT || cmd == F_SET_FILE_RW_HINT) {
    rc = fcntl(hostinfo->filefd, cmd, va_arg(args, uint64_t *));
#endif
  } else {
    rc = einval();
  }

  return rc;
#endif
}

int HostfsIoctl(struct VfsInfo *info, unsigned long request, const void *arg) {
  struct HostfsInfo *hostinfo;
  VFS_LOGF("HostfsIoctl(%p, %lu, %p)", info, request, arg);
  if (info == NULL) {
    return efault();
  }
  hostinfo = (struct HostfsInfo *)info->data;
  return ioctl(hostinfo->filefd, request, arg);
}

int HostfsDup(struct VfsInfo *info, struct VfsInfo **newinfo) {
  struct HostfsInfo *hostinfo, *newhostinfo;
  VFS_LOGF("HostfsDup(%p, %p)", info, newinfo);
  if (info == NULL || newinfo == NULL) {
    return efault();
  }
  *newinfo = NULL;
  newhostinfo = NULL;
  hostinfo = (struct HostfsInfo *)info->data;
  if (hostinfo == NULL) {
    return enoent();
  }
  if (HostfsCreateInfo(&newhostinfo) == -1) {
    return -1;
  }
  newhostinfo->filefd = dup(hostinfo->filefd);
  if (newhostinfo->filefd == -1) {
    goto cleananddie;
  }
  newhostinfo->mode = hostinfo->mode;
  if (S_ISSOCK(hostinfo->mode) && hostinfo->socketaddr != NULL) {
    newhostinfo->socketaddr =
        (struct sockaddr *)malloc(hostinfo->socketaddrlen);
    if (newhostinfo->socketaddr != NULL) {
      memcpy(newhostinfo->socketaddr, hostinfo->socketaddr,
             hostinfo->socketaddrlen);
      newhostinfo->socketaddrlen = hostinfo->socketaddrlen;
    }
  } else if (S_ISDIR(hostinfo->mode) && hostinfo->dirstream != NULL) {
#ifdef OWC_WASM
    newhostinfo->dirstream = NULL;
#else
    newhostinfo->dirstream = fdopendir(newhostinfo->filefd);
    if (newhostinfo->dirstream == NULL) {
      goto cleananddie;
    }
#endif
  }
  if (VfsCreateInfo(newinfo) == -1) {
    goto cleananddie;
  }
  if (info->name != NULL) {
    (*newinfo)->name = strdup(info->name);
    if ((*newinfo)->name == NULL) {
      goto cleananddie;
    }
    (*newinfo)->namelen = info->namelen;
  }
  (*newinfo)->data = newhostinfo;
  (*newinfo)->dev = info->dev;
  unassert(!VfsAcquireDevice(info->device, &(*newinfo)->device));
  (*newinfo)->ino = info->ino;
  (*newinfo)->mode = info->mode;
  unassert(!VfsAcquireInfo(info->parent, &(*newinfo)->parent));
  (*newinfo)->refcount = 1;
  return 0;
cleananddie:
  unassert(!HostfsFreeInfo(newhostinfo));
  unassert(!VfsFreeInfo(*newinfo));
  return -1;
}

#ifdef HAVE_DUP3
int HostfsDup3(struct VfsInfo *info, struct VfsInfo **newinfo, int flags) {
  struct HostfsInfo *hostinfo, *newhostinfo;
  VFS_LOGF("HostfsDup3(%p, %p, %i)", info, newinfo, flags);
  if (info == NULL || newinfo == NULL) {
    return efault();
  }
  hostinfo = (struct HostfsInfo *)info->data;
  if (hostinfo == NULL) {
    return enoent();
  }
  if (HostfsCreateInfo(&newhostinfo) == -1) {
    return -1;
  }
  newhostinfo->filefd =
      dup3(hostinfo->filefd, open("/dev/null", O_RDONLY), flags);
  if (newhostinfo->filefd == -1) {
    goto cleananddie;
  }
  if (VfsCreateInfo(newinfo) == -1) {
    goto cleananddie;
  }
  if (info->name != NULL) {
    (*newinfo)->name = strdup(info->name);
    if ((*newinfo)->name == NULL) {
      goto cleananddie;
    }
    (*newinfo)->namelen = info->namelen;
  }
  if (VfsCreateInfo(newinfo) == -1) {
    goto cleananddie;
  }
  (*newinfo)->data = newhostinfo;
  (*newinfo)->dev = info->dev;
  unassert(!VfsAcquireDevice(info->device, &(*newinfo)->device));
  (*newinfo)->ino = info->ino;
  (*newinfo)->mode = info->mode;
  unassert(!VfsAcquireInfo(info->parent, &(*newinfo)->parent));
  (*newinfo)->refcount = 1;
  return 0;
cleananddie:
  unassert(!HostfsFreeInfo(newhostinfo));
  unassert(!VfsFreeInfo(*newinfo));
  return -1;
}
#endif

int HostfsPoll(struct VfsInfo **infos, struct pollfd *fds, nfds_t nfds,
               int timeout) {
  int rc;
  int oldfd;
  VFS_LOGF("HostfsPoll(%p, %lli, %i)", infos, (long long)nfds, timeout);
  if (infos == NULL) {
    return efault();
  }
  // Same reason as in VfsPoll above
  unassert(nfds == 1);
  oldfd = fds->fd;
#ifdef OWC_WASM
  struct HostfsInfo *hostinfo = (struct HostfsInfo *)infos[0]->data;
  if (S_ISSOCK(hostinfo->mode) && hostinfo->owc_dns) {
    fds->revents = 0;
    if ((fds->events & POLLIN) && hostinfo->dns_response_head) {
      fds->revents |= POLLIN;
    }
    if (fds->events & POLLOUT) fds->revents |= POLLOUT;
    return fds->revents ? 1 : 0;
  }
#endif
  fds->fd = ((struct HostfsInfo *)infos[0]->data)->filefd;
  rc = poll(fds, nfds, timeout);
  fds->fd = oldfd;
  return rc;
}

int HostfsOpendir(struct VfsInfo *info, struct VfsInfo **output) {
  struct HostfsInfo *hostinfo;
#ifndef OWC_WASM
  DIR *dirstream;
#endif
  VFS_LOGF("HostfsOpendir(%p)", info);
  if (info == NULL || output == NULL) {
    return efault();
  }
  hostinfo = (struct HostfsInfo *)info->data;
  unassert(hostinfo->filefd != -1);
#ifdef OWC_WASM
  free(hostinfo->dirjson);
  hostinfo->dirjson = NULL;
  hostinfo->dirpos = 0;
  char path[VFS_PATH_MAX];
  if (HostfsGetHostPath(info, path) == -1) {
    return -1;
  }
  if (OwcReadDirJson(path, &hostinfo->dirjson) == -1) {
    return -1;
  }
#else
  dirstream = fdopendir(hostinfo->filefd);
  if (dirstream == NULL) {
    return -1;
  }
  hostinfo->dirstream = dirstream;
#endif
  unassert(!VfsAcquireInfo(info, output));
  return 0;
}

#ifdef HAVE_SEEKDIR
void HostfsSeekdir(struct VfsInfo *info, long loc) {
  struct HostfsInfo *hostinfo;
  VFS_LOGF("HostfsSeekdir(%p, %ld)", info, loc);
  if (info == NULL) {
    efault();
    return;
  }
  hostinfo = (struct HostfsInfo *)info->data;
#ifdef OWC_WASM
  hostinfo->dirpos = loc > 0 ? loc : 0;
  return;
#else
  return seekdir(hostinfo->dirstream, loc);
#endif
}

long HostfsTelldir(struct VfsInfo *info) {
  struct HostfsInfo *hostinfo;
  VFS_LOGF("HostfsTelldir(%p)", info);
  if (info == NULL) {
    efault();
    return -1;
  }
  hostinfo = (struct HostfsInfo *)info->data;
#ifdef OWC_WASM
  return hostinfo->dirpos;
#else
  return telldir(hostinfo->dirstream);
#endif
}
#endif

struct dirent *HostfsReaddir(struct VfsInfo *info) {
  struct HostfsInfo *hostinfo;
  VFS_LOGF("HostfsReaddir(%p)", info);
  if (info == NULL) {
    efault();
    return NULL;
  }
  hostinfo = (struct HostfsInfo *)info->data;
#ifdef OWC_WASM
  int rc = OwcDirentNext(hostinfo->dirjson, &hostinfo->dirpos,
                         hostinfo->dirent);
  if (rc == 1) return hostinfo->dirent;
  if (rc == -1) errno = EINVAL;
  return NULL;
#else
  return readdir(hostinfo->dirstream);
#endif
}

void HostfsRewinddir(struct VfsInfo *info) {
  struct HostfsInfo *hostinfo;
  VFS_LOGF("HostfsRewinddir(%p)", info);
  if (info == NULL) {
    efault();
    return;
  }
  hostinfo = (struct HostfsInfo *)info->data;
#ifdef OWC_WASM
  hostinfo->dirpos = 0;
  return;
#else
  return rewinddir(hostinfo->dirstream);
#endif
}

int HostfsClosedir(struct VfsInfo *info) {
  struct HostfsInfo *hostinfo;
  VFS_LOGF("HostfsClosedir(%p)", info);
  if (info == NULL) {
    return efault();
  }
  hostinfo = (struct HostfsInfo *)info->data;
#ifdef OWC_WASM
  free(hostinfo->dirjson);
  hostinfo->dirjson = NULL;
  hostinfo->dirpos = 0;
  if (hostinfo->filefd != -1 && close(hostinfo->filefd) == -1) {
    return -1;
  }
#else
  if (closedir(hostinfo->dirstream) == -1) {
    return -1;
  }
  hostinfo->dirstream = NULL;
#endif
  hostinfo->filefd = -1;
  unassert(!VfsFreeInfo(info));
  return 0;
}

#ifdef OWC_WASM

int HostfsBind(struct VfsInfo *info, const struct sockaddr *addr,
               socklen_t addrlen) {
  char path[VFS_PATH_MAX];
  struct HostfsInfo *hostinfo;
  struct sockaddr_un resolved;
  unsigned char wire[OWC_SOCKADDR_UN_LEN];
  u32 wirelen;
  VFS_LOGF("HostfsBind(%p, %p, %i)", info, addr, addrlen);
  if (info == NULL || addr == NULL) return efault();
  hostinfo = (struct HostfsInfo *)info->data;
  if (!S_ISSOCK(hostinfo->mode)) {
    errno = ENOTSOCK;
    return -1;
  }
  if (addr->sa_family == AF_UNIX) {
    const struct sockaddr_un *un = (const struct sockaddr_un *)addr;
    if (un->sun_path[0]) {
      // VfsBind already resolved relative names against the guest cwd and
      // attached this socket to the resulting VFS directory/name. Use that
      // canonical path as the OWC registry key so bind("socket") after chdir
      // matches a later connect("/absolute/path/socket").
      if (HostfsGetHostPath(info, path) == -1) return -1;
      if (getenv("OWC_SOCKET_TRACE")) {
        fprintf(stderr, "[owc] unix bind %s -> %s\n", un->sun_path, path);
      }
      memset(&resolved, 0, sizeof(resolved));
      resolved.sun_family = AF_UNIX;
      if (strlen(path) >= sizeof(resolved.sun_path)) return enametoolong();
      strcpy(resolved.sun_path, path);
      if (OwcSockaddrUnToWire((const struct sockaddr *)&resolved,
                              offsetof(struct sockaddr_un, sun_path) +
                                  strlen(resolved.sun_path) + 1,
                              wire, &wirelen) == -1) return -1;
    } else if (OwcSockaddrUnToWire(addr, addrlen, wire, &wirelen) == -1) {
      return -1;
    }
  } else {
    if (OwcSockaddrToWire(addr, addrlen, wire) == -1) return -1;
    wirelen = OWC_SOCKADDR_IN_LEN;
  }
  if (OwcSocketBind(hostinfo->filefd, wire, wirelen) == -1) return -1;
  hostinfo->socketfamily = addr->sa_family;
  free(hostinfo->socketaddr);
  hostinfo->socketaddr = (struct sockaddr *)malloc(addrlen);
  if (hostinfo->socketaddr) {
    memcpy(hostinfo->socketaddr, addr, addrlen);
    hostinfo->socketaddrlen = addrlen;
  }
  return 0;
}

int HostfsConnect(struct VfsInfo *info, const struct sockaddr *addr,
                  socklen_t addrlen) {
  char cwd[VFS_PATH_MAX];
  int rc;
  struct HostfsInfo *hostinfo;
  struct sockaddr_un resolved;
  unsigned char wire[OWC_SOCKADDR_UN_LEN];
  u32 wirelen;
  VFS_LOGF("HostfsConnect(%p, %p, %i)", info, addr, addrlen);
  if (info == NULL || addr == NULL) return efault();
  hostinfo = (struct HostfsInfo *)info->data;
  if (!S_ISSOCK(hostinfo->mode)) {
    errno = ENOTSOCK;
    return -1;
  }
  if (addr->sa_family == AF_UNIX) {
    const struct sockaddr_un *un = (const struct sockaddr_un *)addr;
    if (un->sun_path[0] && un->sun_path[0] != '/') {
      if (!VfsGetcwd(cwd, sizeof(cwd))) return -1;
      memset(&resolved, 0, sizeof(resolved));
      resolved.sun_family = AF_UNIX;
      if (snprintf(resolved.sun_path, sizeof(resolved.sun_path), "%s%s%s",
                   cwd, !strcmp(cwd, "/") ? "" : "/", un->sun_path) >=
          sizeof(resolved.sun_path)) {
        return enametoolong();
      }
      if (getenv("OWC_SOCKET_TRACE")) {
        fprintf(stderr, "[owc] unix connect %s -> %s\n", un->sun_path,
                resolved.sun_path);
      }
      if (OwcSockaddrUnToWire((const struct sockaddr *)&resolved,
                              offsetof(struct sockaddr_un, sun_path) +
                                  strlen(resolved.sun_path) + 1,
                              wire, &wirelen) == -1) return -1;
    } else {
      if (getenv("OWC_SOCKET_TRACE")) {
        fprintf(stderr, "[owc] unix connect %s\n", un->sun_path);
      }
      if (OwcSockaddrUnToWire(addr, addrlen, wire, &wirelen) == -1) return -1;
    }
  } else {
    if (OwcSockaddrToWire(addr, addrlen, wire) == -1) return -1;
    wirelen = OWC_SOCKADDR_IN_LEN;
  }
  if (hostinfo->owc_dns && addr->sa_family == AF_INET &&
      addrlen >= sizeof(struct sockaddr_in) &&
      OwcNtohs(((const struct sockaddr_in *)addr)->sin_port) == 53) {
    rc = 0;
  } else {
    rc = OwcSocketConnect(hostinfo->filefd, wire, wirelen);
  }
  if (rc == 0 || errno == EINPROGRESS || errno == EALREADY) {
    hostinfo->socketfamily = addr->sa_family;
    free(hostinfo->socketpeeraddr);
    hostinfo->socketpeeraddr = (struct sockaddr *)malloc(addrlen);
    if (hostinfo->socketpeeraddr) {
      memcpy(hostinfo->socketpeeraddr, addr, addrlen);
      hostinfo->socketpeeraddrlen = addrlen;
    }
  }
  return rc;
}

int HostfsConnectUnix(struct VfsInfo *sock, struct VfsInfo *info,
                      const struct sockaddr_un *addr, socklen_t addrlen) {
  (void)sock;
  (void)info;
  (void)addr;
  (void)addrlen;
  return enosys();
}

int HostfsAccept(struct VfsInfo *info, struct sockaddr *addr,
                 socklen_t *addrlen, struct VfsInfo **output) {
  int fd;
  u32 wirelen = OWC_SOCKADDR_UN_LEN;
  struct HostfsInfo *hostinfo, *newhostinfo;
  unsigned char wire[OWC_SOCKADDR_UN_LEN];
  struct sockaddr_storage peer;
  socklen_t peerlen;
  VFS_LOGF("HostfsAccept(%p, %p, %p)", info, addr, addrlen);
  if (info == NULL || output == NULL) return efault();
  *output = NULL;
  hostinfo = (struct HostfsInfo *)info->data;
  if (!S_ISSOCK(hostinfo->mode)) {
    errno = ENOTSOCK;
    return -1;
  }
  if (hostinfo->owc_dns) return eopnotsupp();
  memset(wire, 0, sizeof(wire));
  fd = OwcImportSocketAccept(hostinfo->filefd, wire, &wirelen);
  if (fd < 0) return OwcErrno(fd);
  if (HostfsCreateInfo(&newhostinfo) == -1) {
    OwcSocketClose(fd);
    return -1;
  }
  if (VfsCreateInfo(output) == -1) {
    OwcSocketClose(fd);
    unassert(!HostfsFreeInfo(newhostinfo));
    return -1;
  }
  newhostinfo->filefd = fd;
  newhostinfo->mode = S_IFSOCK | 0600;
  newhostinfo->socketfamily = hostinfo->socketfamily;
  newhostinfo->sockettype = hostinfo->sockettype;
  newhostinfo->socketprotocol = hostinfo->socketprotocol;
  (*output)->data = newhostinfo;
  (*output)->dev = info->dev;
  (*output)->ino = fd;
  (*output)->mode = newhostinfo->mode;
  (*output)->refcount = 1;
  unassert(!VfsAcquireDevice(info->device, &(*output)->device));
  unassert(!VfsAcquireInfo(info->parent, &(*output)->parent));
  OwcWireToSockaddr(wire, wirelen, &peer, &peerlen);
  newhostinfo->socketpeeraddr = (struct sockaddr *)malloc(peerlen);
  if (newhostinfo->socketpeeraddr) {
    memcpy(newhostinfo->socketpeeraddr, &peer, peerlen);
    newhostinfo->socketpeeraddrlen = peerlen;
  }
  OwcCopySockaddrOut((struct sockaddr *)&peer, peerlen, addr, addrlen);
  return 0;
}

int HostfsListen(struct VfsInfo *info, int backlog) {
  struct HostfsInfo *hostinfo;
  if (info == NULL) return efault();
  hostinfo = (struct HostfsInfo *)info->data;
  if (!S_ISSOCK(hostinfo->mode)) {
    errno = ENOTSOCK;
    return -1;
  }
  if (hostinfo->owc_dns) return eopnotsupp();
  return OwcSocketListen(hostinfo->filefd, backlog);
}

int HostfsShutdown(struct VfsInfo *info, int how) {
  struct HostfsInfo *hostinfo;
  if (info == NULL) return efault();
  hostinfo = (struct HostfsInfo *)info->data;
  if (!S_ISSOCK(hostinfo->mode)) {
    errno = ENOTSOCK;
    return -1;
  }
  if (hostinfo->owc_dns) return eopnotsupp();
  return OwcSocketShutdown(hostinfo->filefd, how);
}

// Wraps a HOST (TS fd-table) fd received via SCM_RIGHTS into a hostfs
// VfsInfo registered in the VFS fd table. Returns the new VFS fd, or -1
// with errno set.
static int OwcWrapReceivedFd(int hostfd) {
  struct VfsInfo *newinfo;
  int vfsfd;
  if (HostfsWrapFd(hostfd, false, &newinfo) == -1) return -1;
  if ((vfsfd = VfsAddFd(newinfo)) == -1) {
    unassert(!VfsFreeInfo(newinfo));
    return -1;
  }
  return vfsfd;
}

// Rewrites the HOST (TS fd-table) fds that OwcSocketRecvmsg() synthesized
// into msg_control into freshly wrapped VFS fds, in place. syscall.c's
// ReceiveAncillary() expects VFS fds: TrackScmRightsFd() calls VfsFcntl()
// on them and registers them in the guest fd table, and its truncation
// path closes excess ones. If wrapping fails mid-way (ENOMEM), remaining
// host fds are closed and the control block is truncated to the fds that
// were wrapped, with MSG_CTRUNC set.
static void OwcTranslateRecvmsgFds(struct msghdr *msg) {
  struct cmsghdr *cmsg;
  int *p;
  size_t i, j, n;
  int vfsfd;
  if (!(cmsg = CMSG_FIRSTHDR(msg))) return;
  // OwcSocketRecvmsg only ever synthesizes one SCM_RIGHTS block.
  if (cmsg->cmsg_level != SOL_SOCKET || cmsg->cmsg_type != SCM_RIGHTS) return;
  p = (int *)CMSG_DATA(cmsg);
  n = (cmsg->cmsg_len - CMSG_LEN(0)) / sizeof(int);
  for (i = 0; i < n; ++i) {
    if ((vfsfd = OwcWrapReceivedFd(p[i])) == -1) {
      for (j = i; j < n; ++j) OwcClose(p[j]);
      cmsg->cmsg_len = CMSG_LEN(i * sizeof(int));
      msg->msg_controllen = i ? cmsg->cmsg_len : 0;
      msg->msg_flags |= MSG_CTRUNC;
      return;
    }
    p[i] = vfsfd;
  }
}

// Rewrites SCM_RIGHTS payloads from guest/VFS fds (what SendAncillary()
// produces: SendScmRights() copies guest fd numbers verbatim, and guest
// fds ARE VFS fds) into HOST (TS fd-table) fds, in place. Only fds backed
// by hostfs carry a host-side fd; anything else is EOPNOTSUPP.
static int OwcTranslateSendmsgFds(struct msghdr *msg) {
  struct cmsghdr *cmsg;
  struct VfsInfo *fdinfo;
  int *p;
  size_t i, n;
  for (cmsg = CMSG_FIRSTHDR(msg); cmsg; cmsg = CMSG_NXTHDR(msg, cmsg)) {
    if (cmsg->cmsg_level != SOL_SOCKET || cmsg->cmsg_type != SCM_RIGHTS) {
      return eopnotsupp();
    }
    p = (int *)CMSG_DATA(cmsg);
    n = (cmsg->cmsg_len - CMSG_LEN(0)) / sizeof(int);
    for (i = 0; i < n; ++i) {
      if (VfsGetFd(p[i], &fdinfo) == -1) return -1;  // EBADF
      if (fdinfo->device == NULL || fdinfo->device->ops != &g_hostfs.ops ||
          fdinfo->data == NULL) {
        unassert(!VfsFreeInfo(fdinfo));
        return eopnotsupp();
      }
      p[i] = ((struct HostfsInfo *)fdinfo->data)->filefd;
      unassert(!VfsFreeInfo(fdinfo));
    }
  }
  return 0;
}

ssize_t HostfsRecvmsg(struct VfsInfo *info, struct msghdr *msg, int flags) {
  struct HostfsInfo *hostinfo;
  ssize_t rc;
  size_t total, copied;
  unsigned char *buf;
  struct pollfd pfd;
  VFS_LOGF("HostfsRecvmsg(%p, %p, %i)", info, msg, flags);
  if (info == NULL || msg == NULL) return efault();
  hostinfo = (struct HostfsInfo *)info->data;
  if (!S_ISSOCK(hostinfo->mode)) {
    errno = ENOTSOCK;
    return -1;
  }
  if (hostinfo->owc_dns && hostinfo->dns_response_head) {
    struct OwcDnsResponse *r = hostinfo->dns_response_head;
    if (!r) {
      errno = EAGAIN;
      return -1;
    }
    copied = OwcCopyToIov(r->data + r->pos, r->len - r->pos, msg->msg_iov,
                          msg->msg_iovlen);
    r->pos += copied;
    if (msg->msg_name && msg->msg_namelen && r->peeraddrlen) {
      OwcCopySockaddrOut((struct sockaddr *)&r->peeraddr, r->peeraddrlen,
                         msg->msg_name, &msg->msg_namelen);
    }
    if (r->pos >= r->len) {
      hostinfo->dns_response_head = r->next;
      if (!hostinfo->dns_response_head) hostinfo->dns_response_tail = NULL;
      free(r->data);
      free(r);
    }
    return copied;
  }
#ifdef MSG_PEEK
  if (flags & MSG_PEEK) return eopnotsupp();
#endif
  if (msg->msg_control && msg->msg_controllen) {
    // Ancillary-capable path (SCM_RIGHTS): the wrapper scatters into
    // msg_iov itself and synthesizes a host cmsg with TS fds, which we
    // then rewrite into VFS fds for ReceiveAncillary().
    if ((hostinfo->owc_flags & O_NONBLOCK)
#ifdef MSG_DONTWAIT
        || (flags & MSG_DONTWAIT)
#endif
    ) {
      pfd.fd = hostinfo->filefd;
      pfd.events = POLLIN;
      pfd.revents = 0;
      if (OwcPoll(&pfd, 1, 0) == 0) return eagain();
    }
    rc = OwcSocketRecvmsg(hostinfo->filefd, msg, flags);
    if (rc != -1) {
      if (msg->msg_controllen) OwcTranslateRecvmsgFds(msg);
      return rc;
    }
    if (errno != ENOSYS && errno != EOPNOTSUPP) return -1;
    // Host backend has no recvmsg capability; degrade to a plain recv
    // with no ancillary data (the guest merely offered a control buffer).
    msg->msg_controllen = 0;
  }
  total = OwcIovTotal(msg->msg_iov, msg->msg_iovlen);
  if (!total) return 0;
  if ((hostinfo->owc_flags & O_NONBLOCK)
#ifdef MSG_DONTWAIT
      || (flags & MSG_DONTWAIT)
#endif
  ) {
    pfd.fd = hostinfo->filefd;
    pfd.events = POLLIN;
    pfd.revents = 0;
    if (OwcPoll(&pfd, 1, 0) == 0) return eagain();
  }
  if (!(buf = (unsigned char *)malloc(total))) return enomem();
  if (hostinfo->sockettype == SOCK_DGRAM) {
    unsigned char wire[OWC_SOCKADDR_IN_LEN];
    u32 wirelen = sizeof(wire);
    struct sockaddr_storage peer;
    socklen_t peerlen = 0;
    rc = OwcSocketRecvfrom(hostinfo->filefd, buf, total, flags, wire, &wirelen);
    if (rc != -1 && msg->msg_name && msg->msg_namelen) {
      OwcWireToSockaddr(wire, wirelen, &peer, &peerlen);
      OwcCopySockaddrOut((struct sockaddr *)&peer, peerlen, msg->msg_name,
                         &msg->msg_namelen);
    }
  } else {
    rc = OwcSocketRecv(hostinfo->filefd, buf, total, flags);
  }
  if (rc != -1) {
    rc = OwcCopyToIov(buf, rc, msg->msg_iov, msg->msg_iovlen);
  }
  free(buf);
  return rc;
}

ssize_t HostfsSendmsg(struct VfsInfo *info, const struct msghdr *msg,
                      int flags) {
  struct HostfsInfo *hostinfo;
  const struct sockaddr *dst;
  socklen_t dstlen;
  ssize_t rc;
  size_t total, copied;
  unsigned char *buf;
  VFS_LOGF("HostfsSendmsg(%p, %p, %i)", info, msg, flags);
  if (info == NULL || msg == NULL) return efault();
  hostinfo = (struct HostfsInfo *)info->data;
  if (!S_ISSOCK(hostinfo->mode)) {
    errno = ENOTSOCK;
    return -1;
  }
#ifdef OWC_WASM
  // Coherence-at-IPC-boundary for MAP_SHARED file mappings: a Wayland
  // client draws into its shm pool and signals commit with a socket
  // write (no msync), expecting the compositor to see the pixels.
  // Every guest socket send funnels through here (write/writev/send/
  // sendto/sendmsg on sockets), so flush tracked mappings to their
  // files first. Single empty-list check when nothing is tracked.
  OwcShmMaybeFlushForSend();
#endif
  if (msg->msg_control && msg->msg_controllen && !hostinfo->owc_dns) {
    // Ancillary path (SCM_RIGHTS): SendAncillary() built a host-format
    // cmsg whose payload is guest (= VFS) fds. Deep-copy the control
    // buffer, rewrite the fds into HOST (TS fd-table) fds, and hand the
    // whole msghdr to the sendmsg wrapper (which flattens msg_iov).
    struct msghdr newmsg;
    unsigned char *ctl;
    memcpy(&newmsg, msg, sizeof(newmsg));
    if (!(ctl = (unsigned char *)malloc(msg->msg_controllen))) {
      return enomem();
    }
    memcpy(ctl, msg->msg_control, msg->msg_controllen);
    newmsg.msg_control = ctl;
    if (OwcTranslateSendmsgFds(&newmsg) == -1) {
      free(ctl);
      return -1;
    }
    rc = OwcSocketSendmsg(hostinfo->filefd, &newmsg, flags);
    free(ctl);
    return rc;
  }
  total = OwcIovTotal(msg->msg_iov, msg->msg_iovlen);
  if (!total) return 0;
  if (!(buf = (unsigned char *)malloc(total))) return enomem();
  copied = OwcCopyFromIov(buf, total, msg->msg_iov, msg->msg_iovlen);
  if (hostinfo->owc_dns) {
    dst = msg->msg_name ? (const struct sockaddr *)msg->msg_name
                        : hostinfo->socketpeeraddr;
    dstlen = msg->msg_name ? msg->msg_namelen : hostinfo->socketpeeraddrlen;
    if (!dst) {
      free(buf);
      errno = EDESTADDRREQ;
      return -1;
    }
    if (dstlen >= sizeof(struct sockaddr_in) && dst->sa_family == AF_INET &&
        OwcNtohs(((const struct sockaddr_in *)dst)->sin_port) == 53) {
      if (OwcDnsBuildResponse(hostinfo, buf, copied, dst, dstlen) == -1) {
        free(buf);
        return -1;
      }
      free(buf);
      return copied;
    }
    {
      unsigned char wire[OWC_SOCKADDR_IN_LEN];
      if (OwcSockaddrToWire(dst, dstlen, wire) == -1) {
        free(buf);
        return -1;
      }
      rc = OwcSocketSendto(hostinfo->filefd, buf, copied, flags, wire,
                           sizeof(wire));
      free(buf);
      return rc;
    }
  }
  rc = OwcSocketSend(hostinfo->filefd, buf, copied, flags);
  free(buf);
  return rc;
}

ssize_t HostfsRecvmsgUnix(struct VfsInfo *sock, struct VfsInfo *info,
                          struct msghdr *msg, int flags) {
  (void)sock;
  (void)info;
  (void)msg;
  (void)flags;
  return enosys();
}

ssize_t HostfsSendmsgUnix(struct VfsInfo *sock, struct VfsInfo *info,
                          const struct msghdr *msg, int flags) {
  (void)sock;
  (void)info;
  (void)msg;
  (void)flags;
  return enosys();
}

int HostfsGetsockopt(struct VfsInfo *info, int level, int optname,
                     void *optval, socklen_t *optlen) {
  int val = 0;
  struct HostfsInfo *hostinfo;
  if (info == NULL || optval == NULL || optlen == NULL) return efault();
  hostinfo = (struct HostfsInfo *)info->data;
  if (!S_ISSOCK(hostinfo->mode)) {
    errno = ENOTSOCK;
    return -1;
  }
  if (level == SOL_SOCKET && optname == SO_TYPE) {
    val = hostinfo->sockettype;
  } else if (level == SOL_SOCKET && optname == SO_ERROR) {
    val = hostinfo->socket_error;
    hostinfo->socket_error = 0;
  } else if ((level == SOL_SOCKET &&
              (optname == SO_REUSEADDR || optname == SO_RCVTIMEO ||
               optname == SO_SNDTIMEO)) ||
#ifdef TCP_NODELAY
             (level == IPPROTO_TCP && optname == TCP_NODELAY)
#else
             0
#endif
  ) {
    val = 0;
  } else {
    return eopnotsupp();
  }
  memcpy(optval, &val, MIN(*optlen, (socklen_t)sizeof(val)));
  *optlen = sizeof(val);
  return 0;
}

int HostfsSetsockopt(struct VfsInfo *info, int level, int optname,
                     const void *optval, socklen_t optlen) {
  (void)optval;
  (void)optlen;
  struct HostfsInfo *hostinfo;
  if (info == NULL) return efault();
  hostinfo = (struct HostfsInfo *)info->data;
  if (!S_ISSOCK(hostinfo->mode)) {
    errno = ENOTSOCK;
    return -1;
  }
  if ((level == SOL_SOCKET &&
       (optname == SO_REUSEADDR || optname == SO_RCVTIMEO ||
        optname == SO_SNDTIMEO || optname == SO_ERROR)) ||
#ifdef TCP_NODELAY
      (level == IPPROTO_TCP && optname == TCP_NODELAY)
#else
      0
#endif
  ) {
    return 0;
  }
  return eopnotsupp();
}

int HostfsGetsockname(struct VfsInfo *info, struct sockaddr *addr,
                      socklen_t *addrlen) {
  struct HostfsInfo *hostinfo;
  struct sockaddr_in any;
  if (info == NULL || addr == NULL || addrlen == NULL) return efault();
  hostinfo = (struct HostfsInfo *)info->data;
  if (!S_ISSOCK(hostinfo->mode)) {
    errno = ENOTSOCK;
    return -1;
  }
  if (hostinfo->socketaddr) {
    return OwcCopySockaddrOut(hostinfo->socketaddr, hostinfo->socketaddrlen,
                              addr, addrlen);
  }
  memset(&any, 0, sizeof(any));
  any.sin_family = hostinfo->socketfamily ? hostinfo->socketfamily : AF_INET;
  return OwcCopySockaddrOut((struct sockaddr *)&any, sizeof(any), addr, addrlen);
}

int HostfsGetpeername(struct VfsInfo *info, struct sockaddr *addr,
                      socklen_t *addrlen) {
  struct HostfsInfo *hostinfo;
  if (info == NULL || addr == NULL || addrlen == NULL) return efault();
  hostinfo = (struct HostfsInfo *)info->data;
  if (!S_ISSOCK(hostinfo->mode)) {
    errno = ENOTSOCK;
    return -1;
  }
  if (!hostinfo->socketpeeraddr) {
    errno = ENOTCONN;
    return -1;
  }
  return OwcCopySockaddrOut(hostinfo->socketpeeraddr,
                            hostinfo->socketpeeraddrlen, addr, addrlen);
}

#else

int HostfsBind(struct VfsInfo *info, const struct sockaddr *addr,
               socklen_t addrlen) {
  struct HostfsInfo *hostinfo;
  struct sockaddr_un *hostun;
  struct stat st;
  char hostpath[VFS_PATH_MAX];
  size_t len;
  int ret;
  VFS_LOGF("HostfsBind(%p, %p, %i)", info, addr, addrlen);
  if (info == NULL || addr == NULL) {
    return efault();
  }
  hostinfo = (struct HostfsInfo *)info->data;
  if (addr->sa_family != AF_UNIX) {
    ret = bind(hostinfo->filefd, addr, addrlen);
    if (ret == 0) {
      hostinfo->socketfamily = addr->sa_family;
    }
  } else {
    if (HostfsGetHostPath(info, hostpath) == -1) {
      ret = -1;
    } else {
      len = strlen(hostpath) + 1 + offsetof(struct sockaddr_un, sun_path);
      hostun = (struct sockaddr_un *)malloc(len);
      if (hostun == NULL) {
        ret = -1;
      } else {
        hostun->sun_family = AF_UNIX;
        strcpy(hostun->sun_path, hostpath);
        ret = bind(hostinfo->filefd, (struct sockaddr *)hostun, len);
        if (ret == 0) {
          hostinfo->socketfamily = AF_UNIX;
          unassert(!fstat(hostinfo->filefd, &st));
          info->dev = info->parent->dev;
          info->ino = HostfsHash(st.st_dev, (const char *)&st.st_ino,
                                 sizeof(st.st_ino));
          info->mode = st.st_mode;
          hostinfo->socketaddr = (struct sockaddr *)malloc(addrlen);
          if (hostinfo->socketaddr != NULL) {
            memcpy(hostinfo->socketaddr, addr, addrlen);
            hostinfo->socketaddrlen = addrlen;
          }
        }
        free(hostun);
      }
    }
  }
  return ret;
}

int HostfsConnect(struct VfsInfo *info, const struct sockaddr *addr,
                  socklen_t addrlen) {
  struct HostfsInfo *hostinfo;
  int ret;
  VFS_LOGF("HostfsConnect(%p, %p, %i)", info, addr, addrlen);
  if (info == NULL || addr == NULL) {
    return efault();
  }
  hostinfo = (struct HostfsInfo *)info->data;
  ret = connect(hostinfo->filefd, addr, addrlen);
  if (ret == 0) {
    hostinfo->socketfamily = addr->sa_family;
  }
  return ret;
}

int HostfsConnectUnix(struct VfsInfo *sock, struct VfsInfo *info,
                      const struct sockaddr_un *addr, socklen_t addrlen) {
  struct HostfsInfo *hostinfo;
  struct sockaddr_un *hostun;
  socklen_t hostlen;
  char hostpath[VFS_PATH_MAX];
  size_t hostpathlen;
  int ret;
  VFS_LOGF("HostfsConnectUnix(%p, %p, %p, %i)", sock, info, addr, addrlen);
  if (sock == NULL || info == NULL || addr == NULL) {
    return efault();
  }
  hostinfo = (struct HostfsInfo *)info->data;
  if (HostfsGetHostPath(sock, hostpath) == -1) {
    return -1;
  }
  hostpathlen = strlen(hostpath);
  hostlen = hostpathlen + 1 + offsetof(struct sockaddr_un, sun_path);
  hostun = (struct sockaddr_un *)malloc(hostlen);
  if (hostun == NULL) {
    return enomem();
  }
  hostun->sun_family = AF_UNIX;
  memcpy(hostun->sun_path, hostpath, hostpathlen + 1);
  ret = connect(hostinfo->filefd, (struct sockaddr *)hostun, hostlen);
  free(hostun);
  if (ret != -1) {
    hostinfo->socketpeeraddr = (struct sockaddr *)malloc(addrlen);
    if (hostinfo->socketpeeraddr != NULL) {
      memcpy(hostinfo->socketpeeraddr, addr, addrlen);
      hostinfo->socketpeeraddrlen = addrlen;
    }
  }
  return ret;
}

int HostfsAccept(struct VfsInfo *info, struct sockaddr *addr,
                 socklen_t *addrlen, struct VfsInfo **output) {
  struct HostfsInfo *hostinfo, *newhostinfo;
  int ret;
  VFS_LOGF("HostfsAccept(%p, %p, %p)", info, addr, addrlen);
  if (info == NULL || output == NULL) {
    return efault();
  }
  hostinfo = (struct HostfsInfo *)info->data;
  if (HostfsCreateInfo(&newhostinfo) == -1) {
    return -1;
  }
  if (VfsCreateInfo(output) == -1) {
    unassert(!HostfsFreeInfo(newhostinfo));
    return -1;
  }
  (*output)->data = newhostinfo;
  unassert(!VfsAcquireDevice(info->device, &(*output)->device));
  ret = accept(hostinfo->filefd, addr, addrlen);
  if (ret != -1) {
    newhostinfo->filefd = ret;
    newhostinfo->socketfamily = hostinfo->socketfamily;
    (*output)->ino = info->ino;
    (*output)->dev = info->dev;
    (*output)->mode = info->mode;
    unassert(!VfsFreeInfo((*output)->parent));
    unassert(!VfsAcquireInfo(info->parent, &(*output)->parent));
    (*output)->refcount = 1;
    ret = 0;
  } else {
    unassert(!VfsFreeInfo(*output));
  }
  return ret;
}

int HostfsListen(struct VfsInfo *info, int backlog) {
  struct HostfsInfo *hostinfo;
  VFS_LOGF("HostfsListen(%p, %i)", info, backlog);
  if (info == NULL) {
    return efault();
  }
  hostinfo = (struct HostfsInfo *)info->data;
  return listen(hostinfo->filefd, backlog);
}

int HostfsShutdown(struct VfsInfo *info, int how) {
  struct HostfsInfo *hostinfo;
  VFS_LOGF("HostfsShutdown(%p, %i)", info, how);
  if (info == NULL) {
    return efault();
  }
  hostinfo = (struct HostfsInfo *)info->data;
  return shutdown(hostinfo->filefd, how);
}

ssize_t HostfsRecvmsg(struct VfsInfo *info, struct msghdr *msg, int flags) {
  struct HostfsInfo *hostinfo;
  VFS_LOGF("HostfsRecvmsg(%p, %p, %i)", info, msg, flags);
  if (info == NULL || msg == NULL) {
    return efault();
  }
  hostinfo = (struct HostfsInfo *)info->data;
  return recvmsg(hostinfo->filefd, msg, flags);
}

ssize_t HostfsSendmsg(struct VfsInfo *info, const struct msghdr *msg,
                      int flags) {
  struct HostfsInfo *hostinfo;
  VFS_LOGF("HostfsSendmsg(%p, %p, %i)", info, msg, flags);
  if (info == NULL || msg == NULL) {
    return efault();
  }
  hostinfo = (struct HostfsInfo *)info->data;
  return sendmsg(hostinfo->filefd, msg, flags);
}

ssize_t HostfsRecvmsgUnix(struct VfsInfo *sock, struct VfsInfo *info,
                          struct msghdr *msg, int flags) {
  struct HostfsInfo *hostinfo;
  struct sockaddr_un *hostun, *oldun;
  socklen_t hostlen, oldlen;
  char hostpath[VFS_PATH_MAX];
  size_t hostpathlen;
  int ret;
  VFS_LOGF("HostfsRecvmsgUnix(%p, %p, %p, %i)", sock, info, msg, flags);
  if (sock == NULL || info == NULL || msg == NULL) {
    return efault();
  }
  hostinfo = (struct HostfsInfo *)info->data;
  if (HostfsGetHostPath(sock, hostpath) == -1) {
    return -1;
  }
  hostpathlen = strlen(hostpath);
  hostlen = hostpathlen + 1 + offsetof(struct sockaddr_un, sun_path);
  hostun = (struct sockaddr_un *)malloc(hostlen);
  if (hostun == NULL) {
    return enomem();
  }
  hostun->sun_family = AF_UNIX;
  memcpy(hostun->sun_path, hostpath, hostpathlen + 1);
  oldun = (struct sockaddr_un *)msg->msg_name;
  oldlen = msg->msg_namelen;
  msg->msg_name = hostun;
  msg->msg_namelen = hostlen;
  ret = recvmsg(hostinfo->filefd, msg, flags);
  free(hostun);
  msg->msg_name = oldun;
  msg->msg_namelen = oldlen;
  return ret;
}

ssize_t HostfsSendmsgUnix(struct VfsInfo *sock, struct VfsInfo *info,
                          const struct msghdr *msg, int flags) {
  struct HostfsInfo *hostinfo;
  struct msghdr newmsg;
  struct sockaddr_un *hostun;
  socklen_t hostlen;
  char hostpath[VFS_PATH_MAX];
  size_t hostpathlen;
  int ret;
  VFS_LOGF("HostfsSendmsgUnix(%p, %p, %p, %i)", sock, info, msg, flags);
  if (sock == NULL || info == NULL || msg == NULL) {
    return efault();
  }
  hostinfo = (struct HostfsInfo *)info->data;
  if (HostfsGetHostPath(sock, hostpath) == -1) {
    return -1;
  }
  hostpathlen = strlen(hostpath);
  hostlen = hostpathlen + 1 + offsetof(struct sockaddr_un, sun_path);
  hostun = (struct sockaddr_un *)malloc(hostlen);
  if (hostun == NULL) {
    return enomem();
  }
  hostun->sun_family = AF_UNIX;
  memcpy(hostun->sun_path, hostpath, hostpathlen + 1);
  memcpy(&newmsg, msg, sizeof(struct msghdr));
  newmsg.msg_name = hostun;
  newmsg.msg_namelen = hostlen;
  ret = sendmsg(hostinfo->filefd, &newmsg, flags);
  free(hostun);
  return ret;
}

int HostfsGetsockopt(struct VfsInfo *info, int level, int optname, void *optval,
                     socklen_t *optlen) {
  struct HostfsInfo *hostinfo;
  VFS_LOGF("HostfsGetsockopt(%p, %i, %i, %p, %p)", info, level, optname, optval,
           optlen);
  if (info == NULL || optval == NULL || optlen == NULL) {
    return efault();
  }
  hostinfo = (struct HostfsInfo *)info->data;
  return getsockopt(hostinfo->filefd, level, optname, optval, optlen);
}

int HostfsSetsockopt(struct VfsInfo *info, int level, int optname,
                     const void *optval, socklen_t optlen) {
  struct HostfsInfo *hostinfo;
  VFS_LOGF("HostfsSetsockopt(%p, %i, %i, %p, %i)", info, level, optname, optval,
           optlen);
  if (info == NULL || optval == NULL) {
    return efault();
  }
  hostinfo = (struct HostfsInfo *)info->data;
  return setsockopt(hostinfo->filefd, level, optname, optval, optlen);
}

int HostfsGetsockname(struct VfsInfo *info, struct sockaddr *addr,
                      socklen_t *addrlen) {
  struct HostfsInfo *hostinfo;
  struct sockaddr_un *un;
  char *path;
  VFS_LOGF("HostfsGetsockname(%p, %p, %p)", info, addr, addrlen);
  if (info == NULL || addr == NULL || addrlen == NULL) {
    return efault();
  }
  hostinfo = (struct HostfsInfo *)info->data;
  if (hostinfo->socketfamily != AF_UNIX) {
    return getsockname(hostinfo->filefd, addr, addrlen);
  }
  if (hostinfo->socketaddr) {
    memcpy(addr, hostinfo->socketaddr, MIN(*addrlen, hostinfo->socketaddrlen));
    *addrlen = hostinfo->socketaddrlen;
  } else {
    if (info->parent == NULL) {
      return getsockname(hostinfo->filefd, addr, addrlen);
    }
    un = (struct sockaddr_un *)addr;
    if (VfsPathBuildFull(info, NULL, &path) == -1) {
      return -1;
    }
    un->sun_family = AF_UNIX;
    strncpy(un->sun_path, path,
            *addrlen - offsetof(struct sockaddr_un, sun_path));
    *addrlen = strlen(path) + offsetof(struct sockaddr_un, sun_path);
  }
  return 0;
}

int HostfsGetpeername(struct VfsInfo *info, struct sockaddr *addr,
                      socklen_t *addrlen) {
  struct HostfsInfo *hostinfo;
  struct sockaddr_un *hostun;
  socklen_t hostlen = sizeof(*hostun);
  char *s;
  VFS_LOGF("HostfsGetpeername(%p, %p, %p)", info, addr, addrlen);
  if (info == NULL || addr == NULL || addrlen == NULL) {
    return efault();
  }
  hostinfo = (struct HostfsInfo *)info->data;
  if (hostinfo->socketfamily != AF_UNIX) {
    return getpeername(hostinfo->filefd, addr, addrlen);
  } else {
    if (hostinfo->socketpeeraddr) {
      memcpy(addr, hostinfo->socketpeeraddr,
             MIN(*addrlen, hostinfo->socketpeeraddrlen));
      *addrlen = hostinfo->socketpeeraddrlen;
      return 0;
    }
    hostun = (struct sockaddr_un *)malloc(hostlen + 1);
    if (hostun == NULL) {
      return enomem();
    }
    memset(hostun, 0, hostlen + 1);
    if (getpeername(hostinfo->filefd, (struct sockaddr *)hostun, &hostlen) ==
        -1) {
      return -1;
    } else {
      // As we don't manage the socket connections, this is the best we can do.
      // For relative names we don't know where it's relative from, and for
      // absolute names we don't know which device it lives on.
      // VFS_SYSTEM_ROOT_MOUNT may have been unmounted by the user.
      if (hostun->sun_path[0] == '/') {
        s = (char *)malloc(sizeof(VFS_SYSTEM_ROOT_MOUNT) + hostlen -
                           offsetof(struct sockaddr_un, sun_path));
        if (s == NULL) {
          free(hostun);
          return enomem();
        }
        strcpy(s, VFS_SYSTEM_ROOT_MOUNT);
        strncat(s, hostun->sun_path,
                hostlen - offsetof(struct sockaddr_un, sun_path));
        addr->sa_family = AF_UNIX;
        strncpy(addr->sa_data, s,
                *addrlen - offsetof(struct sockaddr_un, sun_path));
        *addrlen = strlen(s) + offsetof(struct sockaddr_un, sun_path);
        free(s);
      } else {
        // This also includes abstract names, where sun_path[0] == '\0'.
        addr->sa_family = AF_UNIX;
        strncpy(addr->sa_data, hostun->sun_path,
                *addrlen - offsetof(struct sockaddr_un, sun_path));
        *addrlen =
            strlen(hostun->sun_path) + offsetof(struct sockaddr_un, sun_path);
      }
      free(hostun);
      return 0;
    }
  }
}

#endif /* OWC_WASM */

int HostfsRename(struct VfsInfo *oldinfo, const char *oldname,
                 struct VfsInfo *newinfo, const char *newname) {
  int oldhostfd, newhostfd;
  char oldhostname[VFS_PATH_MAX], newhostname[VFS_PATH_MAX];
  VFS_LOGF("HostfsRename(%p, %s, %p, %s)", oldinfo, oldname, newinfo, newname);
  if (HostfsGetOptimalDirFdName(oldinfo, oldname, &oldhostfd, oldhostname) ==
      -1) {
    return -1;
  }
  if (HostfsGetOptimalDirFdName(newinfo, newname, &newhostfd, newhostname) ==
      -1) {
    unassert(!close(oldhostfd));
    return -1;
  }
  return renameat(oldhostfd, oldhostname, newhostfd, newhostname);
}

int HostfsUtime(struct VfsInfo *info, const char *name,
                const struct timespec times[2], int flags) {
  int hostfd;
  char hostname[VFS_PATH_MAX];
  VFS_LOGF("HostfsUtime(%p, %s, %p, %d)", info, name, times, flags);
  if (HostfsGetOptimalDirFdName(info, name, &hostfd, hostname) == -1) {
    return -1;
  }
  return utimensat(hostfd, hostname, times, flags);
}

int HostfsFutime(struct VfsInfo *info, const struct timespec times[2]) {
  struct HostfsInfo *hostinfo;
  VFS_LOGF("HostfsFutime(%p, %p)", info, times);
  if (info == NULL) {
    return efault();
  }
  hostinfo = (struct HostfsInfo *)info->data;
  if (futimens(hostinfo->filefd, times) == -1) {
    return -1;
  }
  return 0;
}

int HostfsSymlink(const char *target, struct VfsInfo *info, const char *name) {
  int hostfd;
  char hostname[VFS_PATH_MAX];
  VFS_LOGF("HostfsSymlink(%s, %p, %s)", target, info, name);
  if (HostfsGetOptimalDirFdName(info, name, &hostfd, hostname) == -1) {
    return -1;
  }
  return symlinkat(target, hostfd, hostname);
}

void *HostfsMmap(struct VfsInfo *info, void *addr, size_t len, int prot,
                 int flags, off_t offset) {
#ifdef OWC_WASM
  void *ret;
  size_t done = 0;
  struct HostfsInfo *hostinfo;
  (void)addr;
  (void)prot;
  (void)flags;
  if (info == NULL) {
    efault();
    return MAP_FAILED;
  }
  if (posix_memalign(&ret, 16, len)) {
    errno = ENOMEM;
    return MAP_FAILED;
  }
  hostinfo = (struct HostfsInfo *)info->data;
  while (done < len) {
    ssize_t got = pread(hostinfo->filefd, (char *)ret + done, len - done,
                        offset + done);
    if (got == -1) {
      free(ret);
      return MAP_FAILED;
    }
    if (!got) break;
    done += got;
  }
  if (done < len) memset((char *)ret + done, 0, len - done);
  return ret;
#else
#ifdef __CYGWIN__
  struct stat st;
#endif
  void *ret;
  int fd;
  VFS_LOGF("HostfsMmap(%p, %p, %zu, %d, %d, %zd)", info, addr, len, prot, flags,
           offset);
  if (info == NULL) {
    efault();
    return MAP_FAILED;
  }
  fd = ((struct HostfsInfo *)info->data)->filefd;
#ifdef __CYGWIN__
  if (fstat(fd, &st) != -1) {
    if (offset >= st.st_size) {
      // Cygwin doesn't like mapping files with offset past the end.
      fd = -1;
      flags |= MAP_ANONYMOUS;
      offset = 0;
    }
  }
#endif
  ret = mmap(addr, len, prot, flags, fd, offset);
  VFS_LOGF("mmap(%p, %zu, %d, %d, %d, %zd) -> %p", addr, len, prot, flags, fd,
           offset, ret);
  return ret;
#endif
}

int HostfsMunmap(struct VfsInfo *info, void *addr, size_t len) {
  VFS_LOGF("HostfsMunmap(%p, %p, %zu)", info, addr, len);
#ifdef OWC_WASM
  (void)info;
  (void)len;
  free(addr);
  return 0;
#endif
  // Do nothing. The host should handle all the cleanup.
  return 0;
}

int HostfsMprotect(struct VfsInfo *info, void *addr, size_t len, int prot) {
  VFS_LOGF("HostfsMprotect(%p, %p, %zu, %d)", info, addr, len, prot);
  // Do nothing, as the host should handle the protection details.
  return 0;
}

int HostfsMsync(struct VfsInfo *info, void *addr, size_t len, int flags) {
  VFS_LOGF("HostfsMsync(%p, %p, %zu, %d)", info, addr, len, flags);
  // Do nothing, as the host should handle the syncing.
  return 0;
}

int HostfsTcgetattr(struct VfsInfo *info, struct termios *termios) {
  struct HostfsInfo *hostinfo;
  VFS_LOGF("HostfsTcgetattr(%p, %p)", info, termios);
  if (info == NULL || termios == NULL) {
    return efault();
  }
  hostinfo = (struct HostfsInfo *)info->data;
  return tcgetattr(hostinfo->filefd, termios);
}

int HostfsTcsetattr(struct VfsInfo *info, int optional_actions,
                    const struct termios *termios) {
  struct HostfsInfo *hostinfo;
  VFS_LOGF("HostfsTcsetattr(%p, %d, %p)", info, optional_actions, termios);
  if (info == NULL || termios == NULL) {
    return efault();
  }
  hostinfo = (struct HostfsInfo *)info->data;
  return tcsetattr(hostinfo->filefd, optional_actions, termios);
}

int HostfsTcflush(struct VfsInfo *info, int queue_selector) {
  struct HostfsInfo *hostinfo;
  VFS_LOGF("HostfsTcflush(%p, %d)", info, queue_selector);
  if (info == NULL) {
    return efault();
  }
  hostinfo = (struct HostfsInfo *)info->data;
  return tcflush(hostinfo->filefd, queue_selector);
}

int HostfsTcdrain(struct VfsInfo *info) {
  struct HostfsInfo *hostinfo;
  VFS_LOGF("HostfsTcdrain(%p)", info);
  if (info == NULL) {
    return efault();
  }
  hostinfo = (struct HostfsInfo *)info->data;
  return tcdrain(hostinfo->filefd);
}

int HostfsTcsendbreak(struct VfsInfo *info, int duration) {
  struct HostfsInfo *hostinfo;
  VFS_LOGF("HostfsTcsendbreak(%p, %d)", info, duration);
  if (info == NULL) {
    return efault();
  }
  hostinfo = (struct HostfsInfo *)info->data;
  return tcsendbreak(hostinfo->filefd, duration);
}

int HostfsTcflow(struct VfsInfo *info, int action) {
  struct HostfsInfo *hostinfo;
  VFS_LOGF("HostfsTcflow(%p, %d)", info, action);
  if (info == NULL) {
    return efault();
  }
  hostinfo = (struct HostfsInfo *)info->data;
  return tcflow(hostinfo->filefd, action);
}

pid_t HostfsTcgetsid(struct VfsInfo *info) {
  struct HostfsInfo *hostinfo;
  VFS_LOGF("HostfsTcgetsid(%p)", info);
  if (info == NULL) {
    return efault();
  }
  hostinfo = (struct HostfsInfo *)info->data;
  return tcgetsid(hostinfo->filefd);
}

pid_t HostfsTcgetpgrp(struct VfsInfo *info) {
  struct HostfsInfo *hostinfo;
  VFS_LOGF("HostfsTcgetpgrp(%p)", info);
  if (info == NULL) {
    return efault();
  }
  hostinfo = (struct HostfsInfo *)info->data;
  return tcgetpgrp(hostinfo->filefd);
}

int HostfsTcsetpgrp(struct VfsInfo *info, pid_t pgrp) {
  struct HostfsInfo *hostinfo;
  VFS_LOGF("HostfsTcsetpgrp(%p, %d)", info, pgrp);
  if (info == NULL) {
    return efault();
  }
  hostinfo = (struct HostfsInfo *)info->data;
  return tcsetpgrp(hostinfo->filefd, pgrp);
}

#ifdef HAVE_SOCKATMARK
int HostfsSockatmark(struct VfsInfo *info) {
  struct HostfsInfo *hostinfo;
  VFS_LOGF("HostfsSockatmark(%p)", info);
  if (info == NULL) {
    return efault();
  }
  hostinfo = (struct HostfsInfo *)info->data;
  return sockatmark(hostinfo->filefd);
}
#endif

int HostfsPipe(struct VfsInfo *infos[2]) {
  int i;
  int fds[2];
  VFS_LOGF("HostfsPipe(%p)", infos);
  if (infos == NULL) {
    return efault();
  }
  fds[0] = fds[1] = -1;
  infos[0] = infos[1] = NULL;
  if (pipe(fds) == -1) {
    return -1;
  }
  for (i = 0; i < 2; ++i) {
    if (HostfsWrapFd(fds[i], false, &infos[i]) == -1) {
      goto cleananddie;
    }
  }
  return 0;
cleananddie:
  for (i = 0; i < 2; ++i) {
    if (infos[i] != NULL) {
      unassert(!VfsFreeInfo(infos[i]));
    } else if (fds[i] != -1) {
      unassert(!close(fds[i]));
    }
  }
  return -1;
}

// TODO(trungnt): pipe2() should be polyfilled not partially disabled
#ifdef HAVE_PIPE2
int HostfsPipe2(struct VfsInfo *infos[2], int flags) {
  int i;
  int fds[2];
  VFS_LOGF("HostfsPipe2(%p, %d)", infos, flags);
  if (infos == NULL) {
    return efault();
  }
  fds[0] = fds[1] = -1;
  infos[0] = infos[1] = NULL;
  if (pipe2(fds, flags) == -1) {
    return -1;
  }
  for (i = 0; i < 2; ++i) {
    if (HostfsWrapFd(fds[i], false, &infos[i]) == -1) {
      goto cleananddie;
    }
  }
  return 0;
cleananddie:
  for (i = 0; i < 2; ++i) {
    if (infos[i] != NULL) {
      unassert(!VfsFreeInfo(infos[i]));
    } else if (fds[i] != -1) {
      unassert(!close(fds[i]));
    }
  }
  return -1;
}
#endif

#ifdef OWC_WASM

int HostfsSocket(int domain, int type, int protocol, struct VfsInfo **output) {
  int fd = -1;
  struct HostfsInfo *hostinfo = NULL;
  VFS_LOGF("HostfsSocket(%d, %d, %d, %p)", domain, type, protocol, output);
  if (output == NULL) return efault();
  *output = NULL;
  if (domain != AF_INET && domain != AF_INET6 && domain != AF_UNIX) {
    errno = EAFNOSUPPORT;
    return -1;
  }
  if (domain == AF_UNIX) {
    // Stream unix sockets route through the host socket backend like inet
    // ones (the TS side speaks Linux sockaddr_un). Datagram unix sockets
    // are not supported.
    if (type != SOCK_STREAM || protocol != 0) {
      errno = EPROTONOSUPPORT;
      return -1;
    }
    fd = OwcSocketOpen(OwcLinuxSocketFamily(domain), OwcLinuxSocketType(type),
                       0);
    if (fd == -1) return -1;
  } else if (type == SOCK_DGRAM && (protocol == 0 || protocol == IPPROTO_UDP)) {
    fd = OwcSocketOpen(OwcLinuxSocketFamily(domain), OwcLinuxSocketType(type),
                       OwcLinuxSocketProtocol(protocol));
    if (fd == -1) return -1;
  } else if (type == SOCK_STREAM && (protocol == 0 || protocol == IPPROTO_TCP)) {
    fd = OwcSocketOpen(OwcLinuxSocketFamily(domain), OwcLinuxSocketType(type),
                       OwcLinuxSocketProtocol(protocol));
    if (fd == -1) return -1;
  } else {
    errno = EPROTONOSUPPORT;
    return -1;
  }
  if (HostfsCreateInfo(&hostinfo) == -1) goto cleananddie;
  if (VfsCreateInfo(output) == -1) goto cleananddie;
  hostinfo->filefd = fd;
  hostinfo->mode = S_IFSOCK | 0600;
  hostinfo->socketfamily = domain;
  hostinfo->sockettype = type;
  hostinfo->socketprotocol = protocol;
  hostinfo->owc_dns = type == SOCK_DGRAM;
  (*output)->data = hostinfo;
  (*output)->dev = -1;
  (*output)->ino = fd >= 0 ? fd : 1;
  (*output)->mode = hostinfo->mode;
  (*output)->refcount = 1;
  unassert(!VfsAcquireDevice(&g_anondevice, &(*output)->device));
  return 0;
cleananddie:
  if (fd != -1) OwcSocketClose(fd);
  if (*output) {
    unassert(!VfsFreeInfo(*output));
  } else {
    unassert(!HostfsFreeInfo(hostinfo));
  }
  return -1;
}

int HostfsSocketpair(int domain, int type, int protocol,
                     struct VfsInfo *infos[2]) {
  int i;
  int fds[2];
  struct HostfsInfo *hostinfo;
  VFS_LOGF("HostfsSocketpair(%d, %d, %d, %p)", domain, type, protocol, infos);
  if (infos == NULL) return efault();
  infos[0] = infos[1] = NULL;
  if (domain != AF_UNIX) {
    // Linux only supports socketpair(2) for AF_UNIX.
    errno = EOPNOTSUPP;
    return -1;
  }
  if (type != SOCK_STREAM || protocol != 0) {
    // Datagram/seqpacket unix pairs are not supported by the host backend
    // (same restriction as HostfsSocket for AF_UNIX).
    errno = EPROTONOSUPPORT;
    return -1;
  }
  if (OwcSocketPair(OwcLinuxSocketFamily(domain), OwcLinuxSocketType(type), 0,
                    fds) == -1) {
    return -1;
  }
  for (i = 0; i < 2; ++i) {
    hostinfo = NULL;
    if (HostfsCreateInfo(&hostinfo) == -1) goto cleananddie;
    if (VfsCreateInfo(&infos[i]) == -1) {
      unassert(!HostfsFreeInfo(hostinfo));
      goto cleananddie;
    }
    hostinfo->filefd = fds[i];
    hostinfo->mode = S_IFSOCK | 0600;
    hostinfo->socketfamily = domain;
    hostinfo->sockettype = type;
    hostinfo->socketprotocol = protocol;
    infos[i]->data = hostinfo;
    infos[i]->dev = -1;
    infos[i]->ino = fds[i] >= 0 ? fds[i] : 1;
    infos[i]->mode = hostinfo->mode;
    infos[i]->refcount = 1;
    unassert(!VfsAcquireDevice(&g_anondevice, &infos[i]->device));
    fds[i] = -1;  // now owned by infos[i]
  }
  return 0;
cleananddie:
  for (i = 0; i < 2; ++i) {
    if (infos[i] != NULL) {
      unassert(!VfsFreeInfo(infos[i]));
      infos[i] = NULL;
    } else if (fds[i] != -1) {
      OwcSocketClose(fds[i]);
    }
  }
  return -1;
}

#else

int HostfsSocket(int domain, int type, int protocol, struct VfsInfo **output) {
  int fd;
  VFS_LOGF("HostfsSocket(%d, %d, %d, %p)", domain, type, protocol, output);
  if (output == NULL) {
    return efault();
  }
  fd = -1;
  *output = NULL;
  fd = socket(domain, type, protocol);
  if (fd == -1) {
    goto cleananddie;
  }
  if (HostfsWrapFd(fd, false, output) == -1) {
    goto cleananddie;
  }
  ((struct HostfsInfo *)(*output)->data)->socketfamily = domain;
  return 0;
cleananddie:
  if (*output != NULL) {
    unassert(!VfsFreeInfo(*output));
  } else if (fd != -1) {
    unassert(!close(fd));
  }
  return -1;
}

int HostfsSocketpair(int domain, int type, int protocol,
                     struct VfsInfo *infos[2]) {
  int i;
  int fds[2];
  VFS_LOGF("HostfsSocketpair(%d, %d, %d, %p)", domain, type, protocol, infos);
  if (infos == NULL) {
    return efault();
  }
  fds[0] = fds[1] = -1;
  infos[0] = infos[1] = NULL;
  if (socketpair(domain, type, protocol, fds) == -1) {
    return -1;
  }
  for (i = 0; i < 2; ++i) {
    if (HostfsWrapFd(fds[i], false, &infos[i]) == -1) {
      goto cleananddie;
    }
    ((struct HostfsInfo *)infos[i]->data)->socketfamily = domain;
  }
  return 0;
cleananddie:
  for (i = 0; i < 2; ++i) {
    if (infos[i] != NULL) {
      unassert(!VfsFreeInfo(infos[i]));
    } else if (fds[i] != -1) {
      unassert(!close(fds[i]));
    }
  }
  return -1;
}

#endif /* OWC_WASM */

int HostfsFexecve(struct VfsInfo *info, char *const *argv, char *const *envp) {
#ifndef HAVE_FEXECVE
  char path[VFS_PATH_MAX];
#endif
  VFS_LOGF("HostfsFexecve(%p, %p, %p)", info, argv, envp);
#ifdef HAVE_FEXECVE
  if (info == NULL) {
    return efault();
  }
  struct HostfsInfo *hostinfo;
  hostinfo = (struct HostfsInfo *)info->data;
  return fexecve(hostinfo->filefd, argv, envp);
#else
  if (HostfsGetHostPath(info, path) == -1) {
    return -1;
  }
  return execve(path, argv, envp);
#endif
}

struct VfsDevice g_anondevice = {
    .mounts = NULL,
    .ops = &g_hostfs.ops,
    .data = NULL,
    .dev = -1u,
    .refcount = 1u,
};

int HostfsWrapFd(int fd, bool dodup, struct VfsInfo **output) {
  struct stat st;
  struct HostfsInfo *hostinfo;
  VFS_LOGF("HostfsWrapFd(%d, %p)", fd, output);
  if (output == NULL) {
    return efault();
  }
  hostinfo = NULL;
  *output = NULL;
  if (dodup) {
    fd = dup(fd);
    if (fd == -1) {
      return -1;
    }
  }
#ifdef OWC_WASM
  if (HostfsFstatOrPipe(fd, &st) == -1) {
#else
  if (fstat(fd, &st) == -1) {
#endif
    goto cleananddie;
  }
  if (HostfsCreateInfo(&hostinfo) == -1) {
    goto cleananddie;
  }
  hostinfo->filefd = fd;
  hostinfo->mode = st.st_mode;
  if (VfsCreateInfo(output) == -1) {
    goto cleananddie;
  }
  (*output)->data = hostinfo;
  (*output)->parent = NULL;
  (*output)->dev = -1;
  (*output)->ino =
      HostfsHash(st.st_dev, (const char *)&st.st_ino, sizeof(st.st_ino));
  (*output)->mode = st.st_mode;
  (*output)->refcount = 1;
  unassert(!VfsAcquireDevice(&g_anondevice, &(*output)->device));
  return 0;
cleananddie:
  if (*output != NULL) {
    unassert(!VfsFreeInfo(*output));
  } else if (hostinfo != NULL) {
    unassert(!HostfsFreeInfo(hostinfo));
  } else if (dodup && fd != -1) {
    unassert(!close(fd));
  }
  return -1;
}

struct VfsSystem g_hostfs = {.name = "hostfs",
                             .nodev = true,
                             .ops = {
                                 .Init = HostfsInit,
                                 .Freeinfo = HostfsFreeInfo,
                                 .Freedevice = HostfsFreeDevice,
                                 .Readmountentry = HostfsReadmountentry,
                                 .Finddir = HostfsFinddir,
                                 .Traverse = HostfsTraverse,
                                 .Readlink = HostfsReadlink,
                                 .Mkdir = HostfsMkdir,
                                 .Mkfifo = HostfsMkfifo,
                                 .Open = HostfsOpen,
                                 .Access = HostfsAccess,
                                 .Stat = HostfsStat,
                                 .Fstat = HostfsFstat,
                                 .Chmod = HostfsChmod,
                                 .Fchmod = HostfsFchmod,
                                 .Chown = HostfsChown,
                                 .Fchown = HostfsFchown,
                                 .Ftruncate = HostfsFtruncate,
                                 .Close = HostfsClose,
                                 .Link = HostfsLink,
                                 .Unlink = HostfsUnlink,
                                 .Read = HostfsRead,
                                 .Write = HostfsWrite,
                                 .Pread = HostfsPread,
                                 .Pwrite = HostfsPwrite,
                                 .Readv = HostfsReadv,
                                 .Writev = HostfsWritev,
                                 .Preadv = HostfsPreadv,
                                 .Pwritev = HostfsPwritev,
                                 .Seek = HostfsSeek,
                                 .Fsync = HostfsFsync,
                                 .Fdatasync = HostfsFdatasync,
                                 .Flock = HostfsFlock,
                                 .Fcntl = HostfsFcntl,
                                 .Ioctl = HostfsIoctl,
                                 .Dup = HostfsDup,
#ifdef HAVE_DUP3
                                 .Dup3 = HostfsDup3,
#endif
                                 .Poll = HostfsPoll,
                                 .Opendir = HostfsOpendir,
#ifdef HAVE_SEEKDIR
                                 .Seekdir = HostfsSeekdir,
                                 .Telldir = HostfsTelldir,
#endif
                                 .Readdir = HostfsReaddir,
                                 .Rewinddir = HostfsRewinddir,
                                 .Closedir = HostfsClosedir,
                                 .Bind = HostfsBind,
                                 .Connect = HostfsConnect,
                                 .Connectunix = HostfsConnectUnix,
                                 .Accept = HostfsAccept,
                                 .Listen = HostfsListen,
                                 .Shutdown = HostfsShutdown,
                                 .Recvmsg = HostfsRecvmsg,
                                 .Sendmsg = HostfsSendmsg,
                                 .Recvmsgunix = HostfsRecvmsgUnix,
                                 .Sendmsgunix = HostfsSendmsgUnix,
                                 .Getsockopt = HostfsGetsockopt,
                                 .Setsockopt = HostfsSetsockopt,
                                 .Getsockname = HostfsGetsockname,
                                 .Getpeername = HostfsGetpeername,
                                 .Rename = HostfsRename,
                                 .Utime = HostfsUtime,
                                 .Futime = HostfsFutime,
                                 .Symlink = HostfsSymlink,
                                 .Mmap = HostfsMmap,
                                 .Munmap = HostfsMunmap,
                                 .Mprotect = HostfsMprotect,
                                 .Msync = HostfsMsync,
                                 .Pipe = HostfsPipe,
#ifdef HAVE_PIPE2
                                 .Pipe2 = HostfsPipe2,
#endif
                                 .Socket = HostfsSocket,
                                 .Socketpair = HostfsSocketpair,
                                 .Tcgetattr = HostfsTcgetattr,
                                 .Tcsetattr = HostfsTcsetattr,
                                 .Tcflush = HostfsTcflush,
                                 .Tcdrain = HostfsTcdrain,
                                 .Tcsendbreak = HostfsTcsendbreak,
                                 .Tcflow = HostfsTcflow,
                                 .Tcgetsid = HostfsTcgetsid,
                                 .Tcgetpgrp = HostfsTcgetpgrp,
                                 .Tcsetpgrp = HostfsTcsetpgrp,
#ifdef HAVE_SOCKATMARK
                                 .Sockatmark = HostfsSockatmark,
#endif
                                 .Fexecve = HostfsFexecve,
                             }};

#endif /* DISABLE_VFS */
