/* compiler.c - turns a syntax tree into bytecode.
 *
 * Names are worked out here rather than while running, so a misspelt name is
 * reported before the program starts. */
#include "opcodes.h"
#include "syntax.h"

#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------- arena */

typedef struct Chunk {
    struct Chunk *next;
    size_t used, size;
    /* data follows */
} Chunk;

struct Arena {
    Chunk *chunks;
};

void *arena_alloc(Arena *a, size_t size) {
    size = (size + 15) & ~(size_t)15;
    size_t header = (sizeof(Chunk) + 15) & ~(size_t)15;
    if (!a->chunks || a->chunks->size - a->chunks->used < size) {
        size_t want = size > 60000 ? size : 60000;
        Chunk *c = malloc(header + want);
        if (!c) {
            fputs("Boa ran out of memory.\n", stderr);
            exit(70);
        }
        c->next = a->chunks;
        c->used = 0;
        c->size = want;
        a->chunks = c;
    }
    void *p = (char *)a->chunks + header + a->chunks->used;
    a->chunks->used += size;
    return p;
}

static void arena_free(Arena *a) {
    while (a->chunks) {
        Chunk *next = a->chunks->next;
        free(a->chunks);
        a->chunks = next;
    }
}

/* ------------------------------------------------------------------- state */

typedef struct Loop {
    struct Loop *outer;
    struct Try *tries; /* the innermost `try` outside this loop */
    int start;
    int *stops;
    int stop_count, stop_cap;
} Loop;

typedef struct Try {
    struct Try *outer;
    bool active;      /* a handler is installed while this code runs */
    Node *after;      /* its `finally` */
} Try;

typedef struct {
    Text *name;
} Local;

typedef struct Fs {
    Unit *u;
    struct Fs *parent;
    Function *fn;
    bool method;
    bool has_parent; /* the method's class has a parent */
    Local *locals;
    int local_count, local_cap;
    Text **outers;
    int outer_count;
    struct {
        int index;
        bool local;
        Text *name;
    } *ups;
    int up_count, up_cap;
    Loop *loop;
    Try *tries;
    Pos pos;
    int code_cap, const_cap, cache_cap;
    Table texts;     /* text -> constant number */
    int last_label;  /* jumps land here, so do not merge across it */
} Fs;

void syntax_error(Unit *u, int line, int col, int len, const char *fmt, ...) {
    char message[600];
    va_list args;
    va_start(args, fmt);
    vsnprintf(message, sizeof message, fmt, args);
    va_end(args);
    for (Fs *fs = u->current; fs; fs = fs->parent) table_free(&fs->texts);
    raise_syntax(u->module, line, col, len, message);
    longjmp(u->failed, 1);
}

static void expr(Fs *fs, Node *n);
static void stmt(Fs *fs, Node *n);
static void body(Fs *fs, Node *n);

#define ERROR(n, ...) syntax_error(fs->u, (n)->line, (n)->col, (n)->len, __VA_ARGS__)

static void *grow(Fs *fs, void *old, int count, int *cap, size_t size) {
    int bigger = *cap ? *cap * 2 : 8;
    void *p = arena_alloc(fs->u->arena, size * (size_t)bigger);
    if (count) memcpy(p, old, size * (size_t)count);
    *cap = bigger;
    return p;
}

static void at(Fs *fs, Node *n) {
    fs->pos.line = n->line;
    fs->pos.col = (uint16_t)(n->col > 65535 ? 65535 : n->col);
    fs->pos.len = (uint16_t)(n->len > 65535 ? 65535 : n->len);
}

static int emit_word(Fs *fs, uint32_t word) {
    Function *f = fs->fn;
    if (f->code_count == fs->code_cap) {
        fs->code_cap = fs->code_cap ? fs->code_cap * 2 : 64;
        f->code = realloc(f->code, sizeof(uint32_t) * (size_t)fs->code_cap);
        f->pos = realloc(f->pos, sizeof(Pos) * (size_t)fs->code_cap);
        if (!f->code || !f->pos) abort();
    }
    if (f->code_count >= (1 << 23)) syntax_error(fs->u, fs->pos.line, 1, 1, "This program is too long for one file.");
    f->code[f->code_count] = word;
    f->pos[f->code_count] = fs->pos;
    return f->code_count++;
}

static int emit(Fs *fs, OpCode op, int a) { return emit_word(fs, (uint32_t)op | ((uint32_t)a << 8)); }

static int here(Fs *fs) { return fs->last_label = fs->fn->code_count; }
static void patch(Fs *fs, int jump) {
    uint32_t *w = &fs->fn->code[jump];
    *w = (*w & 0xFF) | ((uint32_t)here(fs) << 8);
}
static void patch_word(Fs *fs, int word) { fs->fn->code[word] = (uint32_t)here(fs); }

static int constant(Fs *fs, Value v) {
    Function *f = fs->fn;
    Value known;
    if (IS_TEXT(v) && table_get(&fs->texts, v, &known)) return (int)known.as.i;
    if (f->const_count == fs->const_cap) {
        fs->const_cap = fs->const_cap ? fs->const_cap * 2 : 16;
        f->consts = realloc(f->consts, sizeof(Value) * (size_t)fs->const_cap);
        if (!f->consts) abort();
    }
    f->consts[f->const_count] = v;
    if (IS_TEXT(v)) table_set(&fs->texts, v, INT(f->const_count));
    return f->const_count++;
}

