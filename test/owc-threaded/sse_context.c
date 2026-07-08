#include <pthread.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

enum {
  kThreads = 4,
  kRounds = 12,
  kBufSize = 1024,
};

static __thread uint64_t tls_value;

struct Worker {
  int id;
  double in[16][2] __attribute__((aligned(16)));
  double out[16][2] __attribute__((aligned(16)));
  uint8_t buf[kBufSize] __attribute__((aligned(16)));
  uint8_t tmp[kBufSize] __attribute__((aligned(16)));
  uint32_t mxcsr_in;
  uint32_t mxcsr_out;
  uint16_t fcw_in;
  uint16_t fcw_out;
  uint64_t sum;
};

static void RunSseSlice(double in[16][2], double out[16][2],
                        uint32_t *mxcsr_in, uint32_t *mxcsr_out,
                        uint16_t *fcw_in, uint16_t *fcw_out) {
  __asm__ volatile(
      "ldmxcsr (%2)\n\t"
      "fldcw (%4)\n\t"
      "movapd 0(%0), %%xmm0\n\t"
      "movapd 16(%0), %%xmm1\n\t"
      "movapd 32(%0), %%xmm2\n\t"
      "movapd 48(%0), %%xmm3\n\t"
      "movapd 64(%0), %%xmm4\n\t"
      "movapd 80(%0), %%xmm5\n\t"
      "movapd 96(%0), %%xmm6\n\t"
      "movapd 112(%0), %%xmm7\n\t"
      "movapd 128(%0), %%xmm8\n\t"
      "movapd 144(%0), %%xmm9\n\t"
      "movapd 160(%0), %%xmm10\n\t"
      "movapd 176(%0), %%xmm11\n\t"
      "movapd 192(%0), %%xmm12\n\t"
      "movapd 208(%0), %%xmm13\n\t"
      "movapd 224(%0), %%xmm14\n\t"
      "pxor %%xmm15, %%xmm15\n\t"
      "mov $768, %%ecx\n\t"
      "1:\n\t"
      "addpd %%xmm15, %%xmm0\n\t"
      "addpd %%xmm15, %%xmm1\n\t"
      "addpd %%xmm15, %%xmm2\n\t"
      "addpd %%xmm15, %%xmm3\n\t"
      "addpd %%xmm15, %%xmm4\n\t"
      "addpd %%xmm15, %%xmm5\n\t"
      "addpd %%xmm15, %%xmm6\n\t"
      "addpd %%xmm15, %%xmm7\n\t"
      "addpd %%xmm15, %%xmm8\n\t"
      "addpd %%xmm15, %%xmm9\n\t"
      "addpd %%xmm15, %%xmm10\n\t"
      "addpd %%xmm15, %%xmm11\n\t"
      "addpd %%xmm15, %%xmm12\n\t"
      "addpd %%xmm15, %%xmm13\n\t"
      "addpd %%xmm15, %%xmm14\n\t"
      "sub $1, %%ecx\n\t"
      "jnz 1b\n\t"
      "stmxcsr (%3)\n\t"
      "fnstcw (%5)\n\t"
      "movapd %%xmm0, 0(%1)\n\t"
      "movapd %%xmm1, 16(%1)\n\t"
      "movapd %%xmm2, 32(%1)\n\t"
      "movapd %%xmm3, 48(%1)\n\t"
      "movapd %%xmm4, 64(%1)\n\t"
      "movapd %%xmm5, 80(%1)\n\t"
      "movapd %%xmm6, 96(%1)\n\t"
      "movapd %%xmm7, 112(%1)\n\t"
      "movapd %%xmm8, 128(%1)\n\t"
      "movapd %%xmm9, 144(%1)\n\t"
      "movapd %%xmm10, 160(%1)\n\t"
      "movapd %%xmm11, 176(%1)\n\t"
      "movapd %%xmm12, 192(%1)\n\t"
      "movapd %%xmm13, 208(%1)\n\t"
      "movapd %%xmm14, 224(%1)\n\t"
      "movapd %%xmm15, 240(%1)\n\t"
      :
      : "r"(in), "r"(out), "r"(mxcsr_in), "r"(mxcsr_out), "r"(fcw_in),
        "r"(fcw_out)
      : "ecx", "cc", "memory", "xmm0", "xmm1", "xmm2", "xmm3", "xmm4",
        "xmm5", "xmm6", "xmm7", "xmm8", "xmm9", "xmm10", "xmm11", "xmm12",
        "xmm13", "xmm14", "xmm15");
}

