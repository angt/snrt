#undef SNRT_NO_SHORT_NAMES
#include "snrt.h"

#include "consts.h"

#include <limits.h>
#include <string.h>

#ifndef __has_builtin
#define __has_builtin(x) 0
#endif

#ifndef SNRT_BIG_ENDIAN
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
#define SNRT_BIG_ENDIAN 1
#else
#define SNRT_BIG_ENDIAN 0
#endif
#endif

#if __has_builtin(__builtin_expect)
#define likely(x)   __builtin_expect(!!(x), 1)
#define unlikely(x) __builtin_expect(!!(x), 0)
#else
#define likely(x)   (x)
#define unlikely(x) (x)
#endif

#ifndef __has_attribute
#define __has_attribute(x) 0
#endif

#if __has_attribute(always_inline)
#define force_inline inline __attribute__((always_inline))
#else
#define force_inline inline
#endif

#if __has_attribute(noinline)
#define no_inline __attribute__((noinline))
#else
#define no_inline
#endif

#define COUNT(a) (sizeof(a) / sizeof((a)[0]))

#if defined(__SIZEOF_INT128__) && !defined(SNRT_NO_INT128)
#define SNRT_HAS_U128 1
#else
#define SNRT_HAS_U128 0
#endif

#if __has_builtin(__builtin_clzll) && !defined(SNRT_NO_CLZLL)
#define SNRT_HAS_CLZLL 1
#else
#define SNRT_HAS_CLZLL 0
#endif

#if __has_builtin(__builtin_ctzll) && !defined(SNRT_NO_CLZLL)
#define SNRT_HAS_CTZLL 1
#else
#define SNRT_HAS_CTZLL 0
#endif

typedef struct {
    u64 hi;
    u64 lo;
} wide;

#if SNRT_HAS_U128

typedef __uint128_t u128;

static wide
mul64(u64 a, u64 b) {
    u128 p = (u128)a * b;
    wide w = { (u64)(p >> 64), (u64)p };
    return w;
}

static u64
div128(u64 hi, u64 lo, u64 den) {
    u128 n = ((u128)hi << 64) | lo;
    return (u64)(n / den);
}

#else

static u64
lo32(u64 x) {
    return x & 0xFFFFFFFFull;
}

static wide
mul64(u64 a, u64 b) {
    u64 a0 = lo32(a), a1 = a >> 32;
    u64 b0 = lo32(b), b1 = b >> 32;
    u64 t = a0 * b0;
    u64 u = a1 * b0 + (t >> 32);
    u64 v = a0 * b1 + lo32(u);
    wide w = { a1 * b1 + (u >> 32) + (v >> 32), (v << 32) | lo32(t) };
    return w;
}

static u64
div128(u64 hi, u64 lo, u64 den) {
    u64 r = hi, q = 0;
    for (i32 i = 0; i < 64; i++) {
        u64 top = r >> 63;
        r = (r << 1) | (lo >> 63);
        lo <<= 1;
        q <<= 1;
        u64 bit = top | (r >= den);
        r = bit ? r - den : r;
        q |= bit;
    }
    return q;
}

#endif

static i32
u64_bitlen(u64 v) {
    if (!v) {
        return 0;
    }
#if SNRT_HAS_CLZLL && ULLONG_MAX == UINT64_MAX
    return 64 - __builtin_clzll(v);
#else
    i32 n = 0;
    while (v) {
        n++;
        v >>= 1;
    }
    return n;
#endif
}

static i32
pow5bits(i32 e) {
    return (i32)((u64)e * LOG2_5_Q19 >> 19) + 1;
}

enum { BN_LIMBS = 64 };

typedef struct {
    u64 d[BN_LIMBS];
    i32 n;   // used limbs
} bn;

static void
bn_norm(bn *b) {
    while (b->n && !b->d[b->n - 1]) {
        b->n--;
    }
}

static void
bn_mul_add(bn *b, u64 v, u64 carry) {
    for (i32 i = 0; i < b->n; i++) {
        wide p = mul64(b->d[i], v);
        u64 lo = p.lo + carry;
        carry = p.hi + (lo < carry);
        b->d[i] = lo;
    }
    if (carry) {
        b->d[b->n++] = carry;
    }
}

static void
bn_sub(bn *a, const bn *b) {
    u64 borrow = 0;
    for (i32 i = 0; i < a->n; i++) {
        u64 x = i < b->n ? b->d[i] : 0;
        u64 d0 = a->d[i] - x;
        u64 b1 = a->d[i] < x;
        u64 d1 = d0 - borrow;
        u64 b2 = d0 < borrow;
        a->d[i] = d1;
        borrow = b1 | b2;
    }
    bn_norm(a);
}

static void
bn_shl(bn *b, i32 s) {
    if (unlikely(!b->n || !s)) {
        return;
    }
    i32 w = s / 64, f = s % 64;
    if (w) {
        for (i32 i = b->n + w; i-- > w;) {
            b->d[i] = b->d[i - w];
        }
        for (i32 i = 0; i < w; i++) {
            b->d[i] = 0;
        }
        b->n += w;
    }
    if (likely(f)) {
        u64 carry = 0;
        for (i32 i = 0; i < b->n; i++) {
            u64 x = b->d[i];
            b->d[i] = (x << f) | carry;
            carry = x >> (64 - f);
        }
        if (carry) {
            b->d[b->n++] = carry;
        }
    }
}

