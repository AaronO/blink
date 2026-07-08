#include "blink/owc.h"

#ifdef OWC_WASM
#include <ctype.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#undef stdout
#undef stderr

struct Out {
  char *p;
  size_t n;
  size_t i;
  int count;
};

static void OutChar(struct Out *o, int c) {
  if (o->i + 1 < o->n) o->p[o->i] = c;
  ++o->i;
  ++o->count;
}

static void OutRepeat(struct Out *o, int c, int n) {
  while (n-- > 0) OutChar(o, c);
}

static void OutBytes(struct Out *o, const char *s, int n) {
  for (int i = 0; i < n; ++i) OutChar(o, s[i]);
}

static int Utoa(uint64_t x, unsigned base, bool upper, char *buf) {
  static const char kLo[] = "0123456789abcdef";
  static const char kHi[] = "0123456789ABCDEF";
  const char *digits = upper ? kHi : kLo;
  int n = 0;
  do {
    buf[n++] = digits[x % base];
    x /= base;
  } while (x);
  for (int i = 0, j = n - 1; i < j; ++i, --j) {
    char t = buf[i];
    buf[i] = buf[j];
    buf[j] = t;
  }
  return n;
}

static int FormatInt(struct Out *o, uint64_t x, bool neg, unsigned base,
                     bool upper, int width, int prec, bool left, bool zero,
                     bool alt, bool plus, bool space) {
  char buf[64];
  char prefix[3];
  int pn = 0;
  int n = Utoa(x, base, upper, buf);
  int zeros;
  int total;
  if (prec == 0 && x == 0) n = 0;
  if (neg) {
    prefix[pn++] = '-';
  } else if (plus) {
    prefix[pn++] = '+';
  } else if (space) {
    prefix[pn++] = ' ';
  }
  if (alt && x) {
    if (base == 8) {
      prefix[pn++] = '0';
    } else if (base == 16) {
      prefix[pn++] = '0';
      prefix[pn++] = upper ? 'X' : 'x';
    }
  }
  zeros = prec > n ? prec - n : 0;
  if (zero && !left && prec < 0 && width > pn + zeros + n) {
    zeros += width - pn - zeros - n;
  }
  total = pn + zeros + n;
  if (!left) OutRepeat(o, ' ', width - total);
  OutBytes(o, prefix, pn);
  OutRepeat(o, '0', zeros);
  OutBytes(o, buf, n);
  if (left) OutRepeat(o, ' ', width - total);
  return total > width ? total : width;
}

