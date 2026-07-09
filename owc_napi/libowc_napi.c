#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#include "owc_napi_ops.h"

#define NAPI_AUTO_LENGTH ((size_t)-1)

typedef struct napi_env__ *napi_env;
typedef struct napi_value__ *napi_value;
typedef struct napi_callback_info__ *napi_callback_info;
typedef struct napi_ref__ *napi_ref;

typedef enum {
  napi_ok = 0,
  napi_invalid_arg = 1,
  napi_object_expected = 2,
  napi_string_expected = 3,
  napi_name_expected = 4,
  napi_function_expected = 5,
  napi_number_expected = 6,
  napi_boolean_expected = 7,
  napi_array_expected = 8,
  napi_generic_failure = 9,
  napi_pending_exception = 10,
  napi_cancelled = 11,
  napi_escape_called_twice = 12,
  napi_handle_scope_mismatch = 13,
  napi_callback_scope_mismatch = 14,
  napi_queue_full = 15,
  napi_closing = 16,
  napi_bigint_expected = 17,
  napi_date_expected = 18,
  napi_arraybuffer_expected = 19,
  napi_detachable_arraybuffer_expected = 20,
  napi_would_deadlock = 21,
} napi_status;

typedef enum {
  napi_undefined = 0,
  napi_null = 1,
  napi_boolean = 2,
  napi_number = 3,
  napi_string = 4,
  napi_symbol = 5,
  napi_object = 6,
  napi_function = 7,
  napi_external = 8,
  napi_bigint = 9,
} napi_valuetype;

typedef napi_value (*napi_callback)(napi_env env, napi_callback_info info);

typedef struct napi_module {
  int32_t nm_version;
  uint32_t nm_flags;
  const char *nm_filename;
  napi_value (*nm_register_func)(napi_env env, napi_value exports);
  const char *nm_modname;
  void *nm_priv;
  void *reserved[4];
} napi_module;

/*
 * This is the single loader/trampoline dependency for the guest shim. It must
 * be resolved to x86-64 code that traps into blink and then to the wasm import:
 *   owc.napi(op, env, argc, argv_ptr, 0)
 */
__attribute__((visibility("default"))) extern int32_t __owc_napi_host_call(
    int32_t op, uintptr_t env, uint32_t argc, const uint64_t *argv);

static size_t owc_strlen(const char *s) {
  size_t n = 0;
  if (!s) return 0;
  while (s[n]) ++n;
  return n;
}

static uint64_t owc_len(size_t n) {
  return n == NAPI_AUTO_LENGTH ? UINT64_MAX : (uint64_t)n;
}

static napi_status owc_call(int32_t op, napi_env env, uint32_t argc,
                            const uint64_t *argv) {
  return (napi_status)__owc_napi_host_call(op, (uintptr_t)env, argc, argv);
}

__attribute__((visibility("default"))) napi_status
napi_get_undefined(napi_env env, napi_value *result) {
  uint64_t argv[] = {(uintptr_t)result};
  return owc_call(OWC_NAPI_OP_GET_UNDEFINED, env, 1, argv);
}

__attribute__((visibility("default"))) napi_status napi_get_null(
    napi_env env, napi_value *result) {
  uint64_t argv[] = {(uintptr_t)result};
  return owc_call(OWC_NAPI_OP_GET_NULL, env, 1, argv);
}

__attribute__((visibility("default"))) napi_status napi_get_global(
    napi_env env, napi_value *result) {
  uint64_t argv[] = {(uintptr_t)result};
  return owc_call(OWC_NAPI_OP_GET_GLOBAL, env, 1, argv);
}

__attribute__((visibility("default"))) napi_status napi_get_boolean(
    napi_env env, bool value, napi_value *result) {
  uint64_t argv[] = {value ? 1u : 0u, (uintptr_t)result};
  return owc_call(OWC_NAPI_OP_GET_BOOLEAN, env, 2, argv);
}

__attribute__((visibility("default"))) napi_status napi_typeof(
    napi_env env, napi_value value, napi_valuetype *result) {
  uint64_t argv[] = {(uintptr_t)value, (uintptr_t)result};
  return owc_call(OWC_NAPI_OP_TYPEOF, env, 2, argv);
}

__attribute__((visibility("default"))) napi_status napi_create_object(
    napi_env env, napi_value *result) {
  uint64_t argv[] = {(uintptr_t)result};
  return owc_call(OWC_NAPI_OP_CREATE_OBJECT, env, 1, argv);
}

