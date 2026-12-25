/* value.c - truth, equality, ordering and turning values into text. */
#include "boa.h"

#include <ctype.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define MAX_DEPTH 100 /* how far into nested lists and maps we look */

static int depth;

bool is_truthy(Value v) {
    switch (v.type) {
    case V_UNSET:
    case V_NONE: return false;
    case V_BOOL: return v.as.b;
    case V_INT: return v.as.i != 0;
    case V_FLOAT: return v.as.f != 0;
    case V_OBJ: break;
    }
    if (IS_TEXT(v)) return AS_TEXT(v)->len > 0;
    if (IS_LIST(v)) return AS_LIST(v)->count > 0;
    if (IS_MAP(v)) return AS_MAP(v)->table.count > 0;
    if (IS_RANGE(v)) return range_count(AS_RANGE(v)) > 0;
    return true;
}

const char *type_name(Value v) { return class_of(v)->name->data; }

bool value_same(Value a, Value b) {
    if (IS_NUMBER(a) && IS_NUMBER(b)) return num_compare(a, b) == 0;
    if (a.type != b.type) return false;
    switch (a.type) {
    case V_BOOL: return a.as.b == b.as.b;
    case V_OBJ:
        if (a.as.o == b.as.o) return true;
        if (IS_TEXT(a) && IS_TEXT(b)) {
            Text *x = AS_TEXT(a), *y = AS_TEXT(b);
            return x->hash == y->hash && x->len == y->len && memcmp(x->data, y->data, (size_t)x->len) == 0;
        }
        return false;
    default: return true;
    }
}

static bool too_deep(void) {
    return raise_error("ValueError", "These values are nested too deeply to compare (do they contain themselves?).");
}

static bool equal_lists(List *x, List *y, bool *out) {
    *out = x->count == y->count;
    for (int i = 0; *out && i < x->count && i < y->count; i++)
        if (!value_equal(x->items[i], y->items[i], out)) return false;
    return true;
}

static bool equal_maps(Table *x, Table *y, bool *out) {
    *out = x->count == y->count;
    for (int i = 0; *out && i < x->used; i++) {
        Entry e = x->entries[i];
        Value other;
        if (IS_UNSET(e.key)) continue;
        if (!table_get(y, e.key, &other)) {
            *out = false;
            return true;
        }
        if (!value_equal(e.value, other, out)) return false;
    }
    return true;
}

static bool equal_records(Instance *x, Instance *y, bool *out) {
    *out = false;
    int most = x->count > y->count ? x->count : y->count;
    for (int i = 0; i < most; i++) {
        Value a = i < x->count ? x->fields[i] : UNSET;
        Value b = i < y->count ? y->fields[i] : UNSET;
        if (IS_UNSET(a) != IS_UNSET(b)) return true;
        bool same;
        if (!value_equal(a, b, &same)) return false;
        if (!same) return true;
    }
    *out = true;
    return true;
}

bool value_equal(Value a, Value b, bool *out) {
    *out = value_same(a, b);
    if (*out) return true;
    if (IS_INSTANCE(a) || IS_INSTANCE(b)) {
        Value self = IS_INSTANCE(a) ? a : b, other = IS_INSTANCE(a) ? b : a;
        Text *op = text_intern_c("==");
        if (!IS_UNSET(class_method(AS_INSTANCE(self)->cls, op))) {
            Value r;
            if (!vm_invoke(self, op, 1, &other, &r)) return false;
            *out = is_truthy(r);
            return true;
        }
    }
    if (!IS_OBJ(a) || !IS_OBJ(b) || a.as.o->type != b.as.o->type) return true;
    if (depth >= MAX_DEPTH) return too_deep();
    depth++;
    bool ok = true;
    if (IS_LIST(a)) {
        ok = equal_lists(AS_LIST(a), AS_LIST(b), out);
    } else if (IS_MAP(a)) {
        ok = equal_maps(&AS_MAP(a)->table, &AS_MAP(b)->table, out);
    } else if (IS_RANGE(a)) {
        Range *x = AS_RANGE(a), *y = AS_RANGE(b);
        *out = x->from == y->from && x->to == y->to && x->by == y->by;
    } else if (IS_INSTANCE(a) && AS_INSTANCE(a)->cls == AS_INSTANCE(b)->cls && AS_INSTANCE(a)->cls->record) {
        ok = equal_records(AS_INSTANCE(a), AS_INSTANCE(b), out);
    }
    depth--;
    return ok;
}