static void InitRound(struct Worker *w, int round) {
  int i;
  double base = (double)((w->id + 1) * 1000 + round * 17);
  for (i = 0; i < 15; ++i) {
    w->in[i][0] = base + (double)i + 0.25;
    w->in[i][1] = base + (double)i + 0.75;
  }
  w->in[15][0] = 0;
  w->in[15][1] = 0;
  w->mxcsr_in = 0x1f80u | (uint32_t)((w->id & 3) << 13);
  w->fcw_in = (uint16_t)(0x037f | ((w->id & 3) << 10));
  memset(w->out, 0xa5, sizeof(w->out));
  w->mxcsr_out = 0;
  w->fcw_out = 0;
}

static int CheckRound(const struct Worker *w) {
  int i;
  for (i = 0; i < 15; ++i) {
    if (w->out[i][0] != w->in[i][0] || w->out[i][1] != w->in[i][1]) {
      fprintf(stderr, "thread %d xmm%d mismatch\n", w->id, i);
      return -1;
    }
  }
  if (w->out[15][0] != 0 || w->out[15][1] != 0) {
    fprintf(stderr, "thread %d xmm15 mismatch\n", w->id);
    return -1;
  }
  if ((w->mxcsr_out & 0x7f80u) != (w->mxcsr_in & 0x7f80u)) {
    fprintf(stderr, "thread %d mxcsr got %#x want %#x\n", w->id,
            w->mxcsr_out, w->mxcsr_in);
    return -1;
  }
  if ((w->fcw_out & 0x0f7fu) != (w->fcw_in & 0x0f7fu)) {
    fprintf(stderr, "thread %d x87 cw got %#x want %#x\n", w->id, w->fcw_out,
            w->fcw_in);
    return -1;
  }
  return 0;
}

static void *WorkerMain(void *arg) {
  int i, round;
  struct Worker *w = (struct Worker *)arg;
  for (round = 0; round < kRounds; ++round) {
    tls_value = 0x9e3779b97f4a7c15ull ^ (uint64_t)(w->id + 1) ^
                ((uint64_t)round << 32);
    InitRound(w, round);
    for (i = 0; i < kBufSize; ++i) {
      w->tmp[i] = (uint8_t)(w->id * 29 + round * 11 + i);
    }
    memcpy(w->buf, w->tmp, kBufSize);
    RunSseSlice(w->in, w->out, &w->mxcsr_in, &w->mxcsr_out, &w->fcw_in,
                &w->fcw_out);
    if (tls_value != (0x9e3779b97f4a7c15ull ^ (uint64_t)(w->id + 1) ^
                      ((uint64_t)round << 32))) {
      fprintf(stderr, "thread %d tls mismatch\n", w->id);
      return (void *)1;
    }
    if (CheckRound(w) == -1 || memcmp(w->buf, w->tmp, kBufSize)) {
      return (void *)1;
    }
    for (i = 0; i < kBufSize; ++i) w->sum += w->buf[i];
    sched_yield();
  }
  return 0;
}

int main(void) {
  int i;
  void *rc;
  uint64_t total = 0;
  pthread_t th[kThreads];
  struct Worker workers[kThreads];
  memset(workers, 0, sizeof(workers));
  for (i = 0; i < kThreads; ++i) {
    workers[i].id = i;
    if (pthread_create(&th[i], 0, WorkerMain, &workers[i])) {
      perror("pthread_create");
      return 1;
    }
  }
  for (i = 0; i < kThreads; ++i) {
    if (pthread_join(th[i], &rc)) {
      perror("pthread_join");
      return 1;
    }
    if (rc) return 1;
    total += workers[i].sum;
  }
  printf("sse_context ok total=%llu\n", (unsigned long long)total);
  return 0;
}
