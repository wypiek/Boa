/* number.c - arithmetic. Boa has one number type: whole numbers grow without
 * limit, and a division that comes out whole stays whole. */
#include "boa.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define BASE 1000000000u
#define BASE_DIGITS 9
#define MAX_BIG 120000 /* about a million decimal digits */

/* ------------------------------------------------------------ big integers */

static Big *big_alloc(int count) {
    Big *b = (Big *)new_object(sizeof(Big) + sizeof(uint32_t) * (size_t)count, O_BIG);
    b->count = count;
    return b;
}

/* Views any whole number as digits without allocating for small ones. */
typedef struct {
    bool negative;
    int count;
    const uint32_t *digits;
    uint32_t small[3];
} Digits;

static void digits_of(Value v, Digits *d) {
    if (IS_BIG(v)) {
        d->negative = AS_BIG(v)->negative;
        d->count = AS_BIG(v)->count;
        d->digits = AS_BIG(v)->digits;
        return;
    }
    uint64_t m = v.as.i < 0 ? 0 - (uint64_t)v.as.i : (uint64_t)v.as.i;
    d->negative = v.as.i < 0;
    d->count = 0;
    while (m) {
        d->small[d->count++] = (uint32_t)(m % BASE);
        m /= BASE;
    }
    d->digits = d->small;
}

/* Turns raw digits into the smallest representation of the number. */
static Value make_whole(uint32_t *digits, int count, bool negative) {
    while (count && digits[count - 1] == 0) count--;
    if (count <= 3) {
        uint64_t m = 0;
        bool fits = true;
        for (int i = count - 1; i >= 0; i--) {
            if (m > (UINT64_MAX - digits[i]) / BASE) {
                fits = false;
                break;
            }
            m = m * BASE + digits[i];
        }
        if (fits && m <= (uint64_t)INT64_MAX) return INT(negative ? -(int64_t)m : (int64_t)m);
        if (fits && negative && m == (uint64_t)INT64_MAX + 1) return INT(INT64_MIN);
    }
    Big *b = big_alloc(count);
    b->negative = negative;
    memcpy(b->digits, digits, sizeof(uint32_t) * (size_t)count);
    return OBJ(b);
}

static int compare_digits(const uint32_t *a, int na, const uint32_t *b, int nb) {
    if (na != nb) return na < nb ? -1 : 1;
    for (int i = na - 1; i >= 0; i--)
        if (a[i] != b[i]) return a[i] < b[i] ? -1 : 1;
    return 0;
}

static uint32_t *scratch(int count) {
    uint32_t *p = calloc((size_t)count + 1, sizeof(uint32_t));
    if (!p) {
        fputs("Boa ran out of memory.\n", stderr);
        exit(70);
    }
    return p;
}

static Value whole_add(Value x, Value y, bool subtract) {
    Digits a, b;
    digits_of(x, &a);
    digits_of(y, &b);
    if (subtract) b.negative = !b.negative;
    int n = (a.count > b.count ? a.count : b.count) + 1;
    uint32_t *r = scratch(n);
    bool negative = a.negative;
    if (a.negative == b.negative) {
        uint32_t carry = 0;
        for (int i = 0; i < n; i++) {
            uint32_t s = carry + (i < a.count ? a.digits[i] : 0) + (i < b.count ? b.digits[i] : 0);
            r[i] = s % BASE;
            carry = s / BASE;
        }
    } else {
        Digits *big = &a, *small = &b;
        if (compare_digits(a.digits, a.count, b.digits, b.count) < 0) {
            big = &b;
            small = &a;
        }
        negative = big->negative;
        int64_t borrow = 0;
        for (int i = 0; i < big->count; i++) {
            int64_t s = (int64_t)big->digits[i] - borrow - (i < small->count ? small->digits[i] : 0);
            borrow = s < 0;
            r[i] = (uint32_t)(s < 0 ? s + BASE : s);
        }
    }
    Value v = make_whole(r, n, negative);
    free(r);
    return v;
}

static bool whole_mul(Value x, Value y, Value *out) {
    Digits a, b;
    digits_of(x, &a);
    digits_of(y, &b);
    if (a.count + b.count > MAX_BIG)
        return raise_error("MathError", "That number is too big: it would have over a million digits.");
    uint32_t *r = scratch(a.count + b.count);
    for (int i = 0; i < a.count; i++) {
        uint64_t carry = 0;
        for (int j = 0; j < b.count; j++) {
            uint64_t t = (uint64_t)a.digits[i] * b.digits[j] + r[i + j] + carry;
            r[i + j] = (uint32_t)(t % BASE);
            carry = t / BASE;
        }
        r[i + b.count] = (uint32_t)carry;
    }
    *out = make_whole(r, a.count + b.count, a.negative != b.negative);
    free(r);
    return true;
}

