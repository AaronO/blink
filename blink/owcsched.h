#ifndef BLINK_OWCSCHED_H_
#define BLINK_OWCSCHED_H_
#include <stdbool.h>
#include <stdint.h>
#include <time.h>

#include "blink/builtin.h"
#include "blink/types.h"

#if defined(OWC_WASM) || defined(OWC_COOP_TEST)
#define OWC_COOP_SCHED 1

struct Machine;

_Noreturn void OwcSchedStart(struct Machine *);
bool OwcSchedIsActive(void);
int OwcSchedAddMachine(struct Machine *);
void OwcSchedAfterSyscall(struct Machine *);
int OwcSchedFutexWait(struct Machine *, i64, u32, const struct timespec *, int,
                      u32);
int OwcSchedFutexWake(struct Machine *, i64, u32, u32);
int OwcSchedFutexRequeue(struct Machine *, i64, u32, u32, i64, u32, bool);
int OwcSchedEpollWait(struct Machine *, int, i64, i32,
                      const struct timespec *, int, bool, u64);
int OwcSchedEventfdRead(struct Machine *, int, i64, u64);
_Noreturn void OwcSchedSleep(struct Machine *, const struct timespec *, int);
_Noreturn void OwcSchedThreadExit(struct Machine *, int);
_Noreturn void OwcSchedExitGroup(struct Machine *, int);

int OwcEpollFinishWait(struct Machine *, int, i64, i32);
int OwcEventfdFinishRead(struct Machine *, int, i64, u64);

#endif /* OWC_WASM || OWC_COOP_TEST */
#endif /* BLINK_OWCSCHED_H_ */
