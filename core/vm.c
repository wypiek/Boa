/* vm.c - the virtual machine that runs bytecode. */
#include "boa.h"
#include "opcodes.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

VM vm;

static bool run(int base, Value *out);
static bool call_value(int argc);

#define PUSH(v) (*vm.sp++ = (v))

/* ---------------------------------------------------------------- upvalues */

static Upvalue *capture(Value *slot) {
    Upvalue **link = &vm.open_upvalues;
    while (*link && (*link)->at > slot) link = &(*link)->next_open;
    if (*link && (*link)->at == slot) return *link;
    Upvalue *u = (Upvalue *)new_object(sizeof(Upvalue), O_UPVALUE);
    u->at = slot;
    u->closed = NONE;
    u->next_open = *link;
    *link = u;
    return u;
}

static void close_upvalues(Value *from) {
    while (vm.open_upvalues && vm.open_upvalues->at >= from) {
        Upvalue *u = vm.open_upvalues;
        u->closed = *u->at;
        u->at = &u->closed;
        vm.open_upvalues = u->next_open;
    }
}

/* ----------------------------------------------------------------- calling */

static void write_signature(Buffer *b, Closure *c) {
    Function *f = c->fn;
    Text *name = f->is_init && c->owner ? c->owner->name : f->name;
    buf_add(b, name->data, name->len);
    buf_char(b, '(');
    for (int i = 0; i < f->params; i++) {
        if (i) buf_str(b, ", ");
        Text *p = f->local_names[i + 1];
        buf_str(b, p ? p->data : "?");
        if (f->variadic && i == f->params - 1) buf_str(b, "...");
    }
    buf_char(b, ')');
}

static const char *plural(int n) { return n == 1 ? "" : "s"; }

static bool wrong_count(Closure *c, int argc) {
    Function *f = c->fn;
    Buffer b = {0};
    write_signature(&b, c);
    buf_char(&b, 0);
    if (f->params == 0)
        raise_error("TypeError", "%s doesn't take any values, but it was given %d.", b.data, argc);
    else if (f->variadic)
        raise_error("TypeError", "%s needs at least %d value%s, but it was given %d.", b.data, f->required, plural(f->required), argc);
    else if (f->required == f->params)
        raise_error("TypeError", "%s needs %d value%s, but it was given %d.", b.data, f->params, plural(f->params), argc);
    else
        raise_error("TypeError", "%s takes %d to %d values, but it was given %d.", b.data, f->required, f->params, argc);
    buf_free(&b);
    return false;
}

static bool call_closure(Closure *c, int argc) {
    Function *f = c->fn;
    if (UNLIKELY(argc < f->required || (argc > f->params && !f->variadic))) return wrong_count(c, argc);
    if (UNLIKELY(vm.frame_count == MAX_FRAMES || vm.sp + f->locals + STACK_ROOM > vm.stack + STACK_SIZE))
        return raise_error("RecursionError", "%s keeps calling itself and never finishes. Check that it has a way to stop.", f->name->data);
    Value *slots = vm.sp - argc - 1;
    if (f->variadic) {
        int first = f->params - 1;
        List *rest = list_new(argc > first ? argc - first : 0);
        for (int i = first; i < argc; i++) list_add(rest, slots[1 + i]);
        if (argc > first) {
            slots[f->params] = OBJ(rest);
        } else {
            for (int i = argc; i < first; i++) slots[1 + i] = UNSET;
            slots[f->params] = OBJ(rest);
        }
        argc = f->params;
    }
    for (Value *v = slots + argc + 1, *end = slots + f->locals; v < end; v++) *v = UNSET;
    vm.sp = slots + f->locals;
    Frame *frame = &vm.frames[vm.frame_count++];
    frame->closure = c;
    frame->ip = f->code;
    frame->slots = slots;
    return true;
}

static bool call_native(Native *n, int argc) {
    if (UNLIKELY(argc < n->min || (n->max >= 0 && argc > n->max))) {
        if (n->max == 0) return raise_error("TypeError", "%s() doesn't take any values, but it was given %d.", n->name->data, argc);
        if (n->min == n->max) return raise_error("TypeError", "%s() needs %d value%s, but it was given %d.", n->name->data, n->min, plural(n->min), argc);
        if (n->max < 0) return raise_error("TypeError", "%s() needs at least %d value%s, but it was given %d.", n->name->data, n->min, plural(n->min), argc);
        return raise_error("TypeError", "%s() takes %d to %d values, but it was given %d.", n->name->data, n->min, n->max, argc);
    }
    Value *args = vm.sp - argc;
    for (int i = argc; i < n->max; i++) PUSH(UNSET);
    Value out = NONE;
    if (!n->fn(argc, args, &out)) return false;
    vm.sp = args - 1;
    PUSH(out);
    return true;
}

static bool set_fields(Class *c, Value self) {
    Value ignored;
    if (c->parent && !set_fields(c->parent, self)) return false;
    if (IS_UNSET(c->fields)) return true;
    Value bound = OBJ(bound_new(self, c->fields));
    return vm_call(bound, 0, NULL, &ignored);
}

static bool make_instance(Class *c, int argc) {
    if (!IS_UNSET(c->make)) return call_native(AS_NATIVE(c->make), argc);
    if (c == vm.t_none || c == vm.t_range || c == vm.t_function || c == vm.t_class || c == vm.t_module)
        return raise_error("TypeError", "You can't make a new %s this way.", c->name->data);
    Value self = OBJ(instance_new(c));
    vm.sp[-argc - 1] = self;
    if (!set_fields(c, self)) return false;
    Value init = class_method(c, vm.s_init);
    if (IS_CLOSURE(init)) return call_closure(AS_CLOSURE(init), argc);
    if (argc) return raise_error("TypeError", "%s() doesn't take any values, but it was given %d. Add `fn init(...)` to the class to use them.", c->name->data, argc);
    return true;
}

/* Calls the value below its arguments on the stack. Boa functions only get
 * a new frame here; the run loop then carries on inside it. */
static bool call_value(int argc) {
    Value callee = vm.sp[-argc - 1];
    if (IS_OBJ(callee)) {
        switch ((ObjType)callee.as.o->type) {
        case O_CLOSURE: return call_closure(AS_CLOSURE(callee), argc);
        case O_NATIVE: return call_native(AS_NATIVE(callee), argc);
        case O_CLASS: return make_instance(AS_CLASS(callee), argc);
        case O_BOUND: {
            Bound *b = AS_BOUND(callee);
            vm.sp[-argc - 1] = b->self;
            if (IS_CLOSURE(b->method)) return call_closure(AS_CLOSURE(b->method), argc);
            return call_native(AS_NATIVE(b->method), argc);
        }
        default: break;
        }
    }
    if (IS_NONE(callee)) return raise_error("TypeError", "This is `none`, not a function, so it can't be called.");
    return raise_error("TypeError", "This is a value of type %s, not a function, so it can't be called.", type_name(callee));
}

