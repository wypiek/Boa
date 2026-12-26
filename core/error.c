/* error.c - raising errors and explaining them kindly. */
#include "boa.h"

#include <stdlib.h>
#include <string.h>

bool raise_value(Value v) {
    vm.error = v;
    return false;
}

static Instance *make_error(const char *kind, Text *message) {
    Value cls = UNSET;
    if (vm.builtins) module_get(vm.builtins, text_intern_c(kind), &cls);
    if (!IS_CLASS(cls)) {
        /* Only possible while the prelude itself is still loading. */
        fprintf(stderr, "Boa could not start: %s\n", message->data);
        exit(70);
    }
    Instance *e = instance_new(AS_CLASS(cls));
    instance_set(e, vm.s_message, OBJ(message));
    return e;
}

bool (raise_error)(const char *kind, const char *fmt, ...) {
    char small[1024];
    va_list args;
    va_start(args, fmt);
    int n = vsnprintf(small, sizeof small, fmt, args);
    va_end(args);
    if (n >= (int)sizeof small) {
        /* Cut long messages at a character boundary. */
        n = (int)sizeof small - 1;
        while (n > 0 && ((unsigned char)small[n] & 0xC0) == 0x80) n--;
        small[n] = 0;
    }
    return raise_value(OBJ(make_error(kind, text_from(small))));
}

static Text *source_line(Module *m, int line) {
    if (!m || !m->source) return NULL;
    const char *s = m->source->data;
    for (int i = 1; i < line; i++) {
        s = strchr(s, '\n');
        if (!s) return NULL;
        s++;
    }
    int len = (int)strcspn(s, "\r\n");
    return text_new(s, len);
}

static void set_place(Instance *e, Module *m, int line, int col, int len) {
    instance_set(e, vm.s_line, INT(line));
    instance_set(e, vm.s_column, INT(col));
    instance_set(e, vm.s_width, INT(len));
    instance_set(e, vm.s_file, m->path ? OBJ(m->path) : OBJ(m->name));
    Text *source = source_line(m, line);
    instance_set(e, vm.s_source, source ? OBJ(source) : NONE);
}

void raise_syntax(Module *m, int line, int col, int len, const char *message) {
    Instance *e = make_error("SyntaxError", text_from(message));
    set_place(e, m, line, col, len);
    instance_set(e, vm.s_trace, OBJ(list_new(0)));
    raise_value(OBJ(e));
}

/* Errors raised inside the standard library are reported at the line of the
 * user's program that called it. BOA_DEBUG=1 shows the real place. */
void error_locate(void) {
    Value v;
    if (!IS_INSTANCE(vm.error)) return;
    Instance *e = AS_INSTANCE(vm.error);
    if (instance_get(e, vm.s_line, &v) && !IS_NONE(v)) return;

    bool show_lib = getenv("BOA_DEBUG") != NULL;
    bool any_user = show_lib;
    for (int i = 0; i < vm.frame_count && !any_user; i++) any_user = !vm.frames[i].closure->fn->module->is_lib;

    List *trace = list_new(0);
    for (int i = vm.frame_count - 1; i >= 0; i--) {
        Function *fn = vm.frames[i].closure->fn;
        if (any_user && !show_lib && fn->module->is_lib) continue;
        Pos p = fn->pos[vm.frames[i].ip - fn->code - 1];
        if (trace->count == 0) set_place(e, fn->module, p.line, p.col, p.len);
        Buffer b = {0};
        buf_printf(&b, "line %d in %s", p.line, fn->name->data);
        if (fn->module->path) buf_printf(&b, " (%s)", fn->module->path->data);
        list_add(trace, OBJ(buf_text(&b)));
    }
    instance_set(e, vm.s_trace, OBJ(trace));
}

static bool int_field(Instance *e, Text *name, int *out) {
    Value v;
    if (!instance_get(e, name, &v) || !IS_INT(v)) return false;
    *out = (int)v.as.i;
    return true;
}