/* Floor division, like // and %: the remainder takes the divisor's sign. */
static void whole_divmod(Value x, Value y, Value *quotient, Value *remainder) {
    Digits a, b;
    digits_of(x, &a);
    digits_of(y, &b);
    uint32_t *q = scratch(a.count + 1);
    uint32_t *r = scratch(a.count + b.count + 2);
    int rn = b.count;

    if (b.count == 1) {
        uint64_t rest = 0;
        for (int i = a.count - 1; i >= 0; i--) {
            rest = rest * BASE + a.digits[i];
            q[i] = (uint32_t)(rest / b.digits[0]);
            rest %= b.digits[0];
        }
        r[0] = (uint32_t)rest;
    } else if (compare_digits(a.digits, a.count, b.digits, b.count) < 0) {
        memcpy(r, a.digits, sizeof(uint32_t) * (size_t)a.count);
    } else {
        /* Knuth's algorithm D: scale so the top digit is at least BASE/2,
         * then each guessed digit is at most two too large. */
        uint32_t scale = BASE / (b.digits[b.count - 1] + 1);
        uint32_t *d = scratch(b.count);
        uint64_t carry = 0;
        for (int i = 0; i < b.count; i++) {
            uint64_t t = (uint64_t)b.digits[i] * scale + carry;
            d[i] = (uint32_t)(t % BASE);
            carry = t / BASE;
        }
        carry = 0;
        for (int i = 0; i < a.count; i++) {
            uint64_t t = (uint64_t)a.digits[i] * scale + carry;
            r[i] = (uint32_t)(t % BASE);
            carry = t / BASE;
        }
        r[a.count] = (uint32_t)carry;
        int n = b.count;
        for (int k = a.count - n; k >= 0; k--) {
            uint64_t top = (uint64_t)r[k + n] * BASE + r[k + n - 1];
            uint64_t guess = top / d[n - 1], rest = top % d[n - 1];
            while (guess >= BASE || guess * d[n - 2] > rest * BASE + r[k + n - 2]) {
                guess--;
                rest += d[n - 1];
                if (rest >= BASE) break;
            }
            int64_t borrow = 0;
            uint64_t over = 0;
            for (int i = 0; i <= n; i++) {
                uint64_t t = (i < n ? guess * d[i] : 0) + over;
                over = t / BASE;
                int64_t s = (int64_t)r[k + i] - (int64_t)(t % BASE) - borrow;
                borrow = s < 0;
                r[k + i] = (uint32_t)(s < 0 ? s + BASE : s);
            }
            if (borrow) {
                guess--;
                uint32_t c = 0;
                for (int i = 0; i <= n; i++) {
                    uint32_t s = r[k + i] + (i < n ? d[i] : 0) + c;
                    r[k + i] = s % BASE;
                    c = s / BASE;
                }
            }
            q[k] = (uint32_t)guess;
        }
        uint64_t rest = 0;
        for (int i = n - 1; i >= 0; i--) {
            rest = rest * BASE + r[i];
            r[i] = (uint32_t)(rest / scale);
            rest %= scale;
        }
        free(d);
    }
    Value qv = make_whole(q, a.count, a.negative != b.negative);
    Value rv = make_whole(r, rn, a.negative);
    free(q);
    free(r);
    bool has_rest = !(IS_INT(rv) && rv.as.i == 0);
    if (has_rest && a.negative != b.negative) {
        qv = whole_add(qv, INT(1), true);
        rv = whole_add(rv, y, false);
    }
    *quotient = qv;
    *remainder = rv;
}

static double big_double(Big *b) {
    /* Going through text rounds correctly. */
    Buffer buf = {0};
    big_write(&buf, b);
    buf_char(&buf, 0);
    double d = strtod(buf.data, NULL);
    buf_free(&buf);
    return d;
}

uint32_t big_hash(Big *b) {
    return hash_bytes((const char *)b->digits, b->count * (int)sizeof(uint32_t)) ^ (b->negative ? 0x55555555u : 0);
}

