/* boa.h - every type and function shared by the Boa interpreter core.
 *
 * The core is deliberately small: it lexes, parses, compiles to bytecode and
 * runs it. Everything that can be written in Boa lives in lib/ instead.
 */
#ifndef BOA_H
#define BOA_H

#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#define BOA_VERSION "1.0.0"

#if defined(__GNUC__) || defined(__clang__)
#define PRINTF_LIKE(f, a) __attribute__((format(printf, f, a)))
#define LIKELY(x) __builtin_expect(!!(x), 1)
#define UNLIKELY(x) __builtin_expect(!!(x), 0)
#else
#define PRINTF_LIKE(f, a)
#define LIKELY(x) (x)
#define UNLIKELY(x) (x)
#endif

/* ------------------------------------------------------------------ values */

typedef struct Obj Obj;

typedef enum {
    V_UNSET, /* "no value yet"; never visible to Boa programs */
    V_NONE,
    V_BOOL,
    V_INT,
    V_FLOAT,
    V_OBJ
} ValueType;

typedef struct {
    ValueType type;
    union {
        bool b;
        int64_t i;
        double f;
        Obj *o;
    } as;
} Value;

typedef enum {
    O_TEXT,
    O_BIG,
    O_LIST,
    O_MAP,
    O_RANGE,
    O_FUNCTION,
    O_CLOSURE,
    O_UPVALUE,
    O_NATIVE,
    O_BOUND,
    O_CLASS,
    O_INSTANCE,
    O_MODULE
} ObjType;

struct Obj {
    uint8_t type;
    uint8_t marked;
    Obj *next;
};

#define UNSET ((Value){.type = V_UNSET})
#define NONE ((Value){.type = V_NONE})
#define BOOL(x) ((Value){.type = V_BOOL, .as.b = (x)})
#define INT(x) ((Value){.type = V_INT, .as.i = (x)})
#define FLOAT(x) ((Value){.type = V_FLOAT, .as.f = (x)})
#define OBJ(x) ((Value){.type = V_OBJ, .as.o = (Obj *)(x)})

#define IS_UNSET(v) ((v).type == V_UNSET)
#define IS_NONE(v) ((v).type == V_NONE)
#define IS_BOOL(v) ((v).type == V_BOOL)
#define IS_INT(v) ((v).type == V_INT)
#define IS_FLOAT(v) ((v).type == V_FLOAT)
#define IS_OBJ(v) ((v).type == V_OBJ)
#define IS_TYPE(v, t) (IS_OBJ(v) && (v).as.o->type == (t))
#define IS_TEXT(v) IS_TYPE(v, O_TEXT)
#define IS_BIG(v) IS_TYPE(v, O_BIG)
#define IS_LIST(v) IS_TYPE(v, O_LIST)
#define IS_MAP(v) IS_TYPE(v, O_MAP)
#define IS_RANGE(v) IS_TYPE(v, O_RANGE)
#define IS_CLOSURE(v) IS_TYPE(v, O_CLOSURE)
#define IS_NATIVE(v) IS_TYPE(v, O_NATIVE)
#define IS_CLASS(v) IS_TYPE(v, O_CLASS)
#define IS_INSTANCE(v) IS_TYPE(v, O_INSTANCE)
#define IS_MODULE(v) IS_TYPE(v, O_MODULE)
#define IS_NUMBER(v) (IS_INT(v) || IS_FLOAT(v) || IS_BIG(v))

#define AS_TEXT(v) ((Text *)(v).as.o)
#define AS_BIG(v) ((Big *)(v).as.o)
#define AS_LIST(v) ((List *)(v).as.o)
#define AS_MAP(v) ((Map *)(v).as.o)
#define AS_RANGE(v) ((Range *)(v).as.o)
#define AS_CLOSURE(v) ((Closure *)(v).as.o)
#define AS_NATIVE(v) ((Native *)(v).as.o)
#define AS_BOUND(v) ((Bound *)(v).as.o)
#define AS_CLASS(v) ((Class *)(v).as.o)
#define AS_INSTANCE(v) ((Instance *)(v).as.o)
#define AS_MODULE(v) ((Module *)(v).as.o)

/* Text is immutable UTF-8. `chars` is the number of characters in it, so
 * text where chars == len is plain ASCII and can be indexed directly. */
typedef struct {
    Obj obj;
    uint32_t hash;
    int len;
    int chars;
    char data[];
} Text;

/* Whole numbers too large for int64: sign and magnitude in base 10^9,
 * least significant digit first. */
typedef struct {
    Obj obj;
    bool negative;
    int count;
    uint32_t digits[];
} Big;

typedef struct {
    Obj obj;
    int count;
    int cap;
    Value *items;
} List;

/* An insertion-ordered hash table. Removed entries keep an UNSET key until
 * the next rebuild. */
typedef struct {
    Value key;
    Value value;
    uint32_t hash;
} Entry;

typedef struct {
    Entry *entries;
    int used;  /* entries written, including removed ones */
    int count; /* live entries */
    int cap;
    int32_t *index;
    int index_cap;
} Table;

