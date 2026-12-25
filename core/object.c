/* object.c - creating and inspecting the things Boa programs are made of. */
#include "boa.h"

#include <stdlib.h>
#include <string.h>

void *boa_realloc(void *ptr, size_t old_size, size_t new_size) {
    vm.allocated += new_size;
    vm.allocated -= old_size;
    if (new_size == 0) {
        free(ptr);
        return NULL;
    }
    void *p = realloc(ptr, new_size);
    if (!p) {
        fputs("Boa ran out of memory.\n", stderr);
        exit(70);
    }
    return p;
}

/* Allocating never collects garbage; the VM does that between instructions,
 * so C code does not need to protect the objects it is building. */
Obj *new_object(size_t size, ObjType type) {
    Obj *o = boa_realloc(NULL, 0, size);
    memset(o, 0, size);
    o->type = (uint8_t)type;
    o->next = vm.objects;
    vm.objects = o;
    return o;
}

#define NEW(type, tag) ((type *)new_object(sizeof(type), tag))

/* -------------------------------------------------------------------- text */

int utf8_length(unsigned char c) {
    if (c < 0x80) return 1;
    if (c < 0xE0) return 2;
    if (c < 0xF0) return 3;
    return 4;
}

int utf8_decode(const char *s, int left, uint32_t *code) {
    const unsigned char *u = (const unsigned char *)s;
    if (u[0] < 0x80) {
        *code = u[0];
        return 1;
    }
    int n = u[0] >= 0xC2 && u[0] < 0xE0 ? 2 : (u[0] & 0xF0) == 0xE0 ? 3 : u[0] >= 0xF0 && u[0] < 0xF5 ? 4 : 0;
    if (n == 0 || n > left) return 0;
    uint32_t c = u[0] & (0xFF >> (n + 1));
    for (int i = 1; i < n; i++) {
        if ((u[i] & 0xC0) != 0x80) return 0;
        c = (c << 6) | (u[i] & 0x3F);
    }
    if ((n == 3 && c < 0x800) || (n == 4 && c < 0x10000) || c > 0x10FFFF || (c >= 0xD800 && c < 0xE000))
        return 0;
    *code = c;
    return n;
}

int utf8_encode(uint32_t c, char *out) {
    if (c < 0x80) {
        out[0] = (char)c;
        return 1;
    }
    if (c < 0x800) {
        out[0] = (char)(0xC0 | (c >> 6));
        out[1] = (char)(0x80 | (c & 0x3F));
        return 2;
    }
    if (c < 0x10000) {
        out[0] = (char)(0xE0 | (c >> 12));
        out[1] = (char)(0x80 | ((c >> 6) & 0x3F));
        out[2] = (char)(0x80 | (c & 0x3F));
        return 3;
    }
    out[0] = (char)(0xF0 | (c >> 18));
    out[1] = (char)(0x80 | ((c >> 12) & 0x3F));
    out[2] = (char)(0x80 | ((c >> 6) & 0x3F));
    out[3] = (char)(0x80 | (c & 0x3F));
    return 4;
}

bool utf8_valid(const char *s, int len) {
    uint32_t code;
    for (int i = 0; i < len;) {
        int n = utf8_decode(s + i, len - i, &code);
        if (n == 0) return false;
        i += n;
    }
    return true;
}

Text *text_alloc(int len) {
    Text *t = (Text *)new_object(sizeof(Text) + (size_t)len + 1, O_TEXT);
    t->len = len;
    return t;
}

Text *text_finish(Text *t) {
    int chars = 0;
    for (int i = 0; i < t->len; i++)
        if (((unsigned char)t->data[i] & 0xC0) != 0x80) chars++;
    t->chars = chars;
    t->hash = hash_bytes(t->data, t->len);
    t->data[t->len] = 0;
    return t;
}

Text *text_new(const char *data, int len) {
    Text *t = text_alloc(len);
    if (len) memcpy(t->data, data, (size_t)len);
    return text_finish(t);
}

Text *text_from(const char *cstr) { return text_new(cstr, (int)strlen(cstr)); }

