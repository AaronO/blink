#include "blink/owc.h"

#ifdef OWC_WASM
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

extern int main(int, char **);
extern void exit(int) __attribute__((noreturn));
extern void __wasm_call_ctors(void) __attribute__((weak));

char **environ;
char *__owc_cwd;

struct Json {
  const char *p;
};

static void OwcFatal(const char *msg) {
  if (msg) OwcImportWrite(2, msg, strlen(msg));
  OwcImportExit(127);
}

static void JsonWs(struct Json *j) {
  while (*j->p == ' ' || *j->p == '\n' || *j->p == '\r' || *j->p == '\t') {
    ++j->p;
  }
}

static bool JsonEat(struct Json *j, char c) {
  JsonWs(j);
  if (*j->p != c) return false;
  ++j->p;
  return true;
}

static int JsonHex(int c) {
  if ('0' <= c && c <= '9') return c - '0';
  if ('a' <= c && c <= 'f') return c - 'a' + 10;
  if ('A' <= c && c <= 'F') return c - 'A' + 10;
  return -1;
}

static void Utf8Push(char **out, size_t *n, size_t *cap, unsigned x) {
  char tmp[4];
  size_t m = 0;
  if (x < 0x80) {
    tmp[m++] = x;
  } else if (x < 0x800) {
    tmp[m++] = 0xc0 | (x >> 6);
    tmp[m++] = 0x80 | (x & 0x3f);
  } else {
    tmp[m++] = 0xe0 | (x >> 12);
    tmp[m++] = 0x80 | ((x >> 6) & 0x3f);
    tmp[m++] = 0x80 | (x & 0x3f);
  }
  if (*n + m + 1 > *cap) {
    size_t next = *cap ? *cap * 2 : 32;
    while (*n + m + 1 > next) next *= 2;
    char *p = realloc(*out, next);
    if (!p) OwcFatal("owcrt: out of memory\n");
    *out = p;
    *cap = next;
  }
  memcpy(*out + *n, tmp, m);
  *n += m;
}

static char *JsonString(struct Json *j) {
  char *out = 0;
  size_t n = 0;
  size_t cap = 0;
  JsonWs(j);
  if (*j->p != '"') return 0;
  ++j->p;
  while (*j->p && *j->p != '"') {
    unsigned char c = *j->p++;
    if (c == '\\') {
      c = *j->p++;
      switch (c) {
        case '"':
        case '\\':
        case '/':
          break;
        case 'b':
          c = '\b';
          break;
        case 'f':
          c = '\f';
          break;
        case 'n':
          c = '\n';
          break;
        case 'r':
          c = '\r';
          break;
        case 't':
          c = '\t';
          break;
        case 'u': {
          int h0 = JsonHex(j->p[0]);
          int h1 = JsonHex(j->p[1]);
          int h2 = JsonHex(j->p[2]);
          int h3 = JsonHex(j->p[3]);
          if (h0 < 0 || h1 < 0 || h2 < 0 || h3 < 0) {
            free(out);
            return 0;
          }
          j->p += 4;
          Utf8Push(&out, &n, &cap,
                   (unsigned)((h0 << 12) | (h1 << 8) | (h2 << 4) | h3));
          continue;
        }
        default:
          free(out);
          return 0;
      }
    }
    Utf8Push(&out, &n, &cap, c);
  }
  if (*j->p != '"') {
    free(out);
    return 0;
  }
  ++j->p;
  Utf8Push(&out, &n, &cap, 0);
  return out;
}

static void JsonSkip(struct Json *j);

static void JsonSkipString(struct Json *j) {
  char *s = JsonString(j);
  free(s);
}

static void JsonSkipArray(struct Json *j) {
  if (!JsonEat(j, '[')) return;
  JsonWs(j);
  if (JsonEat(j, ']')) return;
  for (;;) {
    JsonSkip(j);
    JsonWs(j);
    if (JsonEat(j, ']')) return;
    if (!JsonEat(j, ',')) return;
  }
}

static void JsonSkipObject(struct Json *j) {
  if (!JsonEat(j, '{')) return;
  JsonWs(j);
  if (JsonEat(j, '}')) return;
  for (;;) {
    JsonSkipString(j);
    JsonEat(j, ':');
    JsonSkip(j);
    JsonWs(j);
    if (JsonEat(j, '}')) return;
    if (!JsonEat(j, ',')) return;
  }
}

static void JsonSkip(struct Json *j) {
  JsonWs(j);
  if (*j->p == '"') {
    JsonSkipString(j);
  } else if (*j->p == '[') {
    JsonSkipArray(j);
  } else if (*j->p == '{') {
    JsonSkipObject(j);
  } else {
    while (*j->p && *j->p != ',' && *j->p != ']' && *j->p != '}') ++j->p;
  }
}

