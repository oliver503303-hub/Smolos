// SmolOS — minimal kprintf to serial. Supports %s %c %d %u %x %p %lx %ld %lu %%.
//
// v5.6: a kprintf is built in a buffer and written out in whole pieces
// (serial_write: into the log in one go, then to the port), so what two
// cores print at the same time does not mix within a line.

#include "kernel.h"

extern void serial_write(const char *s, int n);

typedef struct { char b[256]; int n; } kp_t;
static void kp_flush(kp_t *k) { if (k->n) { serial_write(k->b, k->n); k->n = 0; } }
static void kp_putc(kp_t *k, char c) { if (k->n == (int)sizeof(k->b)) kp_flush(k); k->b[k->n++] = c; }

static void put_uint(kp_t *k, uint64_t v, int base, int upper, int width, char pad) {
    char buf[32];
    int i = 0;
    const char *digits = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    // Cap width so a hostile or buggy format like "%999d" can't walk past
    // the end of `buf`. 31 leaves room for the largest 64-bit decimal
    // (20 digits) plus padding without ever overflowing the stack buffer.
    if (width > (int)sizeof(buf) - 1) width = (int)sizeof(buf) - 1;
    if (v == 0) buf[i++] = '0';
    while (v && i < (int)sizeof(buf)) { buf[i++] = digits[v % base]; v /= base; }
    while (i < width) buf[i++] = pad;
    while (i--) kp_putc(k, buf[i]);
}

static void put_int(kp_t *k, int64_t v, int width, char pad) {
    // Negate via uint64_t so INT64_MIN doesn't trip signed overflow UB.
    uint64_t mag;
    if (v < 0) {
        kp_putc(k, '-');
        if (width) width--;
        mag = -(uint64_t)v;
    } else {
        mag = (uint64_t)v;
    }
    put_uint(k, mag, 10, 0, width, pad);
}

void kvprintf(const char *fmt, __builtin_va_list ap) {
    kp_t kb, *k = &kb;
    kb.n = 0;
    while (*fmt) {
        if (*fmt != '%') { kp_putc(k, *fmt++); continue; }
        fmt++;
        char pad = ' ';
        int width = 0;
        if (*fmt == '0') { pad = '0'; fmt++; }
        while (*fmt >= '0' && *fmt <= '9') { width = width * 10 + (*fmt - '0'); fmt++; }
        int longflag = 0;
        if (*fmt == 'l') { longflag = 1; fmt++; if (*fmt == 'l') fmt++; }

        switch (*fmt) {
            case 'c': kp_putc(k, (char)__builtin_va_arg(ap, int)); break;
            case 's': {
                const char *s = __builtin_va_arg(ap, const char *);
                if (!s) s = "(null)";
#ifdef PIHOLE_BUILD
                while (*s) kp_putc(k, *s++);
#else
                // v5.5: an argument is one piece of text: a line break or
                // an escape in a name someone typed (a path in "[acc] access
                // denied ...") shows as '?' and cannot start a line of its own
                for (; *s; s++) kp_putc(k, ((unsigned char)*s < 0x20 && *s != '\t') || *s == 0x7F ? '?' : *s);
#endif
                break;
            }
            case 'd':
            case 'i':
                if (longflag) put_int(k, __builtin_va_arg(ap, int64_t), width, pad);
                else          put_int(k, __builtin_va_arg(ap, int32_t), width, pad);
                break;
            case 'u':
                if (longflag) put_uint(k, __builtin_va_arg(ap, uint64_t), 10, 0, width, pad);
                else          put_uint(k, __builtin_va_arg(ap, uint32_t), 10, 0, width, pad);
                break;
            case 'x':
                if (longflag) put_uint(k, __builtin_va_arg(ap, uint64_t), 16, 0, width, pad);
                else          put_uint(k, __builtin_va_arg(ap, uint32_t), 16, 0, width, pad);
                break;
            case 'X':
                if (longflag) put_uint(k, __builtin_va_arg(ap, uint64_t), 16, 1, width, pad);
                else          put_uint(k, __builtin_va_arg(ap, uint32_t), 16, 1, width, pad);
                break;
            case 'p':
                kp_putc(k, '0'); kp_putc(k, 'x');
                put_uint(k, (uint64_t)(uintptr_t)__builtin_va_arg(ap, void *), 16, 0, 16, '0');
                break;
            case '%': kp_putc(k, '%'); break;
            default:  kp_putc(k, '%'); if (*fmt) kp_putc(k, *fmt); break;
        }
        if (*fmt) fmt++;
    }
    kp_flush(k);
}

void kprintf(const char *fmt, ...) {
    __builtin_va_list ap;
    __builtin_va_start(ap, fmt);
    kvprintf(fmt, ap);
    __builtin_va_end(ap);
}