__attribute__((visibility("default"))) napi_status napi_create_string_utf8(
    napi_env env, const char *str, size_t length, napi_value *result) {
  uint64_t argv[] = {(uintptr_t)str, owc_len(length), (uintptr_t)result};
  return owc_call(OWC_NAPI_OP_CREATE_STRING_UTF8, env, 3, argv);
}

__attribute__((visibility("default"))) napi_status napi_get_value_string_utf8(
    napi_env env, napi_value value, char *buf, size_t bufsize, size_t *result) {
  uint64_t argv[] = {
      (uintptr_t)value,
      (uintptr_t)buf,
      (uint64_t)bufsize,
      (uintptr_t)result,
  };
  return owc_call(OWC_NAPI_OP_GET_VALUE_STRING_UTF8, env, 4, argv);
}

__attribute__((visibility("default"))) napi_status napi_set_named_property(
    napi_env env, napi_value object, const char *utf8name, napi_value value) {
  uint64_t argv[] = {
      (uintptr_t)object,
      (uintptr_t)utf8name,
      (uint64_t)owc_strlen(utf8name),
      (uintptr_t)value,
  };
  return owc_call(OWC_NAPI_OP_SET_NAMED_PROPERTY, env, 4, argv);
}

__attribute__((visibility("default"))) napi_status napi_get_named_property(
    napi_env env, napi_value object, const char *utf8name, napi_value *result) {
  uint64_t argv[] = {
      (uintptr_t)object,
      (uintptr_t)utf8name,
      (uint64_t)owc_strlen(utf8name),
      (uintptr_t)result,
  };
  return owc_call(OWC_NAPI_OP_GET_NAMED_PROPERTY, env, 4, argv);
}

__attribute__((visibility("default"))) napi_status napi_create_function(
    napi_env env, const char *utf8name, size_t length, napi_callback cb,
    void *data, napi_value *result) {
  static const char empty[] = "";
  if (!utf8name) {
    utf8name = empty;
    length = 0;
  }
  uint64_t argv[] = {
      (uintptr_t)utf8name,
      owc_len(length),
      (uintptr_t)cb,
      (uintptr_t)data,
      (uintptr_t)result,
  };
  return owc_call(OWC_NAPI_OP_CREATE_FUNCTION, env, 5, argv);
}

__attribute__((visibility("default"))) napi_status napi_get_cb_info(
    napi_env env, napi_callback_info cbinfo, size_t *argc, napi_value *argv_out,
    napi_value *this_arg, void **data) {
  uint64_t argv[] = {
      (uintptr_t)cbinfo,
      (uintptr_t)argc,
      (uintptr_t)argv_out,
      (uintptr_t)this_arg,
      (uintptr_t)data,
  };
  return owc_call(OWC_NAPI_OP_GET_CB_INFO, env, 5, argv);
}

__attribute__((visibility("default"))) napi_status napi_create_int32(
    napi_env env, int32_t value, napi_value *result) {
  uint64_t argv[] = {(uint64_t)(int64_t)value, (uintptr_t)result};
  return owc_call(OWC_NAPI_OP_CREATE_INT32, env, 2, argv);
}

__attribute__((visibility("default"))) napi_status napi_create_uint32(
    napi_env env, uint32_t value, napi_value *result) {
  uint64_t argv[] = {(uint64_t)value, (uintptr_t)result};
  return owc_call(OWC_NAPI_OP_CREATE_UINT32, env, 2, argv);
}

__attribute__((visibility("default"))) napi_status napi_create_double(
    napi_env env, double value, napi_value *result) {
  union {
    double d;
    uint64_t u;
  } bits;
  bits.d = value;
  uint64_t argv[] = {bits.u, (uintptr_t)result};
  return owc_call(OWC_NAPI_OP_CREATE_DOUBLE, env, 2, argv);
}

__attribute__((visibility("default"))) napi_status napi_get_value_int32(
    napi_env env, napi_value value, int32_t *result) {
  uint64_t argv[] = {(uintptr_t)value, (uintptr_t)result};
  return owc_call(OWC_NAPI_OP_GET_VALUE_INT32, env, 2, argv);
}

__attribute__((visibility("default"))) napi_status napi_get_value_double(
    napi_env env, napi_value value, double *result) {
  uint64_t argv[] = {(uintptr_t)value, (uintptr_t)result};
  return owc_call(OWC_NAPI_OP_GET_VALUE_DOUBLE, env, 2, argv);
}

__attribute__((visibility("default"))) void napi_module_register(
    napi_module *mod) {
  uint64_t argv[] = {(uintptr_t)mod};
  (void)owc_call(OWC_NAPI_OP_MODULE_REGISTER, 0, 1, argv);
}