void big_write(Buffer *out, Big *b) {
    if (b->negative) buf_char(out, '-');
    buf_printf(out, "%u", b->digits[b->count - 1]);
    for (int i = b->count - 2; i >= 0; i--) {
        char part[BASE_DIGITS + 1];
        uint32_t d = b->digits[i];
        for (int k = BASE_DIGITS - 1; k >= 0; k--) {
            part[k] = (char)('0' + d % 10);
            d /= 10;
        }
        buf_add(out, part, BASE_DIGITS);
    }
}

Value big_parse(const char *digits, int len, bool negative) {
    int count = (len + BASE_DIGITS - 1) / BASE_DIGITS;
    uint32_t *r = scratch(count);
    int end = len;
    for (int i = 0; i < count; i++) {
        int start = end - BASE_DIGITS < 0 ? 0 : end - BASE_DIGITS;
        for (int k = start; k < end; k++) r[i] = r[i] * 10 + (uint32_t)(digits[k] - '0');
        end = start;
    }
    Value v = make_whole(r, count, negative);
    free(r);
    return v;
}

Value num_from_double(double d) {
    if (d >= -9223372036854775808.0 && d < 9223372036854775808.0) return INT((int64_t)d);
    bool negative = d < 0;
    d = fabs(d);
    uint32_t r[40] = {0};
    int n = 0;
    /* fmod and this division are exact enough because d is integral: peel
     * digits off the top with printf, which is exact. */
    char text[400];
    int len = snprintf(text, sizeof text, "%.0f", d);
    int end = len;
    while (end > 0) {
        int start = end < BASE_DIGITS ? 0 : end - BASE_DIGITS;
        for (int k = start; k < end; k++) r[n] = r[n] * 10 + (uint32_t)(text[k] - '0');
        n++;
        end = start;
    }
    return make_whole(r, n, negative);
}

double num_double(Value v) {
    if (IS_INT(v)) return (double)v.as.i;
    if (IS_FLOAT(v)) return v.as.f;
    return big_double(AS_BIG(v));
}

/* --------------------------------------------------------------- operators */

/* Whole results of fractional sums stay floats inside, but print the same. */
#define EITHER_FLOAT(a, b) (IS_FLOAT(a) || IS_FLOAT(b))

bool num_add(Value a, Value b, Value *out) {
    if (EITHER_FLOAT(a, b)) {
        *out = FLOAT(num_double(a) + num_double(b));
        return true;
    }
    if (IS_INT(a) && IS_INT(b)) {
        uint64_t s = (uint64_t)a.as.i + (uint64_t)b.as.i;
        int64_t r = (int64_t)s;
        if (((a.as.i ^ r) & (b.as.i ^ r)) >= 0) {
            *out = INT(r);
            return true;
        }
    }
    *out = whole_add(a, b, false);
    return true;
}

bool num_sub(Value a, Value b, Value *out) {
    if (EITHER_FLOAT(a, b)) {
        *out = FLOAT(num_double(a) - num_double(b));
        return true;
    }
    if (IS_INT(a) && IS_INT(b)) {
        int64_t r = (int64_t)((uint64_t)a.as.i - (uint64_t)b.as.i);
        if (((a.as.i ^ b.as.i) & (a.as.i ^ r)) >= 0) {
            *out = INT(r);
            return true;
        }
    }
    *out = whole_add(a, b, true);
    return true;
}

bool num_mul(Value a, Value b, Value *out) {
    if (EITHER_FLOAT(a, b)) {
        *out = FLOAT(num_double(a) * num_double(b));
        return true;
    }
    if (IS_INT(a) && IS_INT(b)) {
        int64_t x = a.as.i, y = b.as.i;
        const int64_t half = 3037000499; /* square root of INT64_MAX */
        if (x >= -half && x <= half && y >= -half && y <= half) {
            *out = INT(x * y);
            return true;
        }
    }
    return whole_mul(a, b, out);
}

static bool is_zero(Value v) { return (IS_INT(v) && v.as.i == 0) || (IS_FLOAT(v) && v.as.f == 0); }

static bool divided_by_zero(void) { return raise_error("MathError", "You can't divide by zero."); }

