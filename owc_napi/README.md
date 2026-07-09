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

The pending blink integration point is to resolve `__owc_napi_host_call` to an
x86-64 trampoline that enters blink and calls the wasm import:

```c
owc.napi(op, env, argc, argv_ptr, 0)
```

Build:

```sh
./owc_napi/build.sh
```

The output `libowc_napi.so` should be seeded next to addons or into the musl
sysroot once dynamic `dlopen` has a stable library search path.