bool value_less(Value a, Value b, bool *out) {
    if (IS_NUMBER(a) && IS_NUMBER(b)) {
        *out = num_compare(a, b) == -1;
        return true;
    }
    if (IS_TEXT(a) && IS_TEXT(b)) {
        Text *x = AS_TEXT(a), *y = AS_TEXT(b);
        int n = x->len < y->len ? x->len : y->len;
        int c = memcmp(x->data, y->data, (size_t)n);
        *out = c < 0 || (c == 0 && x->len < y->len);
        return true;
    }
    if (IS_LIST(a) && IS_LIST(b)) {
        List *x = AS_LIST(a), *y = AS_LIST(b);
        if (depth >= MAX_DEPTH) return too_deep();
        for (int i = 0; i < x->count && i < y->count; i++) {
            bool same;
            depth++;
            bool ok = value_equal(x->items[i], y->items[i], &same);
            if (ok && !same && i < x->count && i < y->count) ok = value_less(x->items[i], y->items[i], out);
            depth--;
            if (!ok || !same) return ok;
        }
        *out = x->count < y->count;
        return true;
    }
    if (IS_INSTANCE(a)) {
        Text *op = text_intern_c("<");
        if (!IS_UNSET(class_method(AS_INSTANCE(a)->cls, op))) {
            Value r;
            if (!vm_invoke(a, op, 1, &b, &r)) return false;
            *out = is_truthy(r);
            return true;
        }
    }
    const char *x = type_name(a), *y = type_name(b);
    if (IS_TEXT(a) && IS_NUMBER(b))
        return raise_error("TypeError", "I can't compare text with a number. Turn the text into a number first: number(...)");
    if (IS_NUMBER(a) && IS_TEXT(b))
        return raise_error("TypeError", "I can't compare a number with text. Turn the text into a number first: number(...)");
    return raise_error("TypeError", "I can't tell which is smaller: %s or %s.", x, y);
}

bool value_contains(Value box, Value item, bool *out) {
    *out = false;
    if (IS_TEXT(box)) {
        if (!IS_TEXT(item))
            return raise_error("TypeError", "I can only look for text inside text, not a value of type %s.", type_name(item));
        Text *t = AS_TEXT(box), *s = AS_TEXT(item);
        for (int i = 0; i + s->len <= t->len; i++) {
            if (memcmp(t->data + i, s->data, (size_t)s->len) == 0) {
                *out = true;
                break;
            }
        }
        return true;
    }
    if (IS_LIST(box)) {
        List *l = AS_LIST(box);
        for (int i = 0; !*out && i < l->count; i++)
            if (!value_equal(l->items[i], item, out)) return false;
        return true;
    }
    if (IS_MAP(box)) {
        Value ignored;
        *out = can_be_key(item) && table_get(&AS_MAP(box)->table, item, &ignored);
        return true;
    }
    if (IS_RANGE(box)) {
        Range *r = AS_RANGE(box);
        if (IS_FLOAT(item) && floor(item.as.f) == item.as.f && isfinite(item.as.f)) item = num_from_double(item.as.f);
        if (!IS_INT(item)) return true;
        int64_t i = item.as.i;
        *out = r->by > 0 ? i >= r->from && i <= r->to && ((uint64_t)i - (uint64_t)r->from) % (uint64_t)r->by == 0
                         : i <= r->from && i >= r->to && ((uint64_t)r->from - (uint64_t)i) % (0 - (uint64_t)r->by) == 0;
        return true;
    }
    if (IS_INSTANCE(box)) {
        Class *c = AS_INSTANCE(box)->cls;
        Value r;
        if (!IS_UNSET(class_method(c, vm.s_has))) {
            if (!vm_invoke(box, vm.s_has, 1, &item, &r)) return false;
            *out = is_truthy(r);
            return true;
        }
    }
    return raise_error("TypeError", "I can't look inside a value of type %s with `in`.", type_name(box));
}

/* ------------------------------------------------------------------ writing */