/* Calls with a list of values and, maybe, a map of named ones. */
static bool call_with(void) {
    Value named = vm.sp[-1];
    List *args = AS_LIST(vm.sp[-2]);
    Value callee = vm.sp[-3];
    vm.sp -= 2;
    if (args->count > 10000) return raise_error("TypeError", "That's too many values to pass to a function at once.");
    for (int i = 0; i < args->count; i++) PUSH(args->items[i]);
    if (IS_NONE(named)) return call_value(args->count);

    Value target = callee;
    if (IS_TYPE(target, O_BOUND)) target = AS_BOUND(target)->method;
    if (IS_CLASS(target)) target = class_method(AS_CLASS(target), vm.s_init);
    if (!IS_CLOSURE(target)) return raise_error("TypeError", "This doesn't take values with names. Pass them in order instead.");
    Function *f = AS_CLOSURE(target)->fn;
    Table *names = &AS_MAP(named)->table;
    int argc = args->count;
    int takes = f->variadic ? f->params - 1 : f->params;
    Value *base = vm.sp - argc;
    for (int i = 0; i < names->used; i++) {
        Text *name = AS_TEXT(names->entries[i].key);
        int at = 0;
        while (at < takes && f->local_names[at + 1] != name) at++;
        if (at == takes) {
            Buffer b = {0};
            write_signature(&b, AS_CLOSURE(target));
            buf_char(&b, 0);
            raise_error("TypeError", "%s has no input called \"%s\".", b.data, name->data);
            buf_free(&b);
            return false;
        }
        if (at < argc && !IS_UNSET(base[at])) return raise_error("TypeError", "\"%s\" was given twice.", name->data);
        while (argc <= at) {
            PUSH(UNSET);
            argc++;
        }
        base[at] = names->entries[i].value;
    }
    for (int i = 0; i < f->required; i++) {
        if (i < argc && !IS_UNSET(base[i])) continue;
        Buffer b = {0};
        write_signature(&b, AS_CLOSURE(target));
        buf_char(&b, 0);
        raise_error("TypeError", "%s still needs a value for \"%s\".", b.data, f->local_names[i + 1]->data);
        buf_free(&b);
        return false;
    }
    return call_value(argc);
}

bool vm_call(Value callee, int argc, Value *args, Value *out) {
    Value *saved = vm.sp;
    if (vm.nested_runs >= MAX_NESTED_RUNS || vm.sp + STACK_ROOM > vm.stack + STACK_SIZE)
        return raise_error("RecursionError", "This keeps calling itself and never finishes. Check that it has a way to stop.");
    PUSH(callee);
    for (int i = 0; i < argc; i++) PUSH(args[i]);
    int base = vm.frame_count;
    bool ok = call_value(argc);
    if (ok && vm.frame_count > base) {
        vm.nested_runs++;
        ok = run(base, out);
        vm.nested_runs--;
    } else if (ok) {
        *out = vm.sp[-1];
    }
    vm.sp = saved;
    return ok;
}

bool vm_invoke(Value self, Text *name, int argc, Value *args, Value *out) {
    Value method = class_method(class_of(self), name);
    if (IS_UNSET(method)) return raise_error("TypeError", "A value of type %s has no \"%s\".", type_name(self), name->data);
    return vm_call(OBJ(bound_new(self, method)), argc, args, out);
}

/* --------------------------------------------------------------- attributes */

static bool no_attr(Value v, Text *name, bool calling) {
    Class *c = class_of(v);
    Table *tables[8];
    int count = 0;
    if (IS_INSTANCE(v)) tables[count++] = &c->slots;
    if (IS_MODULE(v)) tables[count++] = &AS_MODULE(v)->names;
    if (IS_MAP(v) && !calling) tables[count++] = &AS_MAP(v)->table;
    for (Class *k = c; k && count < 8; k = k->parent) tables[count++] = &k->methods;
    const char *near = suggest(tables, count, name->data, name->len);
    if (IS_MODULE(v)) {
        if (near) return raise_error("NameError", "%s has no \"%s\". Did you mean \"%s\"?", AS_MODULE(v)->name->data, name->data, near);
        return raise_error("NameError", "%s has no \"%s\".", AS_MODULE(v)->name->data, name->data);
    }
    if (IS_NONE(v)) return raise_error("TypeError", "This is `none`, so it has no \"%s\".", name->data);
    if (IS_MAP(v) && !calling) {
        if (near) return raise_error("KeyError", "This map has no \"%s\". Did you mean \"%s\"?", name->data, near);
        return raise_error("KeyError", "This map has no \"%s\".", name->data);
    }
    if (strcmp(name->data, "length") == 0 || strcmp(name->data, "size") == 0 || strcmp(name->data, "len") == 0)
        return raise_error("NameError", "To find how long something is, use len(...)");
    if (strcmp(name->data, "append") == 0 || strcmp(name->data, "push") == 0)
        return raise_error("NameError", "To put something at the end of a list, use add(...)");
    if (near) return raise_error("NameError", "A %s has no \"%s\". Did you mean \"%s\"?", c->name->data, name->data, near);
    return raise_error("NameError", "A %s has no \"%s\".", c->name->data, name->data);
}

bool get_attr(Value v, Text *name, Value *out) {
    if (IS_INSTANCE(v) && instance_get(AS_INSTANCE(v), name, out)) return true;
    if (IS_MODULE(v)) {
        if (module_get(AS_MODULE(v), name, out)) return true;
        Value slot;
        if (table_get_text(&AS_MODULE(v)->names, name, &slot))
            return raise_error("NameError", "%s hasn't made \"%s\" yet. Do these two files `use` each other?", AS_MODULE(v)->name->data, name->data);
        return no_attr(v, name, false);
    }
    if (IS_MAP(v)) return table_get_text(&AS_MAP(v)->table, name, out) || no_attr(v, name, false);
    if (IS_CLASS(v) && name == vm.s_name) {
        *out = OBJ(AS_CLASS(v)->name);
        return true;
    }
    Value method = class_method(class_of(v), name);
    if (IS_UNSET(method)) return no_attr(v, name, false);
    *out = OBJ(bound_new(v, method));
    return true;
}

static bool set_attr(Value v, Text *name, Value value) {
    if (IS_INSTANCE(v)) {
        instance_set(AS_INSTANCE(v), name, value);
        return true;
    }
    if (IS_MAP(v)) {
        table_set(&AS_MAP(v)->table, OBJ(name), value);
        return true;
    }
    if (IS_MODULE(v)) return raise_error("TypeError", "You can't change \"%s\" inside another file. Add a function there that does it.", name->data);
    if (IS_NONE(v)) return raise_error("TypeError", "This is `none`, so I can't set its \"%s\".", name->data);
    return raise_error("TypeError", "A %s can't have its own \"%s\". Only objects and maps can.", type_name(v), name->data);
}

/* Finds what obj.name(...) should call. *plain means it is a value stored
 * under that name rather than a method, so it gets no `self`. */
static bool find_method(Value v, Text *name, Value *out, bool *plain) {
    *plain = true;
    if (IS_INSTANCE(v) && instance_get(AS_INSTANCE(v), name, out)) return true;
    if (IS_MODULE(v)) return get_attr(v, name, out);
    *plain = false;
    *out = class_method(class_of(v), name);
    if (!IS_UNSET(*out)) return true;
    *plain = true;
    if (IS_MAP(v) && table_get_text(&AS_MAP(v)->table, name, out)) return true;
    return no_attr(v, name, true);
}

/* ----------------------------------------------------------------- indexing */

bool whole_number(Value v, int64_t *out) {
    if (IS_INT(v)) {
        *out = v.as.i;
        return true;
    }
    if (IS_FLOAT(v) && floor(v.as.f) == v.as.f && fabs(v.as.f) < 9e18) {
        *out = (int64_t)v.as.f;
        return true;
    }
    return false;
}