void report_error(void) {
    fflush(stdout);
    Value error = vm.error;
    vm.error = UNSET;
    if (!IS_INSTANCE(error)) return;
    Instance *e = AS_INSTANCE(error);

    Text *message = value_text(error);
    if (!message) {
        vm.error = UNSET;
        message = text_from("(the error's own text() method failed)");
    }
    Value file = NONE, source = NONE, trace = NONE;
    int line = 0, col = 1, width = 1;
    instance_get(e, vm.s_file, &file);
    instance_get(e, vm.s_source, &source);
    instance_get(e, vm.s_trace, &trace);
    int_field(e, vm.s_column, &col);
    int_field(e, vm.s_width, &width);

    if (int_field(e, vm.s_line, &line)) {
        fprintf(stderr, "\nThere's a problem in %s on line %d:\n\n", IS_TEXT(file) ? AS_TEXT(file)->data : "your program", line);
        if (IS_TEXT(source)) {
            Text *s = AS_TEXT(source);
            fprintf(stderr, "  %4d | %s\n       | ", line, s->data);
            int at = 0;
            for (int i = 1; i < col && at < s->len; i++) {
                fputc(s->data[at] == '\t' ? '\t' : ' ', stderr);
                at += utf8_length((unsigned char)s->data[at]);
            }
            int left = 0;
            for (int i = at; i < s->len; i++)
                if (((unsigned char)s->data[i] & 0xC0) != 0x80) left++;
            if (width > left) width = left;
            for (int i = 0; i < (width < 1 ? 1 : width); i++) fputc('^', stderr);
            fputs("\n", stderr);
        }
    }
    fprintf(stderr, "\n%s", message->data);
    const char *kind = e->cls->name->data;
    if (strcmp(kind, "Error") != 0 && strcmp(kind, "SyntaxError") != 0) fprintf(stderr, "  (%s)", kind);
    fputs("\n", stderr);

    if (IS_LIST(trace) && AS_LIST(trace)->count > 1) {
        List *t = AS_LIST(trace);
        fputs("\nHow the program got there:\n", stderr);
        for (int i = t->count - 1; i >= 0; i--) {
            if (t->count > 12 && i == t->count - 6) {
                fprintf(stderr, "  ... %d more ...\n", t->count - 10);
                i = 4;
            }
            fprintf(stderr, "  %s\n", AS_TEXT(t->items[i])->data);
        }
    }
    fputs("\n", stderr);
}

/* ------------------------------------------------------------- suggestions */

static int distance(const char *a, int n, const char *b, int m) {
    int prev2[40], prev[40], row[40];
    if (n > 38 || m > 38) return 99;
    for (int j = 0; j <= m; j++) prev[j] = j;
    for (int i = 1; i <= n; i++) {
        row[0] = i;
        for (int j = 1; j <= m; j++) {
            char x = a[i - 1], y = b[j - 1];
            int cost = x == y ? 0 : 1;
            int best = prev[j - 1] + cost;
            if (prev[j] + 1 < best) best = prev[j] + 1;
            if (row[j - 1] + 1 < best) best = row[j - 1] + 1;
            if (i > 1 && j > 1 && x == b[j - 2] && a[i - 2] == y && prev2[j - 2] + 1 < best) best = prev2[j - 2] + 1;
            row[j] = best;
        }
        memcpy(prev2, prev, sizeof prev);
        memcpy(prev, row, sizeof row);
    }
    return prev[m];
}

const char *suggest(Table **tables, int count, const char *name, int len) {
    const char *best = NULL;
    int best_distance = len <= 2 ? 1 : len <= 5 ? 2 : 3;
    for (int t = 0; t < count; t++) {
        for (int i = 0; i < tables[t]->used; i++) {
            Value key = tables[t]->entries[i].key;
            if (!IS_TEXT(key) || AS_TEXT(key)->data[0] == '_' || AS_TEXT(key)->data[0] == '%') continue;
            int d = distance(name, len, AS_TEXT(key)->data, AS_TEXT(key)->len);
            if (d < best_distance && d < len) {
                best_distance = d;
                best = AS_TEXT(key)->data;
            }
        }
    }
    return best;
}

