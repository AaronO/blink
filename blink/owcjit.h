#ifndef BLINK_OWCJIT_H_
#define BLINK_OWCJIT_H_
#include <stdbool.h>
#include <stdint.h>

#include "blink/types.h"

#define OWC_JIT_MAGIC          0x4F4A4954u
#define OWC_JIT_VERSION_LEGACY 0
#define OWC_JIT_VERSION        1
#define OWC_JIT_LAYOUT_WORDS   12
#define OWC_JIT_TERMINAL_JCC_LAYOUT_MARKER (1ull << 63)

#ifndef OWC_JIT_HOT_THRESHOLD_DEFAULT
#define OWC_JIT_HOT_THRESHOLD_DEFAULT 500
#endif

#ifndef OWC_JIT_VERIFY
#define OWC_JIT_VERIFY 1
#endif

struct JitBlock;
struct Jit;
struct Machine;

enum OwcJitSig {
  kOwcJitSigM = 0,
  kOwcJitSigM1 = 1,
  kOwcJitSigM2 = 2,
  kOwcJitSigM3 = 3,
  // Version-1 records retain the original M3 helper and operands as the slow
  // path. Layout carries OWC_JIT_LAYOUT_WORDS little-endian u32 values.
  kOwcJitSigMovLoad = 4,
  kOwcJitSigLayout = 5,
};

// Optional record semantics carried in the formerly-reserved pad byte. Hosts
// that only understand v0 calls ignore this byte and keep dispatching `fn`, so
// every specialized record retains a correctness-preserving fallback.
enum OwcJitKind {
  kOwcJitKindCall = 0,
  kOwcJitKindAdvanceIp = 1,
  kOwcJitKindAddIp = 2,
  kOwcJitKindSkewIp = 3,
  kOwcJitKindEndOp = 4,
  kOwcJitKindMovReg = 5,
  kOwcJitKindTerminalJcc = 6,
};

enum OwcJitLayoutWord {
  kOwcJitLayoutMachineSize = 0,
  kOwcJitLayoutWeg,
  kOwcJitLayoutReadAddr,
  kOwcJitLayoutReadSize,
  kOwcJitLayoutInvalidated,
  kOwcJitLayoutReserving,
  kOwcJitLayoutMetal,
  kOwcJitLayoutTlb,
  kOwcJitLayoutTlbStride,
  kOwcJitLayoutTlbPage,
  kOwcJitLayoutTlbEntry,
  kOwcJitLayoutHostPagesPointer,
};

#ifdef OWC_JIT_MOCK
intptr_t owc_jit_compile(const void *, int);
int owc_jit_free(uintptr_t);
bool OwcJitMockRememberFunction(u32, void *);
#else
#include "blink/owc.h"
#endif

void OwcJitEnter(struct Machine *, uintptr_t);
bool OwcJitShouldStartPath(struct Jit *, u64);
void OwcJitAddIp(struct Machine *, u64);
void OwcJitAdvanceIp(struct Machine *, u64);
void OwcJitSkewIp(struct Machine *, u64, u64);
void OwcJitCommitStashIfNeeded(struct Machine *);
void OwcJitEndOp(struct Machine *);
void OwcJitEndOpLayout(struct Machine *, u64, u64, u64);
void OwcJitMovRegLayout(struct Machine *, u64, u64, u64);
void OwcJitMarkPathOp(struct JitBlock *, u64);
bool OwcJitIsTerminalJcc(u64);
bool OwcJitCanAbsorbTerminalJcc(struct Machine *, u64, i64);
bool OwcJitAppendTerminalJcc(struct Machine *, u64, i64);
bool OwcJitAppendRecord(struct JitBlock *, unsigned, void *, u64, u64, u64);
bool OwcJitAppendRecordKind(struct JitBlock *, unsigned, unsigned, void *, u64,
                            u64, u64);
bool OwcJitAppendEndOpIfNeeded(struct JitBlock *);
bool OwcJitAppendOp(struct JitBlock *, void (*)(struct Machine *, u64, i64, u64),
                    u64, i64, u64);

// Dead-flag elimination: given the op about to be recorded into the path,
// return the handler to record — either the generic dispatch handler or a
// variant that skips computing status flags nothing downstream will read.
// Updates jb->owc_flags_stale to track flags a variant may leave stale.
void (*OwcJitPickOp(struct Machine *, u64 rde, i64 disp, u64 uimm0))(
    struct Machine *, u64, i64, u64);

#endif /* BLINK_OWCJIT_H_ */