static bool position(Value at, int count, const char *what, const char *unit, int64_t *out) {
    if (!whole_number(at, out)) {
        if (IS_NUMBER(at)) return raise_error("IndexError", "Positions are whole numbers.");
        return raise_error("TypeError", "To pick from %s, use a number like [0], not a value of type %s.", what, type_name(at));
    }
    int64_t i = *out < 0 ? *out + count : *out;
    if (i < 0 || i >= count) {
        if (count == 0) return raise_error("IndexError", "There's nothing at position %lld, because this %s is empty.", (long long)*out, what);
        return raise_error("IndexError", "There's nothing at position %lld. This %s has %d %s%s, and counting starts at 0, so the last one is at %d.",
                           (long long)*out, what, count, unit, plural(count), count - 1);
    }
    *out = i;
    return true;
}

/* Works out which positions a range picks: from, how many, and the step.
 * Both ends are included and negative ends count from the back. */
static void slice(Range *r, int count, int64_t *from, int64_t *many) {
    Range fixed = *r;
    if (fixed.from < 0) fixed.from += count;
    if (fixed.to < 0) fixed.to += count;
    if (r->by > 0) {
        if (fixed.from < 0) fixed.from += (-fixed.from + r->by - 1) / r->by * r->by;
        if (fixed.to >= count) fixed.to = count - 1;
        if (fixed.to < 0) fixed.to = -1;
    } else {
        int64_t step = -r->by;
        if (fixed.from >= count) fixed.from -= (fixed.from - count + step) / step * step;
        if (fixed.to < 0) fixed.to = 0;
        if (fixed.from < 0) {
            *many = 0;
            return;
        }
    }
    *from = fixed.from;
    *many = range_count(&fixed);
}

static bool missing_key(Value map, Value key) {
    Buffer b = {0};
    if (!value_write(&b, key, true)) return false;
    buf_char(&b, 0);
    const char *near = NULL;
    Table *t = &AS_MAP(map)->table;
    if (IS_TEXT(key)) near = suggest(&t, 1, AS_TEXT(key)->data, AS_TEXT(key)->len);
    if (near) raise_error("KeyError", "This map has no %s. Did you mean \"%s\"?", b.data, near);
    else raise_error("KeyError", "This map has no %s.", b.data);
    buf_free(&b);
    return false;
}

static bool bad_key(Value key) {
    return raise_error("TypeError", "A %s can't be a key in a map. Use text or a number, like \"{x},{y}\".", type_name(key));
}

bool get_index(Value box, Value at, Value *out) {
    int64_t i, many;
    if (IS_LIST(box)) {
        List *l = AS_LIST(box);
        if (IS_RANGE(at)) {
            slice(AS_RANGE(at), l->count, &i, &many);
            List *part = list_new((int)many);
            for (int64_t k = 0; k < many; k++) list_add(part, l->items[i + k * AS_RANGE(at)->by]);
            *out = OBJ(part);
            return true;
        }
        if (!position(at, l->count, "list", "item", &i)) return false;
        *out = l->items[i];
        return true;
    }
    if (IS_MAP(box)) {
        if (!can_be_key(at)) return bad_key(at);
        return table_get(&AS_MAP(box)->table, at, out) || missing_key(box, at);
    }
    if (IS_TEXT(box)) {
        Text *t = AS_TEXT(box);
        if (IS_RANGE(at)) {
            Buffer b = {0};
            slice(AS_RANGE(at), t->chars, &i, &many);
            if (many > 0 && AS_RANGE(at)->by == 1) {
                int start = text_offset(t, (int)i);
                int end = t->len == t->chars ? start + (int)many : start;
                if (t->len != t->chars)
                    for (int64_t k = 0; k < many; k++) end += utf8_length((unsigned char)t->data[end]);
                *out = OBJ(text_new(t->data + start, end - start));
                return true;
            }
            for (int64_t k = 0; k < many; k++) {
                int start = text_offset(t, (int)(i + k * AS_RANGE(at)->by));
                buf_add(&b, t->data + start, utf8_length((unsigned char)t->data[start]));
            }
            *out = OBJ(buf_text(&b));
            return true;
        }
        if (!position(at, t->chars, "text", "character", &i)) return false;
        int start = text_offset(t, (int)i);
        *out = OBJ(text_intern(t->data + start, utf8_length((unsigned char)t->data[start])));
        return true;
    }
    if (IS_RANGE(box)) {
        Range *r = AS_RANGE(box);
        int64_t count = range_count(r);
        if (!position(at, count > INT32_MAX ? INT32_MAX : (int)count, "range", "number", &i)) return false;
        *out = INT(r->from + i * r->by);
        return true;
    }
    if (IS_INSTANCE(box)) {
        Text *op = text_intern_c("[]");
        if (!IS_UNSET(class_method(AS_INSTANCE(box)->cls, op))) return vm_invoke(box, op, 1, &at, out);
    }
    if (IS_NONE(box)) return raise_error("TypeError", "This is `none`, so there's nothing inside it to pick.");
    return raise_error("TypeError", "I can't pick something out of a value of type %s with [ ].", type_name(box));
}

static bool set_index(Value box, Value at, Value value) {
    int64_t i;
    if (IS_LIST(box)) {
        List *l = AS_LIST(box);
        if (IS_RANGE(at)) return raise_error("TypeError", "I can only change one item at a time.");
        if (IS_INT(at) && at.as.i == l->count)
            return raise_error("IndexError", "There's no position %d yet. To put something at the end of a list, use add(...)", l->count);
        if (!position(at, l->count, "list", "item", &i)) return false;
        l->items[i] = value;
        return true;
    }
    if (IS_MAP(box)) {
        if (!can_be_key(at)) return bad_key(at);
        table_set(&AS_MAP(box)->table, at, value);
        return true;
    }
    if (IS_INSTANCE(box)) {
        Text *op = text_intern_c("[]=");
        Value args[2] = {at, value}, ignored;
        if (!IS_UNSET(class_method(AS_INSTANCE(box)->cls, op))) return vm_invoke(box, op, 2, args, &ignored);
    }
    if (IS_TEXT(box)) return raise_error("TypeError", "Text can't be changed in place. Make new text instead, for example with replace(...)");
    return raise_error("TypeError", "I can't change what's inside a value of type %s with [ ].", type_name(box));
}

/* --------------------------------------------------------------- arithmetic */

static bool repeat_value(Value v, Value times, Value *out) {
    int64_t n;
    if (!whole_number(times, &n)) return raise_error("TypeError", "I can only repeat something a whole number of times.");
    if (n < 0) n = 0;
    if (IS_TEXT(v)) {
        Text *t = AS_TEXT(v);
        if (t->len && n > MAX_TEXT / t->len) return raise_error("ValueError", "That would make a piece of text too long to keep.");
        Text *r = text_alloc((int)n * t->len);
        for (int64_t i = 0; i < n; i++) memcpy(r->data + i * t->len, t->data, (size_t)t->len);
        *out = OBJ(text_finish(r));
        return true;
    }
    List *l = AS_LIST(v);
    if (l->count && n > (1 << 27) / l->count) return raise_error("ValueError", "That would make a list too long to keep.");
    List *r = list_new((int)n * l->count);
    for (int64_t i = 0; i < n; i++)
        for (int k = 0; k < l->count; k++) list_add(r, l->items[k]);
    *out = OBJ(r);
    return true;
}

