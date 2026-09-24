// SmolOS libc — <stdio.h>.
//
// Streams:
//   stdout / stdin  the program's console window (console.c), created
//                   on first use so a program that never prints never
//                   opens one;
//   stderr          the kernel serial log (SYS_WRITE) and the console;
//   files           v5.0: real descriptors on the FAT32 volume
//                   (SYS_OPEN2/PREAD/PWRITE/LSEEK), buffered 4 KiB at a
//                   time, any size, paths with folders.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <errno.h>
#include <stdint.h>
#include "syscall.h"

#define F_CONSOLE_OUT 1
#define F_CONSOLE_IN  2
#define F_SERIAL      3
#define F_FILE        4
#define FBUF          4096

struct _FILE {
    int      kind;
    int      fd;
    uint8_t *buf;          // FBUF bytes
    size_t   len;          // valid bytes in buf (read mode) / pending bytes (write mode)
    size_t   pos;          // read cursor inside buf
    int      writing;      // buffer holds unwritten data
    long     fpos;         // file position of buf[0]
    int      readable, writable, append;
    int      eof, err;
    int      unget;
};

static FILE g_stdin  = { F_CONSOLE_IN,  0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, -1 };
static FILE g_stdout = { F_CONSOLE_OUT, 1, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, -1 };
static FILE g_stderr = { F_SERIAL,      2, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, -1 };
FILE *stdin = &g_stdin, *stdout = &g_stdout, *stderr = &g_stderr;

// console.c
void console_write(const char *s, size_t n);
int  console_getc(void);
int  console_open(void);

// ----------------------------------------------------------------------
// formatting
// ----------------------------------------------------------------------
typedef struct { char *out; size_t cap, len; FILE *f; char tmp[128]; size_t tlen; } sink_t;
static void sink_flush(sink_t *k) {
    if (k->f && k->tlen) fwrite(k->tmp, 1, k->tlen, k->f);
    k->tlen = 0;
}
static void emit(sink_t *k, char c) {
    if (k->f) {
        // stream: collect into tmp and hand it over in chunks (one
        // fwrite per character would repaint the console per byte)
        k->tmp[k->tlen++] = c; k->len++;
        if (k->tlen == sizeof(k->tmp)) sink_flush(k);
        return;
    }
    if (k->len + 1 < k->cap) k->out[k->len] = c;
    k->len++;
}
static void emit_str(sink_t *k, const char *s, int width, int left, int prec) {
    int l = (int)strlen(s);
    if (prec >= 0 && l > prec) l = prec;
    if (!left) for (int i = l; i < width; i++) emit(k, ' ');
    for (int i = 0; i < l; i++) emit(k, s[i]);
    if (left)  for (int i = l; i < width; i++) emit(k, ' ');
}
static void emit_num(sink_t *k, uint64_t v, int base, int upper, int width, char pad, int neg, int left, int plus) {
    char buf[32]; int n = 0;
    const char *digits = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    if (v == 0) buf[n++] = '0';
    while (v && n < 31) { buf[n++] = digits[v % base]; v /= base; }
    char sign = neg ? '-' : (plus ? '+' : 0);
    int total = n + (sign ? 1 : 0);
    if (left) {
        if (sign) emit(k, sign);
        while (n--) emit(k, buf[n]);
        for (int i = total; i < width; i++) emit(k, ' ');
        return;
    }
    if (pad == '0') {
        if (sign) emit(k, sign);
        for (int i = total; i < width; i++) emit(k, '0');
        while (n--) emit(k, buf[n]);
    } else {
        for (int i = total; i < width; i++) emit(k, ' ');
        if (sign) emit(k, sign);
        while (n--) emit(k, buf[n]);
    }
}
// Fixed-point double formatting (%f with up to 9 decimals; %g/%e fall
// back to %f). Enough for a hobby OS; no denormal/NaN niceties.
static void emit_double(sink_t *k, double v, int width, int prec, char pad, int left, int plus) {
    if (prec < 0) prec = 6;
    if (prec > 9) prec = 9;
    int neg = v < 0; if (neg) v = -v;
    uint64_t ip = (uint64_t)v;
    double frac = v - (double)ip;
    uint64_t mul = 1; for (int i = 0; i < prec; i++) mul *= 10;
    uint64_t fp = (uint64_t)(frac * (double)mul + 0.5);
    if (fp >= mul) { ip++; fp -= mul; }
    char buf[48]; int n = 0;
    if (prec) {
        for (int i = 0; i < prec; i++) { buf[n++] = (char)('0' + fp % 10); fp /= 10; }
        buf[n++] = '.';
    }
    if (ip == 0) buf[n++] = '0';
    while (ip && n < 46) { buf[n++] = (char)('0' + ip % 10); ip /= 10; }
    if (neg) buf[n++] = '-'; else if (plus) buf[n++] = '+';
    int len = n;
    if (!left) for (int i = len; i < width; i++) emit(k, pad);
    while (n--) emit(k, buf[n]);
    if (left) for (int i = len; i < width; i++) emit(k, ' ');
}