int vsnprintf(char *s, size_t n, const char *fmt, va_list va) {
  struct Out o = {s, n, 0, 0};
  while (*fmt) {
    if (*fmt != '%') {
      OutChar(&o, *fmt++);
      continue;
    }
    ++fmt;
    if (*fmt == '%') {
      OutChar(&o, *fmt++);
      continue;
    }
    bool left = false;
    bool plus = false;
    bool space = false;
    bool alt = false;
    bool zero = false;
    bool upper = false;
    int width = 0;
    int prec = -1;
    int len = 0;
    for (;;) {
      if (*fmt == '-') left = true;
      else if (*fmt == '+') plus = true;
      else if (*fmt == ' ') space = true;
      else if (*fmt == '#') alt = true;
      else if (*fmt == '0') zero = true;
      else break;
      ++fmt;
    }
    if (*fmt == '*') {
      width = va_arg(va, int);
      if (width < 0) {
        left = true;
        width = -width;
      }
      ++fmt;
    } else {
      while (isdigit((unsigned char)*fmt)) width = width * 10 + *fmt++ - '0';
    }
    if (*fmt == '.') {
      ++fmt;
      prec = 0;
      if (*fmt == '*') {
        prec = va_arg(va, int);
        ++fmt;
      } else {
        while (isdigit((unsigned char)*fmt)) prec = prec * 10 + *fmt++ - '0';
      }
    }
    if (*fmt == 'h') {
      len = fmt[1] == 'h' ? -2 : -1;
      fmt += len == -2 ? 2 : 1;
    } else if (*fmt == 'l') {
      len = fmt[1] == 'l' ? 2 : 1;
      fmt += len == 2 ? 2 : 1;
    } else if (*fmt == 'z' || *fmt == 'j' || *fmt == 't') {
      len = 2;
      ++fmt;
    } else if (*fmt == 'L') {
      len = 3;
      ++fmt;
    }
    char spec = *fmt ? *fmt++ : 0;
    if (spec == 's') {
      const char *p = va_arg(va, const char *);
      int slen;
      if (!p) p = "(null)";
      slen = strlen(p);
      if (prec >= 0 && slen > prec) slen = prec;
      if (!left) OutRepeat(&o, ' ', width - slen);
      OutBytes(&o, p, slen);
      if (left) OutRepeat(&o, ' ', width - slen);
    } else if (spec == 'c') {
      int c = va_arg(va, int);
      if (!left) OutRepeat(&o, ' ', width - 1);
      OutChar(&o, c);
      if (left) OutRepeat(&o, ' ', width - 1);
    } else if (spec == 'd' || spec == 'i') {
      int64_t v;
      if (len >= 2) v = va_arg(va, long long);
      else if (len == 1) v = va_arg(va, long);
      else v = va_arg(va, int);
      FormatInt(&o, v < 0 ? -(uint64_t)v : (uint64_t)v, v < 0, 10, false,
                width, prec, left, zero, false, plus, space);
    } else if (spec == 'u' || spec == 'o' || spec == 'x' || spec == 'X' ||
               spec == 'p') {
      uint64_t v;
      unsigned base = spec == 'o' ? 8 : spec == 'u' ? 10 : 16;
      if (spec == 'p') {
        v = (uintptr_t)va_arg(va, void *);
        alt = true;
      } else if (len >= 2) {
        v = va_arg(va, unsigned long long);
      } else if (len == 1) {
        v = va_arg(va, unsigned long);
      } else {
        v = va_arg(va, unsigned int);
      }
      upper = spec == 'X';
      FormatInt(&o, v, false, base, upper, width, prec, left, zero, alt, false,
                false);
    } else if (spec == 'f' || spec == 'F' || spec == 'g' || spec == 'G' ||
               spec == 'e' || spec == 'E') {
      double d = len == 3 ? (double)va_arg(va, long double) : va_arg(va, double);
      int p = prec >= 0 ? prec : 6;
      if (d < 0) {
        OutChar(&o, '-');
        d = -d;
      }
      uint64_t whole = (uint64_t)d;
      double frac = d - (double)whole;
      char buf[64];
      int m = Utoa(whole, 10, false, buf);
      OutBytes(&o, buf, m);
      if (p) {
        OutChar(&o, '.');
        while (p-- > 0) {
          frac *= 10;
          int digit = (int)frac;
          OutChar(&o, '0' + digit);
          frac -= digit;
        }
      }
    } else if (spec == 'n') {
      int *p = va_arg(va, int *);
      *p = o.count;
    } else {
      OutChar(&o, spec);
    }
  }
  if (o.n) {
    size_t z = o.i < o.n ? o.i : o.n - 1;
    o.p[z] = 0;
  }
  return o.count;
}

int snprintf(char *s, size_t n, const char *fmt, ...) {
  va_list va;
  int rc;
  va_start(va, fmt);
  rc = vsnprintf(s, n, fmt, va);
  va_end(va);
  return rc;
}

int vsprintf(char *s, const char *fmt, va_list va) {
  return vsnprintf(s, (size_t)-1, fmt, va);
}

int sprintf(char *s, const char *fmt, ...) {
  va_list va;
  int rc;
  va_start(va, fmt);
  rc = vsprintf(s, fmt, va);
  va_end(va);
  return rc;
}

int vfprintf(FILE *f, const char *fmt, va_list va) {
  char buf[1024];
  int rc = vsnprintf(buf, sizeof(buf), fmt, va);
  int fd = f == stderr ? 2 : 1;
  if (rc > 0) (void)write(fd, buf, rc < (int)sizeof(buf) ? rc : (int)sizeof(buf) - 1);
  return rc;
}

int fprintf(FILE *f, const char *fmt, ...) {
  va_list va;
  int rc;
  va_start(va, fmt);
  rc = vfprintf(f, fmt, va);
  va_end(va);
  return rc;
}

int vprintf(const char *fmt, va_list va) {
  return vfprintf(stdout, fmt, va);
}

int printf(const char *fmt, ...) {
  va_list va;
  int rc;
  va_start(va, fmt);
  rc = vprintf(fmt, va);
  va_end(va);
  return rc;
}

int vasprintf(char **out, const char *fmt, va_list va) {
  va_list vb;
  va_copy(vb, va);
  int n = vsnprintf(0, 0, fmt, vb);
  va_end(vb);
  if (n < 0) return -1;
  *out = malloc((size_t)n + 1);
  if (!*out) return -1;
  return vsnprintf(*out, (size_t)n + 1, fmt, va);
}

int asprintf(char **out, const char *fmt, ...) {
  va_list va;
  int rc;
  va_start(va, fmt);
  rc = vasprintf(out, fmt, va);
  va_end(va);
  return rc;
}

#endif /* OWC_WASM */
