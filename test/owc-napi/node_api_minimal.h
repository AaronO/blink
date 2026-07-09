#ifndef BLINK_TEST_NODE_API_MINIMAL_H_
#define BLINK_TEST_NODE_API_MINIMAL_H_

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NAPI_AUTO_LENGTH ((size_t)-1)

typedef struct napi_env__ *napi_env;
typedef struct napi_value__ *napi_value;
typedef struct napi_callback_info__ *napi_callback_info;

typedef enum {
  napi_ok = 0,
  napi_invalid_arg = 1,
} napi_status;

typedef napi_value (*napi_callback)(napi_env env, napi_callback_info info);

napi_status napi_create_string_utf8(napi_env env, const char *str,
                                    size_t length, napi_value *result);
napi_status napi_set_named_property(napi_env env, napi_value object,
                                    const char *utf8name, napi_value value);
napi_status napi_create_function(napi_env env, const char *utf8name,
                                 size_t length, napi_callback cb, void *data,
                                 napi_value *result);
napi_status napi_get_cb_info(napi_env env, napi_callback_info cbinfo,
                             size_t *argc, napi_value *argv,
                             napi_value *this_arg, void **data);
napi_status napi_get_value_int32(napi_env env, napi_value value,
                                 int32_t *result);
napi_status napi_create_int32(napi_env env, int32_t value, napi_value *result);

#define NAPI_MODULE_VERSION 1
#define NAPI_MODULE(modname, regfunc)                                      \
  __attribute__((visibility("default"))) napi_value napi_register_module_v1( \
      napi_env env, napi_value exports) {                                  \
    return regfunc(env, exports);                                          \
  }

#ifdef __cplusplus
}
#endif

#endif /* BLINK_TEST_NODE_API_MINIMAL_H_ */