typedef struct {
    Obj obj;
    Table table;
} Map;

typedef struct {
    Obj obj;
    int64_t from, to, by; /* `to` is included */
} Range;

typedef struct Class Class;
struct Class {
    Obj obj;
    Text *name;
    Class *parent;
    Table methods;
    Table slots;      /* field name -> slot number, shared by all instances */
    Value fields;     /* hidden function that sets the class's own fields */
    Value make;       /* native constructor, for built-in types */
    bool record;      /* declared as class Name(a, b): compares by value */
};

typedef struct {
    Obj obj;
    Class *cls;
    int count;
    Value *fields;
} Instance;

typedef struct {
    Obj obj;
    Text *name;
    Text *path;
    Text *source;
    Table names; /* name -> position in values */
    Value *values;
    int count;
    int cap;
    bool is_lib; /* part of the standard library */
} Module;

typedef struct {
    int line;
    uint16_t col;
    uint16_t len;
} Pos;

typedef struct {
    Class *cls;
    uint32_t version;
    int slot;
    Value method;
} Cache;

typedef struct {
    Obj obj;
    Text *name;
    Module *module;
    int params;
    int required;
    bool variadic;
    bool is_init;
    int locals;
    Text **local_names; /* one per local, NULL for hidden ones */
    int upvalues;
    uint32_t *code;
    Pos *pos;
    int code_count;
    Value *consts;
    int const_count;
    Cache *caches;
    int cache_count;
} Function;

typedef struct Upvalue {
    Obj obj;
    Value *at;
    Value closed;
    struct Upvalue *next_open;
} Upvalue;

typedef struct {
    Obj obj;
    Function *fn;
    Class *owner; /* class whose method this is, for `super` */
    Upvalue *up[];
} Closure;

/* A function written in C. Optional inputs that were not given arrive as
 * UNSET. For methods, args[-1] is `self`. Returns false after raising. */
typedef bool (*NativeFn)(int argc, Value *args, Value *out);

typedef struct {
    Obj obj;
    Text *name;
    NativeFn fn;
    int min;
    int max; /* -1: any number */
} Native;

typedef struct {
    Obj obj;
    Value self;
    Value method;
} Bound;

/* ---------------------------------------------------------------- the VM */

#define MAX_FRAMES 10000
#define STACK_SIZE (1024 * 1024)
#define STACK_ROOM 16384 /* free slots every call is guaranteed */
#define MAX_ARGS 64      /* values one call or literal pushes at a time */
#define MAX_NESTED_RUNS 150
#define MAX_TEXT (1 << 30)

typedef struct {
    Closure *closure;
    uint32_t *ip;
    Value *slots;
} Frame;

typedef struct {
    int frame;
    uint32_t *target;
    Value *sp;
} Handler;

typedef struct {
    Value *stack;
    Value *sp;
    Frame *frames;
    int frame_count;
    int nested_runs;

    Handler *handlers;
    int handler_count;
    int handler_cap;

    Upvalue *open_upvalues;
    Value error; /* the error being raised, or UNSET */

    Obj *objects;
    size_t allocated;
    size_t next_gc;
    bool gc_stress;
    Obj **gray;
    int gray_count;
    int gray_cap;

    Table interned;
    Table modules; /* path -> module */
    Module *builtins;
    uint32_t class_version;

    Class *t_none, *t_bool, *t_number, *t_text, *t_list, *t_map, *t_range,
        *t_function, *t_class, *t_module;

    /* Names the core looks up often. */
    Text *s_init, *s_text, *s_length, *s_each, *s_has, *s_message, *s_line,
        *s_column, *s_width, *s_file, *s_trace, *s_source, *s_negate, *s_self,
        *s_name;

    int argc;
    char **argv;
    Text *main_path; /* the program being run, for finding its other files */
    Map *bundle;     /* path -> source, in programs made by `boa build` */
} VM;

extern VM vm;

/* --------------------------------------------------------- object.c, gc.c */

void *boa_realloc(void *ptr, size_t old_size, size_t new_size);
Obj *new_object(size_t size, ObjType type);
void free_object(Obj *o);
size_t object_size(Obj *o);
void gc_collect(void);

Text *text_new(const char *data, int len);
Text *text_from(const char *cstr);
Text *text_intern(const char *data, int len);
Text *text_intern_c(const char *cstr);
Text *text_alloc(int len); /* fill data, then call text_finish */
Text *text_finish(Text *t);
int utf8_length(unsigned char first);
int utf8_decode(const char *s, int left, uint32_t *code);
int utf8_encode(uint32_t code, char *out);
bool utf8_valid(const char *s, int len);
int text_offset(Text *t, int char_index); /* character index -> byte offset */