static i32
bn_cmp(const bn *a, const bn *b) {
    if (a->n != b->n) {
        return a->n < b->n ? -1 : 1;
    }
    for (i32 i = a->n - 1; i >= 0; i--) {
        if (a->d[i] != b->d[i]) {
            return a->d[i] < b->d[i] ? -1 : 1;
        }
    }
    return 0;
}

static i32
bn_bitlen(const bn *b) {
    return (b->n - 1) * 64 + u64_bitlen(b->d[b->n - 1]);
}

static void
bn_mul_pow5(bn *b, i32 q) {
    while (q > POW5_U64_MAX) {
        bn_mul_add(b, pow5_u64[POW5_U64_MAX], 0);
        q -= POW5_U64_MAX;
    }
    if (q) {
        bn_mul_add(b, pow5_u64[q], 0);
    }
}

static u64
div_odd(bn *n, bn *d) {
    if (d->n == 1) {
        u64 q = div128(n->n > 1 ? n->d[1] : 0, n->d[0], d->d[0]);
        return q | (q * d->d[0] != n->d[0]);
    }
    if (bn_cmp(n, d) < 0) {
        return 1;
    }
    i32 lz = 64 - u64_bitlen(d->d[d->n - 1]);
    bn_shl(d, lz);
    bn_shl(n, lz);
    u64 hi = n->n > d->n ? n->d[d->n] : 0;
    u64 lo = n->d[d->n - 1];
    u64 q = div128(hi, lo, d->d[d->n - 1]);
    bn prod = *d;
    bn_mul_add(&prod, q, 0);
    i32 cmp;
    while ((cmp = bn_cmp(&prod, n)) > 0) {
        bn_sub(&prod, d);
        q--;
    }
    return q | (cmp != 0);
}

static u64
shr_odd(const bn *b, i32 shift) {
    i32 w = shift / 64, f = shift % 64;
    if (w >= b->n) {
        return 1;
    }
    u64 v = b->d[w] >> f;
    u64 rest = b->d[w] & ((1ull << f) - 1);
    if (f && w + 1 < b->n) {
        v |= b->d[w + 1] << (64 - f);
    }
    for (i32 i = 0; i < w; i++) {
        rest |= b->d[i];
    }
    return v | (rest != 0);
}

static i32
log10pow2(i32 e) {
    return (i32)((u64)e * LOG10_2_Q18 >> 18);
}

static i32
log10pow5(i32 e) {
    return (i32)((u64)e * LOG10_5_Q20 >> 20);
}

static i32
log2pow10(i32 e) {
    return (i32)((i64)e * LOG2_10_Q29 >> 29);
}

static i32
pow5_factor(u64 value) {
    i32 count = 0;
    for (;;) {
        value *= INV5_MOD64;
        if (value > U64_MAX_DIV5) {
            break;
        }
        count++;
    }
    return count;
}

static u64
mul_shift(u64 m, const u64 *mul, i32 j) {
    wide b0 = mul64(m, mul[0]);
    wide b2 = mul64(m, mul[1]);
    u64 s = b0.hi + b2.lo;
    u64 t = b2.hi + (s < b0.hi);
    i32 sh = j - 64;
    return sh ? ((s >> sh) | (t << (64 - sh))) : s;
}

static no_inline u64
scale_slow(bn *M, i32 k, i32 s) {
    i32 sh = k + s;
    if (s >= 0) {
        bn_mul_pow5(M, s);
        return shr_odd(M, -sh);
    }
    bn p;
    i32 row = -s / POW5_U64_MAX;
    p.n = pow5_off[row + 1] - pow5_off[row];
    memcpy(p.d, pow5_limbs + pow5_off[row], (size_t)p.n * sizeof *p.d);
    bn_mul_pow5(&p, -s % POW5_U64_MAX);
    if (sh < 0) {
        bn_shl(&p, -sh);
    } else {
        bn_shl(M, sh);
    }
    return div_odd(M, &p);
}

static u64
scale(bn *M, i32 k, i32 s) {
    if (unlikely(M->n != 1)) {
        return scale_slow(M, k, s);
    }
    u64 m = M->d[0];
    if ((u32)s <= POW5_U64_MAX) {
        wide p = mul64(m, pow5_u64[s]);
        i32 sh = k + s;
        if (sh >= 0) {
            return p.lo << sh;
        }
        i32 r = -sh;
        if (r >= 64) {
            r -= 64;
            u64 rest = p.lo | (p.hi & ((1ull << r) - 1));
            return (p.hi >> r) | (rest != 0);
        }
        return (p.lo >> r) | (p.hi << (64 - r)) | ((p.lo << (64 - r)) != 0);
    }
    const u64 *mul;
    i32 j;
    if (s >= 0) {
        mul = pow5_split[s];
        j = 125 - pow5bits(s) - k - s + 1;
    } else {
        mul = pow5_recip[-s];
        j = pow5bits(-s) + 124 - k - s + 1;
    }
    if (unlikely(j >= 192)) {
        return 1;
    }
    wide a = mul64(m, mul[0]);
    wide b = mul64(m, mul[1]);
    u64 mid = a.hi + b.lo;
    u64 hi = b.hi + (mid < a.hi);
    u64 v, f;
    if (j >= 128) {
        i32 r = j - 128;
        v = hi >> r;
        f = r ? (mid >> r) | (hi << (64 - r)) : mid;
    } else {
        i32 r = j - 64;
        v = (mid >> r) | (hi << (64 - r));
        f = (a.lo >> r) | (mid << (64 - r));
    }
    if (unlikely(f == 0 || f == UINT64_MAX)) {
        if (!f && s < 0 && s >= -POW5_U64_MAX && k + s >= 1) {
            return v << 1;
        }
        return scale_slow(M, k, s);
    }
    return (v << 1) | 1;
}