static void PushString(char ***v, int *n, int *cap, char *s) {
  if (*n + 2 > *cap) {
    int next = *cap ? *cap * 2 : 8;
    char **p = realloc(*v, next * sizeof(**v));
    if (!p) OwcFatal("owcrt: out of memory\n");
    *v = p;
    *cap = next;
  }
  (*v)[(*n)++] = s;
  (*v)[*n] = 0;
}

static char *JoinEnv(char *k, char *v) {
  size_t kn = strlen(k);
  size_t vn = strlen(v);
  char *s = malloc(kn + 1 + vn + 1);
  if (!s) OwcFatal("owcrt: out of memory\n");
  memcpy(s, k, kn);
  s[kn] = '=';
  memcpy(s + kn + 1, v, vn + 1);
  free(k);
  free(v);
  return s;
}

static void ParseArgv(struct Json *j, char ***argv, int *argc, int *argcap) {
  if (!JsonEat(j, '[')) OwcFatal("owcrt: bad boot_info argv\n");
  JsonWs(j);
  if (JsonEat(j, ']')) return;
  for (;;) {
    char *s = JsonString(j);
    if (!s) OwcFatal("owcrt: bad boot_info argv string\n");
    PushString(argv, argc, argcap, s);
    JsonWs(j);
    if (JsonEat(j, ']')) return;
    if (!JsonEat(j, ',')) OwcFatal("owcrt: bad boot_info argv\n");
  }
}

static void ParseEnv(struct Json *j, char ***env, int *envc, int *envcap) {
  if (!JsonEat(j, '{')) OwcFatal("owcrt: bad boot_info env\n");
  JsonWs(j);
  if (JsonEat(j, '}')) return;
  for (;;) {
    char *k = JsonString(j);
    if (!k || !JsonEat(j, ':')) OwcFatal("owcrt: bad boot_info env\n");
    char *v = JsonString(j);
    if (!v) OwcFatal("owcrt: bad boot_info env string\n");
    PushString(env, envc, envcap, JoinEnv(k, v));
    JsonWs(j);
    if (JsonEat(j, '}')) return;
    if (!JsonEat(j, ',')) OwcFatal("owcrt: bad boot_info env\n");
  }
}

static void ParseBootInfo(char *json, int *argc, char ***argv) {
  int argcap = 0;
  int envc = 0;
  int envcap = 0;
  char **envv = 0;
  struct Json j = {json};
  if (!JsonEat(&j, '{')) OwcFatal("owcrt: bad boot_info\n");
  JsonWs(&j);
  while (!JsonEat(&j, '}')) {
    char *key = JsonString(&j);
    if (!key || !JsonEat(&j, ':')) OwcFatal("owcrt: bad boot_info key\n");
    if (!strcmp(key, "argv")) {
      ParseArgv(&j, argv, argc, &argcap);
    } else if (!strcmp(key, "env")) {
      ParseEnv(&j, &envv, &envc, &envcap);
    } else if (!strcmp(key, "cwd")) {
      free(__owc_cwd);
      __owc_cwd = JsonString(&j);
      if (!__owc_cwd) OwcFatal("owcrt: bad boot_info cwd\n");
    } else {
      JsonSkip(&j);
    }
    free(key);
    JsonWs(&j);
    if (*j.p == ',') {
      ++j.p;
      JsonWs(&j);
    } else if (*j.p != '}') {
      OwcFatal("owcrt: bad boot_info object\n");
    }
  }
  PushString(&envv, &envc, &envcap, 0);
  environ = envv;
  if (!__owc_cwd) __owc_cwd = strdup("/");
}

static char *LoadBootInfo(void) {
  int cap = 4096;
  char *buf = 0;
  for (;;) {
    char *p = realloc(buf, cap + 1);
    if (!p) OwcFatal("owcrt: out of memory\n");
    buf = p;
    int rc = OwcImportBootInfo(buf, cap);
    if (rc >= 0) {
      if (rc > cap) OwcFatal("owcrt: invalid boot_info length\n");
      buf[rc] = 0;
      return buf;
    }
    if (-rc != ERANGE) OwcFatal("owcrt: boot_info failed\n");
    cap *= 2;
  }
}

void _start(void) {
  int argc = 0;
  char **argv = 0;
  if (__wasm_call_ctors) __wasm_call_ctors();
  char *boot = LoadBootInfo();
  ParseBootInfo(boot, &argc, &argv);
  free(boot);
  exit(main(argc, argv));
}

#endif /* OWC_WASM */
