/* builtins.c - the built-in types, and the few functions on them that have
 * to be in C for speed. lib/prelude.boa adds all the others. */
#include "boa.h"

#include <ctype.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define NATIVE(name) static bool name(int argc, Value *args, Value *out)
#define SELF args[-1]
#define GIVEN(i) (!IS_UNSET(args[i]))
#define UNUSED (void)argc, (void)args, (void)out

static bool want_text(Value v, const char *who) {
    return IS_TEXT(v) || raise_error("TypeError", "%s needs text, not a value of type %s.", who, type_name(v));
}

static bool want_whole(Value v, const char *who, int64_t *out) {
    return whole_number(v, out) || raise_error("TypeError", "%s needs a whole number, not %s.", who,
                                               IS_NUMBER(v) ? "a fraction" : type_name(v));
}

static bool want_number(Value v, const char *who) {
    return IS_NUMBER(v) || raise_error("TypeError", "%s needs a number, not a value of type %s.", who, type_name(v));
}

/* --------------------------------------------------------------- functions */

NATIVE(fn_len) {
    (void)argc;
    Value v = args[0];
    if (IS_TEXT(v)) *out = INT(AS_TEXT(v)->chars);
    else if (IS_LIST(v)) *out = INT(AS_LIST(v)->count);
    else if (IS_MAP(v)) *out = INT(AS_MAP(v)->table.count);
    else if (IS_RANGE(v)) *out = INT(range_count(AS_RANGE(v)));
    else if (IS_INSTANCE(v) && !IS_UNSET(class_method(AS_INSTANCE(v)->cls, vm.s_length))) return vm_invoke(v, vm.s_length, 0, NULL, out);
    else return raise_error("TypeError", "A value of type %s has no length.", type_name(v));
    return true;
}

NATIVE(fn_type) {
    (void)argc;
    *out = OBJ(class_of(args[0]));
    return true;
}

NATIVE(fn_abs) {
    (void)argc;
    if (!want_number(args[0], "abs()")) return false;
    if (num_compare(args[0], INT(0)) == -1) return num_neg(args[0], out);
    *out = args[0];
    return true;
}

/* Rounds halves away from zero, the way it is taught in school, looking at
 * the number as it is written: 2.675 to 2 places is 2.68. */
NATIVE(fn_round) {
    (void)argc;
    int64_t places = 0;
    if (!want_number(args[0], "round()")) return false;
    if (GIVEN(1) && !want_whole(args[1], "round()", &places)) return false;
    if (!IS_FLOAT(args[0]) && places >= 0) {
        *out = args[0];
        return true;
    }
    double x = num_double(args[0]);
    if (!isfinite(x)) {
        if (places == 0) return raise_error("MathError", "I can't round infinity to a whole number.");
        *out = args[0];
        return true;
    }
    if (places > 15) {
        *out = args[0];
        return true;
    }
    if (places < -300) {
        *out = INT(0);
        return true;
    }
    double scale = pow(10, (double)llabs(places));
    double scaled = places >= 0 ? x * scale : x / scale;
    if (fabs(scaled) < 1e15) {
        char text[40];
        snprintf(text, sizeof text, "%.15g", scaled);
        scaled = round(strtod(text, NULL));
    }
    if (places <= 0) {
        if (!num_mul(num_from_double(scaled), num_from_double(scale), out)) return false;
        return true;
    }
    *out = isfinite(scaled) ? FLOAT(scaled / scale) : args[0];
    return true;
}

NATIVE(fn_fixed) {
    (void)argc;
    int64_t places;
    if (!want_number(args[0], "fixed()") || !want_whole(args[1], "fixed()", &places)) return false;
    if (places < 0 || places > 100) return raise_error("ValueError", "fixed() can show 0 to 100 decimal places.");
    Value rounded[3] = {NONE, args[0], args[1]};
    if (places <= 15 && !fn_round(2, rounded + 1, &rounded[1])) return false;
    Buffer b = {0};
    if (IS_FLOAT(rounded[1])) {
        buf_printf(&b, "%.*f", (int)places, rounded[1].as.f);
    } else {
        number_write(&b, rounded[1]);
        if (places) buf_char(&b, '.');
        for (int64_t i = 0; i < places; i++) buf_char(&b, '0');
    }
    *out = OBJ(buf_text(&b));
    return true;
}

