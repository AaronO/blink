#!/usr/bin/env node
// Minimal wasm32-wasi runner used by owc-perf-bench.mjs's wasm_native mode:
// runs a program compiled straight to wasm (no x86_64 emulation involved),
// as the "cost of wasm itself" baseline against wasm_jit_on/off.
import { readFileSync } from 'node:fs';
import { WASI } from 'node:wasi';

const [, , wasmPath, ...args] = process.argv;
const wasi = new WASI({
  version: 'preview1',
  args: [wasmPath, ...args],
  env: process.env,
  returnOnExit: true,
});
const bytes = readFileSync(wasmPath);
const mod = await WebAssembly.compile(bytes);
const inst = await WebAssembly.instantiate(mod, wasi.getImportObject());
process.exit(wasi.start(inst));
