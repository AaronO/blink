# OWC Blink perf benchmark

- date: 2026-07-09T17:00:32.577Z
- host: Darwin 27.0.0 arm64
- root: /Users/aaron/git/blink
- native: /Users/aaron/git/blink/o/coop/blink/blink
- wasm: /Users/aaron/git/blink/o/owc-wasm/post/blink.wasm
- harness: /Users/aaron/git/owc/scripts/blink-node-harness.mjs
- runs: 7, warmups: 1

| task | mode | p50 ms | min ms | max ms | jit blocks p50 | jit bytes p50 |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| startup_exit42 | native_jit_on | 6.8 | 6.6 | 7.1 | 0 | 0 |
| startup_exit42 | native_jit_off | 7.1 | 6.4 | 8.0 | 0 | 0 |
| startup_exit42 | wasm_jit_on | 78.6 | 78.2 | 81.0 | 0 | 0 |
| startup_exit42 | wasm_jit_off | 79.9 | 79.0 | 80.9 | 0 | 0 |
| startup_hello | native_jit_on | 7.0 | 6.5 | 7.5 | 0 | 0 |
| startup_hello | native_jit_off | 6.5 | 6.4 | 6.9 | 0 | 0 |
| startup_hello | wasm_jit_on | 79.6 | 78.6 | 80.9 | 0 | 0 |
| startup_hello | wasm_jit_off | 80.7 | 79.2 | 81.9 | 0 | 0 |
| compute_sse | native_jit_on | 82.0 | 81.7 | 86.2 | 0 | 0 |
| compute_sse | native_jit_off | 852.4 | 851.1 | 890.0 | 0 | 0 |
| compute_sse | wasm_jit_on | 955.7 | 949.9 | 963.9 | 3 | 606 |
| compute_sse | wasm_jit_off | 2038.2 | 1999.8 | 2145.5 | 0 | 0 |
| compute_mix | host_native | 23.0 | 22.7 | 23.6 | 0 | 0 |
| compute_mix | wasm_native | 88.9 | 87.7 | 90.1 | 0 | 0 |
| compute_mix | native_jit_on | 160.2 | 158.4 | 164.1 | 0 | 0 |
| compute_mix | native_jit_off | 633.5 | 627.9 | 655.7 | 0 | 0 |
| compute_mix | wasm_jit_on | 834.0 | 830.4 | 856.4 | 22 | 5532 |
| compute_mix | wasm_jit_off | 1330.8 | 1320.8 | 1365.0 | 0 | 0 |
| busybox_grep_sort | wasm_jit_on | 3290.9 | 3261.0 | 5351.5 | 785 | 125898 |
| busybox_grep_sort | wasm_jit_off | 5273.8 | 5115.6 | 5337.1 | 0 | 0 |
| esbuild_version | wasm_jit_on | 275.0 | 270.7 | 322.3 | 188 | 34536 |
| esbuild_version | wasm_jit_off | 260.8 | 259.9 | 264.2 | 0 | 0 |
| esbuild_transform | wasm_jit_on | 1236.5 | 1212.3 | 1252.3 | 972 | 167860 |
| esbuild_transform | wasm_jit_off | 1422.7 | 1403.2 | 1476.3 | 0 | 0 |
| go_hello | wasm_jit_on | 130.1 | 125.7 | 130.6 | 7 | 766 |
| go_hello | wasm_jit_off | 128.8 | 124.7 | 133.8 | 0 | 0 |