static i32
dec_len(u64 v) {
    i32 t = u64_bitlen(v | 1) - 1;
    i32 n = (i32)((u64)t * LOG10_2_Q18 >> 18) + 1;
    return n + (v >= pow10_u64[n]);
}

static force_inline u64
get_word(const char *s) {
    u64 v;
    memcpy(&v, s, sizeof v);
#if SNRT_BIG_ENDIAN
    v = __builtin_bswap64(v);
#endif
    return v;
}

static force_inline void
put_word(char *w, u64 v) {
#if SNRT_BIG_ENDIAN
    v = __builtin_bswap64(v);
#endif
    memcpy(w, &v, sizeof v);
}

static force_inline void
put_pair(char *w, const u16 *tbl, u64 i) {
    u16 v = tbl[i];
#if SNRT_BIG_ENDIAN
    v = __builtin_bswap16(v);
#endif
    memcpy(w, &v, sizeof v);
}

static u64
fmt_n(u64 v, i32 k, char *w) {
    while (k >= 4) {
        u64 q = v / 10000;
        u32 r = (u32)(v - q * 10000);
        u32 rp = r / 100;
        v = q;
        k -= 4;
        w -= 4;
        put_pair(w, dig2, rp);
        put_pair(w + 2, dig2, r - 100 * rp);
    }
    while (k >= 2) {
        u64 p = v % 100;
        v /= 100;
        w -= 2;
        put_pair(w, dig2, p);
        k -= 2;
    }
    if (k) {
        *--w = (char)('0' + v % 10);
        v /= 10;
    }
    return v;
}

static void
fmt_dec(u64 d, i32 e, char *out) {
    while (d >= 10 && d % 10 == 0) {
        d /= 10;
        e++;
    }
    i32 n = dec_len(d);
    i32 exp10 = e + n - 1;
    i32 a = exp10 < 0 ? -exp10 : exp10;
    i32 ed = 1 + (a >= 10) + (a >= 100);
    i32 sci_len = n + (n > 1 ? 1 : 0) + 1 + (exp10 < 0 ? 1 : 0) + ed;
    i32 fixed_len;
    if (exp10 >= 0) {
        fixed_len = n <= exp10 + 1 ? exp10 + 1 : n + 1;
    } else {
        fixed_len = 2 + (-exp10 - 1) + n;
    }
    char *stop;
    if (sci_len < fixed_len) {
        if (likely(n > 1)) {
            out[1] = '.';
        }
        out[0] = (char)('0' + fmt_n(d, n - 1, out + n + 1));
        char *end = out + n + (n > 1 ? 1 : 0);
        end[0] = 'e';
        if (exp10 < 0) {
            end[1] = '-';
        }
        stop = end + 1 + (exp10 < 0 ? 1 : 0) + ed;
        fmt_n((u64)a, ed, stop);
    } else if (exp10 >= 0) {
        if (n <= exp10 + 1) {
            fmt_n(d, n, out + n);
            for (i32 i = n; i <= exp10; i++) {
                out[i] = '0';
            }
            stop = out + exp10 + 1;
        } else {
            i32 k = n - exp10 - 1;
            u64 h = fmt_n(d, k, out + n + 1);
            fmt_n(h, exp10 + 1, out + exp10 + 1);
            out[exp10 + 1] = '.';
            stop = out + n + 1;
        }
    } else {
        out[0] = '0';
        out[1] = '.';
        for (i32 i = 0; i < -exp10 - 1; i++) {
            out[2 + i] = '0';
        }
        stop = out + 2 + (-exp10 - 1) + n;
        fmt_n(d, n, stop);
    }
    stop[0] = '\0';
}

