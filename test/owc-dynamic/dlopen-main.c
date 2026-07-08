#include <dlfcn.h>
#include <stdio.h>

typedef int (*value_fn)(void);

int main(int argc, char **argv) {
  const char *path = argc > 1 ? argv[1] : "./libblink_dlopen_fixture.so";
  void *lib = dlopen(path, RTLD_NOW);
  if (!lib) {
    fprintf(stderr, "dlopen failed: %s\n", dlerror());
    return 2;
  }
  value_fn value = (value_fn)dlsym(lib, "blink_dlopen_fixture_value");
  if (!value) {
    fprintf(stderr, "dlsym failed: %s\n", dlerror());
    return 3;
  }
  printf("dlopen value=%d\n", value());
  dlclose(lib);
  return 0;
}