NATIVE(fn_code) {
    (void)argc;
    uint32_t c;
    if (!want_text(args[0], "code()")) return false;
    Text *t = AS_TEXT(args[0]);
    if (t->chars != 1) return raise_error("ValueError", "code() needs exactly one character.");
    utf8_decode(t->data, t->len, &c);
    *out = INT(c);
    return true;
}

NATIVE(fn_char) {
    (void)argc;
    int64_t c;
    char data[4];
    if (!want_whole(args[0], "char()", &c)) return false;
    if (c < 0 || c > 0x10FFFF || (c >= 0xD800 && c < 0xE000)) return raise_error("ValueError", "There is no character with the number %lld.", (long long)c);
    *out = OBJ(text_new(data, utf8_encode((uint32_t)c, data)));
    return true;
}

NATIVE(fn_write) {
    (void)argc;
    Text *t = value_text(args[0]);
    if (!t) return false;
    fwrite(t->data, 1, (size_t)t->len, stdout);
    fflush(stdout);
    *out = NONE;
    return true;
}

NATIVE(fn_ask) {
    (void)argc;
    if (GIVEN(0)) {
        Value ignored;
        if (!fn_write(1, args, &ignored)) return false;
    }
    fflush(stdout);
    Buffer b = {0};
    int c;
    while ((c = getchar()) != EOF && c != '\n') buf_char(&b, (char)c);
    if (c == EOF && b.len == 0) return raise_error("InputError", "I asked a question, but there was nobody there to answer.");
    if (b.len && b.data[b.len - 1] == '\r') b.len--;
    if (!utf8_valid(b.data, b.len)) {
        buf_free(&b);
        return raise_error("InputError", "That answer isn't text I can read.");
    }
    *out = OBJ(buf_text(&b));
    return true;
}

/* Sorts items by keys that are all numbers or all text. Gives back none for
 * anything else, which the prelude then sorts in Boa. */
typedef struct {
    Value key, item;
} Pair;

static bool pair_after(Pair *a, Pair *b) {
    bool less = false;
    value_less(b->key, a->key, &less);
    return less;
}

static void merge_sort(Pair *p, Pair *spare, int n) {
    if (n <= 8) {
        for (int i = 1; i < n; i++) {
            Pair x = p[i];
            int k = i;
            for (; k > 0 && pair_after(&p[k - 1], &x); k--) p[k] = p[k - 1];
            p[k] = x;
        }
        return;
    }
    int half = n / 2;
    merge_sort(p, spare, half);
    merge_sort(p + half, spare, n - half);
    if (!pair_after(&p[half - 1], &p[half])) return;
    memcpy(spare, p, sizeof(Pair) * (size_t)half);
    int a = 0, b = half, to = 0;
    while (a < half && b < n) p[to++] = pair_after(&spare[a], &p[b]) ? p[b++] : spare[a++];
    while (a < half) p[to++] = spare[a++];
}

NATIVE(fn_sort) {
    (void)argc;
    if (!IS_LIST(args[0]) || !IS_LIST(args[1])) return raise_error("TypeError", "_sort() needs two lists.");
    List *items = AS_LIST(args[0]), *keys = AS_LIST(args[1]);
    int n = items->count;
    bool numbers = true, texts = true;
    *out = NONE;
    if (keys->count != n) return true;
    for (int i = 0; i < n; i++) {
        if (!IS_NUMBER(keys->items[i]) || (IS_FLOAT(keys->items[i]) && isnan(keys->items[i].as.f))) numbers = false;
        if (!IS_TEXT(keys->items[i])) texts = false;
    }
    if (!numbers && !texts) return true;
    Pair *pairs = malloc(sizeof(Pair) * (size_t)(n * 2 + 1));
    if (!pairs) return raise_error("Error", "There isn't enough memory to sort this list.");
    for (int i = 0; i < n; i++) pairs[i] = (Pair){keys->items[i], items->items[i]};
    merge_sort(pairs, pairs + n, n);
    List *sorted = list_new(n);
    for (int i = 0; i < n; i++) list_add(sorted, pairs[i].item);
    free(pairs);
    *out = OBJ(sorted);
    return true;
}

