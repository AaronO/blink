#ifndef BLINK_OWC_H_
#define BLINK_OWC_H_
#include "blink/builtin.h"

#ifdef OWC_WASM
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <setjmp.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <termios.h>
#include <unistd.h>

#include "blink/linux.h"
#include "blink/types.h"

// wasi-libc's <sys/socket.h> compiles out the musl control-message support:
// its msghdr comes from <__struct_msghdr.h> and struct cmsghdr, the CMSG_*
// macros, SCM_RIGHTS, MSG_CTRUNC and MSG_CMSG_CLOEXEC are all inside an
// __wasilibc_unmodified_upstream region. Supply the musl wasm32 layout
// (no padding: __LONG_MAX == 0x7fffffff) so ancillary data works.
#ifdef __wasilibc___struct_msghdr_h
struct cmsghdr {
  socklen_t cmsg_len;
  int cmsg_level;
  int cmsg_type;
};
#endif
#ifndef CMSG_FIRSTHDR
#define CMSG_ALIGN(len) \
  (((len) + sizeof(size_t) - 1) & (size_t) ~(sizeof(size_t) - 1))
#define CMSG_DATA(cmsg) ((unsigned char *)(((struct cmsghdr *)(cmsg)) + 1))
#define CMSG_LEN(len)   (CMSG_ALIGN(sizeof(struct cmsghdr)) + (len))
#define CMSG_SPACE(len) (CMSG_ALIGN(len) + CMSG_ALIGN(sizeof(struct cmsghdr)))
#define __CMSG_LEN(cmsg) \
  (((cmsg)->cmsg_len + sizeof(long) - 1) & ~(long)(sizeof(long) - 1))
#define __CMSG_NEXT(cmsg) ((unsigned char *)(cmsg) + __CMSG_LEN(cmsg))
#define __MHDR_END(mhdr) \
  ((unsigned char *)(mhdr)->msg_control + (mhdr)->msg_controllen)
#define CMSG_FIRSTHDR(mhdr)                                    \
  ((size_t)(mhdr)->msg_controllen >= sizeof(struct cmsghdr)    \
       ? (struct cmsghdr *)(mhdr)->msg_control                 \
       : (struct cmsghdr *)0)
#define CMSG_NXTHDR(mhdr, cmsg)                                     \
  ((cmsg)->cmsg_len < sizeof(struct cmsghdr) ||                     \
           __CMSG_LEN(cmsg) + sizeof(struct cmsghdr) >=             \
               (size_t)(__MHDR_END(mhdr) - (unsigned char *)(cmsg)) \
       ? 0                                                          \
       : (struct cmsghdr *)__CMSG_NEXT(cmsg))
#endif
#ifndef SCM_RIGHTS
#define SCM_RIGHTS 0x01
#endif
#ifndef MSG_CTRUNC
#define MSG_CTRUNC 0x0008
#endif
#ifndef MSG_CMSG_CLOEXEC
#define MSG_CMSG_CLOEXEC 0x40000000
#endif

/*
 * WASI's libc constants are capability-oriented and not Linux ABI values.
 * Blink's guest syscalls are already Linux, and OWC's host ABI expects the
 * same numeric constants, so keep Blink's host-facing layer Linux-shaped.
 */
#undef AT_FDCWD
#undef AT_SYMLINK_NOFOLLOW
#undef AT_REMOVEDIR
#undef AT_SYMLINK_FOLLOW
#undef AT_EACCESS
#undef AT_NO_AUTOMOUNT
#undef AT_EMPTY_PATH
#define AT_FDCWD            AT_FDCWD_LINUX
#define AT_SYMLINK_NOFOLLOW AT_SYMLINK_NOFOLLOW_LINUX
#define AT_REMOVEDIR        AT_REMOVEDIR_LINUX
#define AT_SYMLINK_FOLLOW   AT_SYMLINK_FOLLOW_LINUX
#define AT_EACCESS          AT_EACCESS_LINUX
#define AT_NO_AUTOMOUNT     AT_NO_AUTOMOUNT_LINUX
#define AT_EMPTY_PATH       AT_EMPTY_PATH_LINUX

