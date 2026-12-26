// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The few C library routines this firmware uses, in Thumb code. The toolchain on the build PC has only the ARM-mode
// C library (no Cortex-M multilib), and a Cortex-M can't run ARM code: builds 1-8 crashed at their first memcpy. So
// the firmware links no C library at all (build.sh: -nostdlib) and these take its place.
// vsnprintf covers what the firmware prints: %s %c %d %u %x %X %%, the l size, the - and 0 flags, a width (or *)
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <stdio.h>

void *memcpy(void *d, const void *s, size_t n)
{
	uint8_t *a = d;
	const uint8_t *b = s;
	while (n--) {
		*a++ = *b++;
	}
	return d;
}

void *memmove(void *d, const void *s, size_t n)
{
	uint8_t *a = d;
	const uint8_t *b = s;
	if (a < b) {
		while (n--) {
			*a++ = *b++;
		}
	} else {
		while (n--) {
			a[n] = b[n];
		}
	}
	return d;
}

void *memset(void *d, int c, size_t n)
{
	uint8_t *a = d;
	while (n--) {
		*a++ = (uint8_t)c;
	}
	return d;
}

int memcmp(const void *x, const void *y, size_t n)
{
	const uint8_t *a = x, *b = y;
	for (; n; n--, a++, b++) {
		if (*a != *b) {
			return *a - *b;
		}
	}
	return 0;
}

size_t strlen(const char *s)
{
	size_t n = 0;
	while (s[n]) {
		n++;
	}
	return n;
}

int strcmp(const char *a, const char *b)
{
	while (*a && *a == *b) {
		a++;
		b++;
	}
	return (uint8_t)*a - (uint8_t)*b;
}

int strncmp(const char *a, const char *b, size_t n)
{
	for (; n; n--, a++, b++) {
		if (*a != *b || !*a) {
			return (uint8_t)*a - (uint8_t)*b;
		}
	}
	return 0;
}

char *strcpy(char *d, const char *s)
{
	char *r = d;
	while ((*d++ = *s++) != '\0') {
	}
	return r;
}

char *strncpy(char *d, const char *s, size_t n)
{
	size_t i = 0;
	for (; i < n && s[i]; i++) {
		d[i] = s[i];
	}
	for (; i < n; i++) {
		d[i] = '\0';
	}
	return d;
}

char *strchr(const char *s, int c)
{
	for (;; s++) {
		if (*s == (char)c) {
			return (char *)s;
		}
		if (!*s) {
			return NULL;
		}
	}
}

char *strstr(const char *h, const char *n)
{
	size_t k = strlen(n);
	for (; *h; h++) {
		if (strncmp(h, n, k) == 0) {
			return (char *)h;
		}
	}
	return k == 0 ? (char *)h : NULL;
}

// ---- formatted output ----
typedef struct {
	char *b;
	size_t cap, n;		// n counts every character, written or not (the C rule for the return value)
} sink_t;

static void put(sink_t *o, char c)
{
	if (o->n + 1 < o->cap) {
		o->b[o->n] = c;
	}
	o->n++;
}

static void field(sink_t *o, const char *s, size_t len, int width, bool left, char pad)
{
	int fill = width > (int)len ? width - (int)len : 0;
	if (!left) {
		// A zero-padded negative number keeps its sign first
		if (pad == '0' && len && *s == '-') {
			put(o, *s++);
			len--;
		}
		while (fill--) {
			put(o, pad);
		}
	}
	while (len--) {
		put(o, *s++);
	}
	if (left) {
		while (fill--) {
			put(o, ' ');
		}
	}
}

int vsnprintf(char *buf, size_t cap, const char *f, va_list ap)
{
	sink_t o = {buf, cap, 0};
	for (; *f; f++) {
		if (*f != '%') {
			put(&o, *f);
			continue;
		}
		f++;
		bool left = false;
		char pad = ' ';
		for (;; f++) {
			if (*f == '-') {
				left = true;
			} else if (*f == '0') {
				pad = '0';
			} else if (*f != ' ' && *f != '+' && *f != '#') {
				break;
			}
		}
		int width = 0;
		if (*f == '*') {
			width = va_arg(ap, int);
			if (width < 0) {
				left = true;
				width = -width;
			}
			f++;
		} else {
			while (*f >= '0' && *f <= '9') {
				width = width * 10 + (*f++ - '0');
			}
		}
		int prec = -1;
		if (*f == '.') {
			f++;
			prec = 0;
			if (*f == '*') {
				prec = va_arg(ap, int);
				f++;
			} else {
				while (*f >= '0' && *f <= '9') {
					prec = prec * 10 + (*f++ - '0');
				}
			}
		}
		bool lng = false;
		while (*f == 'l' || *f == 'h' || *f == 'z') {
			lng |= *f == 'l' || *f == 'z';
			f++;
		}
		char t[12];
		int k = (int)sizeof t;
		switch (*f) {
		case '\0':
			f--;
			break;
		case '%':
			put(&o, '%');
			break;
		case 'c':
			t[0] = (char)va_arg(ap, int);
			field(&o, t, 1, width, left, ' ');
			break;
		case 's': {
			const char *s = va_arg(ap, const char *);
			if (!s) {
				s = "(null)";
			}
			size_t len = 0;
			while (s[len] && (prec < 0 || (int)len < prec)) {
				len++;
			}
			field(&o, s, len, width, left, ' ');
			break;
		}
		case 'd':
		case 'i':
		case 'u':
		case 'x':
		case 'X': {
			uint32_t v;
			bool neg = false;
			if (*f == 'd' || *f == 'i') {
				int32_t sv = lng ? (int32_t)va_arg(ap, long) : (int32_t)va_arg(ap, int);
				neg = sv < 0;
				v = neg ? 0u - (uint32_t)sv : (uint32_t)sv;
			} else {
				v = lng ? (uint32_t)va_arg(ap, unsigned long) : (uint32_t)va_arg(ap, unsigned);
			}
			unsigned base = (*f == 'x' || *f == 'X') ? 16u : 10u;
			const char *dig = *f == 'X' ? "0123456789ABCDEF" : "0123456789abcdef";
			do {
				t[--k] = dig[v % base];
				v /= base;
			} while (v);
			if (neg) {
				t[--k] = '-';
			}
			field(&o, t + k, sizeof t - (size_t)k, width, left, left ? ' ' : pad);
			break;
		}
		default:	// not supported: shown as is
			put(&o, '%');
			put(&o, *f);
			break;
		}
	}
	if (cap) {
		buf[o.n < cap ? o.n : cap - 1] = '\0';
	}
	return (int)o.n;
}

int snprintf(char *buf, size_t cap, const char *f, ...)
{
	va_list ap;
	va_start(ap, f);
	int n = vsnprintf(buf, cap, f, ap);
	va_end(ap);
	return n;
}