static void
dtoa_short(u64 m, i32 k, i32 p, i32 k_sub, char *out) {
    u64 mv = 4 * m;
    i32 accept = !(m & 1);
    u64 mm_shift = (m == (1ull << (p - 1)) && k > k_sub) ? 0 : 1;
    i32 e2 = k - 2;
    u64 vr, vp, vm;
    i32 vrz = 0, vmz = 0;
    i32 q, e10;
    if (e2 >= 0) {
        q = log10pow2(e2) - (e2 > 3);
        e10 = q;
        i32 j = -e2 + q + 125 + pow5bits(q) - 1;
        vr = mul_shift(mv, pow5_recip[q], j);
        vp = mul_shift(mv + 2, pow5_recip[q], j);
        vm = mul_shift(mv - 1 - mm_shift, pow5_recip[q], j);
        if (q <= 21) {
            if (unlikely(mv % 5 == 0)) {
                vrz = pow5_factor(mv) >= q;
            } else if (accept) {
                vmz = pow5_factor(mv - 1 - mm_shift) >= q;
            } else if (pow5_factor(mv + 2) >= q) {
                vp--;
            }
        }
    } else {
        q = log10pow5(-e2) - (-e2 > 1);
        e10 = q + e2;
        i32 i = -e2 - q;
        i32 j = q - (pow5bits(i) - 125);
        vr = mul_shift(mv, pow5_split[i], j);
        vp = mul_shift(mv + 2, pow5_split[i], j);
        vm = mul_shift(mv - 1 - mm_shift, pow5_split[i], j);
        if (q <= 1) {
            vrz = 1;
            if (accept) {
                vmz = mm_shift == 1;
            } else {
                vp -= 1;
            }
        } else if (q < 63) {
            vrz = (mv & ((1ull << q) - 1)) == 0;
        }
    }
    i32 removed = 0;
    u64 last = 0;
    u64 mant;
    if (unlikely(vmz || vrz)) {
        for (;;) {
            u64 vp10 = vp / 10;
            u64 vm10 = vm / 10;
            if (vp10 <= vm10) {
                break;
            }
            u64 vr10 = vr / 10;
            vmz = vmz && vm == 10 * vm10;
            vrz = vrz && last == 0;
            last = vr - 10 * vr10;
            vr = vr10;
            vp = vp10;
            vm = vm10;
            removed++;
        }
        if (unlikely(vmz)) {
            while (vm % 10 == 0) {
                u64 vr10 = vr / 10;
                vrz = vrz && last == 0;
                last = vr - 10 * vr10;
                vr = vr10;
                vp /= 10;
                vm /= 10;
                removed++;
            }
        }
        if (unlikely(vrz && last == 5 && !(vr & 1))) {
            last = 4;
        }
        mant = vr + ((vr == vm && (!accept || !vmz)) || last >= 5);
    } else {
        i32 up = 0;
        u64 vp100 = vp / 100;
        u64 vm100 = vm / 100;
        if (likely(vp100 > vm100)) {
            u64 vr100 = vr / 100;
            up = vr - 100 * vr100 >= 50;
            vr = vr100;
            vp = vp100;
            vm = vm100;
            removed += 2;
        }
        for (;;) {
            u64 vp10 = vp / 10;
            u64 vm10 = vm / 10;
            if (vp10 <= vm10) {
                break;
            }
            u64 vr10 = vr / 10;
            up = vr - 10 * vr10 >= 5;
            vr = vr10;
            vp = vp10;
            vm = vm10;
            removed++;
        }
        mant = vr + (vr == vm || up);
    }
    fmt_dec(mant, e10 + removed, out);
}

typedef enum { SCAN_BAD, SCAN_FINITE, SCAN_INF, SCAN_NAN } scan_kind;

static i32
word_eq(const char *s, size_t cap, size_t *i, const char *w) {
    size_t j = *i;
    for (size_t k = 0; w[k]; k++) {
        if (unlikely(j >= cap || !s[j])) {
            return 0;
        }
        char c = s[j];
        if (unlikely(c >= 'A' && c <= 'Z')) {
            c = (char)(c - 'A' + 'a');
        }
        if (likely(c != w[k])) {
            return 0;
        }
        j++;
    }
    *i = j;
    return 1;
}

static no_inline scan_kind
scan_words(const char *s, size_t cap, size_t i, size_t *end) {
    size_t j = i;
    if (word_eq(s, cap, &j, "infinity") || word_eq(s, cap, &j, "inf")) {
        *end = j;
        return SCAN_INF;
    }
    j = i;
    if (word_eq(s, cap, &j, "nan")) {
        *end = j;
        return SCAN_NAN;
    }
    return SCAN_BAD;
}

enum { EXP_Q_LIM = 1 << 20 };

static const u64 EXP_ACC_SAT = (u64)1 << 40;

typedef struct {
    scan_kind spec;
    u64 sign;
    i32 ndigits;
    i32 q;
    i32 sticky;
} numeral;

static i32
digits8(const char *s, u64 *out) {
    u64 x = get_word(s) ^ 0x3030303030303030ull;
    u64 bad = (x | (x + 0x0606060606060606ull)) & 0xF0F0F0F0F0F0F0F0ull;
    i32 p = 8;
    if (bad) {
#if SNRT_HAS_CTZLL
        p = (i32)(__builtin_ctzll(bad) >> 3);
#else
        p = 0;
        for (u64 b = bad; !(b & 0xFF); b >>= 8) {
            p++;
        }
#endif
        if (!p) {
            *out = 0;
            return 0;
        }
        x <<= 8 * (8 - p);
    }
    u64 q = ((x * 0x0A01ull) >> 8) & 0x00FF00FF00FF00FFull;
    u64 r = ((q * 0x00640001ull) >> 16) & 0x0000FFFF0000FFFFull;
    *out = (r * 0x271000000001ull) >> 32;
    return p;
}

