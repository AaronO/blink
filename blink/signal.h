#ifndef BLINK_SIGNAL_H_
#define BLINK_SIGNAL_H_
#include "blink/machine.h"

bool IsSignalSerious(int);
bool IsSignalQueueable(int);
void SigRestore(struct Machine *);
bool IsSignalIgnoredByDefault(int);
void OnSignal(int, siginfo_t *, void *);
void EnqueueSignal(struct Machine *, int);
#ifdef OWC_WASM
void EnqueueSignalInfo(struct Machine *, int, int, int, int, u64, int);
bool OwcPopPendingSignal(struct Machine *, int,
                         struct OwcPendingSignalRecord *);
void OwcFreePendingSignals(struct Machine *);
#else
static inline void EnqueueSignalInfo(struct Machine *m, int sig, int code,
                                     int pid, int uid, u64 value, int status) {
  (void)code;
  (void)pid;
  (void)uid;
  (void)value;
  (void)status;
  EnqueueSignal(m, sig);
}
#endif
bool HasPendingDeliverableSignal(struct Machine *);
void DeliverSignal(struct Machine *, int, int);
void TerminateSignal(struct Machine *, int, int);
int ConsumeSignal(struct Machine *, int *, bool *);
void DeliverSignalToUser(struct Machine *, int, int);

#endif /* BLINK_SIGNAL_H_ */