Text *text_intern(const char *data, int len) {
    Text *t = table_find_text(&vm.interned, data, len, hash_bytes(data, len));
    if (t) return t;
    t = text_new(data, len);
    table_set(&vm.interned, OBJ(t), NONE);
    return t;
}

Text *text_intern_c(const char *cstr) { return text_intern(cstr, (int)strlen(cstr)); }

int text_offset(Text *t, int index) {
    if (t->chars == t->len) return index;
    int at = 0;
    while (index-- > 0) at += utf8_length((unsigned char)t->data[at]);
    return at;
}

/* ------------------------------------------------------------- collections */

List *list_new(int cap) {
    List *l = NEW(List, O_LIST);
    if (cap > 0) {
        l->items = boa_realloc(NULL, 0, sizeof(Value) * (size_t)cap);
        l->cap = cap;
    }
    return l;
}

void list_add(List *l, Value v) {
    if (l->count == l->cap) {
        int cap = l->cap < 4 ? 4 : l->cap + l->cap / 2;
        l->items = boa_realloc(l->items, sizeof(Value) * (size_t)l->cap, sizeof(Value) * (size_t)cap);
        l->cap = cap;
    }
    l->items[l->count++] = v;
}

Map *map_new(void) { return NEW(Map, O_MAP); }

Range *range_new(int64_t from, int64_t to, int64_t by) {
    Range *r = NEW(Range, O_RANGE);
    r->from = from;
    r->to = to;
    r->by = by;
    return r;
}

int64_t range_count(Range *r) {
    if (r->by > 0) {
        if (r->from > r->to) return 0;
        uint64_t n = ((uint64_t)r->to - (uint64_t)r->from) / (uint64_t)r->by;
        return n >= INT64_MAX ? INT64_MAX : (int64_t)n + 1;
    }
    if (r->from < r->to) return 0;
    uint64_t n = ((uint64_t)r->from - (uint64_t)r->to) / (0 - (uint64_t)r->by);
    return n >= INT64_MAX ? INT64_MAX : (int64_t)n + 1;
}

/* ----------------------------------------------------- classes and modules */

Class *class_new(Text *name, Class *parent) {
    Class *c = NEW(Class, O_CLASS);
    c->name = name;
    c->parent = parent;
    c->fields = UNSET;
    c->make = UNSET;
    if (parent) {
        table_copy(&parent->slots, &c->slots);
        c->record = parent->record;
    }
    vm.class_version++;
    return c;
}

Value class_method(Class *c, Text *name) {
    Value v;
    for (; c; c = c->parent)
        if (table_get_text(&c->methods, name, &v)) return v;
    return UNSET;
}

Instance *instance_new(Class *c) {
    Instance *in = NEW(Instance, O_INSTANCE);
    in->cls = c;
    if (c->slots.count) {
        in->count = c->slots.count;
        in->fields = boa_realloc(NULL, 0, sizeof(Value) * (size_t)in->count);
        for (int i = 0; i < in->count; i++) in->fields[i] = UNSET;
    }
    return in;
}

bool instance_get(Instance *in, Text *name, Value *out) {
    Value slot;
    if (!table_get_text(&in->cls->slots, name, &slot) || slot.as.i >= in->count) return false;
    *out = in->fields[slot.as.i];
    return !IS_UNSET(*out);
}

void instance_set(Instance *in, Text *name, Value v) {
    Class *c = in->cls;
    Value slot;
    if (!table_get_text(&c->slots, name, &slot)) {
        slot = INT(c->slots.count);
        table_set(&c->slots, OBJ(name), slot);
        /* A field may now hide a method the VM has cached. */
        if (!IS_UNSET(class_method(c, name))) vm.class_version++;
    }
    if (slot.as.i >= in->count) {
        int count = c->slots.count;
        in->fields = boa_realloc(in->fields, sizeof(Value) * (size_t)in->count, sizeof(Value) * (size_t)count);
        for (int i = in->count; i < count; i++) in->fields[i] = UNSET;
        in->count = count;
    }
    in->fields[slot.as.i] = v;
}

Module *module_new(Text *name, Text *path) {
    Module *m = NEW(Module, O_MODULE);
    m->name = name;
    m->path = path;
    return m;
}