/* -------------------------------------------------------------- conversions */

NATIVE(make_number) {
    (void)argc;
    if (!GIVEN(0)) {
        *out = INT(0);
        return true;
    }
    Value v = args[0];
    if (IS_NUMBER(v)) {
        *out = v;
        return true;
    }
    if (IS_BOOL(v)) {
        *out = INT(v.as.b ? 1 : 0);
        return true;
    }
    if (IS_TEXT(v)) {
        if (parse_number(AS_TEXT(v)->data, AS_TEXT(v)->len, out)) return true;
        Buffer b = {0};
        value_write(&b, v, true);
        buf_char(&b, 0);
        raise_error("ValueError", "I can't turn %s into a number.", b.data);
        buf_free(&b);
        return false;
    }
    return raise_error("TypeError", "I can't turn a value of type %s into a number.", type_name(v));
}

NATIVE(make_text) {
    (void)argc;
    if (!GIVEN(0)) {
        *out = OBJ(text_from(""));
        return true;
    }
    Text *t = value_text(args[0]);
    if (t) *out = OBJ(t);
    return t != NULL;
}

NATIVE(make_bool) {
    (void)argc;
    *out = BOOL(GIVEN(0) && is_truthy(args[0]));
    return true;
}

NATIVE(make_list) {
    (void)argc;
    List *l = list_new(0);
    if (GIVEN(0)) {
        if (!to_list(args[0], &l)) return false;
        List *copy = list_new(l->count);
        for (int i = 0; i < l->count; i++) list_add(copy, l->items[i]);
        l = copy;
    }
    *out = OBJ(l);
    return true;
}

NATIVE(make_map) {
    (void)argc;
    Map *m = map_new();
    *out = OBJ(m);
    if (!GIVEN(0)) return true;
    if (IS_MAP(args[0])) {
        table_copy(&AS_MAP(args[0])->table, &m->table);
        return true;
    }
    List *l;
    if (!to_list(args[0], &l)) return false;
    for (int i = 0; i < l->count; i++) {
        Value v = l->items[i];
        if (!IS_LIST(v) || AS_LIST(v)->count != 2) return raise_error("TypeError", "map() needs a list of pairs, like: map([[\"a\", 1], [\"b\", 2]])");
        if (!can_be_key(AS_LIST(v)->items[0])) return raise_error("TypeError", "A %s can't be a key in a map.", type_name(AS_LIST(v)->items[0]));
        table_set(&m->table, AS_LIST(v)->items[0], AS_LIST(v)->items[1]);
    }
    return true;
}

/* -------------------------------------------------------------------- text */

/* Letter case for the alphabets that pair up neatly: Latin (including the
 * accented letters of European languages), Greek and Cyrillic. */