static int cache(Fs *fs) {
    Function *f = fs->fn;
    if (f->cache_count == fs->cache_cap) {
        fs->cache_cap = fs->cache_cap ? fs->cache_cap * 2 : 16;
        f->caches = realloc(f->caches, sizeof(Cache) * (size_t)fs->cache_cap);
        if (!f->caches) abort();
    }
    memset(&f->caches[f->cache_count], 0, sizeof(Cache));
    return f->cache_count++;
}

static void emit_const(Fs *fs, Value v) {
    if (IS_NONE(v)) emit(fs, OP_NONE, 0);
    else if (IS_BOOL(v)) emit(fs, v.as.b ? OP_YES : OP_NO, 0);
    else if (IS_INT(v) && v.as.i >= -INT_BIAS && v.as.i < INT_BIAS) emit(fs, OP_INT, (int)v.as.i + INT_BIAS);
    else emit(fs, OP_CONST, constant(fs, v));
}

/* ------------------------------------------------------------------- names */

static int find_local(Fs *fs, Text *name) {
    for (int i = fs->local_count - 1; i >= 0; i--)
        if (fs->locals[i].name == name) return i;
    return -1;
}

static int add_local(Fs *fs, Text *name) {
    if (fs->local_count >= 5000) syntax_error(fs->u, fs->pos.line, 1, 1, "This function has too many variables.");
    if (fs->local_count == fs->local_cap)
        fs->locals = grow(fs, fs->locals, fs->local_count, &fs->local_cap, sizeof(Local));
    fs->locals[fs->local_count].name = name;
    return fs->local_count++;
}

static bool is_outer(Fs *fs, Text *name) {
    for (int i = 0; i < fs->outer_count; i++)
        if (fs->outers[i] == name) return true;
    return false;
}

static void declare(Fs *fs, Text *name) {
    if (!name) return;
    if (!fs->parent) module_slot(fs->u->module, name);
    else if (!is_outer(fs, name) && find_local(fs, name) < 0) add_local(fs, name);
}

/* Every name a function stores to belongs to that function, so they are all
 * collected before its code is generated. */
static void collect(Fs *fs, Node *n, bool outers) {
    if (!n) return;
    switch (n->type) {
    case N_BLOCK:
        for (int i = 0; i < n->list.count; i++) collect(fs, n->list.items[i], outers);
        break;
    case N_OUTER:
        if (!outers) break;
        for (int i = 0; i < n->list.count; i++) {
            Text **more = arena_alloc(fs->u->arena, sizeof(Text *) * (size_t)(fs->outer_count + 1));
            if (fs->outer_count) memcpy(more, fs->outers, sizeof(Text *) * (size_t)fs->outer_count);
            more[fs->outer_count++] = n->list.items[i]->name;
            fs->outers = more;
            if (find_local(fs, n->list.items[i]->name) >= 0)
                ERROR(n->list.items[i], "\"%s\" is already the name of one of this function's inputs.", n->list.items[i]->name->data);
        }
        break;
    case N_ASSIGN:
        if (outers) break;
        for (int i = 0; i < n->list.count; i++)
            if (n->list.items[i]->type == N_NAME) declare(fs, n->list.items[i]->name);
        break;
    case N_FN:
    case N_CLASS:
        if (!outers) declare(fs, n->name);
        break;
    case N_FOR:
        if (!outers) {
            declare(fs, n->name);
            declare(fs, n->name2);
        }
        collect(fs, n->b, outers);
        break;
    case N_IF:
        collect(fs, n->b, outers);
        collect(fs, n->c, outers);
        break;
    case N_WHILE:
    case N_REPEAT:
        collect(fs, n->b, outers);
        break;
    case N_TRY:
        collect(fs, n->a, outers);
        for (int i = 0; i < n->list.count; i++) collect(fs, n->list.items[i], outers);
        collect(fs, n->b, outers);
        break;
    case N_CATCH:
        if (!outers) declare(fs, n->name);
        collect(fs, n->b, outers);
        break;
    case N_USE:
        if (outers) break;
        if (!n->list.count) declare(fs, n->name2);
        for (int i = 0; i < n->list.count; i++) declare(fs, n->list.items[i]->name2);
        break;
    default:
        break;
    }
}

static int add_upvalue(Fs *fs, Text *name, int index, bool local) {
    for (int i = 0; i < fs->up_count; i++)
        if (fs->ups[i].index == index && fs->ups[i].local == local) return i;
    if (fs->up_count == fs->up_cap) fs->ups = grow(fs, fs->ups, fs->up_count, &fs->up_cap, sizeof *fs->ups);
    fs->ups[fs->up_count].index = index;
    fs->ups[fs->up_count].local = local;
    fs->ups[fs->up_count].name = name;
    return fs->up_count++;
}

static int find_upvalue(Fs *fs, Text *name) {
    if (!fs->parent) return -1;
    if (fs->parent->parent || fs->parent->method) {
        int local = is_outer(fs->parent, name) ? -1 : find_local(fs->parent, name);
        if (local >= 0) return add_upvalue(fs, name, local, true);
    }
    int up = find_upvalue(fs->parent, name);
    return up < 0 ? -1 : add_upvalue(fs, name, up, false);
}

typedef enum { AT_LOCAL, AT_UP, AT_GLOBAL, AT_BUILTIN, NOWHERE } Place;