static const struct {
    const char *symbol, *verb, *joiner;
} operators[] = {
    {"+", "add", "and"},      {"-", "subtract", "and"}, {"*", "multiply", "and"}, {"/", "divide", "and"},
    {"//", "divide", "and"},  {"%", "divide", "and"},   {"**", "raise", "to the power of"},
};

static bool arithmetic(OpCode op, Value a, Value b, Value *out) {
    if (IS_NUMBER(a) && IS_NUMBER(b)) {
        switch (op) {
        case OP_ADD: return num_add(a, b, out);
        case OP_SUB: return num_sub(a, b, out);
        case OP_MUL: return num_mul(a, b, out);
        case OP_DIV: return num_div(a, b, out);
        case OP_FLOORDIV: return num_floordiv(a, b, out);
        case OP_MOD: return num_mod(a, b, out);
        default: return num_pow(a, b, out);
        }
    }
    if (op == OP_ADD && IS_TEXT(a) && IS_TEXT(b)) {
        Text *x = AS_TEXT(a), *y = AS_TEXT(b);
        if (x->len > MAX_TEXT - y->len) return raise_error("ValueError", "That would make a piece of text too long to keep.");
        Text *t = text_alloc(x->len + y->len);
        memcpy(t->data, x->data, (size_t)x->len);
        memcpy(t->data + x->len, y->data, (size_t)y->len);
        *out = OBJ(text_finish(t));
        return true;
    }
    if (op == OP_ADD && IS_LIST(a) && IS_LIST(b)) {
        List *l = list_new(AS_LIST(a)->count + AS_LIST(b)->count);
        for (int i = 0; i < AS_LIST(a)->count; i++) list_add(l, AS_LIST(a)->items[i]);
        for (int i = 0; i < AS_LIST(b)->count; i++) list_add(l, AS_LIST(b)->items[i]);
        *out = OBJ(l);
        return true;
    }
    if (op == OP_MUL && (IS_TEXT(a) || IS_LIST(a)) && IS_NUMBER(b)) return repeat_value(a, b, out);
    if (op == OP_MUL && (IS_TEXT(b) || IS_LIST(b)) && IS_NUMBER(a)) return repeat_value(b, a, out);

    const char *symbol = operators[op - OP_ADD].symbol;
    Text *name = text_intern_c(symbol);
    if (IS_INSTANCE(a) && !IS_UNSET(class_method(AS_INSTANCE(a)->cls, name))) return vm_invoke(a, name, 1, &b, out);
    if ((op == OP_ADD || op == OP_MUL) && IS_INSTANCE(b) && !IS_UNSET(class_method(AS_INSTANCE(b)->cls, name)))
        return vm_invoke(b, name, 1, &a, out);

    if (op == OP_ADD && (IS_TEXT(a) || IS_TEXT(b)))
        return raise_error("TypeError",
                           "I can't add %s and %s with +. To put a value into text, write it inside {}: \"Total: {total}\"  To do sums with text, turn it into a number first: number(...)",
                           type_name(a), type_name(b));
    if ((IS_TEXT(a) && IS_NUMBER(b)) || (IS_NUMBER(a) && IS_TEXT(b)))
        return raise_error("TypeError", "I can't use %s with text and a number. Turn the text into a number first: number(...)", symbol);
    if (IS_NONE(a) || IS_NONE(b))
        return raise_error("TypeError", "One side of this %s is `none`, so I can't %s them.", symbol, operators[op - OP_ADD].verb);
    return raise_error("TypeError", "I can't use %s with these: %s %s %s.", symbol, type_name(a), operators[op - OP_ADD].joiner, type_name(b));
}

static bool negate(Value v, Value *out) {
    if (IS_NUMBER(v)) return num_neg(v, out);
    if (IS_INSTANCE(v) && !IS_UNSET(class_method(AS_INSTANCE(v)->cls, vm.s_negate))) return vm_invoke(v, vm.s_negate, 0, NULL, out);
    return raise_error("TypeError", "I can't make a value of type %s negative.", type_name(v));
}

static bool compare(OpCode op, Value a, Value b, bool *out) {
    switch (op) {
    case OP_EQ: return value_equal(a, b, out);
    case OP_NE:
        if (!value_equal(a, b, out)) return false;
        *out = !*out;
        return true;
    case OP_LT: return value_less(a, b, out);
    case OP_GT: return value_less(b, a, out);
    default: break;
    }
    if (IS_NUMBER(a) && IS_NUMBER(b)) {
        int c = num_compare(a, b);
        *out = c != 2 && (op == OP_LE ? c <= 0 : c >= 0);
        return true;
    }
    if (op == OP_LE ? !value_less(b, a, out) : !value_less(a, b, out)) return false;
    *out = !*out;
    return true;
}

static bool value_is(Value a, Value b, bool *out) {
    if (IS_CLASS(b)) {
        *out = class_is(class_of(a), AS_CLASS(b)) || (IS_CLASS(a) && class_is(AS_CLASS(a), AS_CLASS(b)));
        return true;
    }
    return value_equal(a, b, out);
}

/* -------------------------------------------------------------------- loops */

static void begin_for(Value *state);
static int next_item(Value *state, Value *first, Value *item);

/* Turns whatever a loop goes over into a list, range, text or map. */
static bool iterable(Value *v) {
    for (int i = 0; i < 100; i++) {
        if (IS_LIST(*v) || IS_RANGE(*v) || IS_TEXT(*v) || IS_MAP(*v)) return true;
        if (!IS_INSTANCE(*v) || IS_UNSET(class_method(AS_INSTANCE(*v)->cls, vm.s_each))) break;
        if (!vm_invoke(*v, vm.s_each, 0, NULL, v)) return false;
    }
    if (IS_NUMBER(*v)) return raise_error("TypeError", "I can't loop over a number. To count, write: for i in 1 to 10");
    if (IS_INSTANCE(*v)) return raise_error("TypeError", "I can't loop over a %s. Add `fn each()` to the class, and return a list from it.", type_name(*v));
    return raise_error("TypeError", "I can't loop over a value of type %s.", type_name(*v));
}

List *map_keys(Map *m) {
    List *l = list_new(m->table.count);
    for (int i = 0; i < m->table.used; i++)
        if (!IS_UNSET(m->table.entries[i].key)) list_add(l, m->table.entries[i].key);
    return l;
}

bool to_list(Value v, List **out) {
    if (!iterable(&v)) return false;
    if (IS_LIST(v)) {
        *out = AS_LIST(v);
        return true;
    }
    if (IS_RANGE(v) && range_count(AS_RANGE(v)) > (1 << 27)) return raise_error("ValueError", "That would make a list too long to keep.");
    Value state[3] = {v}, first, item;
    *out = list_new(0);
    begin_for(state);
    while (next_item(state, &first, &item) > 0) list_add(*out, IS_MAP(v) ? first : item);
    return true;
}

static void begin_for(Value *state) {
    Value v = state[0];
    state[1] = INT(0);
    if (IS_LIST(v)) {
        state[2] = INT(AS_LIST(v)->count);
    } else if (IS_RANGE(v)) {
        state[2] = INT(range_count(AS_RANGE(v)));
    } else if (IS_TEXT(v)) {
        state[2] = INT(0);
    } else {
        /* Going over a copy of the keys lets the loop change the map. */
        state[2] = v;
        state[0] = OBJ(map_keys(AS_MAP(v)));
    }
}