#undef O_RDONLY
#undef O_WRONLY
#undef O_RDWR
#undef O_ACCMODE
#undef O_APPEND
#undef O_CREAT
#undef O_EXCL
#undef O_TRUNC
#undef O_NONBLOCK
#undef O_NDELAY
#undef O_DIRECTORY
#undef O_NOFOLLOW
#undef O_CLOEXEC
#undef O_NOCTTY
#undef O_LARGEFILE
#undef O_DSYNC
#undef O_SYNC
#undef O_PATH
#define O_RDONLY   O_RDONLY_LINUX
#define O_WRONLY   O_WRONLY_LINUX
#define O_RDWR     O_RDWR_LINUX
#define O_ACCMODE  O_ACCMODE_LINUX
#define O_APPEND   O_APPEND_LINUX
#define O_CREAT    O_CREAT_LINUX
#define O_EXCL     O_EXCL_LINUX
#define O_TRUNC    O_TRUNC_LINUX
#define O_NONBLOCK O_NDELAY_LINUX
#define O_NDELAY   O_NDELAY_LINUX
#define O_DIRECTORY O_DIRECTORY_LINUX
#define O_NOFOLLOW O_NOFOLLOW_LINUX
#define O_CLOEXEC  O_CLOEXEC_LINUX
#define O_NOCTTY   O_NOCTTY_LINUX
#define O_LARGEFILE O_LARGEFILE_LINUX
#define O_DSYNC    O_DSYNC_LINUX
#define O_SYNC     O_SYNC_LINUX
#define O_PATH     O_PATH_LINUX

#undef F_DUPFD
#undef F_DUPFD_CLOEXEC
#undef F_GETFD
#undef F_SETFD
#undef FD_CLOEXEC
#undef F_GETFL
#undef F_SETFL
#define F_DUPFD         F_DUPFD_LINUX
#define F_DUPFD_CLOEXEC F_DUPFD_CLOEXEC_LINUX
#define F_GETFD         F_GETFD_LINUX
#define F_SETFD         F_SETFD_LINUX
#define FD_CLOEXEC      FD_CLOEXEC_LINUX
#define F_GETFL         F_GETFL_LINUX
#define F_SETFL         F_SETFL_LINUX
#ifndef F_GETLK
#define F_GETLK F_GETLK_LINUX
#endif
#ifndef F_SETLK
#define F_SETLK F_SETLK_LINUX
#endif
#ifndef F_SETLKW
#define F_SETLKW F_SETLKW_LINUX
#endif
#ifndef F_RDLCK
#define F_RDLCK F_RDLCK_LINUX
#endif
#ifndef F_WRLCK
#define F_WRLCK F_WRLCK_LINUX
#endif
#ifndef F_UNLCK
#define F_UNLCK F_UNLCK_LINUX
#endif

#undef POLLIN
#undef POLLPRI
#undef POLLOUT
#undef POLLERR
#undef POLLHUP
#undef POLLNVAL
#define POLLIN   POLLIN_LINUX
#define POLLPRI  POLLPRI_LINUX
#define POLLOUT  POLLOUT_LINUX
#define POLLERR  POLLERR_LINUX
#define POLLHUP  POLLHUP_LINUX
#define POLLNVAL POLLNVAL_LINUX

#ifndef TIOCGWINSZ
#define TIOCGWINSZ TIOCGWINSZ_LINUX
#endif
#ifndef TIOCSWINSZ
#define TIOCSWINSZ TIOCSWINSZ_LINUX
#endif
#ifndef PIPE_BUF
#define PIPE_BUF 4096
#endif
#ifndef SEGV_MAPERR
#define SEGV_MAPERR SEGV_MAPERR_LINUX
#endif
#ifndef SEGV_ACCERR
#define SEGV_ACCERR SEGV_ACCERR_LINUX
#endif
#ifndef BUS_ADRALN
#define BUS_ADRALN BUS_ADRALN_LINUX
#endif
#ifndef BUS_ADRERR
#define BUS_ADRERR BUS_ADRERR_LINUX
#endif

#define OWC_DIRENT_NAME_MAX 255