static Place resolve(Fs *fs, Text *name, int *index) {
    Value slot;
    if (fs->parent) {
        if (!is_outer(fs, name) && (*index = find_local(fs, name)) >= 0) return AT_LOCAL;
        if ((*index = find_upvalue(fs, name)) >= 0) return AT_UP;
    }
    if (table_get_text(&fs->u->module->names, name, &slot)) {
        *index = (int)slot.as.i;
        return AT_GLOBAL;
    }
    if (vm.builtins != fs->u->module && table_get_text(&vm.builtins->names, name, &slot) &&
        (name->data[0] != '_' || fs->u->module->is_lib)) {
        *index = (int)slot.as.i;
        return AT_BUILTIN;
    }
    return NOWHERE;
}

NORETURN static void unknown_name(Fs *fs, Node *n) {
    Text *name = n->name;
    if (name == vm.s_self) ERROR(n, "`self` only means something inside a class's functions.");
    Table nearby = {0};
    for (Fs *f = fs; f; f = f->parent)
        for (int i = 0; i < f->local_count; i++)
            if (f->locals[i].name) table_set(&nearby, OBJ(f->locals[i].name), NONE);
    Table *tables[] = {&nearby, &fs->u->module->names, &vm.builtins->names};
    const char *hint = foreign_hint(name->data, name->len);
    const char *near = suggest(tables, 3, name->data, name->len);
    /* A close match among the program's own names beats a general hint. */
    bool own = near && !table_find_text(&vm.builtins->names, near, (int)strlen(near), hash_bytes(near, (int)strlen(near)));
    table_free(&nearby);
    if (hint && !own) ERROR(n, "%s", hint);
    if (near) ERROR(n, "I don't know what \"%s\" is. Did you mean \"%s\"?", name->data, near);
    ERROR(n, "I don't know what \"%s\" is. If it's text, put quotes around it: \"%s\"", name->data, name->data);
}

static void get_name(Fs *fs, Node *n) {
    static const OpCode ops[] = {OP_GET_LOCAL, OP_GET_UP, OP_GET_GLOBAL, OP_GET_BUILTIN};
    int index;
    Place place = resolve(fs, n->name, &index);
    if (place == NOWHERE) unknown_name(fs, n);
    at(fs, n);
    emit(fs, ops[place], index);
}

static void set_name(Fs *fs, Text *name) {
    static const OpCode ops[] = {OP_SET_LOCAL, OP_SET_UP, OP_SET_GLOBAL};
    int index;
    Place place = resolve(fs, name, &index);
    if (place > AT_GLOBAL) {
        module_slot(fs->u->module, name);
        place = resolve(fs, name, &index);
    }
    emit(fs, ops[place], index);
}

/* --------------------------------------------------------------- functions */

static void open_function(Fs *fs, Fs *parent, Unit *u, Text *name) {
    memset(fs, 0, sizeof *fs);
    fs->u = u;
    fs->parent = parent;
    fs->fn = function_new();
    fs->fn->name = name;
    fs->fn->module = u->module;
    fs->last_label = -1;
    u->current = fs;
    if (parent) fs->pos = parent->pos;
}

static void close_function(Fs *fs) {
    Function *f = fs->fn;
    emit(fs, OP_NONE, 0);
    emit(fs, OP_RETURN, 0);
    f->upvalues = fs->up_count;
    f->local_names = calloc((size_t)fs->local_count + 1, sizeof(Text *));
    if (!f->local_names) abort();
    for (int i = 0; i < fs->local_count; i++) {
        Text *name = fs->locals[i].name;
        f->local_names[i] = name && name->data[0] != '%' ? name : NULL;
    }
    f->locals = fs->local_count;
    table_free(&fs->texts);
    fs->u->current = fs->parent;
}

static void function(Fs *fs, Func *func, bool has_parent, Node *n) {
    Fs inner;
    open_function(&inner, fs, fs->u, func->name);
    at(&inner, n);
    Function *f = inner.fn;
    inner.method = func->method;
    inner.has_parent = has_parent;
    /* Slot 0 holds `self`, or the function itself. */
    add_local(&inner, func->method ? vm.s_self : NULL);
    f->params = func->params.count;
    f->variadic = func->variadic;
    f->is_init = func->method && func->name == vm.s_init;
    for (int i = 0; i < f->params; i++) {
        Node *p = func->params.items[i];
        if (p->name == vm.s_self && func->method) ERROR(p, "You don't need to list `self` in Boa.");
        add_local(&inner, p->name);
        if (!p->a && !(f->variadic && i == f->params - 1)) f->required = i + 1;
    }
    collect(&inner, func->body, true);
    collect(&inner, func->body, false);
    for (int i = 0; i < f->params; i++) {
        Node *p = func->params.items[i];
        if (!p->a) continue;
        emit(&inner, OP_JUMP_IF_SET, i + 1);
        int target = emit_word(&inner, 0);
        expr(&inner, p->a);
        emit(&inner, OP_SET_LOCAL, i + 1);
        patch_word(&inner, target);
    }
    body(&inner, func->body);
    close_function(&inner);

    at(fs, n);
    emit(fs, OP_CLOSURE, constant(fs, OBJ(f)));
    for (int i = 0; i < inner.up_count; i++)
        emit_word(fs, ((uint32_t)inner.ups[i].index << 1) | (inner.ups[i].local ? 1u : 0u));
}

static bool in_method(Fs *fs, bool *has_parent) {
    for (; fs; fs = fs->parent) {
        if (fs->method) {
            *has_parent = fs->has_parent;
            return true;
        }
    }
    return false;
}

/* ------------------------------------------------------------- expressions */