static uint32_t swap_case(uint32_t c, bool upper) {
    if (c < 0x80) return upper ? (uint32_t)toupper((int)c) : (uint32_t)tolower((int)c);
    if (upper) {
        if (c >= 0xE0 && c <= 0xFE && c != 0xF7) return c - 32;
        if (c == 0xFF) return 0x178;
        if (c == 0x131) return 'I';
        if (c == 0x3C2) return 0x3A3;
        if ((c >= 0x3B1 && c <= 0x3C9) || (c >= 0x430 && c <= 0x44F)) return c - 32;
        if (c >= 0x450 && c <= 0x45F) return c - 80;
    } else {
        if (c >= 0xC0 && c <= 0xDE && c != 0xD7) return c + 32;
        if (c == 0x178) return 0xFF;
        if (c == 0x130) return 'i';
        if ((c >= 0x391 && c <= 0x3A9 && c != 0x3A2) || (c >= 0x410 && c <= 0x42F)) return c + 32;
        if (c >= 0x400 && c <= 0x40F) return c + 80;
    }
    bool even_first = (c >= 0x100 && c <= 0x137) || (c >= 0x14A && c <= 0x177) || (c >= 0x460 && c <= 0x481) || (c >= 0x48A && c <= 0x4BF) || (c >= 0x1E00 && c <= 0x1EFF);
    bool odd_first = (c >= 0x139 && c <= 0x148) || (c >= 0x179 && c <= 0x17E);
    if (c == 0x131 || c == 0x130 || c == 0x138 || (c >= 0x1E96 && c <= 0x1E9F)) return c;
    if (even_first) return upper ? c & ~1u : c | 1u;
    if (odd_first) return upper ? (c % 2 == 0 ? c - 1 : c) : (c % 2 == 1 ? c + 1 : c);
    return c;
}

static Value change_case(Text *t, bool upper) {
    Buffer b = {0};
    for (int i = 0; i < t->len;) {
        uint32_t c;
        int n = utf8_decode(t->data + i, t->len - i, &c);
        if (n == 0) n = 1, c = (unsigned char)t->data[i];
        char data[4];
        buf_add(&b, data, utf8_encode(swap_case(c, upper), data));
        i += n;
    }
    return OBJ(buf_text(&b));
}

NATIVE(text_upper) {
    (void)argc;
    *out = change_case(AS_TEXT(SELF), true);
    return true;
}

NATIVE(text_lower) {
    (void)argc;
    *out = change_case(AS_TEXT(SELF), false);
    return true;
}

static int find_bytes(Text *t, Text *part, int from) {
    for (int i = from; i + part->len <= t->len; i++)
        if (memcmp(t->data + i, part->data, (size_t)part->len) == 0) return i;
    return -1;
}

NATIVE(text_trim) {
    (void)argc, (void)args;
    Text *t = AS_TEXT(SELF);
    int from = 0, to = t->len;
    while (from < to && isspace((unsigned char)t->data[from])) from++;
    while (to > from && isspace((unsigned char)t->data[to - 1])) to--;
    *out = OBJ(text_new(t->data + from, to - from));
    return true;
}

NATIVE(text_split) {
    (void)argc;
    Text *t = AS_TEXT(SELF);
    List *l = list_new(0);
    *out = OBJ(l);
    if (!GIVEN(0)) {
        /* With nothing to split at: the words. */
        for (int i = 0; i < t->len;) {
            while (i < t->len && isspace((unsigned char)t->data[i])) i++;
            int start = i;
            while (i < t->len && !isspace((unsigned char)t->data[i])) i++;
            if (i > start) list_add(l, OBJ(text_new(t->data + start, i - start)));
        }
        return true;
    }
    if (!want_text(args[0], "split()")) return false;
    Text *at = AS_TEXT(args[0]);
    if (at->len == 0) {
        for (int i = 0; i < t->len;) {
            int n = utf8_length((unsigned char)t->data[i]);
            list_add(l, OBJ(text_intern(t->data + i, n)));
            i += n;
        }
        return true;
    }
    int start = 0;
    for (;;) {
        int i = find_bytes(t, at, start);
        if (i < 0) break;
        list_add(l, OBJ(text_new(t->data + start, i - start)));
        start = i + at->len;
    }
    list_add(l, OBJ(text_new(t->data + start, t->len - start)));
    return true;
}

