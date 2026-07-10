#!/usr/bin/env node
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import process from 'node:process';
import { spawnSync } from 'node:child_process';
import { performance } from 'node:perf_hooks';

const root = path.resolve(new URL('..', import.meta.url).pathname);
const owcRoot = process.env.OWC_ROOT || '/Users/aaron/git/owc';
const runs = Number(process.env.BLINK_PERF_RUNS || 7);
const warmups = Number(process.env.BLINK_PERF_WARMUPS || 1);
const nativeBlink = process.env.BLINK_PERF_NATIVE || path.join(root, 'o/coop/blink/blink');
const wasmBlink = process.env.BLINK_PERF_WASM || path.join(root, 'o/owc-wasm/post/blink.wasm');
const harness = process.env.BLINK_PERF_HARNESS ||
  path.join(owcRoot, 'scripts/blink-node-harness.mjs');
const outDir = path.join(root, 'o/perf');
const perfBin = path.join(outDir, 'compute_sse');
const mixBin = path.join(outDir, 'compute_mix');
const mixHostBin = path.join(outDir, 'compute_mix_host');
const mixWasiBin = path.join(outDir, 'compute_mix.wasi.wasm');
const wasiRunner = new URL('./owc-wasi-run.mjs', import.meta.url).pathname;
const busybox = path.join(root, 'o/coop/owc-threaded/busybox');
const goHello = path.join(root, 'o/coop/owc-threaded/go_hello');
const exit42 = path.join(owcRoot, 'src/tests/fixtures/elf/exit42');
const hello = path.join(owcRoot, 'src/tests/fixtures/elf/hello');
const esbuildBin = path.join(outDir, 'esbuild-linux-x64/package/bin/esbuild');
const busyboxInput = path.join(outDir, 'busybox-input.txt');
const esbuildInput = path.join(outDir, 'esbuild-input.js');
const esbuildOut = path.join(outDir, 'esbuild-out.js');

function runChecked(cmd, args, opts = {}) {
  const res = spawnSync(cmd, args, {
    cwd: opts.cwd || root,
    env: { ...process.env, ...(opts.env || {}) },
    encoding: 'utf8',
    maxBuffer: 128 * 1024 * 1024,
  });
  if (res.error) throw res.error;
  const expect = opts.expect ?? 0;
  if (res.status !== expect) {
    throw new Error(
      `${cmd} ${args.join(' ')} exited ${res.status}, expected ${expect}\n` +
      `stdout:\n${res.stdout}\nstderr:\n${res.stderr}`,
    );
  }
  return res;
}

function newer(a, b) {
  try {
    return fs.statSync(a).mtimeMs >= fs.statSync(b).mtimeMs;
  } catch {
    return false;
  }
}

function ensureFixtures() {
  fs.mkdirSync(outDir, { recursive: true });
  const src = path.join(root, 'test/owc-perf/compute_sse.c');
  const zig = process.env.ZIG || '/opt/homebrew/bin/zig';
  runChecked(zig, [
    'cc',
    '-target',
    'x86_64-linux-musl',
    '-static',
    '-O2',
    '-march=x86_64',
    '-mno-sse4.1',
    '-mno-avx',
    src,
    '-o',
    perfBin,
  ]);
  const mixSrc = path.join(root, 'test/owc-perf/compute_mix.c');
  runChecked(zig, [
    'cc',
    '-target',
    'x86_64-linux-musl',
    '-static',
    '-O2',
    '-march=x86_64',
    '-mno-sse4.1',
    '-mno-avx',
    mixSrc,
    '-o',
    mixBin,
  ]);
  // Host-native build of the same source: the true "no emulation" baseline.
  runChecked(process.env.HOST_CC || 'cc', ['-O2', mixSrc, '-o', mixHostBin]);
  // Compiled straight to wasm32-wasi (clang codegen, no x86 in the loop at
  // all): isolates "cost of running in wasm" from "cost of emulating x86_64
  // in wasm" — the gap between this and wasm_jit_on is pure JIT overhead.
  runChecked(zig, [
    'cc',
    '-target',
    'wasm32-wasi',
    '-O2',
    mixSrc,
    '-o',
    mixWasiBin,
  ]);
  if (!fs.existsSync(busyboxInput)) {
    const lines = [];
    for (let i = 0; i < 6000; ++i) {
      const tag = i % 11 === 0 ? 'needle' : 'plain';
      lines.push(`${tag}-${(6000 - i).toString().padStart(4, '0')} field ${(i * 2654435761) >>> 0}`);
    }
    fs.writeFileSync(busyboxInput, `${lines.join('\n')}\n`);
  }
  if (!fs.existsSync(esbuildInput)) {
    const parts = [];
    for (let i = 0; i < 80; ++i) {
      parts.push(`export const v${i} = ${i} * ${i + 3};`);
    }
    parts.push('export function total() {');
    parts.push(`  return [${Array.from({ length: 80 }, (_, i) => `v${i}`).join(',')}].reduce((a, b) => a + b, 0);`);
    parts.push('}');
    parts.push('console.log(total());');
    fs.writeFileSync(esbuildInput, `${parts.join('\n')}\n`);
  }
  if (!fs.existsSync(esbuildBin)) {
    stageEsbuild();
  }
}