#ifndef SOL_SOCKET
#define SOL_SOCKET SOL_SOCKET_LINUX
#endif
#ifndef SO_TYPE
#define SO_TYPE SO_TYPE_LINUX
#endif
#ifndef SO_ERROR
#define SO_ERROR SO_ERROR_LINUX
#endif
#ifndef SO_DEBUG
#define SO_DEBUG SO_DEBUG_LINUX
#endif
#ifndef SO_REUSEADDR
#define SO_REUSEADDR SO_REUSEADDR_LINUX
#endif
#ifndef SO_DONTROUTE
#define SO_DONTROUTE SO_DONTROUTE_LINUX
#endif
#ifndef SO_SNDBUF
#define SO_SNDBUF SO_SNDBUF_LINUX
#endif
#ifndef SO_RCVBUF
#define SO_RCVBUF SO_RCVBUF_LINUX
#endif
#ifndef SO_BROADCAST
#define SO_BROADCAST SO_BROADCAST_LINUX
#endif
#ifndef SO_KEEPALIVE
#define SO_KEEPALIVE SO_KEEPALIVE_LINUX
#endif
#ifndef SO_LINGER
#define SO_LINGER SO_LINGER_LINUX
#endif
#ifndef SO_RCVTIMEO
#define SO_RCVTIMEO SO_RCVTIMEO_LINUX
#endif
#ifndef SO_SNDTIMEO
#define SO_SNDTIMEO SO_SNDTIMEO_LINUX
#endif
#ifndef SO_RCVLOWAT
#define SO_RCVLOWAT SO_RCVLOWAT_LINUX
#endif
#ifndef SO_SNDLOWAT
#define SO_SNDLOWAT SO_SNDLOWAT_LINUX
#endif
#ifndef SOCK_RAW
#define SOCK_RAW SOCK_RAW_LINUX
#endif
#ifndef SCM_RIGHTS
#define SCM_RIGHTS SCM_RIGHTS_LINUX
#endif
#ifndef SCM_CREDENTIALS
#define SCM_CREDENTIALS SCM_CREDENTIALS_LINUX
#endif
#ifndef MSG_OOB
#define MSG_OOB MSG_OOB_LINUX
#endif
#ifndef MSG_PEEK
#define MSG_PEEK MSG_PEEK_LINUX
#endif
#ifndef MSG_DONTROUTE
#define MSG_DONTROUTE MSG_DONTROUTE_LINUX
#endif
#ifndef MSG_TRUNC
#define MSG_TRUNC MSG_TRUNC_LINUX
#endif
#ifndef MSG_DONTWAIT
#define MSG_DONTWAIT MSG_DONTWAIT_LINUX
#endif
#ifndef MSG_EOR
#define MSG_EOR MSG_EOR_LINUX
#endif
#ifndef MSG_WAITALL
#define MSG_WAITALL MSG_WAITALL_LINUX
#endif
#ifndef MSG_CTRUNC
#define MSG_CTRUNC MSG_CTRUNC_LINUX
#endif
#ifndef MSG_CMSG_CLOEXEC
#define MSG_CMSG_CLOEXEC MSG_CMSG_CLOEXEC_LINUX
#endif

#undef DT_UNKNOWN
#undef DT_FIFO
#undef DT_CHR
#undef DT_DIR
#undef DT_BLK
#undef DT_REG
#undef DT_LNK
#undef DT_SOCK
#define DT_UNKNOWN DT_UNKNOWN_LINUX
#define DT_FIFO    DT_FIFO_LINUX
#define DT_CHR     DT_CHR_LINUX
#define DT_DIR     DT_DIR_LINUX
#define DT_BLK     DT_BLK_LINUX
#define DT_REG     DT_REG_LINUX
#define DT_LNK     DT_LNK_LINUX
#define DT_SOCK    DT_SOCK_LINUX

#ifndef SA_SIGINFO
#define SA_SIGINFO 4
#endif
#ifndef SA_NOCLDSTOP
#define SA_NOCLDSTOP SA_NOCLDSTOP_LINUX
#endif

#ifndef SIG_BLOCK
#define SIG_BLOCK 0
#endif
#ifndef SIG_UNBLOCK
#define SIG_UNBLOCK 1
#endif
#ifndef SIG_SETMASK
#define SIG_SETMASK 2
#endif

typedef struct OwcSiginfo {
  int si_signo;
  int si_errno;
  int si_code;
  void *si_addr;
} siginfo_t;

struct sigaction {
  union {
    void (*sa_handler)(int);
    void (*sa_sigaction)(int, siginfo_t *, void *);
  };
  sigset_t sa_mask;
  int sa_flags;
};

#define sigsetjmp(env, savesigs) setjmp(env)
#define siglongjmp(env, val)     longjmp(env, val)