NATIVE(text_replace) {
    (void)argc;
    if (!want_text(args[0], "replace()") || !want_text(args[1], "replace()")) return false;
    Text *t = AS_TEXT(SELF), *old = AS_TEXT(args[0]), *new = AS_TEXT(args[1]);
    if (old->len == 0) return raise_error("ValueError", "replace() needs some text to look for.");
    Buffer b = {0};
    int start = 0;
    for (;;) {
        int i = find_bytes(t, old, start);
        if (i < 0) break;
        buf_add(&b, t->data + start, i - start);
        buf_add(&b, new->data, new->len);
        start = i + old->len;
    }
    buf_add(&b, t->data + start, t->len - start);
    *out = OBJ(buf_text(&b));
    return true;
}

NATIVE(text_find) {
    (void)argc;
    int64_t from = 0;
    Text *t = AS_TEXT(SELF);
    if (!want_text(args[0], "find()")) return false;
    if (GIVEN(1) && !want_whole(args[1], "find()", &from)) return false;
    if (from < 0) from += t->chars;
    if (from < 0) from = 0;
    *out = NONE;
    if (from > t->chars) return true;
    int i = find_bytes(t, AS_TEXT(args[0]), text_offset(t, (int)from));
    if (i < 0) return true;
    int chars = i;
    if (t->len != t->chars) {
        chars = 0;
        for (int k = 0; k < i; k++)
            if (((unsigned char)t->data[k] & 0xC0) != 0x80) chars++;
    }
    *out = INT(chars);
    return true;
}

NATIVE(text_starts_with) {
    (void)argc;
    if (!want_text(args[0], "starts_with()")) return false;
    Text *t = AS_TEXT(SELF), *s = AS_TEXT(args[0]);
    *out = BOOL(s->len <= t->len && memcmp(t->data, s->data, (size_t)s->len) == 0);
    return true;
}

NATIVE(text_ends_with) {
    (void)argc;
    if (!want_text(args[0], "ends_with()")) return false;
    Text *t = AS_TEXT(SELF), *s = AS_TEXT(args[0]);
    *out = BOOL(s->len <= t->len && memcmp(t->data + t->len - s->len, s->data, (size_t)s->len) == 0);
    return true;
}

NATIVE(text_bytes) {
    (void)argc, (void)args;
    Text *t = AS_TEXT(SELF);
    List *l = list_new(t->len);
    for (int i = 0; i < t->len; i++) list_add(l, INT((unsigned char)t->data[i]));
    *out = OBJ(l);
    return true;
}

/* slice(from, to) leaves `to` out, so library code never has to worry about
 * `items[0 to n - 1]` meaning something else when n is 0. */
static bool slice_ends(Value *args, int count, int64_t *from, int64_t *to) {
    *to = count;
    if (!want_whole(args[0], "slice()", from)) return false;
    if (GIVEN(1) && !IS_NONE(args[1]) && !want_whole(args[1], "slice()", to)) return false;
    if (*from < 0) *from = 0;
    if (*to > count) *to = count;
    if (*from > *to) *from = *to = 0;
    return true;
}

NATIVE(text_slice) {
    (void)argc;
    Text *t = AS_TEXT(SELF);
    int64_t from, to;
    if (!slice_ends(args, t->chars, &from, &to)) return false;
    int start = text_offset(t, (int)from);
    int end = start;
    if (t->len == t->chars) end = (int)to;
    else for (int64_t i = from; i < to; i++) end += utf8_length((unsigned char)t->data[end]);
    *out = OBJ(text_new(t->data + start, end - start));
    return true;
}

/* -------------------------------------------------------------------- list */

NATIVE(list_add_method) {
    (void)argc;
    list_add(AS_LIST(SELF), args[0]);
    *out = NONE;
    return true;
}

NATIVE(list_insert) {
    (void)argc;
    List *l = AS_LIST(SELF);
    int64_t at;
    if (!want_whole(args[0], "insert()", &at)) return false;
    if (at < 0) at += l->count;
    if (at < 0 || at > l->count) return raise_error("IndexError", "There's no position %lld to insert at. This list has %d items.", (long long)at, l->count);
    list_add(l, NONE);
    memmove(l->items + at + 1, l->items + at, sizeof(Value) * (size_t)(l->count - 1 - at));
    l->items[at] = args[1];
    *out = NONE;
    return true;
}

