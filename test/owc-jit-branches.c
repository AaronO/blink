#include <stdint.h>
#include <stdio.h>

#define NOINLINE __attribute__((noinline, aligned(64)))

int PageEdgeJe(int);
int PageTargetJe(int);

__asm__(
    ".pushsection .text.owc_jit_page_edge,\"ax\",@progbits\n"
    ".balign 4096\n"
    ".Ledge_page:\n"
    ".fill 4080,1,0x90\n"
    ".globl PageEdgeJe\n"
    ".type PageEdgeJe,@function\n"
    "PageEdgeJe:\n"
    "test %edi,%edi\n"
    ".fill 4095-(.-.Ledge_page),1,0x90\n"
    ".byte 0x74\n"
    ".byte .Ledge_taken-.-1\n"
    "mov $31,%eax\n"
    "ret\n"
    ".Ledge_taken:\n"
    "mov $47,%eax\n"
    "ret\n"
    ".size PageEdgeJe,.-PageEdgeJe\n"
    ".balign 4096\n"
    ".Ltarget_page:\n"
    ".fill 4000,1,0x90\n"
    ".globl PageTargetJe\n"
    ".type PageTargetJe,@function\n"
    "PageTargetJe:\n"
    "test %edi,%edi\n"
    ".byte 0x74\n"
    ".byte .Ltarget_taken-.-1\n"
    "mov $53,%eax\n"
    "ret\n"
    ".fill 4096-(.-.Ltarget_page),1,0x90\n"
    ".Ltarget_taken:\n"
    "mov $67,%eax\n"
    "ret\n"
    ".size PageTargetJe,.-PageTargetJe\n"
    ".popsection\n");

NOINLINE static uint64_t BranchJe(uint64_t x) {
  uint64_t y = 3;
  __asm__ volatile("test %[x],%[x]\n\t"
                   "je 1f\n\t"
                   "add $5,%[y]\n"
                   "1:"
                   : [y] "+r"(y)
                   : [x] "r"(x)
                   : "cc");
  return y;
}

NOINLINE static uint64_t BranchJne(uint64_t x) {
  uint64_t y = 11;
  __asm__ volatile("test %[x],%[x]\n\t"
                   "jne 1f\n\t"
                   "add $7,%[y]\n"
                   "1:"
                   : [y] "+r"(y)
                   : [x] "r"(x)
                   : "cc");
  return y;
}

NOINLINE static uint64_t BranchJeNear(uint64_t x) {
  uint64_t y = 19;
  __asm__ volatile("test %[x],%[x]\n\t"
                   ".byte 0x0f,0x84\n\t"
                   ".long 1f-.-4\n\t"
                   "add $13,%[y]\n"
                   "1:"
                   : [y] "+r"(y)
                   : [x] "r"(x)
                   : "cc");
  return y;
}

NOINLINE static uint64_t BranchJneNear(uint64_t x) {
  uint64_t y = 23;
  __asm__ volatile("test %[x],%[x]\n\t"
                   ".byte 0x0f,0x85\n\t"
                   ".long 1f-.-4\n\t"
                   "add $17,%[y]\n"
                   "1:"
                   : [y] "+r"(y)
                   : [x] "r"(x)
                   : "cc");
  return y;
}

int main(void) {
  uint64_t taken = 0;
  uint64_t not_taken = 0;
  uint64_t alternating = 0;
  uint64_t near_taken = 0;
  uint64_t near_not_taken = 0;
  uint64_t near_alternating = 0;
  uint64_t page_crossing = 0;
  uint64_t target_out_of_page = 0;
  for (unsigned i = 0; i < 20000; ++i) {
    taken += BranchJe(0) + BranchJne(1);
    not_taken += BranchJe(1) + BranchJne(0);
    alternating += BranchJe(i & 1) + BranchJne(i & 1);
  }
  for (unsigned i = 0; i < 10000; ++i) {
    near_taken += BranchJeNear(0) + BranchJneNear(1);
    near_not_taken += BranchJeNear(1) + BranchJneNear(0);
    near_alternating += BranchJeNear(i & 1) + BranchJneNear(i & 1);
  }
  for (unsigned i = 0; i < 1000; ++i) {
    page_crossing += PageEdgeJe(0) + PageEdgeJe(1);
    target_out_of_page += PageTargetJe(0) + PageTargetJe(1);
  }
  printf("branch_fixture taken=%llu not_taken=%llu alternating=%llu\n",
         (unsigned long long)taken, (unsigned long long)not_taken,
         (unsigned long long)alternating);
  printf("branch_near taken=%llu not_taken=%llu alternating=%llu\n",
         (unsigned long long)near_taken, (unsigned long long)near_not_taken,
         (unsigned long long)near_alternating);
  printf("branch_page_edge crossing=%llu target_out_of_page=%llu\n",
         (unsigned long long)page_crossing,
         (unsigned long long)target_out_of_page);
  return taken != 280000 || not_taken != 520000 || alternating != 400000 ||
         near_taken != 420000 || near_not_taken != 720000 ||
         near_alternating != 570000 ||
         page_crossing != 78000 || target_out_of_page != 120000;
}