function stageEsbuild() {
  const packageJson = path.join(owcRoot, 'node_modules/esbuild/package.json');
  const version = JSON.parse(fs.readFileSync(packageJson, 'utf8')).version;
  const npmDir = path.join(outDir, 'npm');
  fs.mkdirSync(npmDir, { recursive: true });
  const pack = runChecked('npm', [
    'pack',
    `@esbuild/linux-x64@${version}`,
    '--pack-destination',
    npmDir,
    '--silent',
  ]);
  const tarball = pack.stdout.trim().split(/\s+/).pop();
  if (!tarball) throw new Error('npm pack did not print a tarball name');
  const stageDir = path.join(outDir, 'esbuild-linux-x64');
  fs.rmSync(stageDir, { recursive: true, force: true });
  fs.mkdirSync(stageDir, { recursive: true });
  runChecked('tar', ['-xzf', path.join(npmDir, tarball), '-C', stageDir]);
}

function p50(values) {
  const sorted = [...values].sort((a, b) => a - b);
  return sorted[Math.floor(sorted.length / 2)];
}

function fmt(n) {
  return n.toFixed(1);
}

function parseJitStats(stderr) {
  const m = /jit_stats enabled=(\d+) compiled=(\d+) freed=(\d+) active=(\d+) bytes=(\d+)/.exec(stderr);
  if (!m) return null;
  return {
    enabled: Number(m[1]),
    compiled: Number(m[2]),
    freed: Number(m[3]),
    active: Number(m[4]),
    bytes: Number(m[5]),
  };
}