NATIVE(list_pop) {
    (void)argc;
    List *l = AS_LIST(SELF);
    int64_t at = -1;
    if (GIVEN(0) && !want_whole(args[0], "pop()", &at)) return false;
    if (l->count == 0) return raise_error("IndexError", "I can't take an item out of an empty list.");
    if (at < 0) at += l->count;
    if (at < 0 || at >= l->count) return raise_error("IndexError", "There's no item at that position. This list has %d items.", l->count);
    *out = l->items[at];
    memmove(l->items + at, l->items + at + 1, sizeof(Value) * (size_t)(l->count - 1 - at));
    l->count--;
    return true;
}

static bool find_item(List *l, Value item, int *at) {
    *at = -1;
    for (int i = 0; i < l->count; i++) {
        bool same;
        if (!value_equal(l->items[i], item, &same)) return false;
        if (same) {
            *at = i;
            break;
        }
    }
    return true;
}

NATIVE(list_find) {
    (void)argc;
    int at;
    if (!find_item(AS_LIST(SELF), args[0], &at)) return false;
    *out = at < 0 ? NONE : INT(at);
    return true;
}

NATIVE(list_remove) {
    (void)argc;
    List *l = AS_LIST(SELF);
    int at;
    if (!find_item(l, args[0], &at)) return false;
    *out = BOOL(at >= 0 && at < l->count);
    if (!out->as.b) return true;
    memmove(l->items + at, l->items + at + 1, sizeof(Value) * (size_t)(l->count - 1 - at));
    l->count--;
    return true;
}

NATIVE(list_clear) {
    (void)argc, (void)args;
    AS_LIST(SELF)->count = 0;
    *out = NONE;
    return true;
}

NATIVE(list_slice) {
    (void)argc;
    List *l = AS_LIST(SELF);
    int64_t from, to;
    if (!slice_ends(args, l->count, &from, &to)) return false;
    List *part = list_new((int)(to - from));
    for (int64_t i = from; i < to; i++) list_add(part, l->items[i]);
    *out = OBJ(part);
    return true;
}

NATIVE(list_add_all) {
    (void)argc;
    List *l = AS_LIST(SELF), *more;
    if (!to_list(args[0], &more)) return false;
    int n = more->count; /* fixed first: a list may add all of itself */
    for (int i = 0; i < n; i++) list_add(l, more->items[i]);
    *out = NONE;
    return true;
}

NATIVE(list_reverse) {
    (void)argc, (void)args;
    List *l = AS_LIST(SELF);
    for (int i = 0, k = l->count - 1; i < k; i++, k--) {
        Value v = l->items[i];
        l->items[i] = l->items[k];
        l->items[k] = v;
    }
    *out = SELF;
    return true;
}

NATIVE(list_join) {
    (void)argc;
    List *l = AS_LIST(SELF);
    Buffer b = {0};
    if (GIVEN(0) && !want_text(args[0], "join()")) return false;
    for (int i = 0; i < l->count; i++) {
        if (i && GIVEN(0)) buf_add(&b, AS_TEXT(args[0])->data, AS_TEXT(args[0])->len);
        if (!value_write(&b, l->items[i], false)) {
            buf_free(&b);
            return false;
        }
    }
    *out = OBJ(buf_text(&b));
    return true;
}

/* --------------------------------------------------------------------- map */

NATIVE(map_get) {
    (void)argc;
    if (!table_get(&AS_MAP(SELF)->table, args[0], out)) *out = GIVEN(1) ? args[1] : NONE;
    return true;
}

NATIVE(map_keys_method) {
    (void)argc, (void)args;
    *out = OBJ(map_keys(AS_MAP(SELF)));
    return true;
}

NATIVE(map_values) {
    (void)argc, (void)args;
    Table *t = &AS_MAP(SELF)->table;
    List *l = list_new(t->count);
    for (int i = 0; i < t->used; i++)
        if (!IS_UNSET(t->entries[i].key)) list_add(l, t->entries[i].value);
    *out = OBJ(l);
    return true;
}

