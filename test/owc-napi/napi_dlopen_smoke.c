#include "node_api_minimal.h"
#include "owc_napi_ops.h"

#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
  NAPI_OK = 0,
  NAPI_INVALID_ARG = 1,
};

enum ValueKind {
  VALUE_NONE,
  VALUE_OBJECT,
  VALUE_STRING,
  VALUE_FUNCTION,
  VALUE_INT32,
};

struct FunctionValue {
  uintptr_t callback;
  uintptr_t data;
  char name[32];
};

struct ObjectValue {
  uint64_t hello;
  uint64_t add;
};

struct Value {
  enum ValueKind kind;
  union {
    char string[64];
    int32_t i32;
    struct FunctionValue function;
    struct ObjectValue object;
  };
};

struct CallbackInfo {
  uint64_t argc;
  uint64_t argv[8];
  uint64_t this_arg;
  uint64_t data;
};

static struct Value g_values[64];
static uint64_t g_next_handle = 1;
static struct CallbackInfo g_callback_info;

static uint64_t NewValue(enum ValueKind kind) {
  uint64_t handle = g_next_handle++;
  if (handle >= sizeof(g_values) / sizeof(g_values[0])) abort();
  memset(&g_values[handle], 0, sizeof(g_values[handle]));
  g_values[handle].kind = kind;
  return handle;
}

static uint64_t NewObject(void) {
  return NewValue(VALUE_OBJECT);
}

static uint64_t NewInt32(int32_t value) {
  uint64_t handle = NewValue(VALUE_INT32);
  g_values[handle].i32 = value;
  return handle;
}

static size_t NapiLen(const char *s, uint64_t len) {
  if (len == UINT64_MAX) return strlen(s);
  return (size_t)len;
}

static void WriteU64(uint64_t *p, uint64_t v) {
  *p = v;
}

__attribute__((visibility("default"))) int32_t __owc_napi_host_call(
    int32_t op, uintptr_t env, uint32_t argc, const uint64_t *argv) {
  (void)env;
  switch (op) {
    case OWC_NAPI_OP_CREATE_STRING_UTF8: {
      uint64_t handle;
      size_t len;
      if (argc != 3 || !argv[0] || !argv[2]) return NAPI_INVALID_ARG;
      handle = NewValue(VALUE_STRING);
      len = NapiLen((const char *)(uintptr_t)argv[0], argv[1]);
      if (len >= sizeof(g_values[handle].string)) {
        len = sizeof(g_values[handle].string) - 1;
      }
      memcpy(g_values[handle].string, (const char *)(uintptr_t)argv[0], len);
      g_values[handle].string[len] = 0;
      WriteU64((uint64_t *)(uintptr_t)argv[2], handle);
      return NAPI_OK;
    }
    case OWC_NAPI_OP_SET_NAMED_PROPERTY: {
      uint64_t object;
      uint64_t value;
      char name[32];
      size_t len;
      if (argc != 4 || !argv[0] || !argv[1]) return NAPI_INVALID_ARG;
      object = argv[0];
      value = argv[3];
      if (object >= g_next_handle || g_values[object].kind != VALUE_OBJECT) {
        return NAPI_INVALID_ARG;
      }
      len = NapiLen((const char *)(uintptr_t)argv[1], argv[2]);
      if (len >= sizeof(name)) len = sizeof(name) - 1;
      memcpy(name, (const char *)(uintptr_t)argv[1], len);
      name[len] = 0;
      if (!strcmp(name, "hello")) {
        g_values[object].object.hello = value;
      } else if (!strcmp(name, "add")) {
        g_values[object].object.add = value;
      } else {
        return NAPI_INVALID_ARG;
      }
      return NAPI_OK;
    }
    case OWC_NAPI_OP_CREATE_FUNCTION: {
      uint64_t handle;
      size_t len;
      if (argc != 5 || !argv[0] || !argv[2] || !argv[4]) {
        return NAPI_INVALID_ARG;
      }
      handle = NewValue(VALUE_FUNCTION);
      len = NapiLen((const char *)(uintptr_t)argv[0], argv[1]);
      if (len >= sizeof(g_values[handle].function.name)) {
        len = sizeof(g_values[handle].function.name) - 1;
      }
      memcpy(g_values[handle].function.name, (const char *)(uintptr_t)argv[0],
             len);
      g_values[handle].function.name[len] = 0;
      g_values[handle].function.callback = (uintptr_t)argv[2];
      g_values[handle].function.data = (uintptr_t)argv[3];
      WriteU64((uint64_t *)(uintptr_t)argv[4], handle);
      return NAPI_OK;
    }
    case OWC_NAPI_OP_GET_CB_INFO: {
      size_t requested;
      size_t ncopy;
      size_t i;
      if (argc != 5 || argv[0] != 1) return NAPI_INVALID_ARG;
      requested = g_callback_info.argc;
      if (argv[1]) requested = *(size_t *)(uintptr_t)argv[1];
      if (argv[2] && requested) {
        ncopy = requested < g_callback_info.argc ? requested
                                                 : g_callback_info.argc;
        for (i = 0; i < ncopy; ++i) {
          ((uint64_t *)(uintptr_t)argv[2])[i] = g_callback_info.argv[i];
        }
      }
      if (argv[1]) *(size_t *)(uintptr_t)argv[1] = g_callback_info.argc;
      if (argv[3]) WriteU64((uint64_t *)(uintptr_t)argv[3],
                            g_callback_info.this_arg);
      if (argv[4]) WriteU64((uint64_t *)(uintptr_t)argv[4],
                            g_callback_info.data);
      return NAPI_OK;
    }
    case OWC_NAPI_OP_CREATE_INT32: {
      uint64_t handle;
      if (argc != 2 || !argv[1]) return NAPI_INVALID_ARG;
      handle = NewInt32((int32_t)argv[0]);
      WriteU64((uint64_t *)(uintptr_t)argv[1], handle);
      return NAPI_OK;
    }
    case OWC_NAPI_OP_GET_VALUE_INT32: {
      uint64_t handle;
      if (argc != 2 || !argv[0] || !argv[1]) return NAPI_INVALID_ARG;
      handle = argv[0];
      if (handle >= g_next_handle || g_values[handle].kind != VALUE_INT32) {
        return NAPI_INVALID_ARG;
      }
      *(int32_t *)(uintptr_t)argv[1] = g_values[handle].i32;
      return NAPI_OK;
    }
    default:
      return NAPI_INVALID_ARG;
  }
}

