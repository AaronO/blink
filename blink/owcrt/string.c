#include "blink/owc.h"

#ifdef OWC_WASM
#include <ctype.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

void *memcpy(void *restrict dst, const void *restrict src, size_t n) {
  unsigned char *d = dst;
  const unsigned char *s = src;
  while (n--) *d++ = *s++;
  return dst;
}

void *memmove(void *dst, const void *src, size_t n) {
  unsigned char *d = dst;
  const unsigned char *s = src;
  if (d < s) {
    while (n--) *d++ = *s++;
  } else if (d > s) {
    d += n;
    s += n;
    while (n--) *--d = *--s;
  }
  return dst;
}

void *memset(void *dst, int c, size_t n) {
  unsigned char *d = dst;
  while (n--) *d++ = c;
  return dst;
}

int memcmp(const void *a, const void *b, size_t n) {
  const unsigned char *p = a;
  const unsigned char *q = b;
  for (; n--; ++p, ++q) {
    if (*p != *q) return *p - *q;
  }
  return 0;
}

void *memchr(const void *s, int c, size_t n) {
  const unsigned char *p = s;
  while (n--) {
    if (*p == (unsigned char)c) return (void *)p;
    ++p;
  }
  return 0;
}

void *memrchr(const void *s, int c, size_t n) {
  const unsigned char *p = (const unsigned char *)s + n;
  while (n--) {
    if (*--p == (unsigned char)c) return (void *)p;
  }
  return 0;
}

size_t strlen(const char *s) {
  const char *p = s;
  while (*p) ++p;
  return p - s;
}

size_t strnlen(const char *s, size_t n) {
  size_t i = 0;
  while (i < n && s[i]) ++i;
  return i;
}

char *strcpy(char *restrict d, const char *restrict s) {
  char *r = d;
  while ((*d++ = *s++)) {}
  return r;
}

char *stpcpy(char *restrict d, const char *restrict s) {
  while ((*d = *s)) {
    ++d;
    ++s;
  }
  return d;
}

char *strncpy(char *restrict d, const char *restrict s, size_t n) {
  char *r = d;
  while (n && *s) {
    *d++ = *s++;
    --n;
  }
  while (n--) *d++ = 0;
  return r;
}

char *strcat(char *restrict d, const char *restrict s) {
  strcpy(d + strlen(d), s);
  return d;
}

char *strncat(char *restrict d, const char *restrict s, size_t n) {
  char *p = d + strlen(d);
  while (n-- && *s) *p++ = *s++;
  *p = 0;
  return d;
}

int strcmp(const char *a, const char *b) {
  while (*a && *a == *b) ++a, ++b;
  return *(unsigned char *)a - *(unsigned char *)b;
}

int strncmp(const char *a, const char *b, size_t n) {
  if (!n) return 0;
  while (--n && *a && *a == *b) ++a, ++b;
  return *(unsigned char *)a - *(unsigned char *)b;
}

int strcasecmp(const char *a, const char *b) {
  while (*a && tolower((unsigned char)*a) == tolower((unsigned char)*b)) {
    ++a;
    ++b;
  }
  return tolower((unsigned char)*a) - tolower((unsigned char)*b);
}

int strncasecmp(const char *a, const char *b, size_t n) {
  if (!n) return 0;
  while (--n && *a && tolower((unsigned char)*a) == tolower((unsigned char)*b)) {
    ++a;
    ++b;
  }
  return tolower((unsigned char)*a) - tolower((unsigned char)*b);
}

char *strchr(const char *s, int c) {
  do {
    if (*s == (char)c) return (char *)s;
  } while (*s++);
  return 0;
}

char *strrchr(const char *s, int c) {
  const char *r = 0;
  do {
    if (*s == (char)c) r = s;
  } while (*s++);
  return (char *)r;
}

char *strstr(const char *h, const char *n) {
  size_t nl = strlen(n);
  if (!nl) return (char *)h;
  for (; *h; ++h) {
    if (*h == *n && !memcmp(h, n, nl)) return (char *)h;
  }
  return 0;
}

char *strchrnul(const char *s, int c) {
  while (*s && *s != (char)c) ++s;
  return (char *)s;
}

char *strdup(const char *s) {
  size_t n = strlen(s) + 1;
  char *p = malloc(n);
  if (p) memcpy(p, s, n);
  return p;
}

char *strndup(const char *s, size_t n) {
  size_t l = strnlen(s, n);
  char *p = malloc(l + 1);
  if (p) {
    memcpy(p, s, l);
    p[l] = 0;
  }
  return p;
}

char *strpbrk(const char *s, const char *accept) {
  for (; *s; ++s) {
    if (strchr(accept, *s)) return (char *)s;
  }
  return 0;
}

size_t strspn(const char *s, const char *accept) {
  size_t n = 0;
  while (s[n] && strchr(accept, s[n])) ++n;
  return n;
}

size_t strcspn(const char *s, const char *reject) {
  size_t n = 0;
  while (s[n] && !strchr(reject, s[n])) ++n;
  return n;
}

char *strtok_r(char *s, const char *delim, char **save) {
  if (!s) s = *save;
  s += strspn(s, delim);
  if (!*s) {
    *save = s;
    return 0;
  }
  char *end = s + strcspn(s, delim);
  if (*end) *end++ = 0;
  *save = end;
  return s;
}

char *strtok(char *s, const char *delim) {
  static char *save;
  return strtok_r(s, delim, &save);
}

int tolower(int c) {
  if ('A' <= c && c <= 'Z') return c + ('a' - 'A');
  return c;
}

int toupper(int c) {
  if ('a' <= c && c <= 'z') return c - ('a' - 'A');
  return c;
}

#endif /* OWC_WASM */