// Minimal sprintf for shell use. Returns length.
int ksnprintf(char *out, size_t cap, const char *fmt, ...) {
    if (cap == 0) return 0;
    int n = 0;

    __builtin_va_list ap;
    __builtin_va_start(ap, fmt);

    // Stage straight into the caller's buffer. The argument is evaluated
    // every time, stored or not: callers pass *fmt++ and *s++, and before
    // v5.5 a full buffer left those pointers where they were, so any
    // output longer than the buffer spun for billions of rounds (a long
    // unknown command froze the shell and, through its lock, every other
    // shell). Once the buffer is full the rest of the format is skipped.
    #define EMIT(c) do { char e_ = (char)(c); if ((size_t)n < cap - 1) out[n] = e_; n++; } while (0)

    while (*fmt && (size_t)n < cap - 1) {
        if (*fmt != '%') { EMIT(*fmt++); continue; }
        fmt++;
        char pad = ' ';
        int width = 0, left = 0;
        // v5.1: '-' (left-justify) is honoured; before it, "%-15s" printed
        // literally and every following argument shifted by one.
        while (*fmt == '-' || *fmt == '0') { if (*fmt == '-') left = 1; else pad = '0'; fmt++; }
        if (left) pad = ' ';
        while (*fmt >= '0' && *fmt <= '9') { width = width * 10 + (*fmt - '0'); fmt++; }
        int longflag = 0;
        if (*fmt == 'l' || *fmt == 'z') { longflag = 1; fmt++; if (*fmt == 'l') fmt++; }
        int start_n = n;

        char numbuf[32];
        int  ni = 0;
        // Same cap as put_uint: refuse pathological widths that would
        // walk past numbuf and corrupt the stack.
        if (width > 255) width = 255;
        int swidth = width;                       // strings pad up to 255
        if (width > (int)sizeof(numbuf) - 1) width = (int)sizeof(numbuf) - 1;
        if (left) width = 0;                      // numbers: pad on the right below

        switch (*fmt) {
            case 'c': EMIT((char)__builtin_va_arg(ap, int)); break;
            case 's': {
                const char *s = __builtin_va_arg(ap, const char *);
                if (!s) s = "(null)";
                int l = 0; while (s[l]) l++;
                if (!left) for (int k = l; k < swidth; k++) EMIT(' ');
                while (*s && (size_t)n < cap - 1) EMIT(*s++);
                break;
            }
            case 'd': case 'i': {
                int64_t v = longflag ? __builtin_va_arg(ap, int64_t) : __builtin_va_arg(ap, int32_t);
                int neg = v < 0;
                // Negate via uint64_t so INT64_MIN doesn't trip signed
                // overflow UB (-INT64_MIN as int64_t is undefined).
                uint64_t uv = neg ? -(uint64_t)v : (uint64_t)v;
                if (uv == 0) numbuf[ni++] = '0';
                while (uv && ni < (int)sizeof(numbuf)) { numbuf[ni++] = '0' + (uv % 10); uv /= 10; }
                if (neg) { EMIT('-'); if (width) width--; }
                while (ni < width) numbuf[ni++] = pad;
                while (ni--) EMIT(numbuf[ni]);
                break;
            }
            case 'u': {
                uint64_t v = longflag ? __builtin_va_arg(ap, uint64_t) : __builtin_va_arg(ap, uint32_t);
                if (v == 0) numbuf[ni++] = '0';
                while (v && ni < (int)sizeof(numbuf)) { numbuf[ni++] = '0' + (v % 10); v /= 10; }
                while (ni < width) numbuf[ni++] = pad;
                while (ni--) EMIT(numbuf[ni]);
                break;
            }
            case 'x': case 'X': {
                const char *digits = (*fmt == 'X') ? "0123456789ABCDEF" : "0123456789abcdef";
                uint64_t v = longflag ? __builtin_va_arg(ap, uint64_t) : __builtin_va_arg(ap, uint32_t);
                if (v == 0) numbuf[ni++] = '0';
                while (v && ni < (int)sizeof(numbuf)) { numbuf[ni++] = digits[v & 0xF]; v >>= 4; }
                while (ni < width) numbuf[ni++] = pad;
                while (ni--) EMIT(numbuf[ni]);
                break;
            }
            // %p: print a pointer as 0x followed by 16 zero-padded lowercase
            // hex digits, matching the kvprintf path used by kprintf. Without
            // this case ksnprintf used to fall through to the default branch
            // and emit a literal "%p" while *not* consuming the va_arg, which
            // made the panic dump in panic.c::render_dump render every
            // RAX..R15 / RIP / CR* line with "%p" placeholders instead of
            // the actual register value — exactly when the operator most
            // needs to read it. The fix is one new case here; panic.c is
            // unchanged.
            case 'p': {
                uint64_t v = (uint64_t)(uintptr_t)__builtin_va_arg(ap, void *);
                EMIT('0'); EMIT('x');
                for (int i = 0; i < 16 && ni < (int)sizeof(numbuf); i++) {
                    numbuf[ni++] = "0123456789abcdef"[v & 0xF];
                    v >>= 4;
                }
                while (ni--) EMIT(numbuf[ni]);
                break;
            }
            case '%': EMIT('%'); break;
            default:  EMIT('%'); if (*fmt) EMIT(*fmt); break;   // (a lone '%' at the end: no NUL)
        }
        if (left) while (n - start_n < swidth) EMIT(' ');
        if (*fmt) fmt++;
    }
    __builtin_va_end(ap);

    size_t copy = (size_t)n < cap - 1 ? (size_t)n : cap - 1;
    out[copy] = 0;
    return (int)copy;

    #undef EMIT
}
