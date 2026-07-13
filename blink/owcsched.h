#ifndef BLINK_OWCSCHED_H_
#define BLINK_OWCSCHED_H_
#include <stdbool.h>
#include <stdint.h>
#include <time.h>
#include <sys/resource.h>

#include "blink/builtin.h"
#include "blink/types.h"

#if defined(OWC_WASM) || defined(OWC_COOP_TEST)
#define OWC_COOP_SCHED 1

struct Machine;
struct System;

_Noreturn void OwcSchedStart(struct Machine *);
bool OwcSchedIsActive(void);
int OwcSchedAddMachine(struct Machine *);
struct Machine *OwcSchedFindTid(struct System *, int);
void OwcSchedAfterSyscall(struct Machine *);
// sched_yield(2): hands the CPU to another runnable task if one exists
// (returns to the caller with 0 in rax when the task is rescheduled).
void OwcSchedYieldCurrent(struct Machine *);
int OwcSchedGetPpid(struct System *);
int OwcSchedSetPpid(struct System *, int);
void OwcSchedForgetSystem(struct System *);
int OwcSchedWaitVfork(struct Machine *, int);
int OwcSchedWaitChild(struct Machine *, int, int, i64, i64);
_Noreturn void OwcSchedReplaceCurrent(struct Machine *, struct Machine *);
int OwcSchedFutexWait(struct Machine *, i64, u32, const struct timespec *, int,
                      u32);
int OwcSchedFutexWake(struct Machine *, i64, u32, u32);
int OwcSchedFutexRequeue(struct Machine *, i64, u32, u32, i64, u32, bool);
int OwcSchedEpollWait(struct Machine *, int, i64, i32,
                      const struct timespec *, int, bool, u64);
int OwcSchedEventfdRead(struct Machine *, int, i64, u64);
int OwcSchedTimerfdRead(struct Machine *, int, i64, u64,
                        const struct timespec *, int);
#ifdef OWC_WASM
int OwcSchedReadWait(struct Machine *, int, i64, u64);
int OwcSchedWriteWait(struct Machine *, int, i64, u64);
int OwcSchedRecvmsgWait(struct Machine *, int, i64, int);
int OwcSchedPollWait(struct Machine *, i64, u64, const struct timespec *, int,
                     bool, u64);
int OwcRecvmsgFinishWait(struct Machine *, int, i64, int, i64 *);
#endif

// process lookup + signal fan-out for kill(2), pty job control (ISIG,
// SIGWINCH, SIGHUP) and host-raised signals (owc.pending_signals).
struct System *OwcSchedFindSystemPid(int pid);
int OwcSchedSignalPgrp(int pgid, int sig);
int OwcSchedSignalPid(int pid, int sig);
// drains owc.pending_signals and delivers to the console foreground
// process group (fallback: the root process). no-op outside OWC_WASM.
void OwcSchedPollHostSignals(void);
_Noreturn void OwcSchedSleep(struct Machine *, const struct timespec *, int);
_Noreturn void OwcSchedThreadExit(struct Machine *, int);
_Noreturn void OwcSchedExitGroup(struct Machine *, int);

// Computes how many milliseconds the whole wasm instance may safely park in
// the host (owc.idle_wait) without delaying any guest task: 0 while any task
// other than `self` is runnable, clamped to the earliest blocked-task
// deadline, and capped when a task waits on host-probed readiness
// (epoll/pipe-read/eventfd) that only re-probes on wakeup. `self` may be
// NULL (scheduler idle loop) or the machine of the currently-running task
// (in-syscall poll/select spin loops).
int OwcSchedIdleParkMs(struct Machine *self, int want_ms);

int OwcEpollFinishWait(struct Machine *, int, i64, i32);
// Clamps a host park interval to the earliest armed timerfd reachable from an
// epoll set. This keeps timerfd readiness progressing while every guest task
// is blocked and the host is parked in an event-driven wait.
int OwcEpollNextWakeMs(struct Machine *, int, int);
int OwcEventfdFinishRead(struct Machine *, int, i64, u64);
#ifdef OWC_WASM
int OwcReadFinishWait(struct Machine *, int, i64, u64, i64 *);
int OwcWriteFinishWait(struct Machine *, int, i64, u64, i64 *);
// re-probes a parked poll(): returns ready count (>0), -errno_linux, or 0
// to keep waiting. defined in syscall.c.
int OwcPollFinishWait(struct Machine *, i64, u64);
#endif

#endif /* OWC_WASM || OWC_COOP_TEST */
#endif /* BLINK_OWCSCHED_H_ */
