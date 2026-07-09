#include "node_api_minimal.h"

static napi_value Add(napi_env env, napi_callback_info info) {
  size_t argc = 2;
  napi_value argv[2];
  int32_t a = 0;
  int32_t b = 0;
  napi_value result;

  if (napi_get_cb_info(env, info, &argc, argv, 0, 0) != napi_ok) return 0;
  if (argc < 2) return 0;
  if (napi_get_value_int32(env, argv[0], &a) != napi_ok) return 0;
  if (napi_get_value_int32(env, argv[1], &b) != napi_ok) return 0;
  if (napi_create_int32(env, a + b, &result) != napi_ok) return 0;
  return result;
}

static napi_value Init(napi_env env, napi_value exports) {
  napi_value s;
  napi_value add;

  if (napi_create_string_utf8(env, "world", NAPI_AUTO_LENGTH, &s) != napi_ok) {
    return 0;
  }
  if (napi_set_named_property(env, exports, "hello", s) != napi_ok) return 0;
  if (napi_create_function(env, "add", NAPI_AUTO_LENGTH, Add, 0, &add) !=
      napi_ok) {
    return 0;
  }
  if (napi_set_named_property(env, exports, "add", add) != napi_ok) return 0;
  return exports;
}

NAPI_MODULE(owc_napi_hello, Init)