/* 1: another item, 0: finished, -1: raised an error. */
static int next_item(Value *state, Value *first, Value *item) {
    Value v = state[0];
    int64_t i = state[1].as.i;
    if (IS_LIST(v) && IS_INT(state[2])) {
        List *l = AS_LIST(v);
        if (UNLIKELY(l->count < state[2].as.i)) {
            raise_error("ValueError", "This list got shorter while the loop was going over it. Loop over a copy instead: for item in items.copy()");
            return -1;
        }
        state[2].as.i = l->count;
        if (i >= l->count) return 0;
        *item = l->items[i];
        *first = INT(i);
    } else if (IS_RANGE(v)) {
        if (i >= state[2].as.i) return 0;
        *item = INT(AS_RANGE(v)->from + i * AS_RANGE(v)->by);
        *first = INT(i);
    } else if (IS_TEXT(v)) {
        Text *t = AS_TEXT(v);
        if (i >= t->len) return 0;
        int n = utf8_length((unsigned char)t->data[i]);
        *item = OBJ(text_intern(t->data + i, n));
        *first = state[2];
        state[2].as.i++;
        state[1].as.i += n;
        return 1;
    } else {
        List *keys = AS_LIST(v);
        for (;;) {
            if (i >= keys->count) return 0;
            *first = keys->items[i++];
            state[1].as.i = i;
            if (table_get(&AS_MAP(state[2])->table, *first, item)) return 1;
        }
    }
    state[1].as.i++;
    return 1;
}

/* ------------------------------------------------------------------ run loop */

static bool unset_name(Text *name, Module *m, bool local) {
    Value outside;
    if (local && module_get(m, name, &outside))
        return raise_error("NameError", "\"%s\" has no value yet in this function. To use the one from outside, write at the top of the function: outer %s", name->data, name->data);
    return raise_error("NameError", "\"%s\" has no value yet. Give it one before this line.", name->data);
}

/* Jumping straight from one instruction to the next is faster, where the C
 * compiler can do it. -DBOA_NO_GOTO uses a plain switch instead. */
#if (defined(__GNUC__) || defined(__clang__)) && !defined(BOA_NO_GOTO)
#define USE_GOTO 1
#endif

#define SYNC() (frame->ip = ip, vm.sp = sp)
#define TRY(ok)                    \
    do {                           \
        SYNC();                    \
        if (UNLIKELY(!(ok))) goto error; \
        sp = vm.sp;                \
    } while (0)
#define ENTER()                                   \
    do {                                          \
        frame = &vm.frames[vm.frame_count - 1];   \
        ip = frame->ip;                           \
        slots = frame->slots;                     \
        fn = frame->closure->fn;                  \
        consts = fn->consts;                      \
        sp = vm.sp;                               \
    } while (0)
#define SAFE_POINT()                                              \
    do {                                                          \
        if (UNLIKELY(vm.allocated > vm.next_gc || vm.gc_stress)) { \
            SYNC();                                               \
            gc_collect();                                         \
        }                                                         \
    } while (0)