int sigemptyset(sigset_t *);
int sigfillset(sigset_t *);
int sigaddset(sigset_t *, int);
int sigdelset(sigset_t *, int);
int sigismember(const sigset_t *, int);
int sigaction(int, const struct sigaction *, struct sigaction *);
int sigprocmask(int, const sigset_t *, sigset_t *);
int sigsuspend(const sigset_t *);
int kill(pid_t, int);
uid_t getuid(void);
uid_t geteuid(void);
gid_t getgid(void);
gid_t getegid(void);
int getgroups(int, gid_t[]);
pid_t getpid(void);
pid_t getppid(void);
pid_t getsid(pid_t);
pid_t setsid(void);
pid_t getpgid(pid_t);
int setpgid(pid_t, pid_t);
int pause(void);
unsigned alarm(unsigned);
mode_t umask(mode_t);
int setuid(uid_t);
int setgid(gid_t);
int seteuid(uid_t);
int setegid(gid_t);

__attribute__((import_module("owc"), import_name("open"))) int32_t
OwcImportOpen(const char *, int32_t, int32_t, int32_t);
__attribute__((import_module("owc"), import_name("close"))) int32_t
OwcImportClose(int32_t);
__attribute__((import_module("owc"), import_name("read"))) int32_t
OwcImportRead(int32_t, void *, int32_t);
__attribute__((import_module("owc"), import_name("write"))) int32_t
OwcImportWrite(int32_t, const void *, int32_t);
__attribute__((import_module("owc"), import_name("pread"))) int32_t
OwcImportPread(int32_t, void *, int32_t, int64_t);
__attribute__((import_module("owc"), import_name("pwrite"))) int32_t
OwcImportPwrite(int32_t, const void *, int32_t, int64_t);
__attribute__((import_module("owc"), import_name("lseek"))) int64_t
OwcImportLseek(int32_t, int64_t, int32_t);
__attribute__((import_module("owc"), import_name("fsync"))) int32_t
OwcImportFsync(int32_t);
__attribute__((import_module("owc"), import_name("ftruncate"))) int32_t
OwcImportFtruncate(int32_t, int64_t);
__attribute__((import_module("owc"), import_name("stat"))) int32_t
OwcImportStat(const char *, int32_t, void *);
__attribute__((import_module("owc"), import_name("lstat"))) int32_t
OwcImportLstat(const char *, int32_t, void *);
__attribute__((import_module("owc"), import_name("fstat"))) int32_t
OwcImportFstat(int32_t, void *);
__attribute__((import_module("owc"), import_name("mkdir"))) int32_t
OwcImportMkdir(const char *, int32_t, int32_t);
__attribute__((import_module("owc"), import_name("rmdir"))) int32_t
OwcImportRmdir(const char *, int32_t);
__attribute__((import_module("owc"), import_name("unlink"))) int32_t
OwcImportUnlink(const char *, int32_t);
__attribute__((import_module("owc"), import_name("rename"))) int32_t
OwcImportRename(const char *, int32_t, const char *, int32_t);
__attribute__((import_module("owc"), import_name("link"))) int32_t
OwcImportLink(const char *, int32_t, const char *, int32_t);
__attribute__((import_module("owc"), import_name("symlink"))) int32_t
OwcImportSymlink(const char *, int32_t, const char *, int32_t);
__attribute__((import_module("owc"), import_name("readlink"))) int32_t
OwcImportReadlink(const char *, int32_t, char *, int32_t);
__attribute__((import_module("owc"), import_name("access"))) int32_t
OwcImportAccess(const char *, int32_t, int32_t);
__attribute__((import_module("owc"), import_name("chmod"))) int32_t
OwcImportChmod(const char *, int32_t, int32_t);
__attribute__((import_module("owc"), import_name("fchmod"))) int32_t
OwcImportFchmod(int32_t, int32_t);
__attribute__((import_module("owc"), import_name("utimens"))) int32_t
OwcImportUtimens(const char *, int32_t, int64_t, int32_t, int64_t, int32_t,
                 int32_t);