static force_inline i32
digits(const char *s, size_t n, u64 *out) {
    if (n >= 8) {
        return digits8(s, out);
    }
    u64 v = 0;
    i32 p = 0;
    while ((size_t)p < n) {
        u64 d = (u64)(s[p] - '0');
        if (d > 9) {
            break;
        }
        v = v * 10 + d;
        p++;
    }
    *out = v;
    return p;
}

static no_inline numeral
scan_numeral(const char *s, size_t cap, bn *m, size_t *end) {
    numeral out = {0};
    m->n = 0;
    *end = 0;
    size_t i = 0;
    if (i < cap && (s[i] == '+' || s[i] == '-')) {
        out.sign = s[i] == '-';
        i++;
    }
    if (unlikely(i >= cap || (s[i] != '.' && (s[i] < '0' || s[i] > '9')))) {
        out.spec = scan_words(s, cap, i, end);
        return out;
    }
    u64 acc = 0;
    i32 held = 0;
    i64 nd = 0;
    i32 sig = 0;
    i64 dropped = 0;
    i64 dot_at = -1;
    u64 exp = 0;
    i32 expneg = 0;
    for (;;) {
        if (i >= cap || !s[i]) {
            break;
        }
        char c = s[i];
        if (likely(c >= '0' && c <= '9')) {
            u64 part;
            i32 p = digits(s + i, cap - i, &part);
            nd += p;
            i += (size_t)p;
            if (unlikely(sig + p > DIGITS_KEPT)) {
                i32 drop = sig + p - DIGITS_KEPT;
                dropped += drop;
                if (drop == p) {
                    out.sticky |= part != 0;
                    continue;
                }
                out.sticky |= part % pow10_u64[drop] != 0;
                part /= pow10_u64[drop];
                p -= drop;
            }
            if (unlikely(held + p > POW10_U64_MAX)) {
                bn_mul_add(m, pow10_u64[held], acc);
                acc = 0;
                held = 0;
            }
            acc = acc * pow10_u64[p] + part;
            held += p;
            if (sig || c != '0') {
                sig += p;
            } else if (part) {
                sig = dec_len(part);
            }
        } else if (c == '.' && dot_at < 0) {
            dot_at = nd;
            i++;
        } else if ((c == 'e' || c == 'E') && nd > 0) {
            size_t ie = i;
            i++;
            if (i < cap && (s[i] == '+' || s[i] == '-')) {
                expneg = s[i] == '-';
                i++;
            }
            size_t e0 = i;
            u64 e10 = 0;
            for (; i < cap && s[i] >= '0' && s[i] <= '9'; i++) {
                u64 d10 = e10 * 10 + (u64)(s[i] - '0');
                e10 = d10 > EXP_ACC_SAT ? EXP_ACC_SAT : d10;
            }
            if (unlikely(i == e0)) {
                i = ie;
                break;
            }
            exp = e10;
            break;
        } else {
            break;
        }
    }
    if (unlikely(!nd)) {
        return out;
    }
    bn_mul_add(m, pow10_u64[held], acc);
    out.ndigits = sig;
    i64 q = (dot_at < 0 ? 0 : dot_at - nd)
          + (expneg ? -(i64)exp : (i64)exp) + dropped;
    out.q = q > EXP_Q_LIM ? EXP_Q_LIM : q < -EXP_Q_LIM ? -EXP_Q_LIM : (i32)q;
    out.spec = SCAN_FINITE;
    *end = i;
    return out;
}

typedef enum {
    FMT_IEEE,   // inf and nan at the all-ones exponent
    FMT_FN,     // e4m3fn saturates and has one nan pattern
    FMT_FINITE  // e2m1 is finite only and saturates
} fmt_kind;

static u64
max_finite_bits(u64 sign, i32 ebits, i32 sbits, fmt_kind kind) {
    u64 signb = sign << (ebits + sbits);
    u64 smask = (1ull << sbits) - 1;
    u64 emaxf = (1ull << ebits) - 1;
    if (kind == FMT_FN) {
        return signb | (emaxf << sbits) | (smask - 1);
    }
    return signb | (emaxf << sbits) | smask;
}

static u64
overflow_bits(u64 sign, i32 ebits, i32 sbits, fmt_kind kind) {
    if (kind == FMT_IEEE) {
        return (sign << (ebits + sbits)) | (((1ull << ebits) - 1) << sbits);
    }
    return max_finite_bits(sign, ebits, sbits, kind);
}

static no_inline u64
special_bits(scan_kind spec, u64 sign, i32 ebits, i32 sbits, fmt_kind kind) {
    if (spec == SCAN_BAD) {
        return 0;
    }
    if (spec == SCAN_INF) {
        return overflow_bits(sign, ebits, sbits, kind);
    }
    u64 signb = sign << (ebits + sbits);
    u64 emaxf = (1ull << ebits) - 1;
    if (kind == FMT_IEEE) {
        return signb | (emaxf << sbits) | (1ull << (sbits - 1));
    }
    if (kind == FMT_FN) {
        return signb | (emaxf << sbits) | ((1ull << sbits) - 1);
    }
    return 0;
}