```json
[
  {
    "task": "startup_exit42",
    "mode": "native_jit_on",
    "p50": 6.754875000000084,
    "min": 6.591499999999996,
    "max": 7.103166999999985,
    "jitCompiledP50": 0,
    "jitBytesP50": 0
  },
  {
    "task": "startup_exit42",
    "mode": "native_jit_off",
    "p50": 7.127291000000014,
    "min": 6.419709000000012,
    "max": 7.953917000000047,
    "jitCompiledP50": 0,
    "jitBytesP50": 0
  },
  {
    "task": "startup_exit42",
    "mode": "wasm_jit_on",
    "p50": 78.56304099999988,
    "min": 78.19824999999992,
    "max": 80.98995800000012,
    "jitCompiledP50": 0,
    "jitBytesP50": 0
  },
  {
    "task": "startup_exit42",
    "mode": "wasm_jit_off",
    "p50": 79.92116699999997,
    "min": 78.99245799999994,
    "max": 80.86795799999982,
    "jitCompiledP50": 0,
    "jitBytesP50": 0
  },
  {
    "task": "startup_hello",
    "mode": "native_jit_on",
    "p50": 7.026458999999704,
    "min": 6.505583000000115,
    "max": 7.480499999999665,
    "jitCompiledP50": 0,
    "jitBytesP50": 0
  },
  {
    "task": "startup_hello",
    "mode": "native_jit_off",
    "p50": 6.526292000000012,
    "min": 6.374083000000155,
    "max": 6.875791999999819,
    "jitCompiledP50": 0,
    "jitBytesP50": 0
  },
  {
    "task": "startup_hello",
    "mode": "wasm_jit_on",
    "p50": 79.6295839999998,
    "min": 78.59329200000002,
    "max": 80.9269589999999,
    "jitCompiledP50": 0,
    "jitBytesP50": 0
  },
  {
    "task": "startup_hello",
    "mode": "wasm_jit_off",
    "p50": 80.67250000000013,
    "min": 79.2049579999998,
    "max": 81.85479200000009,
    "jitCompiledP50": 0,
    "jitBytesP50": 0
  },
  {
    "task": "compute_sse",
    "mode": "native_jit_on",
    "p50": 82.04029200000059,
    "min": 81.71412499999997,
    "max": 86.18862499999977,
    "jitCompiledP50": 0,
    "jitBytesP50": 0
  },
  {
    "task": "compute_sse",
    "mode": "native_jit_off",
    "p50": 852.4445000000005,
    "min": 851.1030420000006,
    "max": 889.9656250000007,
    "jitCompiledP50": 0,
    "jitBytesP50": 0
  },
  {
    "task": "compute_sse",
    "mode": "wasm_jit_on",
    "p50": 955.6645840000001,
    "min": 949.9404590000013,
    "max": 963.929791999999,
    "jitCompiledP50": 3,
    "jitBytesP50": 606
  },
  {
    "task": "compute_sse",
    "mode": "wasm_jit_off",
    "p50": 2038.1659169999984,
    "min": 1999.8058749999982,
    "max": 2145.4999159999934,
    "jitCompiledP50": 0,
    "jitBytesP50": 0
  },
  {
    "task": "compute_mix",
    "mode": "host_native",
    "p50": 22.961959000000206,
    "min": 22.724333000005572,
    "max": 23.61804200000188,
    "jitCompiledP50": 0,
    "jitBytesP50": 0
  },
  {
    "task": "compute_mix",
    "mode": "wasm_native",
    "p50": 88.90012500000012,
    "min": 87.69587499999761,
    "max": 90.06958299999678,
    "jitCompiledP50": 0,
    "jitBytesP50": 0
  },
  {
    "task": "compute_mix",
    "mode": "native_jit_on",
    "p50": 160.22324999999546,
    "min": 158.4311250000028,
    "max": 164.06141699999716,
    "jitCompiledP50": 0,
    "jitBytesP50": 0
  },
  {
    "task": "compute_mix",
    "mode": "native_jit_off",
    "p50": 633.4746249999953,
    "min": 627.9212919999991,
    "max": 655.6577090000064,
    "jitCompiledP50": 0,
    "jitBytesP50": 0
  },
  {
    "task": "compute_mix",
    "mode": "wasm_jit_on",
    "p50": 833.9762919999994,
    "min": 830.3790420000005,
    "max": 856.3725840000043,
    "jitCompiledP50": 22,
    "jitBytesP50": 5532
  },
  {
    "task": "compute_mix",
    "mode": "wasm_jit_off",
    "p50": 1330.8238750000019,
    "min": 1320.8142919999955,
    "max": 1365.0375839999979,
    "jitCompiledP50": 0,
    "jitBytesP50": 0
  },
  {
    "task": "busybox_grep_sort",
    "mode": "wasm_jit_on",
    "p50": 3290.883958999999,
    "min": 3261.0445420000033,
    "max": 5351.516458999991,
    "jitCompiledP50": 785,
    "jitBytesP50": 125898
  },
  {
    "task": "busybox_grep_sort",
    "mode": "wasm_jit_off",
    "p50": 5273.806625000012,
    "min": 5115.567083000002,
    "max": 5337.1052920000075,
    "jitCompiledP50": 0,
    "jitBytesP50": 0
  },
  {
    "task": "esbuild_version",
    "mode": "wasm_jit_on",
    "p50": 275.03575000001,
    "min": 270.74695800000336,
    "max": 322.29770900000585,
    "jitCompiledP50": 188,
    "jitBytesP50": 34536
  },
  {
    "task": "esbuild_version",
    "mode": "wasm_jit_off",
    "p50": 260.8216670000111,
    "min": 259.94537499998114,
    "max": 264.2320839999884,
    "jitCompiledP50": 0,
    "jitBytesP50": 0
  },
  {
    "task": "esbuild_transform",
    "mode": "wasm_jit_on",
    "p50": 1236.5053330000082,
    "min": 1212.2779169999994,
    "max": 1252.2948329999927,
    "jitCompiledP50": 972,
    "jitBytesP50": 167860
  },
  {
    "task": "esbuild_transform",
    "mode": "wasm_jit_off",
    "p50": 1422.6902920000139,
    "min": 1403.217875000002,
    "max": 1476.2549999999756,
    "jitCompiledP50": 0,
    "jitBytesP50": 0
  },
  {
    "task": "go_hello",
    "mode": "wasm_jit_on",
    "p50": 130.05033299999195,
    "min": 125.6559160000179,
    "max": 130.56100000001607,
    "jitCompiledP50": 7,
    "jitBytesP50": 766
  },
  {
    "task": "go_hello",
    "mode": "wasm_jit_off",
    "p50": 128.81058299998404,
    "min": 124.68083300002036,
    "max": 133.84025000000838,
    "jitCompiledP50": 0,
    "jitBytesP50": 0
  }
]
```