static OpCode binary_op(int token) {
    switch (token) {
    case T_PLUS: return OP_ADD;
    case T_MINUS: return OP_SUB;
    case T_STAR: return OP_MUL;
    case T_SLASH: return OP_DIV;
    case T_FLOOR: return OP_FLOORDIV;
    case T_PERCENT: return OP_MOD;
    default: return OP_POW;
    }
}

static void operate(Fs *fs, Node *n, int token, Node *right) {
    if ((token == T_PLUS || token == T_MINUS) && right->type == N_CONST && IS_INT(right->value) &&
        right->value.as.i > -INT_BIAS && right->value.as.i < INT_BIAS) {
        at(fs, n);
        emit(fs, token == T_PLUS ? OP_ADD_INT : OP_SUB_INT, (int)right->value.as.i + INT_BIAS);
        return;
    }
    expr(fs, right);
    at(fs, n);
    emit(fs, binary_op(token), 0);
}

static void compare_op(Fs *fs, Node *n, int token) {
    OpCode op;
    at(fs, n);
    switch (token) {
    case T_EQ: op = OP_EQ; break;
    case T_NE: op = OP_NE; break;
    case T_LT: op = OP_LT; break;
    case T_LE: op = OP_LE; break;
    case T_GT: op = OP_GT; break;
    case T_GE: op = OP_GE; break;
    case T_IN: op = OP_IN; break;
    case -T_IN: op = OP_NOT_IN; break;
    case T_IS: op = OP_IS; break;
    default: op = OP_IS_NOT; break;
    }
    emit(fs, op, 0);
}

static void comparison(Fs *fs, Node *n) {
    /* 1 < x < 10 checks each neighbouring pair, stopping at the first no. */
    int fails[16], fail_count = 0;
    int pairs = n->list.count - 1;
    expr(fs, n->list.items[0]);
    for (int i = 0; i < pairs; i++) {
        expr(fs, n->list.items[i + 1]);
        if (i < pairs - 1) emit(fs, OP_TUCK, 0);
        compare_op(fs, n, n->ops[i]);
        if (i < pairs - 1) fails[fail_count++] = emit(fs, OP_JUMP_NO_KEEP, 0);
    }
    if (fail_count) {
        int done = emit(fs, OP_JUMP, 0);
        for (int i = 0; i < fail_count; i++) patch(fs, fails[i]);
        emit(fs, OP_SWAP, 0);
        emit(fs, OP_POP, 0);
        patch(fs, done);
    }
}

/* Jumps away when the value just computed is falsy. */
static int jump_if_no(Fs *fs) {
    Function *f = fs->fn;
    int last = f->code_count - 1;
    if (last >= 0 && fs->last_label != f->code_count) {
        uint32_t op = f->code[last] & 0xFF;
        /* Comparisons have operand 0, unlike a stray extra word that looks
         * like one; those are ruled out by who calls us. */
        if (op >= OP_EQ && op <= OP_GE && f->code[last] == op) {
            f->code[last] = op - OP_EQ + OP_JUMP_NOT_EQ;
            return last;
        }
    }
    return emit(fs, OP_JUMP_IF_NO, 0);
}

static int condition(Fs *fs, Node *n) {
    expr(fs, n);
    /* Only merge when the last thing emitted really is a comparison. */
    if (n->type != N_COMPARE || n->list.count != 2) return emit(fs, OP_JUMP_IF_NO, 0);
    return jump_if_no(fs);
}

static void list_items(Fs *fs, NodeList *l) {
    int waiting = 0;
    bool made = false;
    for (int i = 0; i < l->count; i++) {
        Node *item = l->items[i];
        if (item->type == N_NAMED) continue;
        if (item->type == N_SPREAD || waiting == MAX_ARGS) {
            emit(fs, made ? OP_LIST_MORE : OP_LIST, waiting);
            made = true;
            waiting = 0;
        }
        if (item->type == N_SPREAD) {
            expr(fs, item->a);
            at(fs, item);
            emit(fs, OP_LIST_SPREAD, 0);
        } else {
            expr(fs, item);
            waiting++;
        }
    }
    if (waiting || !made) emit(fs, made ? OP_LIST_MORE : OP_LIST, waiting);
}

static void call(Fs *fs, Node *n) {
    Node *callee = n->a;
    if (callee->type == N_SUPER) {
        bool has_parent = false;
        if (!in_method(fs, &has_parent)) ERROR(callee, "`super` only means something inside a class's functions.");
        if (!has_parent) ERROR(callee, "This class has no parent, so there is no `super`.");
        Node self = *callee;
        self.type = N_NAME;
        self.name = vm.s_self;
        get_name(fs, &self);
    }
    if (n->op) {
        /* Named values or spreads: collect a list and a map. */
        if (callee->type == N_SUPER) emit(fs, OP_GET_SUPER, constant(fs, OBJ(callee->name)));
        else expr(fs, callee);
        list_items(fs, &n->list);
        bool named = false;
        for (int i = 0; i < n->list.count; i++) {
            Node *item = n->list.items[i];
            if (item->type != N_NAMED) continue;
            if (!named) emit(fs, OP_MAP, 0);
            named = true;
            expr(fs, item->a);
            at(fs, item);
            emit(fs, OP_NAMED, constant(fs, OBJ(item->name)));
        }
        at(fs, n);
        if (!named) emit(fs, OP_NONE, 0);
        emit(fs, OP_CALL_EX, 0);
        return;
    }
    if (callee->type == N_ATTR) expr(fs, callee->a);
    else if (callee->type != N_SUPER) expr(fs, callee);
    for (int i = 0; i < n->list.count; i++) expr(fs, n->list.items[i]);
    if (callee->type == N_ATTR) {
        at(fs, callee);
        emit(fs, OP_INVOKE, constant(fs, OBJ(callee->name)));
        emit_word(fs, (uint32_t)n->list.count);
        emit_word(fs, (uint32_t)cache(fs));
    } else if (callee->type == N_SUPER) {
        at(fs, callee);
        emit(fs, OP_SUPER, constant(fs, OBJ(callee->name)));
        emit_word(fs, (uint32_t)n->list.count);
    } else {
        at(fs, n);
        emit(fs, OP_CALL, n->list.count);
    }
}