static int format(sink_t *k, const char *fmt, va_list ap) {
    for (; *fmt; fmt++) {
        if (*fmt != '%') { emit(k, *fmt); continue; }
        fmt++;
        char pad = ' '; int width = 0, prec = -1, longs = 0, left = 0, plus = 0;
        for (;; fmt++) {
            if (*fmt == '0') pad = '0';
            else if (*fmt == '-') left = 1;
            else if (*fmt == '+') plus = 1;
            else if (*fmt == ' ' || *fmt == '#') {}
            else break;
        }
        if (*fmt == '*') { width = va_arg(ap, int); fmt++; }
        else while (*fmt >= '0' && *fmt <= '9') { width = width * 10 + (*fmt - '0'); fmt++; }
        if (*fmt == '.') {
            fmt++; prec = 0;
            if (*fmt == '*') { prec = va_arg(ap, int); fmt++; }
            else while (*fmt >= '0' && *fmt <= '9') { prec = prec * 10 + (*fmt - '0'); fmt++; }
        }
        while (*fmt == 'l' || *fmt == 'z' || *fmt == 'h' || *fmt == 'j' || *fmt == 't') { if (*fmt == 'l' || *fmt == 'z' || *fmt == 'j') longs++; fmt++; }
        switch (*fmt) {
            case 'c': { char c = (char)va_arg(ap, int); char s[2] = { c, 0 }; emit_str(k, s, width, left, -1); break; }
            case 's': { const char *s = va_arg(ap, const char *); emit_str(k, s ? s : "(null)", width, left, prec); break; }
            case 'd': case 'i': {
                int64_t v = longs ? va_arg(ap, int64_t) : (int64_t)va_arg(ap, int);
                int neg = v < 0; uint64_t u = neg ? (uint64_t)(-(v + 1)) + 1 : (uint64_t)v;
                emit_num(k, u, 10, 0, width, pad, neg, left, plus); break; }
            case 'u': { uint64_t v = longs ? va_arg(ap, uint64_t) : (uint64_t)va_arg(ap, unsigned); emit_num(k, v, 10, 0, width, pad, 0, left, 0); break; }
            case 'x': case 'X': { uint64_t v = longs ? va_arg(ap, uint64_t) : (uint64_t)va_arg(ap, unsigned); emit_num(k, v, 16, *fmt == 'X', width, pad, 0, left, 0); break; }
            case 'o': { uint64_t v = longs ? va_arg(ap, uint64_t) : (uint64_t)va_arg(ap, unsigned); emit_num(k, v, 8, 0, width, pad, 0, left, 0); break; }
            case 'p': { uint64_t v = (uint64_t)(uintptr_t)va_arg(ap, void *); emit(k, '0'); emit(k, 'x'); emit_num(k, v, 16, 0, 0, ' ', 0, 0, 0); break; }
            case 'f': case 'F': case 'g': case 'G': case 'e': case 'E': emit_double(k, va_arg(ap, double), width, prec, pad, left, plus); break;
            case '%': emit(k, '%'); break;
            case 0:   fmt--; break;
            default:  emit(k, '%'); emit(k, *fmt); break;
        }
    }
    return (int)k->len;
}