static bool run(int base, Value *out) {
    Frame *frame;
    uint32_t *ip;
    Value *slots, *sp, *consts;
    Function *fn;
    uint32_t word;
    ENTER();

#define A ((int)(word >> 8))
#ifdef USE_GOTO
    static const void *const labels[] = {
#define X(name) &&L_##name,
        OPCODES(X)
#undef X
    };
#define CASE(name) L_##name
#define NEXT                              \
    do {                                  \
        word = *ip++;                     \
        goto *labels[word & 0xFF];        \
    } while (0)
    NEXT;
#else
#define CASE(name) case OP_##name
#define NEXT continue
resume:
    for (;;) {
        word = *ip++;
        switch ((OpCode)(word & 0xFF)) {
#endif

    CASE(CONST): *sp++ = consts[A]; NEXT;
    CASE(NONE): *sp++ = NONE; NEXT;
    CASE(YES): *sp++ = BOOL(true); NEXT;
    CASE(NO): *sp++ = BOOL(false); NEXT;
    CASE(INT): *sp++ = INT(A - INT_BIAS); NEXT;
    CASE(POP): sp--; NEXT;
    CASE(DUP): sp[0] = sp[-1]; sp++; NEXT;
    CASE(DUP2): sp[0] = sp[-2]; sp[1] = sp[-1]; sp += 2; NEXT;
    CASE(SWAP): { Value v = sp[-1]; sp[-1] = sp[-2]; sp[-2] = v; NEXT; }
    CASE(TUCK): sp[0] = sp[-1]; sp[-1] = sp[-2]; sp[-2] = sp[0]; sp++; NEXT;
    CASE(ROT): { Value v = sp[-3]; sp[-3] = sp[-2]; sp[-2] = sp[-1]; sp[-1] = v; NEXT; }

    CASE(GET_LOCAL): {
        Value v = slots[A];
        if (UNLIKELY(IS_UNSET(v))) {
            Text *name = fn->local_names[A];
            if (!module_get(vm.builtins, name, &v)) TRY(unset_name(name, fn->module, true));
        }
        *sp++ = v;
        NEXT;
    }
    CASE(SET_LOCAL): slots[A] = *--sp; NEXT;
    CASE(GET_UP): {
        Value v = *frame->closure->up[A]->at;
        if (UNLIKELY(IS_UNSET(v))) TRY(raise_error("NameError", "This name has no value yet. Give it one before this function runs."));
        *sp++ = v;
        NEXT;
    }
    CASE(SET_UP): *frame->closure->up[A]->at = *--sp; NEXT;
    CASE(GET_GLOBAL): {
        Value v = fn->module->values[A];
        if (UNLIKELY(IS_UNSET(v))) {
            /* number = number(...) means the built-in one on the right. */
            Text *name = AS_TEXT(fn->module->names.entries[A].key);
            if (!module_get(vm.builtins, name, &v)) TRY(unset_name(name, fn->module, false));
        }
        *sp++ = v;
        NEXT;
    }
    CASE(SET_GLOBAL): fn->module->values[A] = *--sp; NEXT;
    CASE(GET_BUILTIN): *sp++ = vm.builtins->values[A]; NEXT;

    CASE(GET_ATTR): {
        Text *name = AS_TEXT(consts[A]);
        Cache *c = &fn->caches[*ip++];
        Value v = sp[-1];
        if (LIKELY(IS_INSTANCE(v))) {
            Instance *in = AS_INSTANCE(v);
            if (c->cls == in->cls && c->version == vm.class_version && c->slot < in->count && !IS_UNSET(in->fields[c->slot])) {
                sp[-1] = in->fields[c->slot];
                NEXT;
            }
            Value slot;
            if (table_get_text(&in->cls->slots, name, &slot)) {
                c->cls = in->cls;
                c->version = vm.class_version;
                c->slot = (int)slot.as.i;
            }
        }
        TRY(get_attr(v, name, &v));
        sp[-1] = v;
        NEXT;
    }
    CASE(SET_ATTR): {
        Text *name = AS_TEXT(consts[A]);
        Cache *c = &fn->caches[*ip++];
        Value v = sp[-2];
        if (LIKELY(IS_INSTANCE(v))) {
            Instance *in = AS_INSTANCE(v);
            if (c->cls == in->cls && c->version == vm.class_version && c->slot < in->count) {
                in->fields[c->slot] = sp[-1];
                sp -= 2;
                NEXT;
            }
            instance_set(in, name, sp[-1]);
            Value slot;
            table_get_text(&in->cls->slots, name, &slot);
            c->cls = in->cls;
            c->version = vm.class_version;
            c->slot = (int)slot.as.i;
            sp -= 2;
            NEXT;
        }
        TRY(set_attr(v, name, sp[-1]));
        sp -= 2;
        NEXT;
    }
    CASE(GET_INDEX): {
        Value box = sp[-2], at = sp[-1], v;
        if (LIKELY(IS_LIST(box) && IS_INT(at) && at.as.i >= 0 && at.as.i < AS_LIST(box)->count)) {
            v = AS_LIST(box)->items[at.as.i];
        } else {
            TRY(get_index(box, at, &v));
        }
        *--sp = UNSET;
        sp[-1] = v;
        NEXT;
    }
    CASE(SET_INDEX): {
        Value box = sp[-3], at = sp[-2];
        if (LIKELY(IS_LIST(box) && IS_INT(at) && at.as.i >= 0 && at.as.i < AS_LIST(box)->count)) {
            AS_LIST(box)->items[at.as.i] = sp[-1];
        } else {
            TRY(set_index(box, at, sp[-1]));
        }
        sp -= 3;
        NEXT;
    }

#define ARITH(name, fast)                                            \
    CASE(name): {                                                    \
        Value a = sp[-2], b = sp[-1], v;                             \
        fast                                                         \
        TRY(arithmetic(OP_##name, a, b, &v));                        \
        *--sp = UNSET;                                               \
        sp[-1] = v;                                                  \
        NEXT;                                                        \
    }
#define DONE(x)        \
    {                  \
        sp--;          \
        sp[-1] = x;    \
        NEXT;          \
    }
    ARITH(ADD, {
        if (IS_INT(a) && IS_INT(b)) {
            int64_t r = (int64_t)((uint64_t)a.as.i + (uint64_t)b.as.i);
            if (LIKELY(((a.as.i ^ r) & (b.as.i ^ r)) >= 0)) DONE(INT(r));
        } else if (IS_FLOAT(a) && IS_FLOAT(b)) DONE(FLOAT(a.as.f + b.as.f));
    })
    ARITH(SUB, {
        if (IS_INT(a) && IS_INT(b)) {
            int64_t r = (int64_t)((uint64_t)a.as.i - (uint64_t)b.as.i);
            if (LIKELY(((a.as.i ^ b.as.i) & (a.as.i ^ r)) >= 0)) DONE(INT(r));
        } else if (IS_FLOAT(a) && IS_FLOAT(b)) DONE(FLOAT(a.as.f - b.as.f));
    })
    ARITH(MUL, {
        if (IS_INT(a) && IS_INT(b)) {
            if (LIKELY(a.as.i == (int32_t)a.as.i && b.as.i == (int32_t)b.as.i)) DONE(INT(a.as.i * b.as.i));
        } else if (IS_FLOAT(a) && IS_FLOAT(b)) DONE(FLOAT(a.as.f * b.as.f));
    })
    ARITH(DIV, { if (IS_FLOAT(a) && IS_FLOAT(b) && b.as.f != 0) DONE(FLOAT(a.as.f / b.as.f)); })
    ARITH(FLOORDIV, { if (IS_INT(a) && IS_INT(b) && a.as.i >= 0 && b.as.i > 0) DONE(INT(a.as.i / b.as.i)); })
    ARITH(MOD, { if (IS_INT(a) && IS_INT(b) && a.as.i >= 0 && b.as.i > 0) DONE(INT(a.as.i % b.as.i)); })
    ARITH(POW, {})

    CASE(ADD_INT): {
        Value a = sp[-1], v;
        int64_t k = A - INT_BIAS;
        if (LIKELY(IS_INT(a) && a.as.i < INT64_MAX - INT_BIAS && a.as.i > INT64_MIN + INT_BIAS)) {
            sp[-1].as.i = a.as.i + k;
            NEXT;
        }
        TRY(arithmetic(OP_ADD, a, INT(k), &v));
        sp[-1] = v;
        NEXT;
    }
    CASE(SUB_INT): {
        Value a = sp[-1], v;
        int64_t k = A - INT_BIAS;
        if (LIKELY(IS_INT(a) && a.as.i < INT64_MAX - INT_BIAS && a.as.i > INT64_MIN + INT_BIAS)) {
            sp[-1].as.i = a.as.i - k;
            NEXT;
        }
        TRY(arithmetic(OP_SUB, a, INT(k), &v));
        sp[-1] = v;
        NEXT;
    }
    CASE(NEG): {
        Value v;
        TRY(negate(sp[-1], &v));
        sp[-1] = v;
        NEXT;
    }
    CASE(NOT): sp[-1] = BOOL(!is_truthy(sp[-1])); NEXT;

#define COMPARE_VALUES(name, op, result)                       \
    bool result;                                               \
    {                                                          \
        Value a = sp[-2], b = sp[-1];                          \
        if (IS_INT(a) && IS_INT(b)) result = a.as.i op b.as.i; \
        else TRY(compare(OP_##name, a, b, &result));           \
    }
#define COMPARE(name, op)                 \
    CASE(name): {                         \
        COMPARE_VALUES(name, op, r)       \
        sp--;                             \
        sp[-1] = BOOL(r);                 \
        NEXT;                             \
    }                                     \
    CASE(JUMP_NOT_##name): {              \
        COMPARE_VALUES(name, op, r)       \
        sp -= 2;                          \
        if (!r) ip = fn->code + A;        \
        NEXT;                             \
    }
    COMPARE(EQ, ==)
    COMPARE(NE, !=)
    COMPARE(LT, <)
    COMPARE(LE, <=)
    COMPARE(GT, >)
    COMPARE(GE, >=)

    CASE(IN): {
        bool r;
        TRY(value_contains(sp[-1], sp[-2], &r));
        sp--;
        sp[-1] = BOOL(r);
        NEXT;
    }
    CASE(NOT_IN): {
        bool r;
        TRY(value_contains(sp[-1], sp[-2], &r));
        sp--;
        sp[-1] = BOOL(!r);
        NEXT;
    }
    CASE(IS): {
        bool r;
        TRY(value_is(sp[-2], sp[-1], &r));
        sp--;
        sp[-1] = BOOL(r);
        NEXT;
    }
    CASE(IS_NOT): {
        bool r;
        TRY(value_is(sp[-2], sp[-1], &r));
        sp--;
        sp[-1] = BOOL(!r);
        NEXT;
    }

    CASE(JUMP): ip = fn->code + A; NEXT;
    CASE(LOOP):
        SAFE_POINT();
        ip = fn->code + A;
        NEXT;
    CASE(JUMP_IF_NO): {
        Value v = *--sp;
        if (IS_BOOL(v) ? !v.as.b : !is_truthy(v)) ip = fn->code + A;
        NEXT;
    }
    CASE(JUMP_NO_KEEP):
        if (!is_truthy(sp[-1])) ip = fn->code + A;
        else sp--;
        NEXT;
    CASE(JUMP_YES_KEEP):
        if (is_truthy(sp[-1])) ip = fn->code + A;
        else sp--;
        NEXT;
    CASE(JUMP_IF_SET): {
        uint32_t target = *ip++;
        if (!IS_UNSET(slots[A])) ip = fn->code + target;
        NEXT;
    }

    CASE(CALL):
        SAFE_POINT();
        SYNC();
        if (UNLIKELY(!call_value(A))) goto error;
        ENTER();
        NEXT;
    CASE(CALL_EX):
        SAFE_POINT();
        SYNC();
        if (UNLIKELY(!call_with())) goto error;
        ENTER();
        NEXT;
    CASE(INVOKE): {
        Text *name = AS_TEXT(consts[A]);
        int argc = (int)*ip++;
        Cache *c = &fn->caches[*ip++];
        SAFE_POINT();
        SYNC();
        Value self = sp[-argc - 1];
        Class *cls = class_of(self);
        Value method;
        if (LIKELY(c->cls == cls && c->version == vm.class_version)) {
            method = c->method;
        } else {
            bool plain;
            if (UNLIKELY(!find_method(self, name, &method, &plain))) goto error;
            if (plain) {
                sp[-argc - 1] = method;
                if (UNLIKELY(!call_value(argc))) goto error;
                ENTER();
                NEXT;
            }
            Value slot;
            if (!table_get_text(&cls->slots, name, &slot)) {
                c->cls = cls;
                c->version = vm.class_version;
                c->method = method;
            }
        }
        if (UNLIKELY(!(IS_CLOSURE(method) ? call_closure(AS_CLOSURE(method), argc) : call_native(AS_NATIVE(method), argc)))) goto error;
        ENTER();
        NEXT;
    }
    CASE(SUPER): {
        Text *name = AS_TEXT(consts[A]);
        int argc = (int)*ip++;
        SAFE_POINT();
        SYNC();
        Class *owner = frame->closure->owner;
        Value method = owner && owner->parent ? class_method(owner->parent, name) : UNSET;
        if (IS_UNSET(method)) {
            if (name == vm.s_init && argc == 0) {
                sp[-1] = NONE; /* the parent needs no setting up */
                NEXT;
            }
            raise_error("NameError", "The parent class has no \"%s\".", name->data);
            goto error;
        }
        if (UNLIKELY(!(IS_CLOSURE(method) ? call_closure(AS_CLOSURE(method), argc) : call_native(AS_NATIVE(method), argc)))) goto error;
        ENTER();
        NEXT;
    }
    CASE(GET_SUPER): {
        Text *name = AS_TEXT(consts[A]);
        Class *owner = frame->closure->owner;
        Value method = owner && owner->parent ? class_method(owner->parent, name) : UNSET;
        if (IS_UNSET(method)) TRY(raise_error("NameError", "The parent class has no \"%s\".", name->data));
        sp[-1] = OBJ(bound_new(sp[-1], method));
        NEXT;
    }
    CASE(RETURN): {
        Value v = sp[-1];
        if (fn->is_init) v = slots[0];
        if (UNLIKELY(vm.open_upvalues && vm.open_upvalues->at >= slots)) close_upvalues(slots);
        vm.frame_count--;
        if (vm.frame_count == base) {
            vm.sp = slots;
            *out = v;
            return true;
        }
        slots[0] = v;
        vm.sp = slots + 1;
        ENTER();
        NEXT;
    }

    CASE(LIST): {
        int n = A;
        List *l = list_new(n);
        if (n) memcpy(l->items, sp - n, sizeof(Value) * (size_t)n);
        l->count = n;
        sp -= n;
        *sp++ = OBJ(l);
        NEXT;
    }
    CASE(LIST_MORE): {
        int n = A;
        List *l = AS_LIST(sp[-n - 1]);
        for (int i = n; i > 0; i--) list_add(l, sp[-i]);
        sp -= n;
        NEXT;
    }
    CASE(LIST_SPREAD): {
        TRY(iterable(&sp[-1]));
        Value state[3] = {sp[-1]}, first, item;
        List *l = AS_LIST(sp[-2]);
        begin_for(state);
        while (next_item(state, &first, &item) > 0) list_add(l, IS_MAP(sp[-1]) ? first : item);
        sp--;
        NEXT;
    }
    CASE(MAP): {
        int n = A;
        Map *m = map_new();
        for (int i = n; i > 0; i--) {
            Value key = sp[-2 * i];
            if (UNLIKELY(!can_be_key(key))) TRY(bad_key(key));
            table_set(&m->table, key, sp[-2 * i + 1]);
        }
        sp -= 2 * n;
        *sp++ = OBJ(m);
        NEXT;
    }
    CASE(MAP_MORE): {
        int n = A;
        Map *m = AS_MAP(sp[-2 * n - 1]);
        for (int i = n; i > 0; i--) {
            Value key = sp[-2 * i];
            if (UNLIKELY(!can_be_key(key))) TRY(bad_key(key));
            table_set(&m->table, key, sp[-2 * i + 1]);
        }
        sp -= 2 * n;
        NEXT;
    }
    CASE(NAMED): {
        Text *name = AS_TEXT(consts[A]);
        if (!table_set(&AS_MAP(sp[-2])->table, OBJ(name), sp[-1]))
            TRY(raise_error("TypeError", "\"%s\" was given twice.", name->data));
        sp--;
        NEXT;
    }
    CASE(RANGE): {
        int64_t from, to, by = 1;
        Value *v = sp - (A ? 3 : 2);
        if (!whole_number(v[0], &from) || !whole_number(v[1], &to) || (A && !whole_number(v[2], &by)))
            TRY(raise_error("TypeError", "`to` counts with whole numbers, like: 1 to 10"));
        if (by == 0) TRY(raise_error("ValueError", "Counting by 0 would never end."));
        if (by == INT64_MIN) by++;
        /* Keeps every number the range can reach inside int64. */
        const int64_t most = INT64_MAX / 4;
        if (from > most || from < -most || to > most || to < -most || by > most || by < -most)
            TRY(raise_error("ValueError", "These numbers are too big to count with."));
        sp = v;
        *sp++ = OBJ(range_new(from, to, by));
        NEXT;
    }
    CASE(INTERP): {
        int n = A;
        Buffer b = {0};
        SYNC();
        for (int i = n; i > 0; i--) {
            if (UNLIKELY(!value_write(&b, sp[-i], false))) {
                buf_free(&b);
                goto error;
            }
        }
        sp -= n;
        *sp++ = OBJ(buf_text(&b));
        NEXT;
    }
    CASE(APPEND): list_add(AS_LIST(sp[-2]), sp[-1]); sp -= 2; NEXT;
    CASE(UNPACK): {
        int n = A;
        Value v = sp[-1];
        if (!IS_LIST(v)) TRY(raise_error("TypeError", "I need a list with %d values here, but this is a value of type %s.", n, type_name(v)));
        List *l = AS_LIST(v);
        if (l->count != n) TRY(raise_error("ValueError", "There are %d names on the left but %d value%s on the right.", n, l->count, plural(l->count)));
        sp--;
        for (int i = n - 1; i >= 0; i--) *sp++ = l->items[i];
        NEXT;
    }
    CASE(CLOSURE): {
        Closure *c = closure_new((Function *)consts[A].as.o);
        c->owner = frame->closure->owner;
        *sp++ = OBJ(c);
        for (int i = 0; i < c->fn->upvalues; i++) {
            uint32_t up = *ip++;
            c->up[i] = (up & 1) ? capture(&slots[up >> 1]) : frame->closure->up[up >> 1];
        }
        NEXT;
    }
    CASE(CLASS): {
        uint32_t record = *ip++;
        Value parent = sp[-1];
        if (!IS_NONE(parent) && !IS_CLASS(parent)) TRY(raise_error("TypeError", "A class can only be based on another class, not on a value of type %s.", type_name(parent)));
        if (IS_CLASS(parent) && (!IS_UNSET(AS_CLASS(parent)->make) || class_of(parent) == AS_CLASS(parent)))
            TRY(raise_error("TypeError", "A class can't be based on the built-in type %s. Keep one in a field instead.", AS_CLASS(parent)->name->data));
        Class *c = class_new(AS_TEXT(consts[A]), IS_NONE(parent) ? NULL : AS_CLASS(parent));
        if (record) c->record = true;
        sp[-1] = OBJ(c);
        NEXT;
    }
    CASE(METHOD): {
        Class *c = AS_CLASS(sp[-2]);
        AS_CLOSURE(sp[-1])->owner = c;
        table_set(&c->methods, consts[A], sp[-1]);
        vm.class_version++;
        sp--;
        NEXT;
    }
    CASE(FIELDS): {
        AS_CLOSURE(sp[-1])->owner = AS_CLASS(sp[-2]);
        AS_CLASS(sp[-2])->fields = sp[-1];
        sp--;
        NEXT;
    }
    CASE(CHECK_CLASS):
        if (!IS_CLASS(sp[-1])) TRY(raise_error("TypeError", "`extend` adds functions to a class, but this is a value of type %s.", type_name(sp[-1])));
        NEXT;

    CASE(SAY): {
        int n = A;
        Buffer b = {0};
        SYNC();
        for (int i = n; i > 0; i--) {
            if (i < n) buf_char(&b, ' ');
            if (UNLIKELY(!value_write(&b, sp[-i], false))) {
                buf_free(&b);
                goto error;
            }
        }
        buf_char(&b, '\n');
        fwrite(b.data, 1, (size_t)b.len, stdout);
        buf_free(&b);
        sp -= n;
        NEXT;
    }
    CASE(FAIL): {
        Value v = sp[-1];
        SYNC();
        Value base_error = UNSET;
        module_get(vm.builtins, text_intern_c("Error"), &base_error);
        if (IS_TEXT(v)) {
            raise_error("Error", "%s", "");
            instance_set(AS_INSTANCE(vm.error), vm.s_message, v);
        } else if (IS_INSTANCE(v) && IS_CLASS(base_error) && class_is(AS_INSTANCE(v)->cls, AS_CLASS(base_error))) {
            raise_value(v);
        } else {
            raise_error("TypeError", "`fail` needs text or an Error, like: fail \"That didn't work\"");
        }
        goto error;
    }
    CASE(TRY): {
        if (vm.handler_count == vm.handler_cap) {
            vm.handler_cap = vm.handler_cap ? vm.handler_cap * 2 : 16;
            vm.handlers = realloc(vm.handlers, sizeof(Handler) * (size_t)vm.handler_cap);
            if (!vm.handlers) abort();
        }
        vm.handlers[vm.handler_count++] = (Handler){vm.frame_count - 1, fn->code + A, sp};
        NEXT;
    }
    CASE(POP_TRY): vm.handler_count--; NEXT;

    CASE(FOR_PREP): {
        TRY(iterable(&sp[-1]));
        slots[A] = *--sp;
        begin_for(&slots[A]);
        NEXT;
    }
    CASE(FOR_NEXT): {
        uint32_t exit = *ip++;
        Value *state = &slots[A], first, item;
        if (IS_RANGE(state[0])) {
            int64_t i = state[1].as.i;
            if (i >= state[2].as.i) {
                ip = fn->code + exit;
                NEXT;
            }
            state[1].as.i = i + 1;
            *sp++ = INT(AS_RANGE(state[0])->from + i * AS_RANGE(state[0])->by);
            NEXT;
        }
        int more = next_item(state, &first, &item);
        if (UNLIKELY(more < 0)) TRY(false);
        if (more) *sp++ = IS_MAP(state[2]) ? first : item;
        else ip = fn->code + exit;
        NEXT;
    }
    CASE(FOR_NEXT2): {
        uint32_t exit = *ip++;
        Value first, item;
        int more = next_item(&slots[A], &first, &item);
        if (UNLIKELY(more < 0)) TRY(false);
        if (more) {
            *sp++ = first;
            *sp++ = item;
        } else {
            ip = fn->code + exit;
        }
        NEXT;
    }
    CASE(REPEAT_PREP): {
        int64_t n;
        if (!whole_number(sp[-1], &n)) TRY(raise_error("TypeError", "`repeat` needs a whole number, like: repeat 3"));
        slots[A] = INT(n);
        sp--;
        NEXT;
    }
    CASE(REPEAT_NEXT): {
        uint32_t exit = *ip++;
        if (slots[A].as.i-- <= 0) ip = fn->code + exit;
        NEXT;
    }
    CASE(USE): {
        Value v;
        TRY(vm_use(fn->module, AS_TEXT(consts[A]), &v));
        *sp++ = v;
        NEXT;
    }

#ifndef USE_GOTO
        }
    }
#endif

error:
    error_locate();
    if (vm.handler_count && vm.handlers[vm.handler_count - 1].frame >= base) {
        Handler h = vm.handlers[--vm.handler_count];
        close_upvalues(vm.frames[h.frame].slots + vm.frames[h.frame].closure->fn->locals);
        vm.frame_count = h.frame + 1;
        vm.frames[h.frame].ip = h.target;
        vm.sp = h.sp;
        PUSH(vm.error);
        vm.error = UNSET;
        ENTER();
#ifdef USE_GOTO
        NEXT;
#else
        goto resume;
#endif
    }
    close_upvalues(vm.frames[base].slots);
    vm.frame_count = base;
    return false;
}

/* ----------------------------------------------------------------- modules */

bool vm_run_module(Module *m, const char *source, bool echo, Value *out) {
    Function *f = compile(m, source, echo);
    if (!f) return false;
    return vm_call(OBJ(closure_new(f)), 0, NULL, out);
}

void vm_init(int argc, char **argv) {
    memset(&vm, 0, sizeof vm);
    vm.argc = argc;
    vm.argv = argv;
    vm.stack = malloc(sizeof(Value) * STACK_SIZE);
    vm.frames = malloc(sizeof(Frame) * MAX_FRAMES);
    if (!vm.stack || !vm.frames) {
        fputs("Boa needs more memory to start.\n", stderr);
        exit(70);
    }
    vm.sp = vm.stack;
    vm.error = UNSET;
    vm.next_gc = 8 * 1024 * 1024;
    vm.class_version = 1;
    vm.gc_stress = getenv("BOA_GC_STRESS") != NULL;

    vm.s_init = text_intern_c("init");
    vm.s_text = text_intern_c("text");
    vm.s_length = text_intern_c("length");
    vm.s_each = text_intern_c("each");
    vm.s_has = text_intern_c("has");
    vm.s_message = text_intern_c("message");
    vm.s_line = text_intern_c("line");
    vm.s_column = text_intern_c("_column");
    vm.s_width = text_intern_c("_width");
    vm.s_file = text_intern_c("file");
    vm.s_trace = text_intern_c("trace");
    vm.s_source = text_intern_c("_source");
    vm.s_negate = text_intern_c("negate");
    vm.s_self = text_intern_c("self");
    vm.s_name = text_intern_c("name");
    install_types();
    install_modules();
}

void vm_free(void) {
    while (vm.objects) {
        Obj *next = vm.objects->next;
        free_object(vm.objects);
        free(vm.objects);
        vm.objects = next;
    }
    table_free(&vm.interned);
    table_free(&vm.modules);
    free(vm.gray);
    free(vm.handlers);
    free(vm.stack);
    free(vm.frames);
}