NATIVE(map_remove) {
    (void)argc;
    *out = BOOL(can_be_key(args[0]) && table_remove(&AS_MAP(SELF)->table, args[0]));
    return true;
}

NATIVE(map_clear) {
    (void)argc, (void)args;
    table_free(&AS_MAP(SELF)->table);
    *out = NONE;
    return true;
}

/* ------------------------------------------------------------- installation */

void define_native(Module *m, const char *name, NativeFn fn, int min, int max) {
    module_set(m, name, OBJ(native_new(name, fn, min, max)));
}

static Class *type(const char *name, NativeFn make) {
    Class *c = class_new(text_intern_c(name), NULL);
    if (make) c->make = OBJ(native_new(name, make, 0, 1));
    return c;
}

static void method(Class *c, const char *name, NativeFn fn, int min, int max) {
    table_set(&c->methods, OBJ(text_intern_c(name)), OBJ(native_new(name, fn, min, max)));
}

void install_types(void) {
    vm.t_class = type("class", NULL);
    vm.t_none = type("none", NULL);
    vm.t_function = type("function", NULL);
    vm.t_module = type("module", NULL);
    vm.t_range = type("range", NULL);
    vm.t_bool = type("bool", make_bool);
    vm.t_number = type("number", make_number);
    vm.t_text = type("text", make_text);
    vm.t_list = type("list", make_list);
    vm.t_map = type("map", make_map);

    Class *t = vm.t_text;
    method(t, "upper", text_upper, 0, 0);
    method(t, "lower", text_lower, 0, 0);
    method(t, "trim", text_trim, 0, 0);
    method(t, "split", text_split, 0, 1);
    method(t, "replace", text_replace, 2, 2);
    method(t, "find", text_find, 1, 2);
    method(t, "starts_with", text_starts_with, 1, 1);
    method(t, "ends_with", text_ends_with, 1, 1);
    method(t, "slice", text_slice, 1, 2);
    method(t, "bytes", text_bytes, 0, 0);

    Class *l = vm.t_list;
    method(l, "add", list_add_method, 1, 1);
    method(l, "add_all", list_add_all, 1, 1);
    method(l, "insert", list_insert, 2, 2);
    method(l, "pop", list_pop, 0, 1);
    method(l, "remove", list_remove, 1, 1);
    method(l, "find", list_find, 1, 1);
    method(l, "clear", list_clear, 0, 0);
    method(l, "slice", list_slice, 1, 2);
    method(l, "reverse", list_reverse, 0, 0);
    method(l, "join", list_join, 0, 1);

    Class *m = vm.t_map;
    method(m, "get", map_get, 1, 2);
    method(m, "keys", map_keys_method, 0, 0);
    method(m, "values", map_values, 0, 0);
    method(m, "remove", map_remove, 1, 1);
    method(m, "clear", map_clear, 0, 0);

    Module *b = module_new(text_intern_c("prelude"), NULL);
    b->is_lib = true;
    vm.builtins = b;
    Class *visible[] = {vm.t_bool, vm.t_number, vm.t_text, vm.t_list, vm.t_map, vm.t_function};
    for (size_t i = 0; i < sizeof visible / sizeof *visible; i++) module_set(b, visible[i]->name->data, OBJ(visible[i]));
    module_set(b, "_range", OBJ(vm.t_range));
    define_native(b, "len", fn_len, 1, 1);
    define_native(b, "type", fn_type, 1, 1);
    define_native(b, "abs", fn_abs, 1, 1);
    define_native(b, "round", fn_round, 1, 2);
    define_native(b, "fixed", fn_fixed, 2, 2);
    define_native(b, "code", fn_code, 1, 1);
    define_native(b, "char", fn_char, 1, 1);
    define_native(b, "write", fn_write, 1, 1);
    define_native(b, "ask", fn_ask, 0, 1);
    define_native(b, "_sort", fn_sort, 2, 2);
}