__attribute__((import_module("owc"), import_name("readdir"))) int32_t
OwcImportReaddir(const char *, int32_t, char *, int32_t);
__attribute__((import_module("owc"), import_name("dup"))) int32_t
OwcImportDup(int32_t);
__attribute__((import_module("owc"), import_name("dup2"))) int32_t
OwcImportDup2(int32_t, int32_t);
__attribute__((import_module("owc"), import_name("pipe"))) int32_t
OwcImportPipe(void *);
__attribute__((import_module("owc"), import_name("fcntl"))) int32_t
OwcImportFcntl(int32_t, int32_t, int32_t);
__attribute__((import_module("owc"), import_name("isatty"))) int32_t
OwcImportIsatty(int32_t);
__attribute__((import_module("owc"), import_name("tty_winsize"))) int32_t
OwcImportTtyWinsize(int32_t, void *);
__attribute__((import_module("owc"), import_name("poll"))) int32_t
OwcImportPoll(void *, int32_t, int32_t);
__attribute__((import_module("owc"), import_name("getpid"))) int32_t
OwcImportGetpid(void);
__attribute__((import_module("owc"), import_name("exit"))) void
OwcImportExit(int32_t) __attribute__((noreturn));
__attribute__((import_module("owc"), import_name("clock_ns"))) int64_t
OwcImportClockNs(int32_t);
__attribute__((import_module("owc"), import_name("random_get"))) int32_t
OwcImportRandomGet(void *, int32_t);
__attribute__((import_module("owc"), import_name("boot_info"))) int32_t
OwcImportBootInfo(char *, int32_t);
__attribute__((import_module("owc"), import_name("sched_yield"))) int32_t
OwcImportSchedYield(void);
// readiness_epoch() snapshots the shared external-readiness generation.
__attribute__((import_module("owc"), import_name("readiness_epoch"))) int32_t
OwcImportReadinessEpoch(void);
// idle_wait(expected_epoch, max_ms) sleeps only if the generation is still
// unchanged, closing the readiness-probe-to-sleep lost-wakeup race. The host
// may return early for any reason and callers must always re-probe.
__attribute__((import_module("owc"), import_name("idle_wait"))) int32_t
OwcImportIdleWait(int32_t, int32_t);
// pending_signals() -> i64 bitmask (bit N-1 = Linux signal N pending on the
// host side, e.g. terminal Ctrl+C -> SIGINT). Reading CONSUMES the returned
// bits. Polled from CheckInterrupt (syscall paths) and from the cooperative
// scheduler (quantum boundaries + idle loop) so host-raised signals reach
// spinning and blocked guests alike.
__attribute__((import_module("owc"), import_name("pending_signals"))) int64_t
OwcImportPendingSignals(void);
__attribute__((import_module("owc"), import_name("inotify_create"))) int32_t
OwcImportInotifyCreate(int32_t);
__attribute__((import_module("owc"), import_name("inotify_add"))) int32_t
OwcImportInotifyAdd(int32_t, const char *, int32_t, uint32_t);
__attribute__((import_module("owc"), import_name("inotify_rm"))) int32_t
OwcImportInotifyRm(int32_t, int32_t);
__attribute__((import_module("owc"), import_name("inotify_read"))) int32_t
OwcImportInotifyRead(int32_t, void *, int32_t);
__attribute__((import_module("owc"), import_name("inotify_poll"))) int32_t
OwcImportInotifyPoll(int32_t);
__attribute__((import_module("owc"), import_name("inotify_close"))) int32_t
OwcImportInotifyClose(int32_t);
// Virtual /dev/dri/renderD128 (virtio-gpu DRM). drm_open() returns an i32
// host device handle (< 0 = -linux_errno). drm_ioctl(dev, request, arg, argLen,
// aux, auxLen) forwards one ioctl: `arg` is a scratch copy of the ioctl struct
// (argLen = _IOC_SIZE), copied back to the guest afterwards for READ dirs; `aux`
// carries variable-length side data (VIRTGPU_MAP reply, EXECBUFFER command +
// bo-handle stream, GET_CAPS caps blob). Returns 0 or -linux_errno.
__attribute__((import_module("owc"), import_name("drm_open"))) int32_t
OwcImportDrmOpen(void);
__attribute__((import_module("owc"), import_name("drm_ioctl"))) int32_t
OwcImportDrmIoctl(int32_t, int64_t, void *, int32_t, void *, int32_t);
__attribute__((import_module("owc"), import_name("drm_close"))) int32_t
OwcImportDrmClose(int32_t);
__attribute__((import_module("owc"), import_name("jit_compile"))) int32_t
OwcImportJitCompile(const void *, int32_t);
__attribute__((import_module("owc"), import_name("jit_free"))) int32_t
OwcImportJitFree(uintptr_t);
// jit_chain_ready(virt, fnptr): the hook for `virt` points at `fnptr` and the
// block is safe to enter WITHOUT Actor mediation (first-run differential
// verify already cleared, or was never armed). The host may now patch pending
// block-chaining exit cells that target `virt`, and admit virt->fnptr for
// edges installed later. Purely advisory for hosts without wasm tail calls.
__attribute__((import_module("owc"), import_name("jit_chain_ready"))) void
OwcImportJitChainReady(uint64_t, int32_t);
__attribute__((import_module("owc"), import_name("spawn_sync"))) int32_t
OwcImportSpawnSync(const char *, int32_t, const char *, int32_t, const char *,
                   int32_t, const char *, int32_t, char *, int32_t);