int vsnprintf(char *out, size_t cap, const char *fmt, va_list ap) {
    sink_t k; k.out = out; k.cap = cap; k.len = 0; k.f = 0; k.tlen = 0;
    int n = format(&k, fmt, ap);
    if (cap) out[k.len < cap ? k.len : cap - 1] = 0;
    return n;
}
int vsprintf(char *out, const char *fmt, va_list ap) { return vsnprintf(out, (size_t)1 << 30, fmt, ap); }
int snprintf(char *out, size_t cap, const char *fmt, ...) { va_list ap; va_start(ap, fmt); int n = vsnprintf(out, cap, fmt, ap); va_end(ap); return n; }
int sprintf(char *out, const char *fmt, ...) { va_list ap; va_start(ap, fmt); int n = vsprintf(out, fmt, ap); va_end(ap); return n; }
int vfprintf(FILE *f, const char *fmt, va_list ap) {
    sink_t k; k.out = 0; k.cap = 0; k.len = 0; k.f = f; k.tlen = 0;
    int n = format(&k, fmt, ap);
    sink_flush(&k);
    return n;
}
int vprintf(const char *fmt, va_list ap) { return vfprintf(stdout, fmt, ap); }
int fprintf(FILE *f, const char *fmt, ...) { va_list ap; va_start(ap, fmt); int n = vfprintf(f, fmt, ap); va_end(ap); return n; }
int printf(const char *fmt, ...) { va_list ap; va_start(ap, fmt); int n = vfprintf(stdout, fmt, ap); va_end(ap); return n; }

// ----------------------------------------------------------------------
// output
// ----------------------------------------------------------------------
// stdout is line buffered: the console repaints its window when it is
// handed text, so bytes are collected until a newline (or 1 KiB) and
// pushed in one go. Reading stdin and exit() flush first.
static char  g_obuf[1024];
static size_t g_olen;
static void con_flush(void) {
    if (g_olen) { console_write(g_obuf, g_olen); g_olen = 0; }
}
static void con_put(const char *p, size_t n) {
    int nl = 0;
    while (n) {
        size_t room = sizeof(g_obuf) - g_olen;
        size_t c = n < room ? n : room;
        if (memchr(p, '\n', c)) nl = 1;
        memcpy(g_obuf + g_olen, p, c);
        g_olen += c; p += c; n -= c;
        if (g_olen == sizeof(g_obuf)) { con_flush(); nl = 0; }
    }
    if (nl) con_flush();
}
void __libc_stdout_flush(void) { con_flush(); }

static void set_errno_from(int64_t r) { errno = r < 0 ? (int)-r : 0; }

// Write the pending buffer of a file stream.
static int file_flush(FILE *f) {
    if (!f->writing || f->len == 0) { f->writing = 0; return 0; }
    size_t done = 0;
    while (done < f->len) {
        int64_t w = sys_pwrite(f->fd, f->buf + done, f->len - done);
        if (w <= 0) { set_errno_from(w ? w : -EIO); f->err = 1; f->len = 0; f->writing = 0; return EOF; }
        done += (size_t)w;
    }
    f->fpos += (long)f->len;
    f->len = 0; f->pos = 0; f->writing = 0;
    return 0;
}
// Drop a read-ahead buffer, moving the kernel position to the logical one.
static int file_drop_read(FILE *f) {
    if (f->writing || f->len == 0) return 0;
    long logical = f->fpos + (long)f->pos;
    if (sys_lseek(f->fd, logical, SEEK_SET) < 0) return -1;
    f->fpos = logical; f->len = 0; f->pos = 0;
    return 0;
}