static void expr(Fs *fs, Node *n) {
    at(fs, n);
    switch (n->type) {
    case N_CONST:
        emit_const(fs, n->value);
        break;
    case N_INTERP: {
        int waiting = 0;
        for (int i = 0; i < n->list.count; i++) {
            expr(fs, n->list.items[i]);
            if (++waiting == MAX_ARGS) {
                emit(fs, OP_INTERP, waiting);
                waiting = 1;
            }
        }
        at(fs, n);
        emit(fs, OP_INTERP, waiting);
        break;
    }
    case N_NAME:
        get_name(fs, n);
        break;
    case N_LIST:
        list_items(fs, &n->list);
        break;
    case N_MAP: {
        int waiting = 0;
        bool made = false;
        for (int i = 0; i < n->list.count; i++) {
            if (waiting == MAX_ARGS / 2) {
                emit(fs, made ? OP_MAP_MORE : OP_MAP, waiting);
                made = true;
                waiting = 0;
            }
            expr(fs, n->list.items[i]);
            expr(fs, n->list2.items[i]);
            waiting++;
        }
        at(fs, n);
        if (waiting || !made) emit(fs, made ? OP_MAP_MORE : OP_MAP, waiting);
        break;
    }
    case N_BINARY:
        expr(fs, n->a);
        operate(fs, n, n->op, n->b);
        break;
    case N_AND:
    case N_OR: {
        expr(fs, n->a);
        int skip = emit(fs, n->type == N_AND ? OP_JUMP_NO_KEEP : OP_JUMP_YES_KEEP, 0);
        expr(fs, n->b);
        patch(fs, skip);
        break;
    }
    case N_NOT:
        expr(fs, n->a);
        emit(fs, OP_NOT, 0);
        break;
    case N_NEG:
        expr(fs, n->a);
        at(fs, n);
        emit(fs, OP_NEG, 0);
        break;
    case N_COMPARE:
        comparison(fs, n);
        break;
    case N_RANGE:
        expr(fs, n->a);
        expr(fs, n->b);
        if (n->c) expr(fs, n->c);
        at(fs, n);
        emit(fs, OP_RANGE, n->c ? 1 : 0);
        break;
    case N_CALL:
        call(fs, n);
        break;
    case N_ATTR:
        expr(fs, n->a);
        at(fs, n);
        emit(fs, OP_GET_ATTR, constant(fs, OBJ(n->name)));
        emit_word(fs, (uint32_t)cache(fs));
        break;
    case N_INDEX:
        expr(fs, n->a);
        expr(fs, n->b);
        at(fs, n);
        emit(fs, OP_GET_INDEX, 0);
        break;
    case N_TERNARY: {
        int otherwise = condition(fs, n->a);
        expr(fs, n->b);
        int done = emit(fs, OP_JUMP, 0);
        patch(fs, otherwise);
        expr(fs, n->c);
        patch(fs, done);
        break;
    }
    case N_LAMBDA:
        function(fs, n->fn, false, n);
        break;
    default:
        ERROR(n, "I don't understand this here.");
    }
}

/* -------------------------------------------------------------- statements */

static int hidden_local(Fs *fs, int count) {
    int first = fs->local_count;
    while (count--) add_local(fs, NULL);
    return first;
}

/* Runs the `finally` parts between here and `until`, for return and stop. */
static void leave_tries(Fs *fs, Try *until) {
    Try *saved = fs->tries;
    for (Try *t = saved; t != until; t = t->outer) {
        if (t->active) emit(fs, OP_POP_TRY, 0);
        fs->tries = t->outer;
        if (t->after) body(fs, t->after);
    }
    fs->tries = saved;
}

static bool must_run_finally(Fs *fs) {
    for (Try *t = fs->tries; t; t = t->outer)
        if (t->after) return true;
    return false;
}

static void begin_loop(Fs *fs, Loop *l, int start) {
    memset(l, 0, sizeof *l);
    l->outer = fs->loop;
    l->tries = fs->tries;
    l->start = start;
    fs->loop = l;
}

static void add_stop(Fs *fs, int jump) {
    Loop *l = fs->loop;
    if (l->stop_count == l->stop_cap) l->stops = grow(fs, l->stops, l->stop_count, &l->stop_cap, sizeof(int));
    l->stops[l->stop_count++] = jump;
}

static void end_loop(Fs *fs) {
    Loop *l = fs->loop;
    emit(fs, OP_LOOP, l->start);
    for (int i = 0; i < l->stop_count; i++) patch(fs, l->stops[i]);
    fs->loop = l->outer;
}