bool num_div(Value a, Value b, Value *out) {
    if (is_zero(b)) return divided_by_zero();
    if (!EITHER_FLOAT(a, b)) {
        if (IS_INT(a) && IS_INT(b)) {
            if (b.as.i == -1) return num_neg(a, out);
            if (a.as.i % b.as.i == 0) {
                *out = INT(a.as.i / b.as.i);
                return true;
            }
        } else {
            Value q, r;
            whole_divmod(a, b, &q, &r);
            if (is_zero(r)) {
                *out = q;
                return true;
            }
        }
    }
    double x = num_double(a), y = num_double(b);
    if (isinf(x) && isinf(y) && !EITHER_FLOAT(a, b)) {
        /* Both too large for a float: the whole part is still exact. */
        Value r;
        whole_divmod(a, b, out, &r);
        return true;
    }
    *out = FLOAT(x / y);
    return true;
}

static bool divmod(Value a, Value b, Value *q, Value *r) {
    if (is_zero(b)) return divided_by_zero();
    if (EITHER_FLOAT(a, b)) {
        double x = num_double(a), y = num_double(b);
        double rest = fmod(x, y);
        if (rest != 0 && (rest < 0) != (y < 0)) rest += y;
        *r = FLOAT(rest);
        double whole = floor(x / y);
        *q = isfinite(whole) ? num_from_double(whole) : FLOAT(whole);
        return true;
    }
    if (IS_INT(a) && IS_INT(b)) {
        if (b.as.i == -1) {
            *r = INT(0);
            return num_neg(a, q);
        }
        int64_t whole = a.as.i / b.as.i, rest = a.as.i % b.as.i;
        if (rest != 0 && (rest < 0) != (b.as.i < 0)) {
            rest += b.as.i;
            whole--;
        }
        *q = INT(whole);
        *r = INT(rest);
        return true;
    }
    whole_divmod(a, b, q, r);
    return true;
}

bool num_floordiv(Value a, Value b, Value *out) {
    Value r;
    return divmod(a, b, out, &r);
}

bool num_mod(Value a, Value b, Value *out) {
    Value q;
    return divmod(a, b, &q, out);
}

bool num_neg(Value a, Value *out) {
    if (IS_FLOAT(a)) {
        *out = FLOAT(-a.as.f);
        return true;
    }
    return num_sub(INT(0), a, out);
}

bool num_pow(Value a, Value b, Value *out) {
    if (IS_INT(b) && !IS_FLOAT(a) && b.as.i >= 0) {
        int64_t n = b.as.i;
        if (IS_INT(a) && (a.as.i == 0 || a.as.i == 1 || a.as.i == -1)) {
            *out = INT(n == 0 ? 1 : a.as.i == -1 && n % 2 == 0 ? 1 : a.as.i);
            return true;
        }
        /* Refuse hopeless sizes before spending minutes on them. */
        if ((double)n * log10(fabs(num_double(a))) > MAX_BIG * 9.0 || n > 10000000)
            return raise_error("MathError", "That number is too big: it would have over a million digits.");
        Value result = INT(1), square = a;
        while (n) {
            if ((n & 1) && !num_mul(result, square, &result)) return false;
            n >>= 1;
            if (n && !num_mul(square, square, &square)) return false;
        }
        *out = result;
        return true;
    }
    double x = num_double(a), y = num_double(b);
    if (x == 0 && y < 0) return divided_by_zero();
    double r = pow(x, y);
    if (isnan(r) && !isnan(x) && !isnan(y))
        return raise_error("MathError", "A negative number can't be raised to a power that isn't whole.");
    *out = FLOAT(r);
    return true;
}

int num_compare(Value a, Value b) {
    if (IS_INT(a) && IS_INT(b)) return a.as.i < b.as.i ? -1 : a.as.i > b.as.i;
    if (IS_FLOAT(a) && IS_FLOAT(b)) {
        if (isnan(a.as.f) || isnan(b.as.f)) return 2;
        return a.as.f < b.as.f ? -1 : a.as.f > b.as.f;
    }
    if (EITHER_FLOAT(a, b)) {
        /* Compare exactly: a float's whole part against the whole number. */
        bool flip = IS_FLOAT(a);
        double f = flip ? a.as.f : b.as.f;
        Value whole = flip ? b : a;
        int c;
        if (isnan(f)) return 2;
        if (isinf(f)) {
            c = f > 0 ? -1 : 1;
        } else {
            double base = floor(f);
            c = num_compare(whole, num_from_double(base));
            if (c == 0 && f > base) c = -1;
        }
        return flip ? -c : c;
    }
    Digits x, y;
    digits_of(a, &x);
    digits_of(b, &y);
    if (x.negative != y.negative) return x.negative ? -1 : 1;
    int c = compare_digits(x.digits, x.count, y.digits, y.count);
    return x.negative ? -c : c;
}