size_t fwrite(const void *buf, size_t size, size_t n, FILE *f) {
    size_t bytes = size * n;
    if (!f || bytes == 0) return 0;
    switch (f->kind) {
        case F_CONSOLE_OUT: con_put((const char *)buf, bytes); return n;
        case F_SERIAL: {
            // stderr: the serial log always, and the console window too
            // so the user sees error messages where the output is. v5.6:
            // without a window (a daemon, or a program on the Server's
            // status screen) the console's text goes to the log already:
            // there it is written once.
            const char *p = (const char *)buf;
            if (console_open() == 0)
                while (bytes) { size_t c = bytes > 1024 ? 1024 : bytes; sys_write(1, p, c); p += c; bytes -= c; }
            con_put((const char *)buf, size * n);
            con_flush();
            return n;
        }
        case F_FILE: {
            if (!f->writable) { errno = EBADF; f->err = 1; return 0; }
            if (!f->writing && file_drop_read(f) < 0) { f->err = 1; return 0; }
            f->writing = 1;
            const uint8_t *p = (const uint8_t *)buf; size_t left = bytes;
            while (left) {
                if (f->len == FBUF && file_flush(f) < 0) return (bytes - left) / (size ? size : 1);
                if (f->len == 0 && left >= FBUF) {
                    // big write: straight through
                    int64_t w = sys_pwrite(f->fd, p, left);
                    if (w <= 0) { set_errno_from(w ? w : -EIO); f->err = 1; return (bytes - left) / (size ? size : 1); }
                    f->fpos += (long)w; p += w; left -= (size_t)w;
                    continue;
                }
                size_t c = FBUF - f->len; if (c > left) c = left;
                memcpy(f->buf + f->len, p, c);
                f->len += c; p += c; left -= c;
                f->writing = 1;
            }
            return n;
        }
        default: errno = EBADF; return 0;
    }
}
int fputc(int c, FILE *f) { unsigned char ch = (unsigned char)c; return fwrite(&ch, 1, 1, f) == 1 ? c : EOF; }
int putc(int c, FILE *f) { return fputc(c, f); }
int putchar(int c) { return fputc(c, stdout); }
int fputs(const char *s, FILE *f) { return fwrite(s, 1, strlen(s), f) == strlen(s) ? 0 : EOF; }
int puts(const char *s) { fputs(s, stdout); return fputc('\n', stdout) == '\n' ? 0 : EOF; }

int fflush(FILE *f) {
    if (!f) { fflush(stdout); return 0; }
    if (f->kind == F_CONSOLE_OUT || f->kind == F_SERIAL) { con_flush(); return 0; }
    if (f->kind == F_FILE) return file_flush(f);
    return 0;
}

// ----------------------------------------------------------------------
// input
// ----------------------------------------------------------------------
static int file_fill(FILE *f) {
    if (f->writing && file_flush(f) < 0) return -1;
    f->fpos += (long)f->len;
    f->len = 0; f->pos = 0;
    int64_t r = sys_pread(f->fd, f->buf, FBUF);
    if (r < 0) { set_errno_from(r); f->err = 1; return -1; }
    if (r == 0) { f->eof = 1; return -1; }
    f->len = (size_t)r;
    return 0;
}
int fgetc(FILE *f) {
    if (!f) return EOF;
    if (f->unget >= 0) { int c = f->unget; f->unget = -1; return c; }
    switch (f->kind) {
        case F_CONSOLE_IN: { con_flush(); int c = console_getc(); if (c < 0) { f->eof = 1; return EOF; } return c; }
        case F_FILE:
            if (!f->readable) { errno = EBADF; return EOF; }
            if (f->writing || f->pos >= f->len) { if (file_fill(f) < 0) return EOF; }
            return f->buf[f->pos++];
        default: return EOF;
    }
}
int getc(FILE *f) { return fgetc(f); }
int getchar(void) { return fgetc(stdin); }
int ungetc(int c, FILE *f) { if (!f || c == EOF) return EOF; f->unget = c; f->eof = 0; return c; }
char *fgets(char *buf, int cap, FILE *f) {
    if (cap <= 0) return 0;
    int n = 0;
    while (n < cap - 1) {
        int c = fgetc(f);
        if (c == EOF) break;
        buf[n++] = (char)c;
        if (c == '\n') break;
    }
    if (n == 0) return 0;
    buf[n] = 0;
    return buf;
}
size_t fread(void *buf, size_t size, size_t n, FILE *f) {
    size_t bytes = size * n, got = 0;
    uint8_t *p = (uint8_t *)buf;
    if (!f || bytes == 0) return 0;
    if (f->kind == F_FILE) {
        if (!f->readable) { errno = EBADF; return 0; }
        if (f->unget >= 0) { p[got++] = (uint8_t)f->unget; f->unget = -1; }
        if (f->writing && file_flush(f) < 0) return got / (size ? size : 1);
        while (got < bytes) {
            if (f->pos < f->len) {
                size_t c = f->len - f->pos; if (c > bytes - got) c = bytes - got;
                memcpy(p + got, f->buf + f->pos, c);
                f->pos += c; got += c;
                continue;
            }
            if (bytes - got >= FBUF) {
                // big read: straight through
                f->fpos += (long)f->len; f->len = 0; f->pos = 0;
                int64_t r = sys_pread(f->fd, p + got, bytes - got);
                if (r < 0) { set_errno_from(r); f->err = 1; break; }
                if (r == 0) { f->eof = 1; break; }
                f->fpos += (long)r; got += (size_t)r;
                continue;
            }
            if (file_fill(f) < 0) break;
        }
    } else {
        while (got < bytes) { int c = fgetc(f); if (c == EOF) break; p[got++] = (uint8_t)c; }
    }
    return size ? got / size : 0;
}