static void store(Fs *fs, Node *target) {
    /* The value is on the stack. */
    if (target->type == N_NAME) {
        at(fs, target);
        set_name(fs, target->name);
    } else if (target->type == N_ATTR) {
        expr(fs, target->a);
        at(fs, target);
        emit(fs, OP_SWAP, 0);
        emit(fs, OP_SET_ATTR, constant(fs, OBJ(target->name)));
        emit_word(fs, (uint32_t)cache(fs));
    } else {
        expr(fs, target->a);
        expr(fs, target->b);
        at(fs, target);
        emit(fs, OP_ROT, 0);
        emit(fs, OP_SET_INDEX, 0);
    }
}

static void assign(Fs *fs, Node *n) {
    NodeList *targets = &n->list;
    if (targets->count == 1) {
        Node *t = targets->items[0];
        if (t->type == N_ATTR) {
            expr(fs, t->a);
            expr(fs, n->a);
            at(fs, t);
            emit(fs, OP_SET_ATTR, constant(fs, OBJ(t->name)));
            emit_word(fs, (uint32_t)cache(fs));
        } else if (t->type == N_INDEX) {
            expr(fs, t->a);
            expr(fs, t->b);
            expr(fs, n->a);
            at(fs, t);
            emit(fs, OP_SET_INDEX, 0);
        } else {
            expr(fs, n->a);
            store(fs, t);
        }
        return;
    }
    /* a, b = b, a needs no list in between. */
    bool direct = n->a->type == N_LIST && n->a->list.count == targets->count && targets->count <= MAX_ARGS;
    for (int i = 0; direct && i < targets->count; i++) direct = targets->items[i]->type == N_NAME;
    if (direct) {
        for (int i = 0; i < targets->count; i++) expr(fs, n->a->list.items[i]);
        for (int i = targets->count - 1; i >= 0; i--) store(fs, targets->items[i]);
        return;
    }
    if (targets->count > MAX_ARGS) ERROR(n, "This stores too many values at once.");
    expr(fs, n->a);
    at(fs, n);
    emit(fs, OP_UNPACK, targets->count);
    for (int i = 0; i < targets->count; i++) store(fs, targets->items[i]);
}

static void augment(Fs *fs, Node *n) {
    Node *t = n->a;
    if (t->type == N_NAME) {
        int index;
        Place place = resolve(fs, t->name, &index);
        if (place == NOWHERE) unknown_name(fs, t);
        if (fs->parent && place != AT_LOCAL && !is_outer(fs, t->name))
            ERROR(t, "\"%s\" was made outside this function. To change it here, put this line at the top of the function: outer %s",
                  t->name->data, t->name->data);
        get_name(fs, t);
        operate(fs, n, n->op, n->b);
        set_name(fs, t->name);
    } else if (t->type == N_ATTR) {
        expr(fs, t->a);
        emit(fs, OP_DUP, 0);
        at(fs, t);
        emit(fs, OP_GET_ATTR, constant(fs, OBJ(t->name)));
        emit_word(fs, (uint32_t)cache(fs));
        operate(fs, n, n->op, n->b);
        at(fs, t);
        emit(fs, OP_SET_ATTR, constant(fs, OBJ(t->name)));
        emit_word(fs, (uint32_t)cache(fs));
    } else {
        expr(fs, t->a);
        expr(fs, t->b);
        emit(fs, OP_DUP2, 0);
        at(fs, t);
        emit(fs, OP_GET_INDEX, 0);
        operate(fs, n, n->op, n->b);
        at(fs, t);
        emit(fs, OP_SET_INDEX, 0);
    }
}

static void try_catch(Fs *fs, Node *n) {
    Try with_finally = {.outer = fs->tries, .active = true, .after = n->b};
    int unwind = 0;
    if (n->b) {
        unwind = emit(fs, OP_TRY, 0);
        fs->tries = &with_finally;
    }
    if (n->list.count) {
        Try with_catch = {.outer = fs->tries, .active = true};
        int handler = emit(fs, OP_TRY, 0);
        fs->tries = &with_catch;
        body(fs, n->a);
        fs->tries = with_catch.outer;
        emit(fs, OP_POP_TRY, 0);
        int *done = arena_alloc(fs->u->arena, sizeof(int) * (size_t)(n->list.count + 1));
        int done_count = 0;
        done[done_count++] = emit(fs, OP_JUMP, 0);
        patch(fs, handler);
        bool all = false; /* the last `catch` takes everything */
        for (int i = 0; i < n->list.count; i++) {
            Node *c = n->list.items[i];
            int next = -1;
            if (all) ERROR(c, "The `catch` above already catches everything, so this one can never run.");
            at(fs, c);
            if (c->a) {
                emit(fs, OP_DUP, 0);
                expr(fs, c->a);
                at(fs, c);
                emit(fs, OP_IS, 0);
                next = emit(fs, OP_JUMP_IF_NO, 0);
            } else {
                all = true;
            }
            if (c->name) set_name(fs, c->name);
            else emit(fs, OP_POP, 0);
            body(fs, c->b);
            done[done_count++] = emit(fs, OP_JUMP, 0);
            if (next >= 0) patch(fs, next);
        }
        if (!all) emit(fs, OP_FAIL, 0); /* nobody wanted it: keep failing */
        for (int i = 0; i < done_count; i++) patch(fs, done[i]);
    } else {
        body(fs, n->a);
    }
    if (n->b) {
        fs->tries = with_finally.outer;
        emit(fs, OP_POP_TRY, 0);
        body(fs, n->b);
        int done = emit(fs, OP_JUMP, 0);
        patch(fs, unwind);
        int saved = hidden_local(fs, 1);
        emit(fs, OP_SET_LOCAL, saved);
        body(fs, n->b);
        emit(fs, OP_GET_LOCAL, saved);
        emit(fs, OP_FAIL, 0);
        patch(fs, done);
    }
}

