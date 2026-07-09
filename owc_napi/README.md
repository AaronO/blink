# OWC N-API guest shim

This directory is intentionally standalone. It does not edit blink loader or
syscall files.

`libowc_napi.c` exports the N-API symbols that a linux-x64 `.node` addon expects
to bind (`napi_create_string_utf8`, `napi_set_named_property`, `napi_create_function`,
and the other MVP calls). Each exported function packs its arguments into u64
slots and calls exactly one unresolved shim dependency:

```c
__owc_napi_host_call(op, env, argc, argv)
```

Blink's OWC wasm build exports `__owc_napi_host_call` as the import forwarder:

```c
owc.napi(op, env, argc, argv_ptr, 0)
```

That export is for the OWC host to call. A real `.node` loaded by musl still
needs an x86-64 guest-visible provider for `__owc_napi_host_call` (for example a
tiny trampoline library or loader/harness symbol) so the guest dynamic linker can
resolve this shim dependency.

Build:

```sh
./owc_napi/build.sh
```

The output `libowc_napi.so` should be seeded next to addons or into the musl
sysroot once dynamic `dlopen` has a stable library search path.