// ----------------------------------------------------------------------
// files
// ----------------------------------------------------------------------
FILE *fdopen(int fd, const char *mode) {
    if (fd < 0 || !mode) { errno = EINVAL; return 0; }
    FILE *f = (FILE *)calloc(1, sizeof(FILE));
    if (!f) return 0;
    f->buf = (uint8_t *)malloc(FBUF);
    if (!f->buf) { free(f); return 0; }
    f->kind = F_FILE; f->fd = fd; f->unget = -1;
    int rd = mode[0] == 'r', wr = mode[0] == 'w', ap = mode[0] == 'a', plus = strchr(mode, '+') != 0;
    f->readable = rd || plus; f->writable = wr || ap || plus; f->append = ap;
    f->fpos = 0;
    if (ap) { int64_t e = sys_lseek(fd, 0, SEEK_END); f->fpos = e > 0 ? (long)e : 0; }
    return f;
}
FILE *fopen(const char *name, const char *mode) {
    if (!name || !mode) { errno = EINVAL; return 0; }
    int rd = mode[0] == 'r', wr = mode[0] == 'w', ap = mode[0] == 'a', plus = strchr(mode, '+') != 0;
    if (!rd && !wr && !ap) { errno = EINVAL; return 0; }
    int flags = plus ? SMOL_O_RDWR : rd ? SMOL_O_RDONLY : SMOL_O_WRONLY;
    if (wr) flags |= SMOL_O_CREAT | SMOL_O_TRUNC;
    if (ap) flags |= SMOL_O_CREAT | SMOL_O_APPEND;
    int fd = sys_open(name, flags);
    if (fd < 0) { set_errno_from(fd); return 0; }
    FILE *f = fdopen(fd, mode);
    if (!f) { sys_close(fd); return 0; }
    return f;
}
int fclose(FILE *f) {
    if (!f || f->kind != F_FILE) return 0;
    int r = file_flush(f);
    sys_close(f->fd);
    free(f->buf);
    free(f);
    return r;
}
int fseek(FILE *f, long off, int whence) {
    if (!f || f->kind != F_FILE) return -1;
    if (f->writing && file_flush(f) < 0) return -1;
    long logical = f->fpos + (long)f->pos;
    long target;
    if (whence == SEEK_SET) target = off;
    else if (whence == SEEK_CUR) target = logical + off;
    else { int64_t e = sys_lseek(f->fd, 0, SEEK_END); if (e < 0) { set_errno_from(e); return -1; } target = (long)e + off; }
    if (target < 0) { errno = EINVAL; return -1; }
    // inside the read buffer? just move the cursor
    if (!f->writing && f->len && target >= f->fpos && target < f->fpos + (long)f->len) { f->pos = (size_t)(target - f->fpos); f->eof = 0; f->unget = -1; return 0; }
    int64_t r = sys_lseek(f->fd, target, SEEK_SET);
    if (r < 0) { set_errno_from(r); return -1; }
    f->fpos = target; f->len = 0; f->pos = 0; f->eof = 0; f->unget = -1;
    return 0;
}
long ftell(FILE *f) {
    if (!f || f->kind != F_FILE) return -1;
    return f->fpos + (long)(f->writing ? f->len : f->pos) - (f->unget >= 0 ? 1 : 0);
}
void rewind(FILE *f) { fseek(f, 0, SEEK_SET); }
int feof(FILE *f) { return f ? f->eof : 1; }
int ferror(FILE *f) { return f ? f->err : 1; }
void clearerr(FILE *f) { if (f) { f->eof = 0; f->err = 0; } }
int fileno(FILE *f) { return f ? f->fd : -1; }
int remove(const char *name) {
    int r = sys_unlink(name);
    if (r == -EISDIR) r = sys_rmdir(name);
    if (r < 0) { set_errno_from(r); return -1; }
    return 0;
}
int rename(const char *from, const char *to) { int r = sys_rename(from, to); if (r < 0) { set_errno_from(r); return -1; } return 0; }
void perror(const char *s) { fprintf(stderr, "%s%s%s\n", s ? s : "", s ? ": " : "", strerror(errno)); }