List *list_new(int cap);
void list_add(List *l, Value v);
Map *map_new(void);
Range *range_new(int64_t from, int64_t to, int64_t by);
int64_t range_count(Range *r);
Class *class_new(Text *name, Class *parent);
Value class_method(Class *c, Text *name);
Instance *instance_new(Class *c);
bool instance_get(Instance *in, Text *name, Value *out);
void instance_set(Instance *in, Text *name, Value v);
Module *module_new(Text *name, Text *path);
int module_slot(Module *m, Text *name); /* finds or adds */
bool module_get(Module *m, Text *name, Value *out);
void module_set(Module *m, const char *name, Value v);
Function *function_new(void);
Closure *closure_new(Function *fn);
Native *native_new(const char *name, NativeFn fn, int min, int max);
Bound *bound_new(Value self, Value method);
Class *class_of(Value v);
bool class_is(Class *c, Class *ancestor);

/* A growable byte buffer. */
typedef struct {
    char *data;
    int len;
    int cap;
} Buffer;

void buf_add(Buffer *b, const char *data, int len);
void buf_str(Buffer *b, const char *cstr);
void buf_char(Buffer *b, char c);
void buf_printf(Buffer *b, const char *fmt, ...) PRINTF_LIKE(2, 3);
Text *buf_text(Buffer *b); /* makes a Text and frees the buffer */
void buf_free(Buffer *b);

/* ------------------------------------------------------------------ table.c */

bool table_get(Table *t, Value key, Value *out);
bool table_get_text(Table *t, Text *key, Value *out);
bool table_set(Table *t, Value key, Value value); /* true if key is new */
bool table_remove(Table *t, Value key);
void table_copy(Table *from, Table *to);
void table_free(Table *t);
Text *table_find_text(Table *t, const char *data, int len, uint32_t hash);
uint32_t hash_bytes(const char *data, int len);
bool can_be_key(Value v);
void table_compact(Table *t);

/* ------------------------------------------------------------------ value.c */

bool is_truthy(Value v);
bool value_same(Value a, Value b); /* equality that never runs Boa code */
bool value_equal(Value a, Value b, bool *out);
bool value_less(Value a, Value b, bool *out);
bool value_contains(Value box, Value item, bool *out);
bool value_write(Buffer *b, Value v, bool quoted);
Text *value_text(Value v); /* NULL after raising */
void number_write(Buffer *b, Value v);
bool parse_number(const char *s, int len, Value *out);
const char *type_name(Value v);

/* ------------------------------------------------------------------ number.c */

bool num_add(Value a, Value b, Value *out);
bool num_sub(Value a, Value b, Value *out);
bool num_mul(Value a, Value b, Value *out);
bool num_div(Value a, Value b, Value *out);
bool num_floordiv(Value a, Value b, Value *out);
bool num_mod(Value a, Value b, Value *out);
bool num_pow(Value a, Value b, Value *out);
bool num_neg(Value a, Value *out);
int num_compare(Value a, Value b); /* -1, 0, 1, or 2 when nan is involved */
double num_double(Value v);
Value num_from_double(double d); /* whole number nearest to an integral d */
uint32_t big_hash(Big *b);
void big_write(Buffer *b, Big *big);
Value big_parse(const char *digits, int len, bool negative);

/* ------------------------------------------------------------------ error.c */

bool raise_error(const char *kind, const char *fmt, ...) PRINTF_LIKE(2, 3);
/* Always false; spelling that out lets the C compiler follow along. */
static inline bool always_false(bool b) { return b && false; }
#define raise_error(...) always_false(raise_error(__VA_ARGS__))
bool raise_value(Value v);
void raise_syntax(Module *m, int line, int col, int len, const char *message);
void error_locate(void); /* records where vm.error happened */
void report_error(void); /* prints vm.error to stderr and clears it */
const char *suggest(Table **tables, int count, const char *name, int len);
const char *foreign_hint(const char *name, int len);

/* --------------------------------------------------------- lexer.c, parser.c */

typedef struct Node Node;
typedef struct Arena Arena;

/* --------------------------------------------------------------- compiler.c */

/* Compiles a module. Returns NULL after raising. With `echo`, the value of a
 * final expression becomes the result, which is what the REPL shows. */
Function *compile(Module *m, const char *source, bool echo);
bool scan_uses(Module *m, const char *source, List *out);

/* ------------------------------------------------------------------ vm.c */

void vm_init(int argc, char **argv);
void vm_free(void);
bool vm_call(Value callee, int argc, Value *args, Value *out);
bool vm_invoke(Value self, Text *method, int argc, Value *args, Value *out);
bool vm_run_module(Module *m, const char *source, bool echo, Value *out);
bool get_index(Value box, Value at, Value *out);
bool get_attr(Value v, Text *name, Value *out);
bool whole_number(Value v, int64_t *out);
bool to_list(Value v, List **out); /* may return the list itself */
List *map_keys(Map *m);

/* --------------------------------------------------------- builtins.c, etc. */

void install_types(void);
void install_modules(void);
bool load_prelude(void);
bool vm_use(Module *from, Text *name, Value *out);
bool run_file(const char *path, Value *out);
void define_native(Module *m, const char *name, NativeFn fn, int min, int max);
char *read_file(const char *path, int *len); /* NULL if it cannot be read */

/* Standard library sources compiled into the program by tools/embed.boa. */
typedef struct {
    const char *name;
    const char *source;
} LibFile;
extern const LibFile boa_lib_files[];

#endif