__attribute__((import_module("owc"), import_name("socket_open"))) int32_t
OwcImportSocketOpen(int32_t, int32_t, int32_t);
// socket_pair(domain, type, protocol, fds_out): create two pre-connected
// AF_UNIX stream sockets (Linux socketpair(2)); writes two i32 host fds at
// fds_out. tokio's signal driver builds its self-pipe with this.
__attribute__((import_module("owc"), import_name("socket_pair"))) int32_t
OwcImportSocketPair(int32_t, int32_t, int32_t, void *);
__attribute__((import_module("owc"), import_name("socket_connect"))) int32_t
OwcImportSocketConnect(int32_t, const void *, int32_t);
__attribute__((import_module("owc"), import_name("socket_bind"))) int32_t
OwcImportSocketBind(int32_t, const void *, int32_t);
__attribute__((import_module("owc"), import_name("socket_listen"))) int32_t
OwcImportSocketListen(int32_t, int32_t);
__attribute__((import_module("owc"), import_name("socket_accept"))) int32_t
OwcImportSocketAccept(int32_t, void *, void *);
__attribute__((import_module("owc"), import_name("socket_send"))) int32_t
OwcImportSocketSend(int32_t, const void *, int32_t, int32_t);
__attribute__((import_module("owc"), import_name("socket_sendto"))) int32_t
OwcImportSocketSendto(int32_t, const void *, int32_t, int32_t, const void *,
                      int32_t);
__attribute__((import_module("owc"), import_name("socket_recvfrom"))) int32_t
OwcImportSocketRecvfrom(int32_t, void *, int32_t, int32_t, void *, void *);
__attribute__((import_module("owc"), import_name("socket_recv"))) int32_t
OwcImportSocketRecv(int32_t, void *, int32_t, int32_t);
// socket_sendmsg(fd, buf, len, flags, fds_ptr, nfds): send + SCM_RIGHTS.
// fds_ptr points at nfds i32 HOST (TS fd-table) fds in linear memory.
__attribute__((import_module("owc"), import_name("socket_sendmsg"))) int32_t
OwcImportSocketSendmsg(int32_t, const void *, int32_t, int32_t, const void *,
                       int32_t);
// socket_recvmsg(fd, buf, len, flags, fds_out, max_fds, nfds_out): recv +
// SCM_RIGHTS. Writes up to max_fds received i32 HOST fds at fds_out and the
// count at nfds_out (i32). Fds beyond max_fds are dropped by the host, like
// Linux does on control-buffer truncation.
__attribute__((import_module("owc"), import_name("socket_recvmsg"))) int32_t
OwcImportSocketRecvmsg(int32_t, void *, int32_t, int32_t, void *, int32_t,
                       void *);
__attribute__((import_module("owc"), import_name("socket_shutdown"))) int32_t
OwcImportSocketShutdown(int32_t, int32_t);
__attribute__((import_module("owc"), import_name("socket_close"))) int32_t
OwcImportSocketClose(int32_t);
__attribute__((import_module("owc"), import_name("dns_resolve"))) int32_t
OwcImportDnsResolve(const char *, int32_t, void *, int32_t);
__attribute__((import_module("owc"), import_name("napi"))) int32_t
OwcImportNapi(int32_t, int32_t, int32_t, const void *, int32_t);

struct OwcSpawnResult {
  int exit_code;
  char *stdout_data;
  size_t stdout_len;
  char *stderr_data;
  size_t stderr_len;
};