// ----------------------------------------------------------------------
// scanf — the subset real programs use: %d %i %u %x %s %c %ld %lu %f, widths
// ----------------------------------------------------------------------
static int vsscanf_impl(const char *s, const char *fmt, va_list ap) {
    int assigned = 0;
    for (; *fmt; fmt++) {
        if (isspace((unsigned char)*fmt)) { while (isspace((unsigned char)*s)) s++; continue; }
        if (*fmt != '%') { if (*s != *fmt) break; s++; continue; }
        fmt++;
        int suppress = 0, width = 0, longs = 0;
        if (*fmt == '*') { suppress = 1; fmt++; }
        while (*fmt >= '0' && *fmt <= '9') { width = width * 10 + (*fmt - '0'); fmt++; }
        while (*fmt == 'l' || *fmt == 'h') { if (*fmt == 'l') longs++; fmt++; }
        if (*fmt != 'c' && *fmt != '%') while (isspace((unsigned char)*s)) s++;
        switch (*fmt) {
            case 'd': case 'i': case 'u': case 'x': {
                char *end; int base = *fmt == 'x' ? 16 : *fmt == 'i' ? 0 : 10;
                long long v = strtoll(s, &end, base);
                if (end == s) return assigned;
                s = end;
                if (!suppress) { if (longs) *va_arg(ap, long *) = (long)v; else *va_arg(ap, int *) = (int)v; assigned++; }
                break;
            }
            case 'f': case 'g': case 'e': {
                char *end; long ip = strtol(s, &end, 10); double v = (double)ip;
                if (end == s && *s != '.') return assigned;
                s = end;
                if (*s == '.') { s++; double scale = 0.1; while (isdigit((unsigned char)*s)) { v += (ip < 0 ? -1 : 1) * (*s - '0') * scale; scale /= 10; s++; } }
                if (!suppress) { if (longs) *va_arg(ap, double *) = v; else *va_arg(ap, float *) = (float)v; assigned++; }
                break;
            }
            case 's': {
                char *out = suppress ? 0 : va_arg(ap, char *); int n = 0;
                if (!*s) return assigned;
                while (*s && !isspace((unsigned char)*s) && (width == 0 || n < width)) { if (out) out[n] = *s; n++; s++; }
                if (out) { out[n] = 0; assigned++; }
                break;
            }
            case 'c': {
                if (!*s) return assigned;
                if (!suppress) { *va_arg(ap, char *) = *s; assigned++; }
                s++;
                break;
            }
            case '%': if (*s != '%') return assigned; s++; break;
            default: return assigned;
        }
    }
    return assigned;
}
int sscanf(const char *s, const char *fmt, ...) { va_list ap; va_start(ap, fmt); int n = vsscanf_impl(s, fmt, ap); va_end(ap); return n; }
int scanf(const char *fmt, ...) {
    char line[512];
    if (!fgets(line, sizeof(line), stdin)) return EOF;
    va_list ap; va_start(ap, fmt); int n = vsscanf_impl(line, fmt, ap); va_end(ap);
    return n;
}