static void *CheckedDlopen(const char *path, int flags) {
  void *handle = dlopen(path, flags);
  if (!handle) {
    fprintf(stderr, "dlopen(%s): %s\n", path, dlerror());
    exit(1);
  }
  return handle;
}

static void *CheckedDlsym(void *handle, const char *name) {
  void *sym = dlsym(handle, name);
  if (!sym) {
    fprintf(stderr, "dlsym(%s): %s\n", name, dlerror());
    exit(1);
  }
  return sym;
}

static void JoinPath(char *out, size_t out_size, const char *dir,
                     const char *name) {
  size_t n = strlen(dir);
  if (!n || (n == 1 && dir[0] == '.')) {
    snprintf(out, out_size, "./%s", name);
  } else if (dir[n - 1] == '/') {
    snprintf(out, out_size, "%s%s", dir, name);
  } else {
    snprintf(out, out_size, "%s/%s", dir, name);
  }
}

int main(int argc, char **argv) {
  const char *dir = argc > 1 ? argv[1] : ".";
  char shim_path[256];
  char addon_path[256];
  void *shim;
  void *addon;
  napi_value (*init)(napi_env, napi_value);
  napi_callback add_cb;
  uint64_t exports;
  uint64_t result;
  uint64_t hello;
  uint64_t add;
  uint64_t ret;

  JoinPath(shim_path, sizeof(shim_path), dir, "libowc_napi.so");
  JoinPath(addon_path, sizeof(addon_path), dir, "hello.node");
  shim = CheckedDlopen(shim_path, RTLD_NOW | RTLD_GLOBAL);
  addon = CheckedDlopen(addon_path, RTLD_NOW | RTLD_LOCAL);
  (void)shim;

  init = (napi_value(*)(napi_env, napi_value))CheckedDlsym(
      addon, "napi_register_module_v1");
  exports = NewObject();
  result = (uint64_t)(uintptr_t)init((napi_env)(uintptr_t)1,
                                     (napi_value)(uintptr_t)exports);
  if (result != exports) {
    fprintf(stderr, "unexpected exports handle: %llu\n",
            (unsigned long long)result);
    return 1;
  }

  hello = g_values[exports].object.hello;
  if (hello >= g_next_handle || strcmp(g_values[hello].string, "world")) {
    fprintf(stderr, "exports.hello mismatch\n");
    return 1;
  }

  add = g_values[exports].object.add;
  if (add >= g_next_handle || g_values[add].kind != VALUE_FUNCTION) {
    fprintf(stderr, "exports.add missing\n");
    return 1;
  }
  add_cb = (napi_callback)g_values[add].function.callback;
  g_callback_info.argc = 2;
  g_callback_info.argv[0] = NewInt32(2);
  g_callback_info.argv[1] = NewInt32(3);
  g_callback_info.this_arg = exports;
  g_callback_info.data = 0;
  ret = (uint64_t)(uintptr_t)add_cb((napi_env)(uintptr_t)1,
                                    (napi_callback_info)(uintptr_t)1);
  if (ret >= g_next_handle || g_values[ret].kind != VALUE_INT32 ||
      g_values[ret].i32 != 5) {
    fprintf(stderr, "exports.add(2,3) mismatch\n");
    return 1;
  }

  printf("exports.hello===\"%s\"\n", g_values[hello].string);
  printf("exports.add(2,3)=%d\n", g_values[ret].i32);
  return 0;
}
