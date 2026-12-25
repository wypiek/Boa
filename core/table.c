/* table.c - the insertion-ordered hash table behind maps, methods and names. */
#include "boa.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define EMPTY (-1)
#define GONE (-2)

uint32_t hash_bytes(const char *data, int len) {
    uint32_t h = 2166136261u;
    for (int i = 0; i < len; i++) {
        h ^= (unsigned char)data[i];
        h *= 16777619u;
    }
    return h;
}

static uint32_t hash_int(uint64_t x) {
    x ^= x >> 33;
    x *= 0xff51afd7ed558ccdULL;
    x ^= x >> 33;
    return (uint32_t)(x ^ (x >> 32));
}

/* Numbers that compare equal must hash equal, whichever way they are stored. */
static uint32_t hash_value(Value v) {
    switch (v.type) {
    case V_UNSET:
    case V_NONE:
        return 7;
    case V_BOOL:
        return v.as.b ? 11 : 13;
    case V_INT:
        return hash_int((uint64_t)v.as.i);
    case V_FLOAT: {
        if (floor(v.as.f) == v.as.f && !isinf(v.as.f)) {
            Value whole = num_from_double(v.as.f);
            return IS_INT(whole) ? hash_int((uint64_t)whole.as.i) : big_hash(AS_BIG(whole));
        }
        uint64_t bits;
        memcpy(&bits, &v.as.f, sizeof bits);
        return hash_int(bits);
    }
    case V_OBJ:
        if (IS_TEXT(v)) return AS_TEXT(v)->hash;
        if (IS_BIG(v)) return big_hash(AS_BIG(v));
        return hash_int((uint64_t)(uintptr_t)v.as.o >> 4);
    }
    return 0;
}

bool can_be_key(Value v) {
    if (!IS_OBJ(v)) return !IS_UNSET(v);
    switch (v.as.o->type) {
    case O_LIST:
    case O_MAP:
    case O_RANGE:
        return false;
    case O_INSTANCE: {
        /* Things that compare by value can change, so they cannot be keys. */
        Class *c = AS_INSTANCE(v)->cls;
        return !c->record && IS_UNSET(class_method(c, text_intern_c("==")));
    }
    default:
        return true;
    }
}

/* Position in the index where key lives, or where it should go. */
static int probe(Table *t, Value key, uint32_t hash, bool *found) {
    uint32_t mask = (uint32_t)t->index_cap - 1;
    uint32_t i = hash & mask;
    int free_slot = -1;
    for (;;) {
        int32_t at = t->index[i];
        if (at == EMPTY) {
            *found = false;
            return free_slot >= 0 ? free_slot : (int)i;
        }
        if (at == GONE) {
            if (free_slot < 0) free_slot = (int)i;
        } else {
            Entry *e = &t->entries[at];
            if (e->hash == hash && value_same(e->key, key)) {
                *found = true;
                return (int)i;
            }
        }
        i = (i + 1) & mask;
    }
}

static void rebuild(Table *t, int new_cap) {
    Entry *entries = boa_realloc(NULL, 0, sizeof(Entry) * (size_t)new_cap);
    int n = 0;
    for (int i = 0; i < t->used; i++)
        if (!IS_UNSET(t->entries[i].key)) entries[n++] = t->entries[i];
    boa_realloc(t->entries, sizeof(Entry) * (size_t)t->cap, 0);

    int index_cap = 8;
    while (index_cap < new_cap * 2) index_cap *= 2;
    if (index_cap != t->index_cap) {
        t->index = boa_realloc(t->index, sizeof(int32_t) * (size_t)t->index_cap,
                               sizeof(int32_t) * (size_t)index_cap);
        t->index_cap = index_cap;
    }
    t->entries = entries;
    t->cap = new_cap;
    t->used = t->count = n;
    for (int i = 0; i < index_cap; i++) t->index[i] = EMPTY;
    uint32_t mask = (uint32_t)index_cap - 1;
    for (int k = 0; k < n; k++) {
        uint32_t i = entries[k].hash & mask;
        while (t->index[i] != EMPTY) i = (i + 1) & mask;
        t->index[i] = k;
    }
}

bool table_get(Table *t, Value key, Value *out) {
    if (t->count == 0) return false;
    bool found;
    int i = probe(t, key, hash_value(key), &found);
    if (found) *out = t->entries[t->index[i]].value;
    return found;
}

bool table_get_text(Table *t, Text *key, Value *out) {
    return table_get(t, OBJ(key), out);
}

bool table_set(Table *t, Value key, Value value) {
    if (t->used == t->cap) {
        int cap = t->count < 4 ? 4 : t->count + t->count / 2 + 1;
        rebuild(t, cap);
    }
    uint32_t hash = hash_value(key);
    bool found;
    int i = probe(t, key, hash, &found);
    if (found) {
        t->entries[t->index[i]].value = value;
        return false;
    }
    t->index[i] = t->used;
    t->entries[t->used++] = (Entry){key, value, hash};
    t->count++;
    return true;
}

bool table_remove(Table *t, Value key) {
    if (t->count == 0) return false;
    bool found;
    int i = probe(t, key, hash_value(key), &found);
    if (!found) return false;
    Entry *e = &t->entries[t->index[i]];
    e->key = UNSET;
    e->value = NONE;
    t->index[i] = GONE;
    t->count--;
    /* An emptied table starts afresh, so old markers never pile up. */
    if (t->count == 0) {
        t->used = 0;
        for (int k = 0; k < t->index_cap; k++) t->index[k] = EMPTY;
    }
    return true;
}

void table_compact(Table *t) {
    if (t->used != t->count) rebuild(t, t->cap);
}

void table_copy(Table *from, Table *to) {
    for (int i = 0; i < from->used; i++)
        if (!IS_UNSET(from->entries[i].key))
            table_set(to, from->entries[i].key, from->entries[i].value);
}

void table_free(Table *t) {
    boa_realloc(t->entries, sizeof(Entry) * (size_t)t->cap, 0);
    boa_realloc(t->index, sizeof(int32_t) * (size_t)t->index_cap, 0);
    memset(t, 0, sizeof *t);
}

Text *table_find_text(Table *t, const char *data, int len, uint32_t hash) {
    if (t->count == 0) return NULL;
    uint32_t mask = (uint32_t)t->index_cap - 1;
    for (uint32_t i = hash & mask;; i = (i + 1) & mask) {
        int32_t at = t->index[i];
        if (at == EMPTY) return NULL;
        if (at == GONE) continue;
        Entry *e = &t->entries[at];
        if (e->hash != hash || !IS_TEXT(e->key)) continue;
        Text *s = AS_TEXT(e->key);
        if (s->len == len && memcmp(s->data, data, (size_t)len) == 0) return s;
    }
}
