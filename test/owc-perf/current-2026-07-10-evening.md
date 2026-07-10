# OWC Blink perf benchmark

- date: 2026-07-10T09:43:22.483Z
- host: Darwin 27.0.0 arm64
- root: /Users/aaron/git/blink
- native: /Users/aaron/git/blink/o/coop/blink/blink
- wasm: /Users/aaron/git/owc/vendor/blink/blink.wasm
- harness: /Users/aaron/git/owc/scripts/blink-node-harness.mjs
- runs: 7, warmups: 1

| task | mode | p50 ms | min ms | max ms | jit blocks p50 | jit bytes p50 |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| startup_exit42 | native_jit_on | 6.8 | 6.5 | 7.2 | 0 | 0 |
| startup_exit42 | native_jit_off | 6.7 | 6.4 | 7.4 | 0 | 0 |
| startup_exit42 | wasm_jit_on | 66.2 | 65.9 | 68.4 | 0 | 0 |
| startup_exit42 | wasm_jit_off | 66.2 | 65.4 | 82.8 | 0 | 0 |
| startup_hello | native_jit_on | 6.6 | 6.4 | 7.0 | 0 | 0 |
| startup_hello | native_jit_off | 6.8 | 6.8 | 7.4 | 0 | 0 |
| startup_hello | wasm_jit_on | 66.5 | 64.9 | 68.4 | 0 | 0 |
| startup_hello | wasm_jit_off | 66.3 | 65.0 | 111.8 | 0 | 0 |
| compute_sse | native_jit_on | 66.8 | 65.7 | 89.0 | 0 | 0 |
| compute_sse | native_jit_off | 698.3 | 662.3 | 809.8 | 0 | 0 |
| compute_sse | wasm_jit_on | 628.4 | 598.2 | 695.6 | 3 | 738 |
| compute_sse | wasm_jit_off | 1740.0 | 1581.8 | 2237.0 | 0 | 0 |
| compute_mix | host_native | 37.0 | 27.1 | 42.2 | 0 | 0 |
| compute_mix | wasm_native | 156.8 | 99.0 | 314.1 | 0 | 0 |
| compute_mix | native_jit_on | 151.1 | 138.7 | 182.0 | 0 | 0 |
| compute_mix | native_jit_off | 554.5 | 511.1 | 636.5 | 0 | 0 |
| compute_mix | wasm_jit_on | 732.6 | 644.1 | 1287.5 | 22 | 6990 |
| compute_mix | wasm_jit_off | 1207.6 | 1083.7 | 1284.4 | 0 | 0 |
| busybox_grep_sort | wasm_jit_on | 1866.6 | 1849.1 | 2106.2 | 785 | 178932 |
| busybox_grep_sort | wasm_jit_off | 4026.1 | 4011.1 | 4103.8 | 0 | 0 |
| esbuild_version | wasm_jit_on | 212.8 | 210.1 | 220.6 | 188 | 48312 |
| esbuild_version | wasm_jit_off | 205.1 | 202.6 | 213.5 | 0 | 0 |
| esbuild_transform | wasm_jit_on | 875.4 | 865.6 | 883.5 | 975 | 241826 |
| esbuild_transform | wasm_jit_off | 1110.2 | 1067.6 | 1212.3 | 0 | 0 |
| go_hello | wasm_jit_on | 103.5 | 102.1 | 105.1 | 7 | 982 |
| go_hello | wasm_jit_off | 102.3 | 101.8 | 103.4 | 0 | 0 |