/* Words people bring from other languages, and what Boa says instead. */
const char *foreign_hint(const char *name, int len) {
    static const char *const hints[][2] = {
        {"print", "To show something in Boa, use `say`: say \"Hello\""},
        {"println", "To show something in Boa, use `say`: say \"Hello\""},
        {"echo", "To show something in Boa, use `say`: say \"Hello\""},
        {"out", "To show something in Boa, use `say`: say \"Hello\""},
        {"input", "To ask a question in Boa, use `ask`: name = ask \"What's your name? \""},
        {"def", "Functions in Boa start with `fn`: fn greet(name)"},
        {"function", "Functions in Boa start with `fn`: fn greet(name)"},
        {"func", "Functions in Boa start with `fn`: fn greet(name)"},
        {"fun", "Functions in Boa start with `fn`: fn greet(name)"},
        {"lambda", "Short functions in Boa look like this: x => x * 2"},
        {"cls", "Classes in Boa start with `class`: class Dog"},
        {"elif", "In Boa that's written `else if`."},
        {"elsif", "In Boa that's written `else if`."},
        {"elseif", "In Boa that's written `else if`."},
        {"ef", "In Boa that's written `else if`."},
        {"True", "In Boa, true is written `yes`."},
        {"true", "In Boa, true is written `yes`."},
        {"False", "In Boa, false is written `no`."},
        {"false", "In Boa, false is written `no`."},
        {"None", "In Boa that's written `none`."},
        {"null", "In Boa, \"no value\" is written `none`."},
        {"nil", "In Boa, \"no value\" is written `none`."},
        {"undefined", "In Boa, \"no value\" is written `none`."},
        {"import", "To use a library in Boa, write `use`: use math"},
        {"from", "To use part of a library in Boa, write: use math: sqrt"},
        {"include", "To use a library in Boa, write `use`: use math"},
        {"require", "To use a library in Boa, write `use`: use math"},
        {"break", "To leave a loop in Boa, use `stop`."},
        {"continue", "To go to the next round of a loop in Boa, use `skip`."},
        {"raise", "To report an error in Boa, use `fail`: fail \"That didn't work\""},
        {"throw", "To report an error in Boa, use `fail`: fail \"That didn't work\""},
        {"except", "In Boa that's written `catch`: catch err"},
        {"ret", "To give back a value in Boa, use `return`."},
        {"let", "Boa variables need no special word: name = \"Sam\""},
        {"var", "Boa variables need no special word: name = \"Sam\""},
        {"const", "Boa variables need no special word: name = \"Sam\""},
        {"this", "In Boa, an object calls itself `self`."},
        {"new", "Boa needs no `new`: my_dog = Dog(\"Rex\")"},
        {"global", "To change a variable from outside a function, write: outer score"},
        {"nonlocal", "To change a variable from outside a function, write: outer score"},
        {"range", "To count in Boa, write: for i in 1 to 10"},
        {"str", "To turn something into text, use text(...)"},
        {"string", "To turn something into text, use text(...)"},
        {"int", "To turn something into a number, use number(...)"},
        {"float", "To turn something into a number, use number(...)"},
        {"dict", "Boa calls that a map: {name: \"Sam\", age: 12}"},
        {"length", "To find how long something is, use len(...)"},
        {"size", "To find how long something is, use len(...)"},
        {"foreach", "To loop in Boa, write: for item in items"},
        {"loop", "To loop in Boa, use `repeat 10`, `for item in items` or `while x < 10`."},
        {"switch", "Boa uses `if` and `else if` for that."},
        {"match", "Boa uses `if` and `else if` for that."},
        {"async", "Boa programs run one step at a time, so there is no `async`."},
        {"afn", "Boa programs run one step at a time, so there is no `afn`."},
        {"await", "Boa programs run one step at a time, so there is no `await`."},
    };
    for (size_t i = 0; i < sizeof hints / sizeof *hints; i++)
        if ((int)strlen(hints[i][0]) == len && memcmp(hints[i][0], name, (size_t)len) == 0) return hints[i][1];
    return NULL;
}