static void methods(Fs *fs, Node *n, bool has_parent) {
    for (int i = 0; i < n->list.count; i++) {
        Node *fn = n->list.items[i];
        function(fs, fn->fn, has_parent, fn);
        emit(fs, OP_METHOD, constant(fs, OBJ(fn->name)));
    }
}

static void class_statement(Fs *fs, Node *n) {
    if (n->a) expr(fs, n->a);
    else emit(fs, OP_NONE, 0);
    at(fs, n->a ? n->a : n);
    emit(fs, OP_CLASS, constant(fs, OBJ(n->name)));
    emit_word(fs, n->op ? 1 : 0);
    if (n->list2.count) {
        /* score = 0 in a class body runs once for every new object. */
        Func *fields = arena_alloc(fs->u->arena, sizeof(Func));
        memset(fields, 0, sizeof *fields);
        fields->name = n->name;
        fields->method = true;
        fields->body = arena_alloc(fs->u->arena, sizeof(Node));
        *fields->body = *n;
        fields->body->type = N_BLOCK;
        fields->body->list = (NodeList){0};
        Node **steps = arena_alloc(fs->u->arena, sizeof(Node *) * (size_t)n->list2.count);
        for (int i = 0; i < n->list2.count; i++) {
            Node *field = n->list2.items[i];
            Node *made = arena_alloc(fs->u->arena, sizeof(Node) * 3);
            made[0] = made[1] = made[2] = *field;
            made[0].type = N_ASSIGN;
            made[0].list.items = arena_alloc(fs->u->arena, sizeof(Node *));
            made[0].list.items[0] = &made[1];
            made[0].list.count = 1;
            made[1].type = N_ATTR;
            made[1].a = &made[2];
            made[2].type = N_NAME;
            made[2].name = vm.s_self;
            steps[i] = made;
        }
        fields->body->list.items = steps;
        fields->body->list.count = n->list2.count;
        function(fs, fields, n->a != NULL, n);
        emit(fs, OP_FIELDS, 0);
    }
    methods(fs, n, n->a != NULL);
    at(fs, n);
    set_name(fs, n->name);
}

static void stmt(Fs *fs, Node *n) {
    at(fs, n);
    switch (n->type) {
    case N_SAY:
        if (n->list.count > MAX_ARGS) ERROR(n, "This says too many things at once. Split it up.");
        for (int i = 0; i < n->list.count; i++) expr(fs, n->list.items[i]);
        at(fs, n);
        emit(fs, OP_SAY, n->list.count);
        break;
    case N_EXPR:
        if (n->op) ERROR(n->a, "This compares two values but doesn't use the answer. To store a value, use one =");
        if (n->a->type == N_NAME) {
            int index;
            if (resolve(fs, n->a->name, &index) == NOWHERE) unknown_name(fs, n->a);
            ERROR(n->a, "This line does nothing. To run a function, add brackets: %s()  To show a value: say %s", n->a->name->data, n->a->name->data);
        }
        if (n->a->type == N_ATTR)
            ERROR(n->a, "This line does nothing. To run a function, add brackets after \"%s\": %s()", n->a->name->data, n->a->name->data);
        expr(fs, n->a);
        emit(fs, OP_POP, 0);
        break;
    case N_ASSIGN: assign(fs, n); break;
    case N_AUGMENT: augment(fs, n); break;
    case N_APPEND: {
        Node list = *n;
        list.type = N_NAME;
        get_name(fs, &list);
        expr(fs, n->a);
        emit(fs, OP_APPEND, 0);
        break;
    }
    case N_IF: {
        int otherwise = condition(fs, n->a);
        body(fs, n->b);
        if (n->c) {
            int done = emit(fs, OP_JUMP, 0);
            patch(fs, otherwise);
            stmt(fs, n->c);
            patch(fs, done);
        } else {
            patch(fs, otherwise);
        }
        break;
    }
    case N_WHILE: {
        Loop l;
        begin_loop(fs, &l, here(fs));
        add_stop(fs, condition(fs, n->a));
        body(fs, n->b);
        end_loop(fs);
        break;
    }
    case N_REPEAT: {
        Loop l;
        if (n->a) {
            expr(fs, n->a);
            at(fs, n->a);
            int counter = hidden_local(fs, 1);
            emit(fs, OP_REPEAT_PREP, counter);
            begin_loop(fs, &l, here(fs));
            emit(fs, OP_REPEAT_NEXT, counter);
            int exit = emit_word(fs, 0);
            body(fs, n->b);
            end_loop(fs);
            patch_word(fs, exit);
        } else {
            begin_loop(fs, &l, here(fs));
            body(fs, n->b);
            end_loop(fs);
        }
        break;
    }
    case N_FOR: {
        Loop l;
        expr(fs, n->a);
        at(fs, n->a);
        int state = hidden_local(fs, 3);
        emit(fs, OP_FOR_PREP, state);
        begin_loop(fs, &l, here(fs));
        emit(fs, n->name2 ? OP_FOR_NEXT2 : OP_FOR_NEXT, state);
        int exit = emit_word(fs, 0);
        if (n->name2) set_name(fs, n->name2);
        set_name(fs, n->name);
        body(fs, n->b);
        at(fs, n);
        end_loop(fs);
        patch_word(fs, exit);
        break;
    }
    case N_FN:
        function(fs, n->fn, false, n);
        set_name(fs, n->name);
        break;
    case N_CLASS: class_statement(fs, n); break;
    case N_EXTEND:
        expr(fs, n->a);
        emit(fs, OP_CHECK_CLASS, 0);
        methods(fs, n, false);
        emit(fs, OP_POP, 0);
        break;
    case N_RETURN:
        if (!fs->parent) ERROR(n, "`return` only works inside a function.");
        if (n->a) {
            if (fs->fn->is_init) ERROR(n, "`init` sets up a new object, so it can't return a value.");
            expr(fs, n->a);
        } else {
            emit(fs, OP_NONE, 0);
        }
        if (must_run_finally(fs)) {
            int saved = hidden_local(fs, 1);
            emit(fs, OP_SET_LOCAL, saved);
            leave_tries(fs, NULL);
            emit(fs, OP_GET_LOCAL, saved);
        } else {
            leave_tries(fs, NULL);
        }
        at(fs, n);
        emit(fs, OP_RETURN, 0);
        break;
    case N_STOP:
        if (!fs->loop) ERROR(n, "`stop` only works inside a loop (for, while or repeat).");
        leave_tries(fs, fs->loop->tries);
        add_stop(fs, emit(fs, OP_JUMP, 0));
        break;
    case N_SKIP:
        if (!fs->loop) ERROR(n, "`skip` only works inside a loop (for, while or repeat).");
        leave_tries(fs, fs->loop->tries);
        emit(fs, OP_LOOP, fs->loop->start);
        break;
    case N_PASS: break;
    case N_FAIL:
        expr(fs, n->a);
        at(fs, n);
        emit(fs, OP_FAIL, 0);
        break;
    case N_TRY: try_catch(fs, n); break;
    case N_USE:
        emit(fs, OP_USE, constant(fs, OBJ(n->name)));
        if (!n->list.count) {
            set_name(fs, n->name2);
            break;
        }
        for (int i = 0; i < n->list.count; i++) {
            Node *part = n->list.items[i];
            emit(fs, OP_DUP, 0);
            at(fs, part);
            emit(fs, OP_GET_ATTR, constant(fs, OBJ(part->name)));
            emit_word(fs, (uint32_t)cache(fs));
            set_name(fs, part->name2);
        }
        emit(fs, OP_POP, 0);
        break;
    case N_OUTER:
        if (!fs->parent) ERROR(n, "`outer` only works inside a function.");
        for (int i = 0; i < n->list.count; i++) {
            Node *name = n->list.items[i];
            int index;
            Place place = resolve(fs, name->name, &index);
            if (place == NOWHERE || place == AT_BUILTIN)
                ERROR(name, "There is no \"%s\" outside this function. Make it first, above the function.", name->name->data);
        }
        break;
    case N_BLOCK: body(fs, n); break;
    default: ERROR(n, "I don't understand this here.");
    }
}