function shQuote(s) {
  return `'${String(s).replace(/'/g, `'\\''`)}'`;
}

function timed(cmd, args, opts = {}) {
  const start = performance.now();
  const res = spawnSync(cmd, args, {
    cwd: opts.cwd || root,
    env: { ...process.env, ...(opts.env || {}) },
    input: opts.input || '',
    encoding: 'utf8',
    maxBuffer: 128 * 1024 * 1024,
  });
  const ms = performance.now() - start;
  if (res.error) throw res.error;
  const expect = opts.expect ?? 0;
  if (res.status !== expect) {
    throw new Error(
      `${opts.name || cmd} exited ${res.status}, expected ${expect}\n` +
      `stdout:\n${res.stdout}\nstderr:\n${res.stderr}`,
    );
  }
  return { ms, stdout: res.stdout, stderr: res.stderr, jit: parseJitStats(res.stderr) };
}

function timedShell(script, opts = {}) {
  return timed('/bin/sh', ['-c', script], opts);
}

function nativeArgs(jit, elf, args = []) {
  return [jit ? '-m' : '-jm', elf, ...args];
}

function wasmArgs(elf, args = []) {
  return [harness, wasmBlink, elf, ...args];
}

function taskMatrix() {
  const busyboxScript =
    `i=0; while [ $i -lt 2 ]; do ` +
    `${busybox} grep needle ${busyboxInput} | ${busybox} sort >/dev/null || exit 2; ` +
    `i=$((i+1)); done`;
  const esbuildTransform = [
    '--bundle',
    '--platform=node',
    '--format=cjs',
    '--loader=js',
    `--outfile=${esbuildOut}`,
  ];
  return [
    { name: 'startup_exit42', elf: exit42, args: [], expect: 42 },
    { name: 'startup_hello', elf: hello, args: [] },
    { name: 'compute_sse', elf: perfBin, args: ['3000000'] },
    {
      name: 'compute_mix',
      elf: mixBin,
      hostBin: mixHostBin,
      wasiBin: mixWasiBin,
      args: ['400'],
    },
    {
      name: 'busybox_grep_sort',
      elf: busybox,
      args: ['sh', '-c', busyboxScript],
      skipNative: true,
    },
    { name: 'esbuild_version', elf: esbuildBin, args: ['--version'], skipNative: true },
    {
      name: 'esbuild_transform',
      elf: esbuildBin,
      args: esbuildTransform,
      stdinFile: esbuildInput,
      skipNative: true,
    },
    { name: 'go_hello', elf: goHello, args: [], skipNative: true },
  ];
}

function runOne(task, mode) {
  if (mode.engine === 'host') {
    return timed(task.hostBin, task.args, {
      name: `${task.name}/${mode.name}`,
      expect: task.expect,
      env: mode.env,
      input: task.input,
    });
  }
  if (mode.engine === 'wasi') {
    return timed(process.execPath, [wasiRunner, task.wasiBin, ...task.args], {
      name: `${task.name}/${mode.name}`,
      expect: task.expect,
      env: mode.env,
      input: task.input,
    });
  }
  if (mode.engine === 'native') {
    return timed(nativeBlink, nativeArgs(mode.jit, task.elf, task.args), {
      name: `${task.name}/${mode.name}`,
      expect: task.expect,
      env: mode.env,
      input: task.input,
    });
  }
  const wasmEnv = {
    BLINK_NODE_HARNESS_JIT_STATS: '1',
    ...(mode.jit ? {} : { BLINK_NODE_HARNESS_JIT: '0' }),
    ...mode.env,
  };
  if (task.stdinFile) {
    const script = [
      'cat',
      shQuote(task.stdinFile),
      '|',
      shQuote(process.execPath),
      shQuote(harness),
      shQuote(wasmBlink),
      shQuote(task.elf),
      ...task.args.map(shQuote),
    ].join(' ');
    return timedShell(script, {
      name: `${task.name}/${mode.name}`,
      expect: task.expect,
      env: wasmEnv,
    });
  }
  return timed(process.execPath, wasmArgs(task.elf, task.args), {
    name: `${task.name}/${mode.name}`,
    expect: task.expect,
    env: wasmEnv,
    input: task.input,
  });
}

function summarize(samples) {
  const ms = samples.map((s) => s.ms);
  const compiled = samples.map((s) => s.jit?.compiled ?? 0);
  const bytes = samples.map((s) => s.jit?.bytes ?? 0);
  return {
    p50: p50(ms),
    min: Math.min(...ms),
    max: Math.max(...ms),
    jitCompiledP50: p50(compiled),
    jitBytesP50: p50(bytes),
  };
}

// --profile: after timing each wasm_jit_on task, run one extra UNTIMED pass
// with OWC_JIT_PROFILE=1 and append the dynamic record histogram to the
// report. Uses the harness's in-tree profiler (owc scripts/blink-node-harness
// .mjs); helper names resolve when wasmBlink is unstripped.
const profileEnabled = process.argv.includes('--profile');

function profileOne(task) {
  try {
    const res = timed(process.execPath, wasmArgs(task.elf, task.args), {
      name: `${task.name}/profile`,
      expect: task.expect,
      env: { OWC_JIT_PROFILE: '1' },
      input: task.input,
    });
    const lines = res.stderr
      .split('\n')
      .filter((l) => l.startsWith('jit_profile') || l.startsWith('  '));
    return lines.join('\n');
  } catch (e) {
    return `profile failed: ${e?.message?.split('\n')[0] ?? e}`;
  }
}

function main() {
  ensureFixtures();
  const modes = [
    { name: 'host_native', engine: 'host' },
    { name: 'wasm_native', engine: 'wasi' },
    { name: 'native_jit_on', engine: 'native', jit: true },
    { name: 'native_jit_off', engine: 'native', jit: false },
    { name: 'wasm_jit_on', engine: 'wasm', jit: true },
    { name: 'wasm_jit_off', engine: 'wasm', jit: false },
  ];
  const results = [];
  for (const task of taskMatrix()) {
    for (const mode of modes) {
      if (task.skipNative && mode.engine === 'native') continue;
      if (mode.engine === 'host' && !task.hostBin) continue;
      if (mode.engine === 'wasi' && !task.wasiBin) continue;
      for (let i = 0; i < warmups; ++i) runOne(task, mode);
      const samples = [];
      for (let i = 0; i < runs; ++i) samples.push(runOne(task, mode));
      results.push({ task: task.name, mode: mode.name, ...summarize(samples) });
      process.stderr.write(`bench ${task.name} ${mode.name} p50=${fmt(results.at(-1).p50)}ms\n`);
    }
  }
  const profiles = [];
  if (profileEnabled) {
    for (const task of taskMatrix()) {
      if (task.stdinFile) continue; // shell-piped tasks: profile manually
      process.stderr.write(`profile ${task.name}\n`);
      profiles.push({ task: task.name, report: profileOne(task) });
    }
  }
  console.log(`# OWC Blink perf benchmark

- date: ${new Date().toISOString()}
- host: ${os.type()} ${os.release()} ${os.arch()}
- root: ${root}
- native: ${nativeBlink}
- wasm: ${wasmBlink}
- harness: ${harness}
- runs: ${runs}, warmups: ${warmups}

| task | mode | p50 ms | min ms | max ms | jit blocks p50 | jit bytes p50 |
| --- | --- | ---: | ---: | ---: | ---: | ---: |`);
  for (const r of results) {
    console.log(`| ${r.task} | ${r.mode} | ${fmt(r.p50)} | ${fmt(r.min)} | ${fmt(r.max)} | ${r.jitCompiledP50} | ${r.jitBytesP50} |`);
  }
  console.log('');
  for (const p of profiles) {
    console.log(`## jit profile: ${p.task}\n\n\`\`\`\n${p.report}\n\`\`\`\n`);
  }
  console.log('```json');
  console.log(JSON.stringify(results, null, 2));
  console.log('```');
}

main();