void number_write(Buffer *b, Value v) {
    if (IS_INT(v)) {
        buf_printf(b, "%lld", (long long)v.as.i);
        return;
    }
    if (IS_BIG(v)) {
        big_write(b, AS_BIG(v));
        return;
    }
    double d = v.as.f;
    if (isnan(d)) {
        buf_str(b, "nan");
    } else if (isinf(d)) {
        buf_str(b, d < 0 ? "-infinity" : "infinity");
    } else if (floor(d) == d && fabs(d) < 1e16) {
        buf_printf(b, "%.0f", d == 0 ? 0.0 : d);
    } else {
        /* The shortest text that reads back as the same number. */
        char text[40];
        for (int digits = 15; digits <= 17; digits++) {
            snprintf(text, sizeof text, "%.*g", digits, d);
            if (strtod(text, NULL) == d) break;
        }
        buf_str(b, text);
    }
}

static void write_quoted(Buffer *b, Text *t) {
    buf_char(b, '"');
    for (int i = 0; i < t->len; i++) {
        unsigned char c = (unsigned char)t->data[i];
        if (c == '"' || c == '\\' || c == '{') {
            buf_char(b, '\\');
            buf_char(b, (char)c);
        } else if (c == '\n') {
            buf_str(b, "\\n");
        } else if (c == '\t') {
            buf_str(b, "\\t");
        } else if (c == '\r') {
            buf_str(b, "\\r");
        } else if (c < 32 || c == 127) {
            buf_printf(b, "\\u{%x}", c);
        } else {
            buf_char(b, (char)c);
        }
    }
    buf_char(b, '"');
}

static bool plain_key(Value key) {
    if (!IS_TEXT(key) || AS_TEXT(key)->len == 0) return false;
    Text *t = AS_TEXT(key);
    for (int i = 0; i < t->len; i++) {
        unsigned char c = (unsigned char)t->data[i];
        if (!(isalpha(c) || c == '_' || c >= 0x80 || (i && isdigit(c)))) return false;
    }
    return true;
}

static bool write_items(Buffer *b, Value v) {
    if (IS_LIST(v)) {
        List *l = AS_LIST(v);
        buf_char(b, '[');
        for (int i = 0; i < l->count; i++) {
            if (i) buf_str(b, ", ");
            if (!value_write(b, l->items[i], true)) return false;
        }
        buf_char(b, ']');
        return true;
    }
    Table *t = &AS_MAP(v)->table;
    bool first = true;
    buf_char(b, '{');
    for (int i = 0; i < t->used; i++) {
        Entry e = t->entries[i];
        if (IS_UNSET(e.key)) continue;
        if (!first) buf_str(b, ", ");
        first = false;
        if (plain_key(e.key)) {
            buf_add(b, AS_TEXT(e.key)->data, AS_TEXT(e.key)->len);
        } else if (!value_write(b, e.key, true)) {
            return false;
        }
        buf_str(b, ": ");
        if (!value_write(b, e.value, true)) return false;
    }
    buf_char(b, '}');
    return true;
}

static bool write_instance(Buffer *b, Value v) {
    Instance *in = AS_INSTANCE(v);
    if (!IS_UNSET(class_method(in->cls, vm.s_text))) {
        Value r;
        if (!vm_invoke(v, vm.s_text, 0, NULL, &r)) return false;
        if (!IS_TEXT(r))
            return raise_error("TypeError", "%s.text() should return text, but it returned a value of type %s.",
                               in->cls->name->data, type_name(r));
        buf_add(b, AS_TEXT(r)->data, AS_TEXT(r)->len);
        return true;
    }
    buf_str(b, in->cls->name->data);
    buf_char(b, '(');
    bool first = true;
    Table *slots = &in->cls->slots;
    for (int i = 0; i < slots->used && i < in->count; i++) {
        Text *name = AS_TEXT(slots->entries[i].key);
        if (IS_UNSET(in->fields[i]) || name->data[0] == '_') continue;
        if (!first) buf_str(b, ", ");
        first = false;
        buf_add(b, name->data, name->len);
        buf_str(b, ": ");
        if (!value_write(b, in->fields[i], true)) return false;
    }
    buf_char(b, ')');
    return true;
}