```json
[
  {
    "task": "startup_exit42",
    "mode": "native_jit_on",
    "p50": 6.7627080000002024,
    "min": 6.492166999999881,
    "max": 7.246958999999833,
    "jitCompiledP50": 0,
    "jitBytesP50": 0
  },
  {
    "task": "startup_exit42",
    "mode": "native_jit_off",
    "p50": 6.66841700000009,
    "min": 6.382415999999921,
    "max": 7.442332999999962,
    "jitCompiledP50": 0,
    "jitBytesP50": 0
  },
  {
    "task": "startup_exit42",
    "mode": "wasm_jit_on",
    "p50": 66.23350000000005,
    "min": 65.86954199999991,
    "max": 68.35349999999994,
    "jitCompiledP50": 0,
    "jitBytesP50": 0
  },
  {
    "task": "startup_exit42",
    "mode": "wasm_jit_off",
    "p50": 66.17441699999972,
    "min": 65.40074999999979,
    "max": 82.8464170000002,
    "jitCompiledP50": 0,
    "jitBytesP50": 0
  },
  {
    "task": "startup_hello",
    "mode": "native_jit_on",
    "p50": 6.594540999999936,
    "min": 6.425917000000027,
    "max": 7.009916999999859,
    "jitCompiledP50": 0,
    "jitBytesP50": 0
  },
  {
    "task": "startup_hello",
    "mode": "native_jit_off",
    "p50": 6.840875000000324,
    "min": 6.8028330000001915,
    "max": 7.372542000000067,
    "jitCompiledP50": 0,
    "jitBytesP50": 0
  },
  {
    "task": "startup_hello",
    "mode": "wasm_jit_on",
    "p50": 66.49333399999978,
    "min": 64.85162500000024,
    "max": 68.44212500000003,
    "jitCompiledP50": 0,
    "jitBytesP50": 0
  },
  {
    "task": "startup_hello",
    "mode": "wasm_jit_off",
    "p50": 66.25816699999996,
    "min": 64.99837500000012,
    "max": 111.80516699999998,
    "jitCompiledP50": 0,
    "jitBytesP50": 0
  },
  {
    "task": "compute_sse",
    "mode": "native_jit_on",
    "p50": 66.80025000000023,
    "min": 65.72050000000036,
    "max": 89.04045899999983,
    "jitCompiledP50": 0,
    "jitBytesP50": 0
  },
  {
    "task": "compute_sse",
    "mode": "native_jit_off",
    "p50": 698.3464589999994,
    "min": 662.3477500000008,
    "max": 809.7549589999999,
    "jitCompiledP50": 0,
    "jitBytesP50": 0
  },
  {
    "task": "compute_sse",
    "mode": "wasm_jit_on",
    "p50": 628.4167079999988,
    "min": 598.2325830000009,
    "max": 695.6361250000009,
    "jitCompiledP50": 3,
    "jitBytesP50": 738
  },
  {
    "task": "compute_sse",
    "mode": "wasm_jit_off",
    "p50": 1740.0476249999992,
    "min": 1581.7900829999999,
    "max": 2236.9844999999987,
    "jitCompiledP50": 0,
    "jitBytesP50": 0
  },
  {
    "task": "compute_mix",
    "mode": "host_native",
    "p50": 36.96258300000045,
    "min": 27.10558300000048,
    "max": 42.23608400000012,
    "jitCompiledP50": 0,
    "jitBytesP50": 0
  },
  {
    "task": "compute_mix",
    "mode": "wasm_native",
    "p50": 156.83016599999974,
    "min": 99.04312500000015,
    "max": 314.1330830000006,
    "jitCompiledP50": 0,
    "jitBytesP50": 0
  },
  {
    "task": "compute_mix",
    "mode": "native_jit_on",
    "p50": 151.13370900000155,
    "min": 138.72816700000112,
    "max": 182.02024999999776,
    "jitCompiledP50": 0,
    "jitBytesP50": 0
  },
  {
    "task": "compute_mix",
    "mode": "native_jit_off",
    "p50": 554.5328749999971,
    "min": 511.1015419999967,
    "max": 636.4846670000043,
    "jitCompiledP50": 0,
    "jitBytesP50": 0
  },
  {
    "task": "compute_mix",
    "mode": "wasm_jit_on",
    "p50": 732.575417,
    "min": 644.1337079999939,
    "max": 1287.4579589999994,
    "jitCompiledP50": 22,
    "jitBytesP50": 6990
  },
  {
    "task": "compute_mix",
    "mode": "wasm_jit_off",
    "p50": 1207.5954590000038,
    "min": 1083.6616670000003,
    "max": 1284.4089999999997,
    "jitCompiledP50": 0,
    "jitBytesP50": 0
  },
  {
    "task": "busybox_grep_sort",
    "mode": "wasm_jit_on",
    "p50": 1866.6471670000028,
    "min": 1849.1302499999947,
    "max": 2106.2371669999993,
    "jitCompiledP50": 785,
    "jitBytesP50": 178932
  },
  {
    "task": "busybox_grep_sort",
    "mode": "wasm_jit_off",
    "p50": 4026.090916000001,
    "min": 4011.121207999997,
    "max": 4103.796375000005,
    "jitCompiledP50": 0,
    "jitBytesP50": 0
  },
  {
    "task": "esbuild_version",
    "mode": "wasm_jit_on",
    "p50": 212.7711249999993,
    "min": 210.05558299999393,
    "max": 220.64633299999696,
    "jitCompiledP50": 188,
    "jitBytesP50": 48312
  },
  {
    "task": "esbuild_version",
    "mode": "wasm_jit_off",
    "p50": 205.1083329999965,
    "min": 202.64450000000943,
    "max": 213.5405000000028,
    "jitCompiledP50": 0,
    "jitBytesP50": 0
  },
  {
    "task": "esbuild_transform",
    "mode": "wasm_jit_on",
    "p50": 875.4015420000069,
    "min": 865.5786250000092,
    "max": 883.5448330000072,
    "jitCompiledP50": 975,
    "jitBytesP50": 241826
  },
  {
    "task": "esbuild_transform",
    "mode": "wasm_jit_off",
    "p50": 1110.244584,
    "min": 1067.5508750000008,
    "max": 1212.3012919999892,
    "jitCompiledP50": 0,
    "jitBytesP50": 0
  },
  {
    "task": "go_hello",
    "mode": "wasm_jit_on",
    "p50": 103.50800000000163,
    "min": 102.07562499999767,
    "max": 105.1474589999998,
    "jitCompiledP50": 7,
    "jitBytesP50": 982
  },
  {
    "task": "go_hello",
    "mode": "wasm_jit_off",
    "p50": 102.25187500000175,
    "min": 101.8083340000012,
    "max": 103.42587500000081,
    "jitCompiledP50": 0,
    "jitBytesP50": 0
  }
]
```
