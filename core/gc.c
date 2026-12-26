/* gc.c - mark-and-sweep garbage collection.
 *
 * Collection only happens when the VM asks for it between instructions. At
 * that point everything alive is reachable from the stack, the call frames,
 * the modules or the built-in types. */
#include "boa.h"

#include <stdlib.h>

static void mark(Obj *o) {
    if (!o || o->marked) return;
    o->marked = 1;
    if (o->type == O_TEXT || o->type == O_BIG || o->type == O_RANGE) return;
    if (vm.gray_count == vm.gray_cap) {
        vm.gray_cap = vm.gray_cap ? vm.gray_cap * 2 : 256;
        vm.gray = realloc(vm.gray, sizeof(Obj *) * (size_t)vm.gray_cap);
        if (!vm.gray) {
            fputs("Boa ran out of memory.\n", stderr);
            exit(70);
        }
    }
    vm.gray[vm.gray_count++] = o;
}

static void mark_value(Value v) {
    if (IS_OBJ(v)) mark(v.as.o);
}

static void mark_table(Table *t) {
    for (int i = 0; i < t->used; i++) {
        mark_value(t->entries[i].key);
        mark_value(t->entries[i].value);
    }
}

static void mark_children(Obj *o) {
    switch ((ObjType)o->type) {
    case O_TEXT:
    case O_BIG:
    case O_RANGE:
        break;
    case O_LIST: {
        List *l = (List *)o;
        for (int i = 0; i < l->count; i++) mark_value(l->items[i]);
        break;
    }
    case O_MAP:
        mark_table(&((Map *)o)->table);
        break;
    case O_FUNCTION: {
        Function *f = (Function *)o;
        mark((Obj *)f->name);
        mark((Obj *)f->module);
        for (int i = 0; i < f->const_count; i++) mark_value(f->consts[i]);
        for (int i = 0; i < f->locals; i++) mark((Obj *)f->local_names[i]);
        break;
    }
    case O_CLOSURE: {
        Closure *c = (Closure *)o;
        mark((Obj *)c->fn);
        mark((Obj *)c->owner);
        for (int i = 0; i < c->fn->upvalues; i++) mark((Obj *)c->up[i]);
        break;
    }
    case O_UPVALUE:
        mark_value(*((Upvalue *)o)->at);
        break;
    case O_NATIVE:
        mark((Obj *)((Native *)o)->name);
        break;
    case O_BOUND:
        mark_value(((Bound *)o)->self);
        mark_value(((Bound *)o)->method);
        break;
    case O_CLASS: {
        Class *c = (Class *)o;
        mark((Obj *)c->name);
        mark((Obj *)c->parent);
        mark_table(&c->methods);
        mark_table(&c->slots);
        mark_value(c->fields);
        mark_value(c->make);
        break;
    }
    case O_INSTANCE: {
        Instance *in = (Instance *)o;
        mark((Obj *)in->cls);
        for (int i = 0; i < in->count; i++) mark_value(in->fields[i]);
        break;
    }
    case O_MODULE: {
        Module *m = (Module *)o;
        mark((Obj *)m->name);
        mark((Obj *)m->path);
        mark((Obj *)m->source);
        mark_table(&m->names);
        for (int i = 0; i < m->count; i++) mark_value(m->values[i]);
        break;
    }
    }
}

size_t object_size(Obj *o) {
    switch ((ObjType)o->type) {
    case O_TEXT: return sizeof(Text) + (size_t)((Text *)o)->len + 1;
    case O_BIG: return sizeof(Big) + sizeof(uint32_t) * (size_t)((Big *)o)->count;
    case O_LIST: return sizeof(List);
    case O_MAP: return sizeof(Map);
    case O_RANGE: return sizeof(Range);
    case O_FUNCTION: return sizeof(Function);
    case O_CLOSURE: return sizeof(Closure) + sizeof(Upvalue *) * (size_t)((Closure *)o)->fn->upvalues;
    case O_UPVALUE: return sizeof(Upvalue);
    case O_NATIVE: return sizeof(Native);
    case O_BOUND: return sizeof(Bound);
    case O_CLASS: return sizeof(Class);
    case O_INSTANCE: return sizeof(Instance);
    case O_MODULE: return sizeof(Module);
    }
    return 0;
}

void free_object(Obj *o) {
    /* A closure's size depends on its function, so sizes are read before
     * anything is freed; see gc_collect. */
    switch ((ObjType)o->type) {
    case O_LIST:
        boa_realloc(((List *)o)->items, sizeof(Value) * (size_t)((List *)o)->cap, 0);
        break;
    case O_MAP:
        table_free(&((Map *)o)->table);
        break;
    case O_FUNCTION: {
        Function *f = (Function *)o;
        free(f->code);
        free(f->pos);
        free(f->consts);
        free(f->caches);
        free(f->local_names);
        break;
    }
    case O_CLASS:
        table_free(&((Class *)o)->methods);
        table_free(&((Class *)o)->slots);
        break;
    case O_INSTANCE:
        boa_realloc(((Instance *)o)->fields, sizeof(Value) * (size_t)((Instance *)o)->count, 0);
        break;
    case O_MODULE:
        table_free(&((Module *)o)->names);
        boa_realloc(((Module *)o)->values, sizeof(Value) * (size_t)((Module *)o)->cap, 0);
        break;
    default:
        break;
    }
}

static void mark_roots(void) {
    for (Value *v = vm.stack; v < vm.sp; v++) mark_value(*v);
    for (int i = 0; i < vm.frame_count; i++) mark((Obj *)vm.frames[i].closure);
    for (Upvalue *u = vm.open_upvalues; u; u = u->next_open) mark((Obj *)u);
    mark_value(vm.error);
    mark_table(&vm.modules);
    mark((Obj *)vm.builtins);
    mark((Obj *)vm.main_path);
    mark((Obj *)vm.bundle);
    Class *types[] = {vm.t_none, vm.t_bool, vm.t_number, vm.t_text, vm.t_list,
                      vm.t_map, vm.t_range, vm.t_function, vm.t_class, vm.t_module};
    for (size_t i = 0; i < sizeof types / sizeof *types; i++) mark((Obj *)types[i]);
    Text *names[] = {vm.s_init, vm.s_text, vm.s_length, vm.s_each, vm.s_has, vm.s_message,
                     vm.s_line, vm.s_column, vm.s_width, vm.s_file, vm.s_trace, vm.s_source,
                     vm.s_negate, vm.s_self, vm.s_name};
    for (size_t i = 0; i < sizeof names / sizeof *names; i++) mark((Obj *)names[i]);
}

void gc_collect(void) {
    mark_roots();
    while (vm.gray_count) mark_children(vm.gray[--vm.gray_count]);

    /* Interned names nobody uses any more are dropped from the table. */
    for (int i = 0; i < vm.interned.used; i++) {
        Value key = vm.interned.entries[i].key;
        if (IS_OBJ(key) && !key.as.o->marked) table_remove(&vm.interned, key);
    }

    Obj *dead = NULL;
    Obj **link = &vm.objects;
    while (*link) {
        Obj *o = *link;
        if (o->marked) {
            o->marked = 0;
            link = &o->next;
        } else {
            *link = o->next;
            o->next = dead;
            dead = o;
            vm.allocated -= object_size(o);
        }
    }
    while (dead) {
        Obj *next = dead->next;
        free_object(dead);
        free(dead);
        dead = next;
    }
    vm.next_gc = vm.allocated * 2;
    if (vm.next_gc < 8 * 1024 * 1024) vm.next_gc = 8 * 1024 * 1024;
}