bool value_write(Buffer *b, Value v, bool quoted) {
    static Obj *writing[MAX_DEPTH];
    switch (v.type) {
    case V_UNSET:
    case V_NONE: buf_str(b, "none"); return true;
    case V_BOOL: buf_str(b, v.as.b ? "yes" : "no"); return true;
    case V_INT:
    case V_FLOAT: number_write(b, v); return true;
    case V_OBJ: break;
    }
    switch ((ObjType)v.as.o->type) {
    case O_TEXT:
        if (quoted) write_quoted(b, AS_TEXT(v));
        else buf_add(b, AS_TEXT(v)->data, AS_TEXT(v)->len);
        return true;
    case O_BIG: number_write(b, v); return true;
    case O_LIST:
    case O_MAP:
    case O_INSTANCE: {
        /* A value that contains itself is cut short. */
        for (int i = 0; i < depth && i < MAX_DEPTH; i++) {
            if (writing[i] == v.as.o) {
                buf_str(b, "...");
                return true;
            }
        }
        if (depth >= MAX_DEPTH) {
            buf_str(b, "...");
            return true;
        }
        writing[depth++] = v.as.o;
        bool ok = IS_INSTANCE(v) ? write_instance(b, v) : write_items(b, v);
        writing[--depth] = NULL;
        return ok;
    }
    case O_RANGE: {
        Range *r = AS_RANGE(v);
        buf_printf(b, "%lld to %lld", (long long)r->from, (long long)r->to);
        if (r->by != 1) buf_printf(b, " by %lld", (long long)r->by);
        return true;
    }
    case O_CLASS: buf_str(b, AS_CLASS(v)->name->data); return true;
    case O_MODULE: buf_printf(b, "<module %s>", AS_MODULE(v)->name->data); return true;
    case O_CLOSURE: buf_printf(b, "<function %s>", AS_CLOSURE(v)->fn->name->data); return true;
    case O_NATIVE: buf_printf(b, "<function %s>", AS_NATIVE(v)->name->data); return true;
    case O_BOUND: return value_write(b, AS_BOUND(v)->method, quoted);
    default: buf_str(b, "<internal>"); return true;
    }
}

Text *value_text(Value v) {
    if (IS_TEXT(v)) return AS_TEXT(v);
    Buffer b = {0};
    if (!value_write(&b, v, false)) {
        buf_free(&b);
        return NULL;
    }
    return buf_text(&b);
}

/* Reads the numbers Boa source can contain, plus a sign. */
bool parse_number(const char *s, int len, Value *out) {
    while (len && isspace((unsigned char)*s)) s++, len--;
    while (len && isspace((unsigned char)s[len - 1])) len--;
    bool negative = false;
    if (len && (*s == '-' || *s == '+')) {
        negative = *s == '-';
        s++, len--;
    }
    if (len == 0) return false;

    Buffer b = {0};
    bool ok = true, whole = true;
    int base = 10;
    if (len > 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) base = 16;
    if (len > 2 && s[0] == '0' && (s[1] == 'b' || s[1] == 'B')) base = 2;
    if (base != 10) {
        Value total = INT(0);
        for (int i = 2; i < len; i++) {
            int c = tolower((unsigned char)s[i]);
            if (c == '_' && i > 2 && i + 1 < len) continue;
            int digit = isdigit(c) ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : 99;
            if (digit >= base) return false;
            if (!num_mul(total, INT(base), &total)) return false;
            num_add(total, INT(digit), &total);
        }
        if (negative) num_neg(total, &total);
        *out = total;
        return true;
    }
    int digits = 0;
    for (int i = 0; i < len && ok; i++) {
        char c = s[i];
        if (isdigit((unsigned char)c)) {
            digits++;
            buf_char(&b, c);
        } else if (c == '_') {
            ok = i > 0 && i + 1 < len && isdigit((unsigned char)s[i - 1]) && isdigit((unsigned char)s[i + 1]);
        } else if (c == '.') {
            ok = whole && digits > 0 && i + 1 < len && isdigit((unsigned char)s[i + 1]);
            whole = false;
            buf_char(&b, c);
        } else if ((c == 'e' || c == 'E') && digits) {
            whole = false;
            buf_char(&b, 'e');
            i++;
            if (i < len && (s[i] == '+' || s[i] == '-')) buf_char(&b, s[i++]);
            ok = i < len;
            for (; i < len; i++) {
                if (!isdigit((unsigned char)s[i])) ok = false;
                else buf_char(&b, s[i]);
            }
        } else {
            ok = false;
        }
    }
    if (ok && digits) {
        if (whole) {
            *out = big_parse(b.data, b.len, negative);
        } else {
            buf_char(&b, 0);
            double d = strtod(b.data, NULL);
            *out = FLOAT(negative ? -d : d);
        }
    }
    buf_free(&b);
    return ok && digits > 0;
}