static void body(Fs *fs, Node *n) {
    for (int i = 0; i < n->list.count; i++) stmt(fs, n->list.items[i]);
}

/* ----------------------------------------------------------------- modules */

/* Windows line endings would otherwise end up inside multi-line text. */
static Text *plain_lines(const char *source) {
    Buffer b = {0};
    for (const char *s = source; *s; s++)
        if (!(s[0] == '\r' && s[1] == '\n')) buf_char(&b, *s);
    return buf_text(&b);
}

static bool start(Unit *u, Arena *arena, Module *m, const char *source) {
    memset(u, 0, sizeof *u);
    u->module = m;
    u->arena = arena;
    m->source = plain_lines(source);
    if (utf8_valid(m->source->data, m->source->len)) return true;
    raise_syntax(m, 1, 1, 1, "This file isn't plain UTF-8 text, so I can't read it.");
    return false;
}

Function *compile(Module *m, const char *source, bool echo) {
    Arena arena = {0};
    Unit u;
    if (!start(&u, &arena, m, source)) return NULL;
    if (setjmp(u.failed)) {
        arena_free(&arena);
        return NULL;
    }
    Node *program = parse(&u, m->source->data);
    Fs *fs = arena_alloc(&arena, sizeof(Fs));
    open_function(fs, NULL, &u, m->name);
    add_local(fs, NULL);
    collect(fs, program, false);
    for (int i = 0; i < program->list.count; i++) {
        Node *n = program->list.items[i];
        if (echo && i == program->list.count - 1 && n->type == N_EXPR) {
            expr(fs, n->a);
            emit(fs, OP_RETURN, 0);
        } else {
            stmt(fs, n);
        }
    }
    close_function(fs);
    Function *f = fs->fn;
    arena_free(&arena);
    return f;
}

static void find_uses(Node *n, List *out) {
    if (!n) return;
    if (n->type == N_USE) list_add(out, OBJ(n->name));
    if (n->type == N_FN) find_uses(n->fn->body, out);
    if (n->type >= N_SAY) {
        find_uses(n->a, out);
        find_uses(n->b, out);
        find_uses(n->c, out);
        if (n->type != N_USE)
            for (int i = 0; i < n->list.count; i++) find_uses(n->list.items[i], out);
    }
}

/* Lists the modules a program uses, for `boa build`. */
bool scan_uses(Module *m, const char *source, List *out) {
    Arena arena = {0};
    Unit u;
    if (!start(&u, &arena, m, source)) return false;
    if (setjmp(u.failed)) {
        arena_free(&arena);
        return false;
    }
    find_uses(parse(&u, m->source->data), out);
    arena_free(&arena);
    return true;
}