int OwcErrno(int64_t);
int OwcReturn(int64_t);
ssize_t OwcReturnSsize(int64_t);
int64_t OwcReturnI64(int64_t);
int OwcTtyIsatty(int);
int OwcTtyGetattr(int, struct termios *);
int OwcTtySetattr(int, int, const struct termios *);
pid_t OwcTtyGetsid(int);
pid_t OwcTtyGetpgrp(int);
int OwcTtySetpgrp(int, pid_t);
int OwcTtyCtty(int);
// foreground pgrp of the HOST console tty (0 if never set); host-raised
// signals (owc.pending_signals) are directed at this group first.
pid_t OwcTtyForegroundPgrp(void);
// destructive read of the host-pending signal bitmask (owc.pending_signals)
uint64_t OwcPendingSignals(void);
void OwcStatToHost(struct stat *, const u8 *);
int OwcStatPath(const char *, struct stat *, bool);
int OwcFstat(int, struct stat *);
int OwcOpen(const char *, int, int);
int OwcClose(int);
ssize_t OwcRead(int, void *, size_t);
bool OwcTtyLdiscApplies(int);
ssize_t OwcTtyLdiscRead(int, void *, size_t);
ssize_t OwcWrite(int, const void *, size_t);
void OwcTraceMissing(const char *, int64_t);
void OwcTraceSyscallFail(int64_t, int64_t, int64_t, int);
void OwcTraceSyscallAll(int64_t, int64_t, int64_t, int64_t);
ssize_t OwcPread(int, void *, size_t, off_t);
ssize_t OwcPwrite(int, const void *, size_t, off_t);
off_t OwcSeek(int, off_t, int);
int OwcFsync(int);
int OwcFtruncate(int, off_t);
int OwcMkdir(const char *, mode_t);
int OwcRmdir(const char *);
int OwcUnlink(const char *);
int OwcRename(const char *, const char *);
int OwcLink(const char *, const char *);
int OwcSymlink(const char *, const char *);
ssize_t OwcReadlink(const char *, char *, size_t);
int OwcAccess(const char *, int);
int OwcChmod(const char *, mode_t);
int OwcFchmod(int, mode_t);
int OwcUtimens(const char *, const struct timespec[2], int);
int OwcDup(int);
int OwcDup2(int, int);
int OwcPipe(int[2]);
int OwcFcntl(int, int, int);
int OwcPoll(struct pollfd *, nfds_t, int);
int OwcReadinessEpoch(void);
int OwcIdleWait(int, int);
int OwcTtyWinsize(int, struct winsize *);
int OwcReadDirJson(const char *, char **);
int OwcDirentNext(char *, size_t *, struct dirent *);
int OwcSpawnSync(const char *, char *const *, char *const *, const char *,
                 struct OwcSpawnResult *);
void OwcSpawnResultFree(struct OwcSpawnResult *);
int OwcSocketOpen(int, int, int);
int OwcSocketPair(int, int, int, int[2]);
int OwcSocketConnect(int, const void *, int);
int OwcSocketBind(int, const void *, int);
int OwcSocketListen(int, int);
int OwcSocketAccept(int, void *, void *);
ssize_t OwcSocketSend(int, const void *, size_t, int);
ssize_t OwcSocketRecv(int, void *, size_t, int);
ssize_t OwcSocketSendto(int, const void *, size_t, int, const void *, int);
ssize_t OwcSocketRecvfrom(int, void *, size_t, int, void *, void *);
ssize_t OwcSocketSendmsg(int, const struct msghdr *, int);
ssize_t OwcSocketRecvmsg(int, struct msghdr *, int);
int OwcSocketShutdown(int, int);
int OwcSocketClose(int);
int OwcDnsResolve(const char *, size_t, void *, size_t);
int32_t __owc_napi_host_call(int32_t, uintptr_t, uint32_t, const void *);
int32_t owc_napi_host_call(int32_t, uintptr_t, uint32_t, const void *);
uintptr_t owc_napi_call_guest_function(uintptr_t, uintptr_t, uintptr_t);

void *__wasm_alloc(size_t);

// the process's initial working directory, as delivered by the host's
// owc.boot_info() call and parsed by owcrt/crt0.c's ParseBootInfo().
// It's the *sole* delivery mechanism for the boot-time cwd (see
// blink-host.ts), but historically nothing ever consumed it after
// parsing: every guest process silently booted at VFS "/" regardless
// of what the host asked for. main() applies it once, right after
// VfsInit(), before the first program is loaded.
extern char *__owc_cwd;

#endif /* OWC_WASM */
#endif /* BLINK_OWC_H_ */