static force_inline u64
parse_float(const char *s, size_t cap, size_t *end, i32 strict, i32 ebits,
            i32 sbits, i32 bias, fmt_kind kind) {
    bn M;
    size_t e;
    numeral num = scan_numeral(s, cap, &M, &e);
    if (end) {
        *end = e;
    }
    if (strict && e != cap) {
        return 0;
    }
    u64 signb = num.sign << (ebits + sbits);
    if (unlikely(num.spec != SCAN_FINITE)) {
        return special_bits(num.spec, num.sign, ebits, sbits, kind);
    }
    if (unlikely(!M.n || num.q + num.ndigits <= EXP_UNDERFLOW)) {
        return signb;
    }
    if (unlikely(num.q + num.ndigits > EXP_OVERFLOW + 1)) {
        return overflow_bits(num.sign, ebits, sbits, kind);
    }
    i32 E = bn_bitlen(&M) - 1 + log2pow10(num.q);
    if (E < 1 - bias) {
        E = 1 - bias;
    }
    u64 v = scale(&M, sbits + 2 - E, num.q) | num.sticky;
    i32 up = (i32)(v >> (sbits + 3));
    v = (v >> up) | (v & 1);
    E += up;
    u64 m = (v + 1 + ((v >> 2) & 1)) >> 2;
    u64 bits = ((u64)(E + bias - 1) << sbits) + m;
    u64 limit = overflow_bits(0, ebits, sbits, kind);
    return signb | (bits > limit ? limit : bits);
}

static no_inline u64
parse_any(const char *s, size_t cap, size_t *end, i32 ebits, i32 sbits,
          i32 bias, fmt_kind kind) {
    return parse_float(s, cap, end, 0, ebits, sbits, bias, kind);
}

static force_inline void
emit_float(u64 bits, i32 ebits, i32 sbits, i32 bias, char *out) {
    if (ebits + sbits + 1 < 64) {
        bits &= (1ull << (ebits + sbits + 1)) - 1;
    }
    u64 sign = (bits >> (ebits + sbits)) & 1;
    u64 smask = (1ull << sbits) - 1;
    u64 emaxf = (1ull << ebits) - 1;
    u64 expf = (bits >> sbits) & emaxf;
    u64 frac = bits & smask;
    out[0] = '-';
    char *o = out + sign;
    if (unlikely(expf == emaxf)) {
        memcpy(o, frac ? "nan" : "inf", sizeof "nan");
        return;
    }
    u64 m;
    i32 k;
    if (unlikely(!expf)) {
        m = frac;
        k = 1 - bias - sbits;
    } else {
        m = frac | (1ull << sbits);
        k = (i32)expf - bias - sbits;
    }
    if (unlikely(!m)) {
        memcpy(o, "0", sizeof "0");
        return;
    }
    dtoa_short(m, k, sbits + 1, 1 - bias - sbits, o);
}

b32
from_f64(f64 v) {
    b32 r;
    u64 bits;
    memcpy(&bits, &v, sizeof bits);
    emit_float(bits, F64_EBITS, F64_SBITS, F64_BIAS, r.b);
    return r;
}

f64
scan_f64(const char *s, size_t n, size_t *consumed) {
    u64 bits = parse_any(s, n, consumed,
                         F64_EBITS, F64_SBITS, F64_BIAS, FMT_IEEE);
    f64 v;
    memcpy(&v, &bits, sizeof v);
    return v;
}

f64
to_f64(const char *s) {
    u64 bits = parse_float(s, strlen(s), NULL, 1,
                           F64_EBITS, F64_SBITS, F64_BIAS, FMT_IEEE);
    f64 v;
    memcpy(&v, &bits, sizeof v);
    return v;
}

b32
from_f32(f32 v) {
    b32 r;
    u32 bits;
    memcpy(&bits, &v, sizeof bits);
    emit_float(bits, F32_EBITS, F32_SBITS, F32_BIAS, r.b);
    return r;
}

f32
scan_f32(const char *s, size_t n, size_t *consumed) {
    u32 bits = (u32)parse_any(s, n, consumed,
                              F32_EBITS, F32_SBITS, F32_BIAS, FMT_IEEE);
    f32 v;
    memcpy(&v, &bits, sizeof v);
    return v;
}

f32
to_f32(const char *s) {
    u32 bits = (u32)parse_float(s, strlen(s), NULL, 1,
                                F32_EBITS, F32_SBITS, F32_BIAS, FMT_IEEE);
    f32 v;
    memcpy(&v, &bits, sizeof v);
    return v;
}

b32
from_f16(f16 bits) {
    b32 r;
    emit_float(bits, F16_EBITS, F16_SBITS, F16_BIAS, r.b);
    return r;
}

f16
scan_f16(const char *s, size_t n, size_t *consumed) {
    return (f16)parse_any(s, n, consumed, F16_EBITS, F16_SBITS,
                          F16_BIAS, FMT_IEEE);
}

f16
to_f16(const char *s) {
    return (f16)parse_float(s, strlen(s), NULL, 1, F16_EBITS, F16_SBITS,
                            F16_BIAS, FMT_IEEE);
}

b32
from_bf16(bf16 bits) {
    b32 r;
    emit_float(bits, BF16_EBITS, BF16_SBITS, BF16_BIAS, r.b);
    return r;
}

bf16
scan_bf16(const char *s, size_t n, size_t *consumed) {
    return (bf16)parse_any(s, n, consumed, BF16_EBITS, BF16_SBITS,
                           BF16_BIAS, FMT_IEEE);
}