int module_slot(Module *m, Text *name) {
    Value at;
    if (table_get_text(&m->names, name, &at)) return (int)at.as.i;
    if (m->count == m->cap) {
        int cap = m->cap < 8 ? 8 : m->cap * 2;
        m->values = boa_realloc(m->values, sizeof(Value) * (size_t)m->cap, sizeof(Value) * (size_t)cap);
        m->cap = cap;
    }
    m->values[m->count] = UNSET;
    table_set(&m->names, OBJ(name), INT(m->count));
    return m->count++;
}

bool module_get(Module *m, Text *name, Value *out) {
    Value at;
    if (!table_get_text(&m->names, name, &at)) return false;
    *out = m->values[at.as.i];
    return !IS_UNSET(*out);
}

void module_set(Module *m, const char *name, Value v) {
    int slot = module_slot(m, text_intern_c(name));
    m->values[slot] = v;
}

Function *function_new(void) { return NEW(Function, O_FUNCTION); }

Closure *closure_new(Function *fn) {
    Closure *c = (Closure *)new_object(sizeof(Closure) + sizeof(Upvalue *) * (size_t)fn->upvalues, O_CLOSURE);
    c->fn = fn;
    return c;
}

Native *native_new(const char *name, NativeFn fn, int min, int max) {
    Native *n = NEW(Native, O_NATIVE);
    n->name = text_intern_c(name);
    n->fn = fn;
    n->min = min;
    n->max = max;
    return n;
}

Bound *bound_new(Value self, Value method) {
    Bound *b = NEW(Bound, O_BOUND);
    b->self = self;
    b->method = method;
    return b;
}

Class *class_of(Value v) {
    switch (v.type) {
    case V_UNSET:
    case V_NONE: return vm.t_none;
    case V_BOOL: return vm.t_bool;
    case V_INT:
    case V_FLOAT: return vm.t_number;
    case V_OBJ: break;
    }
    switch ((ObjType)v.as.o->type) {
    case O_TEXT: return vm.t_text;
    case O_BIG: return vm.t_number;
    case O_LIST: return vm.t_list;
    case O_MAP: return vm.t_map;
    case O_RANGE: return vm.t_range;
    case O_CLASS: return vm.t_class;
    case O_MODULE: return vm.t_module;
    case O_INSTANCE: return AS_INSTANCE(v)->cls;
    default: return vm.t_function;
    }
}

bool class_is(Class *c, Class *ancestor) {
    for (; c; c = c->parent)
        if (c == ancestor) return true;
    return false;
}

/* ------------------------------------------------------------------ buffer */

void buf_add(Buffer *b, const char *data, int len) {
    if (len <= 0) return;
    if (b->len > MAX_TEXT - len) {
        fputs("Boa ran out of memory: a piece of text grew past 1 GB.\n", stderr);
        exit(70);
    }
    if (b->len + len > b->cap) {
        int cap = b->cap ? b->cap : 64;
        while (cap < b->len + len) cap = cap > MAX_TEXT / 2 ? MAX_TEXT : cap * 2;
        b->data = boa_realloc(b->data, (size_t)b->cap, (size_t)cap);
        b->cap = cap;
    }
    memcpy(b->data + b->len, data, (size_t)len);
    b->len += len;
}

void buf_str(Buffer *b, const char *cstr) { buf_add(b, cstr, (int)strlen(cstr)); }
void buf_char(Buffer *b, char c) { buf_add(b, &c, 1); }

void buf_printf(Buffer *b, const char *fmt, ...) {
    char small[256];
    va_list args, again;
    va_start(args, fmt);
    va_copy(again, args);
    int n = vsnprintf(small, sizeof small, fmt, args);
    va_end(args);
    if (n < (int)sizeof small) {
        buf_add(b, small, n);
    } else {
        char *big = malloc((size_t)n + 1);
        if (big) {
            vsnprintf(big, (size_t)n + 1, fmt, again);
            buf_add(b, big, n);
            free(big);
        }
    }
    va_end(again);
}

Text *buf_text(Buffer *b) {
    Text *t = text_new(b->data, b->len);
    buf_free(b);
    return t;
}

void buf_free(Buffer *b) {
    boa_realloc(b->data, (size_t)b->cap, 0);
    memset(b, 0, sizeof *b);
}