bf16
to_bf16(const char *s) {
    return (bf16)parse_float(s, strlen(s), NULL, 1, BF16_EBITS, BF16_SBITS,
                             BF16_BIAS, FMT_IEEE);
}

#if __has_attribute(aligned)
#define word_align __attribute__((aligned(32)))
#else
#define word_align
#endif

word_align b32
from_e5m2(e5m2 bits) {
    b32 r;
    put_word(r.b, e5m2_word[bits]);
    return r;
}

word_align b32
from_e4m3(e4m3 bits) {
    b32 r;
    put_word(r.b, e4m3_word[bits]);
    return r;
}

word_align b32
from_e2m1(e2m1 bits) {
    b32 r;
    put_word(r.b, e2m1_word[bits & 15]);
    return r;
}

#undef word_align

e5m2
scan_e5m2(const char *s, size_t n, size_t *consumed) {
    return (e5m2)parse_any(s, n, consumed, E5M2_EBITS, E5M2_SBITS,
                           E5M2_BIAS, FMT_IEEE);
}

e5m2
to_e5m2(const char *s) {
    return (e5m2)parse_float(s, strlen(s), NULL, 1, E5M2_EBITS, E5M2_SBITS,
                             E5M2_BIAS, FMT_IEEE);
}

e4m3
scan_e4m3(const char *s, size_t n, size_t *consumed) {
    return (e4m3)parse_any(s, n, consumed, E4M3_EBITS, E4M3_SBITS,
                           E4M3_BIAS, FMT_FN);
}

e4m3
to_e4m3(const char *s) {
    return (e4m3)parse_float(s, strlen(s), NULL, 1, E4M3_EBITS, E4M3_SBITS,
                             E4M3_BIAS, FMT_FN);
}

e2m1
scan_e2m1(const char *s, size_t n, size_t *consumed) {
    return (e2m1)parse_any(s, n, consumed, E2M1_EBITS, E2M1_SBITS,
                           E2M1_BIAS, FMT_FINITE);
}

e2m1
to_e2m1(const char *s) {
    return (e2m1)parse_float(s, strlen(s), NULL, 1, E2M1_EBITS, E2M1_SBITS,
                             E2M1_BIAS, FMT_FINITE);
}

static void
fmt_u64(u64 v, char *out) {
    i32 n = dec_len(v);
    fmt_n(v, n, out + n);
    out[n] = '\0';
}

typedef struct {
    i32 neg;
    u64 mag;
} signmag;

static force_inline signmag
scan_mag(const char *s, size_t cap, size_t *end) {
    signmag out = {0};
    if (!cap) {
        *end = 0;
        return out;
    }
    out.neg = s[0] == '-';
    size_t start = (s[0] == '+') | out.neg;
    size_t i = start;
    u64 v;
    i32 p = digits(s + i, cap - i, &v);
    i += (size_t)p;
    while (p == 8 && i < cap) {
        u64 part;
        p = digits(s + i, cap - i, &part);
        wide t = mul64(v, pow10_u64[p]);
        t.lo += part;
        t.hi += t.lo < part;
        v = t.hi ? UINT64_MAX : t.lo;
        i += (size_t)p;
    }
    out.mag = v;
    *end = i == start ? 0 : i;
    return out;
}

static u64
mag_u64(i64 v) {
    return v < 0 ? (u64)0 - (u64)v : (u64)v;
}

static void
fmt_i64(i64 v, char *out) {
    i32 neg = v < 0;
    out[0] = '-';
    fmt_u64(mag_u64(v), out + neg);
}

static i64
apply_sign(u64 v, i32 neg) {
    u64 mask = 0 - (u64)neg;
    return (i64)((v ^ mask) - mask);
}

static i64
clamp_int(u64 v, i32 neg, u64 hi) {
    u64 lim = hi + (u64)neg;
    return apply_sign(v > lim ? lim : v, neg);
}

static force_inline u64
scan_uint(const char *s, size_t cap, size_t *end, i32 strict, u64 hi) {
    size_t e;
    signmag sm = scan_mag(s, cap, &e);
    if (end) {
        *end = e;
    }
    if (strict && e != cap) {
        return 0;
    }
    u64 v = sm.mag > hi ? hi : sm.mag;
    return sm.neg ? 0 : v;
}

static no_inline u64
scan_uint_any(const char *s, size_t cap, size_t *end, u64 hi) {
    return scan_uint(s, cap, end, 0, hi);
}

static no_inline i64
scan_int_any(const char *s, size_t cap, size_t *end, u64 hi) {
    size_t e;
    signmag sm = scan_mag(s, cap, &e);
    if (end) {
        *end = e;
    }
    return clamp_int(sm.mag, sm.neg, hi);
}

static no_inline i32
small_int(const char *s, i32 neg) {
    if (*s == '0') {
        s++;
        while (s[0] == '0' && s[1] == '0') {
            s += 2;
        }
    }
    i32 v = 0;
    for (i32 i = 0; i < 4; i++) {
        u32 a = (u32)(*s - '0');
        if (a > 9) {
            break;
        }
        s++;
        u32 b = (u32)(*s - '0');
        if (b > 9) {
            v = v * 10 + (i32)a;
            break;
        }
        v = v * 100 + (i32)(10 * a + b);
        s++;
    }
    while ((u32)(*s - '0') <= 9) {
        s++;
    }
    return *s ? 0 : (i32)apply_sign((u64)v, neg);
}

static no_inline i64
long_int(const char *s, size_t n, i32 neg, u64 hi) {
    while (unlikely(n > POW10_U64_MAX) && *s == '0') {
        size_t skip = get_word(s) == 0x3030303030303030ull ? 8 : 1;
        s += skip;
        n -= skip;
    }
    i32 overflow = n > POW10_U64_MAX;
    u64 v = 0;
    do {
        u64 part;
        if (digits8(s, &part) != 8) {
            return 0;
        }
        v = v * 100000000 + part;
        s += 8;
        n -= 8;
    } while (n >= 8);
    while (n >= 2) {
        u32 a = (u32)(s[0] - '0');
        u32 b = (u32)(s[1] - '0');
        if (a > 9 || b > 9) {
            return 0;
        }
        v = v * 100 + (10 * a + b);
        s += 2;
        n -= 2;
    }
    if (n) {
        u32 d = (u32)(*s - '0');
        if (d > 9) {
            return 0;
        }
        v = v * 10 + d;
    }
    return clamp_int(overflow ? UINT64_MAX : v, neg, hi);
}

static force_inline i64
parse_int(const char *s, size_t n, i32 neg, u64 hi) {
    size_t start = (*s == '+') | neg;
    n -= start;
    s += start;
    if (n <= 8) {
        u64 v;
        return (size_t)digits(s, n, &v) == n ? apply_sign(v, neg) : 0;
    }
    return long_int(s, n, neg, hi);
}

static no_inline i64
to_int(const char *s, size_t n, u64 hi) {
    return parse_int(s, n, *s == '-', hi);
}

static i32
to_small(const char *s, i32 lo, i32 hi) {
    i32 neg = (lo != 0) & (*s == '-');
    s += (*s == '+') | neg;
    i32 v = small_int(s, neg);
    return v < lo ? lo : v > hi ? hi : v;
}

b32
from_u8(u8 v) {
    b32 r;
    fmt_u64(v, r.b);
    return r;
}

u8
scan_u8(const char *s, size_t n, size_t *consumed) {
    return (u8)scan_uint_any(s, n, consumed, UINT8_MAX);
}

u8
to_u8(const char *s) {
    return (u8)to_small(s, 0, UINT8_MAX);
}

b32
from_i8(i8 v) {
    b32 r;
    fmt_i64(v, r.b);
    return r;
}

i8
scan_i8(const char *s, size_t n, size_t *consumed) {
    return (i8)scan_int_any(s, n, consumed, INT8_MAX);
}

i8
to_i8(const char *s) {
    return (i8)to_small(s, INT8_MIN, INT8_MAX);
}

b32
from_u16(u16 v) {
    b32 r;
    fmt_u64(v, r.b);
    return r;
}

u16
scan_u16(const char *s, size_t n, size_t *consumed) {
    return (u16)scan_uint_any(s, n, consumed, UINT16_MAX);
}

u16
to_u16(const char *s) {
    return (u16)to_small(s, 0, UINT16_MAX);
}

b32
from_i16(i16 v) {
    b32 r;
    fmt_i64(v, r.b);
    return r;
}

i16
scan_i16(const char *s, size_t n, size_t *consumed) {
    return (i16)scan_int_any(s, n, consumed, INT16_MAX);
}

i16
to_i16(const char *s) {
    return (i16)to_small(s, INT16_MIN, INT16_MAX);
}

b32
from_u32(u32 v) {
    b32 r;
    fmt_u64(v, r.b);
    return r;
}

u32
scan_u32(const char *s, size_t n, size_t *consumed) {
    return (u32)scan_uint_any(s, n, consumed, UINT32_MAX);
}

u32
to_u32(const char *s) {
    if (unlikely(*s == '-')) {
        return 0;
    }
    return (u32)parse_int(s, strlen(s), 0, UINT32_MAX);
}

b32
from_i32(i32 v) {
    b32 r;
    fmt_i64(v, r.b);
    return r;
}

i32
scan_i32(const char *s, size_t n, size_t *consumed) {
    return (i32)scan_int_any(s, n, consumed, INT32_MAX);
}

i32
to_i32(const char *s) {
    return (i32)to_int(s, strlen(s), INT32_MAX);
}

b32
from_u64(u64 v) {
    b32 r;
    fmt_u64(v, r.b);
    return r;
}

u64
scan_u64(const char *s, size_t n, size_t *consumed) {
    return scan_uint_any(s, n, consumed, UINT64_MAX);
}

u64
to_u64(const char *s) {
    return scan_uint(s, strlen(s), NULL, 1, UINT64_MAX);
}

b32
from_i64(i64 v) {
    b32 r;
    fmt_i64(v, r.b);
    return r;
}

i64
scan_i64(const char *s, size_t n, size_t *consumed) {
    return scan_int_any(s, n, consumed, INT64_MAX);
}

i64
to_i64(const char *s) {
    return to_int(s, strlen(s), INT64_MAX);
}
