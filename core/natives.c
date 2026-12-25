/* natives.c - the modules only C can provide (files, clock, processes), and
 * finding and loading modules. Their names start with _ because programs use
 * the friendlier libraries in lib/ that are built on them. */
#include "boa.h"

#include <dirent.h>
#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#ifdef _WIN32
#include <direct.h>
#include <io.h>
#include <windows.h>
#undef near /* windows.h claims this word */
#define popen _popen
#define pclose _pclose
#define make_dir(p) _mkdir(p)
#else
#include <sys/time.h>
#include <sys/wait.h>
#define make_dir(p) mkdir(p, 0777)
#endif
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif

#define NATIVE(name) static bool name(int argc, Value *args, Value *out)
#define NO_ARGS (void)argc, (void)args
#define GIVEN(i) (!IS_UNSET(args[i]))

static bool want_text(Value v, const char *who, const char **out) {
    if (!IS_TEXT(v)) return raise_error("TypeError", "%s needs text, not a value of type %s.", who, type_name(v));
    if ((int)strlen(AS_TEXT(v)->data) != AS_TEXT(v)->len) return raise_error("ValueError", "%s can't use text with a \\0 in it.", who);
    *out = AS_TEXT(v)->data;
    return true;
}

static bool want_whole(Value v, const char *who, int64_t *out) {
    return whole_number(v, out) || raise_error("TypeError", "%s needs a whole number, not a value of type %s.", who, type_name(v));
}

static bool want_number(Value v, const char *who, double *out) {
    if (!IS_NUMBER(v)) return raise_error("TypeError", "%s needs a number, not a value of type %s.", who, type_name(v));
    *out = num_double(v);
    return true;
}

/* ------------------------------------------------------------------- files */

char *read_file(const char *path, int *len) {
    struct stat info;
    if (stat(path, &info) == 0 && S_ISDIR(info.st_mode)) {
        errno = EISDIR;
        return NULL;
    }
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    size_t cap = 4096, used = 0;
    char *data = malloc(cap);
    while (data) {
        used += fread(data + used, 1, cap - used - 1, f);
        if (used < cap - 1) break;
        if (cap > (size_t)MAX_TEXT) {
            free(data);
            fclose(f);
            errno = EFBIG;
            return NULL;
        }
        char *more = realloc(data, cap * 2);
        if (!more) free(data);
        data = more;
        cap *= 2;
    }
    fclose(f);
    if (!data) {
        errno = ENOMEM;
        return NULL;
    }
    data[used] = 0;
    *len = (int)used;
    return data;
}

static bool file_error(const char *verb, const char *path) {
    int code = errno;
    if (code == ENOENT) return raise_error("FileError", "I can't %s \"%s\", because it doesn't exist.", verb, path);
    if (code == EACCES || code == EPERM) return raise_error("FileError", "I'm not allowed to %s \"%s\".", verb, path);
    if (code == EISDIR) return raise_error("FileError", "I can't %s \"%s\", because it's a folder.", verb, path);
    if (code == EEXIST) return raise_error("FileError", "I can't %s \"%s\", because it already exists.", verb, path);
    if (code == ENOTEMPTY) return raise_error("FileError", "I can't %s \"%s\", because it isn't empty.", verb, path);
    return raise_error("FileError", "I can't %s \"%s\": %s.", verb, path, strerror(code));
}

NATIVE(files_read) {
    (void)argc;
    const char *path;
    int len;
    if (!want_text(args[0], "read()", &path)) return false;
    char *data = read_file(path, &len);
    if (!data) return file_error("read", path);
    if (!utf8_valid(data, len)) {
        free(data);
        return raise_error("FileError", "\"%s\" isn't a text file.", path);
    }
    *out = OBJ(text_new(data, len));
    free(data);
    return true;
}

NATIVE(files_read_bytes) {
    (void)argc;
    const char *path;
    int len;
    if (!want_text(args[0], "read_bytes()", &path)) return false;
    char *data = read_file(path, &len);
    if (!data) return file_error("read", path);
    List *l = list_new(len);
    for (int i = 0; i < len; i++) list_add(l, INT((unsigned char)data[i]));
    free(data);
    *out = OBJ(l);
    return true;
}

static bool put(Value *args, const char *mode, const char *who) {
    const char *path;
    if (!want_text(args[0], who, &path)) return false;
    Text *t = value_text(args[1]);
    if (!t) return false;
    FILE *f = fopen(path, mode);
    if (!f) return file_error("write to", path);
    bool ok = fwrite(t->data, 1, (size_t)t->len, f) == (size_t)t->len;
    if (fclose(f) != 0) ok = false;
    return ok || file_error("write to", path);
}

NATIVE(files_write) {
    (void)argc;
    *out = NONE;
    return put(args, "wb", "write()");
}

NATIVE(files_append) {
    (void)argc;
    *out = NONE;
    return put(args, "ab", "append()");
}

NATIVE(files_write_bytes) {
    (void)argc;
    const char *path;
    if (!want_text(args[0], "write_bytes()", &path)) return false;
    if (!IS_LIST(args[1])) return raise_error("TypeError", "write_bytes() needs a list of numbers from 0 to 255.");
    List *l = AS_LIST(args[1]);
    for (int i = 0; i < l->count; i++) {
        int64_t byte;
        if (!whole_number(l->items[i], &byte) || byte < 0 || byte > 255) return raise_error("ValueError", "write_bytes() needs a list of numbers from 0 to 255.");
    }
    FILE *f = fopen(path, "wb");
    if (!f) return file_error("write to", path);
    bool ok = true;
    for (int i = 0; i < l->count && ok; i++) {
        int64_t byte = 0;
        whole_number(l->items[i], &byte);
        ok = fputc((int)byte, f) != EOF;
    }
    if (fclose(f) != 0) ok = false;
    *out = NONE;
    return ok || file_error("write to", path);
}

NATIVE(files_copy) {
    (void)argc;
    const char *from, *to;
    char block[65536];
    if (!want_text(args[0], "copy()", &from) || !want_text(args[1], "copy()", &to)) return false;
    struct stat a, b;
    if (stat(from, &a) != 0) return file_error("copy", from);
    if (S_ISDIR(a.st_mode)) {
        errno = EISDIR;
        return file_error("copy", from);
    }
#ifndef _WIN32
    if (stat(to, &b) == 0 && a.st_dev == b.st_dev && a.st_ino == b.st_ino)
        return raise_error("FileError", "I can't copy \"%s\" onto itself.", from);
#else
    (void)b;
#endif
    FILE *in = fopen(from, "rb");
    if (!in) return file_error("copy", from);
    FILE *of = fopen(to, "wb");
    if (!of) {
        file_error("write to", to);
        fclose(in);
        return false;
    }
    size_t n;
    bool ok = true;
    while (ok && (n = fread(block, 1, sizeof block, in)) > 0) ok = fwrite(block, 1, n, of) == n;
    if (ferror(in)) ok = false;
    fclose(in);
    if (fclose(of) != 0) ok = false;
    *out = NONE;
    return ok || file_error("write to", to);
}

NATIVE(files_kind) {
    (void)argc;
    const char *path;
    struct stat info;
    if (!want_text(args[0], "This", &path)) return false;
    *out = NONE;
    if (stat(path, &info) == 0) *out = OBJ(text_from(S_ISDIR(info.st_mode) ? "folder" : "file"));
    return true;
}

NATIVE(files_info) {
    (void)argc;
    const char *path;
    struct stat info;
    if (!want_text(args[0], "This", &path)) return false;
    if (stat(path, &info) != 0) return file_error("look at", path);
    List *l = list_new(2);
    list_add(l, INT((int64_t)info.st_size));
    list_add(l, INT((int64_t)info.st_mtime));
    *out = OBJ(l);
    return true;
}

NATIVE(files_list) {
    (void)argc;
    const char *path;
    if (!want_text(args[0], "list()", &path)) return false;
    DIR *d = opendir(path);
    if (!d) return file_error("look in", path);
    List *l = list_new(0);
    struct dirent *e;
    while ((e = readdir(d)))
        if (strcmp(e->d_name, ".") != 0 && strcmp(e->d_name, "..") != 0 && utf8_valid(e->d_name, (int)strlen(e->d_name)))
            list_add(l, OBJ(text_from(e->d_name)));
    closedir(d);
    *out = OBJ(l);
    return true;
}

NATIVE(files_delete) {
    (void)argc;
    const char *path;
    struct stat info;
    if (!want_text(args[0], "delete()", &path)) return false;
    if (stat(path, &info) == 0 && S_ISDIR(info.st_mode)) {
        if (rmdir(path) != 0) return file_error("delete", path);
    } else if (remove(path) != 0) {
        return file_error("delete", path);
    }
    *out = NONE;
    return true;
}

NATIVE(files_make_folder) {
    (void)argc;
    const char *path;
    if (!want_text(args[0], "make_folder()", &path)) return false;
    *out = NONE;
    return make_dir(path) == 0 || file_error("make", path);
}

NATIVE(files_rename) {
    (void)argc;
    const char *from, *to;
    if (!want_text(args[0], "move()", &from) || !want_text(args[1], "move()", &to)) return false;
    *out = NONE;
    return rename(from, to) == 0 || file_error("move", from);
}

NATIVE(files_make_executable) {
    (void)argc;
    const char *path;
    if (!want_text(args[0], "make_executable()", &path)) return false;
    *out = NONE;
#ifndef _WIN32
    if (chmod(path, 0755) != 0) return file_error("change", path);
#endif
    return true;
}

NATIVE(files_folder) {
    NO_ARGS;
    char path[4096];
    if (!getcwd(path, sizeof path)) return file_error("find", "the current folder");
    *out = OBJ(text_from(path));
    return true;
}

/* ------------------------------------------------------------------ system */

NATIVE(sys_args) {
    NO_ARGS;
    List *l = list_new(vm.argc);
    for (int i = 1; i < vm.argc; i++) list_add(l, OBJ(text_from(vm.argv[i])));
    *out = OBJ(l);
    return true;
}

NATIVE(sys_env) {
    (void)argc;
    const char *name;
    if (!want_text(args[0], "env()", &name)) return false;
    const char *value = getenv(name);
    *out = value ? OBJ(text_from(value)) : NONE;
    return true;
}

NATIVE(sys_exit) {
    (void)argc, (void)out;
    int64_t code = 0;
    if (GIVEN(0) && !want_whole(args[0], "exit()", &code)) return false;
    fflush(stdout);
    exit((int)code);
}

NATIVE(sys_platform) {
    NO_ARGS;
#if defined(_WIN32)
    *out = OBJ(text_from("windows"));
#elif defined(__APPLE__)
    *out = OBJ(text_from("mac"));
#else
    *out = OBJ(text_from("linux"));
#endif
    return true;
}

NATIVE(sys_clock) {
    NO_ARGS;
#ifdef _WIN32
    LARGE_INTEGER count, rate;
    QueryPerformanceCounter(&count);
    QueryPerformanceFrequency(&rate);
    *out = FLOAT((double)count.QuadPart / (double)rate.QuadPart);
#else
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    *out = FLOAT((double)t.tv_sec + (double)t.tv_nsec / 1e9);
#endif
    return true;
}

NATIVE(sys_now) {
    NO_ARGS;
#ifdef _WIN32
    FILETIME f;
    GetSystemTimeAsFileTime(&f);
    uint64_t t = ((uint64_t)f.dwHighDateTime << 32) | f.dwLowDateTime;
    *out = FLOAT((double)t / 1e7 - 11644473600.0);
#else
    struct timeval t;
    gettimeofday(&t, NULL);
    *out = FLOAT((double)t.tv_sec + (double)t.tv_usec / 1e6);
#endif
    return true;
}

/* Seconds that local time is ahead of UTC at a given moment. */
NATIVE(sys_utc_offset) {
    (void)argc;
    int64_t when;
    if (!want_whole(args[0], "utc_offset()", &when)) return false;
    time_t t = (time_t)when;
    struct tm *g = gmtime(&t);
    if (!g) {
        *out = INT(0);
        return true;
    }
    struct tm utc = *g;
    struct tm local = *localtime(&t);
    int days = local.tm_yday - utc.tm_yday;
    if (local.tm_year != utc.tm_year) days = local.tm_year > utc.tm_year ? 1 : -1;
    *out = INT(((days * 24 + local.tm_hour - utc.tm_hour) * 60 + local.tm_min - utc.tm_min) * 60 + local.tm_sec - utc.tm_sec);
    return true;
}

NATIVE(sys_sleep) {
    (void)argc;
    double seconds;
    if (!want_number(args[0], "wait()", &seconds)) return false;
    fflush(stdout);
    if (seconds > 0) {
#ifdef _WIN32
        Sleep((DWORD)(seconds * 1000));
#else
        struct timespec t;
        if (seconds > 1e9) seconds = 1e9;
        t.tv_sec = (time_t)seconds;
        t.tv_nsec = (long)((seconds - floor(seconds)) * 1e9);
        while (nanosleep(&t, &t) != 0 && errno == EINTR) {}
#endif
    }
    *out = NONE;
    return true;
}

NATIVE(sys_run) {
    (void)argc;
    const char *command;
    if (!want_text(args[0], "run()", &command)) return false;
    fflush(stdout);
#ifdef _WIN32
    /* cmd.exe removes one pair of quotes from around the whole command. */
    Buffer quoted = {0};
    buf_printf(&quoted, "\"%s\"", command);
    buf_char(&quoted, 0);
    FILE *p = popen(quoted.data, "r");
    buf_free(&quoted);
#else
    FILE *p = popen(command, "r");
#endif
    if (!p) return raise_error("Error", "I couldn't start that command: %s.", strerror(errno));
    Buffer b = {0};
    char block[4096];
    size_t n;
    while ((n = fread(block, 1, sizeof block, p)) > 0) buf_add(&b, block, (int)n);
    int code = pclose(p);
#ifndef _WIN32
    code = WIFEXITED(code) ? WEXITSTATUS(code) : 128 + WTERMSIG(code);
#endif
    if (!utf8_valid(b.data, b.len)) {
        buf_free(&b);
        return raise_error("ValueError", "That command's output isn't text.");
    }
    List *l = list_new(2);
    list_add(l, INT(code));
    list_add(l, OBJ(buf_text(&b)));
    *out = OBJ(l);
    return true;
}

NATIVE(sys_read_line) {
    NO_ARGS;
    Buffer b = {0};
    int c;
    fflush(stdout);
    while ((c = getchar()) != EOF && c != '\n') buf_char(&b, (char)c);
    *out = NONE;
    if (c == EOF && b.len == 0) return true;
    if (b.len && b.data[b.len - 1] == '\r') b.len--;
    if (!utf8_valid(b.data, b.len)) {
        buf_free(&b);
        return raise_error("InputError", "That isn't text I can read.");
    }
    *out = OBJ(buf_text(&b));
    return true;
}

NATIVE(sys_write_error) {
    (void)argc;
    Text *t = value_text(args[0]);
    if (!t) return false;
    fflush(stdout);
    fwrite(t->data, 1, (size_t)t->len, stderr);
    *out = NONE;
    return true;
}

NATIVE(sys_is_terminal) {
    NO_ARGS;
    *out = BOOL(isatty(fileno(stdin)) && isatty(fileno(stdout)));
    return true;
}

NATIVE(sys_program) {
    NO_ARGS;
    char path[4096];
    *out = NONE;
#if defined(_WIN32)
    DWORD n = GetModuleFileNameA(NULL, path, sizeof path);
    if (n > 0 && n < sizeof path) *out = OBJ(text_from(path));
#elif defined(__APPLE__)
    uint32_t size = sizeof path;
    if (_NSGetExecutablePath(path, &size) == 0) *out = OBJ(text_from(path));
#else
    ssize_t n = readlink("/proc/self/exe", path, sizeof path - 1);
    if (n > 0) *out = OBJ(text_new(path, (int)n));
#endif
    if (IS_NONE(*out) && vm.argc > 0) *out = OBJ(text_from(vm.argv[0]));
    return true;
}

/* -------------------------------------------------------------------- math */

#define MATH(name, call, test, complaint)                                                      \
    NATIVE(math_##name) {                                                                      \
        (void)argc;                                                                            \
        double x;                                                                              \
        if (!want_number(args[0], #name "()", &x)) return false;                               \
        if (!(test)) return raise_error("MathError", complaint);                               \
        *out = FLOAT(call(x));                                                                 \
        return true;                                                                           \
    }
MATH(sqrt, sqrt, !(x < 0), "A negative number has no square root.")
MATH(sin, sin, isfinite(x), "sin() needs an ordinary number.")
MATH(cos, cos, isfinite(x), "cos() needs an ordinary number.")
MATH(tan, tan, isfinite(x), "tan() needs an ordinary number.")
MATH(asin, asin, fabs(x) <= 1, "asin() needs a number from -1 to 1.")
MATH(acos, acos, fabs(x) <= 1, "acos() needs a number from -1 to 1.")
MATH(atan, atan, !isnan(x), "atan() needs an ordinary number.")
MATH(exp, exp, !isnan(x), "exp() needs an ordinary number.")
MATH(log, log, x > 0, "Only numbers above 0 have a logarithm.")
MATH(log2, log2, x > 0, "Only numbers above 0 have a logarithm.")
MATH(log10, log10, x > 0, "Only numbers above 0 have a logarithm.")

NATIVE(math_atan2) {
    (void)argc;
    double y, x;
    if (!want_number(args[0], "atan2()", &y) || !want_number(args[1], "atan2()", &x)) return false;
    *out = FLOAT(atan2(y, x));
    return true;
}

NATIVE(math_floor) {
    (void)argc;
    double x;
    if (!want_number(args[0], "floor()", &x)) return false;
    if (!IS_FLOAT(args[0])) *out = args[0];
    else if (!isfinite(x)) return raise_error("MathError", "I can't turn that into a whole number.");
    else *out = num_from_double(floor(x));
    return true;
}

NATIVE(math_infinity) {
    NO_ARGS;
    *out = FLOAT(INFINITY);
    return true;
}

/* ------------------------------------------------------------------ random */

static uint64_t random_state[4];
static uint64_t rotate(uint64_t x, int k) { return (x << k) | (x >> (64 - k)); }

/* xoshiro256** by David Blackman and Sebastiano Vigna (public domain). */
static uint64_t random_next(void) {
    uint64_t *s = random_state, result = rotate(s[1] * 5, 7) * 9, t = s[1] << 17;
    s[2] ^= s[0];
    s[3] ^= s[1];
    s[1] ^= s[2];
    s[0] ^= s[3];
    s[2] ^= t;
    s[3] = rotate(s[3], 45);
    return result;
}

static void random_start(uint64_t seed) {
    for (int i = 0; i < 4; i++) {
        uint64_t z = (seed += 0x9E3779B97F4A7C15ULL);
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
        random_state[i] = z ^ (z >> 31);
    }
}

NATIVE(random_seed) {
    (void)argc;
    int64_t seed;
    if (!want_whole(args[0], "seed()", &seed)) return false;
    random_start((uint64_t)seed);
    *out = NONE;
    return true;
}

NATIVE(random_fraction) {
    NO_ARGS;
    *out = FLOAT((double)(random_next() >> 11) / 9007199254740992.0);
    return true;
}

/* A whole number from 0 up to, but not including, the limit. */
NATIVE(random_below) {
    (void)argc;
    int64_t limit;
    if (!want_whole(args[0], "below()", &limit)) return false;
    if (limit < 1) return raise_error("ValueError", "below() needs a number above 0.");
    uint64_t n = (uint64_t)limit, reject = (0 - n) % n, r;
    do r = random_next();
    while (r < reject);
    *out = INT((int64_t)(r % n));
    return true;
}

/* -------------------------------------------------------------------- bits */

#define BITS(name, expression)                                                                      \
    NATIVE(bits_##name) {                                                                           \
        (void)argc;                                                                                 \
        int64_t a, b;                                                                               \
        if (!want_whole(args[0], #name "()", &a) || !want_whole(args[1], #name "()", &b)) return false; \
        *out = INT(expression);                                                                     \
        return true;                                                                                \
    }
BITS(both, a &b)
BITS(either, a | b)
BITS(differ, a ^ b)
BITS(left, b < 0 || b > 63 ? 0 : (int64_t)((uint64_t)a << b))
BITS(right, b < 0 || b > 63 ? (a < 0 ? -1 : 0) : a >> b)

/* -------------------------------------------------------------- the core */

static const char *lib_source(const char *name, char **owned) {
    *owned = NULL;
    const char *folder = getenv("BOA_LIB");
#ifdef BOA_BOOTSTRAP
    if (!folder) folder = "lib";
#endif
    if (folder) {
        char path[4096];
        int len;
        snprintf(path, sizeof path, "%s/%s.boa", folder, name);
        *owned = read_file(path, &len);
        if (*owned) return *owned;
    }
    for (const LibFile *f = boa_lib_files; f->name; f++)
        if (strcmp(f->name, name) == 0) return f->source;
    return NULL;
}

static bool load(Module *m, const char *key, const char *source) {
    Value ignored, k = OBJ(text_from(key));
    table_set(&vm.modules, k, OBJ(m));
    if (vm_run_module(m, source, false, &ignored)) return true;
    table_remove(&vm.modules, k);
    return false;
}

bool load_prelude(void) {
    char *owned;
    Value ignored;
    const char *source = lib_source("prelude", &owned);
    if (!source) {
        fputs("Boa can't find its library. Set BOA_LIB to the folder with prelude.boa.\n", stderr);
        return false;
    }
    bool ok = vm_run_module(vm.builtins, source, false, &ignored);
    free(owned);
    return ok;
}

static bool use_lib(const char *name, bool from_lib, Value *out, bool *found) {
    char key[300];
    Value v;
    *found = false;
    if (strlen(name) > 200 || (name[0] == '_' && !from_lib)) return true;
    snprintf(key, sizeof key, "lib:%s", name);
    if (table_get(&vm.modules, OBJ(text_from(key)), &v)) {
        *found = true;
        *out = v;
        return true;
    }
    char *owned;
    const char *source = strcmp(name, "prelude") == 0 ? NULL : lib_source(name, &owned);
    if (!source) return true;
    *found = true;
    Module *m = module_new(text_from(name), text_from(key));
    m->is_lib = true;
    bool ok = load(m, key, source);
    free(owned);
    *out = OBJ(m);
    return ok;
}

/* The source of a user's file: from the bundle in a built program, or disk. */
static bool user_source(const char *path, char **source) {
    int len;
    Value v;
    *source = NULL;
    if (vm.bundle) {
        if (!table_get(&vm.bundle->table, OBJ(text_from(path)), &v) || !IS_TEXT(v)) return false;
        *source = malloc((size_t)AS_TEXT(v)->len + 1);
        if (!*source) return false;
        memcpy(*source, AS_TEXT(v)->data, (size_t)AS_TEXT(v)->len + 1);
        return true;
    }
    *source = read_file(path, &len);
    if (*source && (int)strlen(*source) != len) {
        free(*source);
        *source = NULL;
    }
    return *source != NULL;
}

static bool use_file(Text *near, const char *name, Value *out, bool *found) {
    char path[4096];
    const char *base = near ? near->data : "";
    int folder = 0;
    for (int i = 0; base[i]; i++)
        if (base[i] == '/' || base[i] == '\\') folder = i + 1;
    *found = false;
    if (snprintf(path, sizeof path, "%.*s%s.boa", folder, base, name) >= (int)sizeof path) return true;
    if (near && strcmp(path, near->data) == 0) return true; /* a file named like the library it uses */
    if (table_get(&vm.modules, OBJ(text_from(path)), out)) {
        *found = true;
        return true;
    }
    char *source;
    if (!user_source(path, &source)) return true;
    *found = true;
    Module *m = module_new(text_from(name), text_from(path));
    bool ok = load(m, path, source);
    free(source);
    *out = OBJ(m);
    return ok;
}

bool vm_use(Module *from, Text *name, Value *out) {
    bool found = false;
    if (!from->is_lib) {
        if (!use_file(from->path, name->data, out, &found)) return false;
        if (!found && !use_file(vm.main_path, name->data, out, &found)) return false;
    }
    if (!found && !use_lib(name->data, from->is_lib, out, &found)) return false;
    if (found) return true;
    Table names = {0};
    for (const LibFile *f = boa_lib_files; f->name; f++) table_set(&names, OBJ(text_from(f->name)), NONE);
    Table *tables[] = {&names};
    const char *near = suggest(tables, 1, name->data, name->len);
    char hint[300] = "";
    if (near) snprintf(hint, sizeof hint, " Did you mean \"%s\"?", near);
    table_free(&names);
    return raise_error("NameError", "I can't find a library or file called \"%s\".%s", name->data, hint);
}

bool run_file(const char *path, Value *out) {
    char *source;
    errno = 0;
    if (!user_source(path, &source)) {
        if (errno == 0) return raise_error("FileError", "\"%s\" isn't a Boa program.", path);
        return file_error("run", path);
    }
    vm.main_path = text_from(path);
    Module *m = module_new(text_from("the main program"), vm.main_path);
    table_set(&vm.modules, OBJ(vm.main_path), OBJ(m));
    bool ok = vm_run_module(m, source, false, out);
    free(source);
    return ok;
}

NATIVE(core_run_file) {
    (void)argc;
    const char *path;
    return want_text(args[0], "run_file()", &path) && run_file(path, out);
}

/* A place to run code in piece by piece; its variables stay around. */
NATIVE(core_session) {
    (void)argc;
    if (!IS_TEXT(args[0])) return raise_error("TypeError", "session() needs a name.");
    *out = OBJ(module_new(AS_TEXT(args[0]), AS_TEXT(args[0])));
    return true;
}

NATIVE(core_run) {
    (void)argc;
    const char *source;
    if (!IS_MODULE(args[0])) return raise_error("TypeError", "run() needs a session.");
    return want_text(args[1], "run()", &source) && vm_run_module(AS_MODULE(args[0]), source, true, out);
}

NATIVE(core_check) {
    (void)argc;
    const char *source, *name;
    if (!want_text(args[0], "check()", &source) || !want_text(args[1], "check()", &name)) return false;
    *out = NONE;
    return compile(module_new(text_from("the main program"), AS_TEXT(args[1])), source, false) != NULL;
}

NATIVE(core_uses) {
    (void)argc;
    const char *source, *name;
    if (!want_text(args[0], "uses()", &source) || !want_text(args[1], "uses()", &name)) return false;
    List *l = list_new(0);
    *out = OBJ(l);
    return scan_uses(module_new(text_from("the main program"), AS_TEXT(args[1])), source, l);
}

NATIVE(core_report) {
    (void)argc;
    vm.error = args[0];
    report_error();
    *out = NONE;
    return true;
}

NATIVE(core_libraries) {
    NO_ARGS;
    List *l = list_new(0);
    for (const LibFile *f = boa_lib_files; f->name; f++)
        if (strcmp(f->name, "prelude") != 0 && strcmp(f->name, "cli") != 0) list_add(l, OBJ(text_from(f->name)));
    *out = OBJ(l);
    return true;
}

NATIVE(core_names) {
    (void)argc;
    List *l = list_new(0);
    Module *m = IS_MODULE(args[0]) ? AS_MODULE(args[0]) : vm.builtins;
    for (int i = 0; i < m->names.used; i++) {
        Text *name = AS_TEXT(m->names.entries[i].key);
        if (name->data[0] != '_' && !IS_UNSET(m->values[i])) list_add(l, OBJ(name));
    }
    *out = OBJ(l);
    return true;
}

NATIVE(core_bundle) {
    (void)argc;
    if (!IS_MAP(args[0])) return raise_error("TypeError", "bundle() needs a map.");
    vm.bundle = AS_MAP(args[0]);
    *out = NONE;
    return true;
}

/* A built program is Boa itself with "<payload><length: 20 digits>BOA-APP1"
 * after it. Gives back the payload, or none for plain Boa. */
#define APP_MARK "BOA-APP1"
NATIVE(core_payload) {
    NO_ARGS;
    Value path;
    char tail[29] = {0};
    *out = NONE;
    if (!sys_program(0, NULL, &path) || !IS_TEXT(path)) return true;
    FILE *f = fopen(AS_TEXT(path)->data, "rb");
    if (!f) return true;
    if (fseek(f, -28, SEEK_END) == 0 && fread(tail, 1, 28, f) == 28 && memcmp(tail + 20, APP_MARK, 8) == 0) {
        tail[20] = 0;
        long len = strtol(tail, NULL, 10);
        if (len > 0 && len < MAX_TEXT && fseek(f, -28 - len, SEEK_END) == 0) {
            Text *t = text_alloc((int)len);
            if (fread(t->data, 1, (size_t)len, f) == (size_t)len) *out = OBJ(text_finish(t));
            else text_finish(t);
        }
    }
    fclose(f);
    return true;
}

NATIVE(core_memory) {
    NO_ARGS;
    *out = INT((int64_t)vm.allocated);
    return true;
}

/* ------------------------------------------------------------- installation */

typedef struct {
    const char *name;
    NativeFn fn;
    int min, max;
} NativeEntry;

static void install(const char *name, const NativeEntry *entries) {
    char key[64];
    snprintf(key, sizeof key, "lib:%s", name);
    Module *m = module_new(text_from(name), text_from(key));
    m->is_lib = true;
    for (; entries->name; entries++) define_native(m, entries->name, entries->fn, entries->min, entries->max);
    table_set(&vm.modules, OBJ(text_from(key)), OBJ(m));
}

void install_modules(void) {
    static const NativeEntry files[] = {
        {"read", files_read, 1, 1}, {"read_bytes", files_read_bytes, 1, 1}, {"write", files_write, 2, 2},
        {"append", files_append, 2, 2}, {"write_bytes", files_write_bytes, 2, 2}, {"copy", files_copy, 2, 2},
        {"kind", files_kind, 1, 1}, {"info", files_info, 1, 1}, {"list", files_list, 1, 1},
        {"delete", files_delete, 1, 1}, {"make_folder", files_make_folder, 1, 1}, {"rename", files_rename, 2, 2},
        {"make_executable", files_make_executable, 1, 1}, {"folder", files_folder, 0, 0}, {0},
    };
    static const NativeEntry sys[] = {
        {"args", sys_args, 0, 0}, {"env", sys_env, 1, 1}, {"exit", sys_exit, 0, 1},
        {"platform", sys_platform, 0, 0}, {"clock", sys_clock, 0, 0}, {"now", sys_now, 0, 0},
        {"utc_offset", sys_utc_offset, 1, 1}, {"sleep", sys_sleep, 1, 1}, {"run", sys_run, 1, 1},
        {"read_line", sys_read_line, 0, 0}, {"write_error", sys_write_error, 1, 1},
        {"is_terminal", sys_is_terminal, 0, 0}, {"program", sys_program, 0, 0}, {0},
    };
    static const NativeEntry math[] = {
        {"sqrt", math_sqrt, 1, 1}, {"sin", math_sin, 1, 1}, {"cos", math_cos, 1, 1}, {"tan", math_tan, 1, 1},
        {"asin", math_asin, 1, 1}, {"acos", math_acos, 1, 1}, {"atan", math_atan, 1, 1}, {"exp", math_exp, 1, 1},
        {"log", math_log, 1, 1}, {"log2", math_log2, 1, 1}, {"log10", math_log10, 1, 1},
        {"atan2", math_atan2, 2, 2}, {"floor", math_floor, 1, 1}, {"infinity", math_infinity, 0, 0}, {0},
    };
    static const NativeEntry random[] = {
        {"seed", random_seed, 1, 1}, {"fraction", random_fraction, 0, 0}, {"below", random_below, 1, 1}, {0},
    };
    static const NativeEntry bits[] = {
        {"both", bits_both, 2, 2}, {"either", bits_either, 2, 2}, {"differ", bits_differ, 2, 2},
        {"left", bits_left, 2, 2}, {"right", bits_right, 2, 2}, {0},
    };
    static const NativeEntry core[] = {
        {"run_file", core_run_file, 1, 1}, {"session", core_session, 1, 1}, {"run", core_run, 2, 2},
        {"check", core_check, 2, 2}, {"uses", core_uses, 2, 2}, {"report", core_report, 1, 1},
        {"libraries", core_libraries, 0, 0}, {"names", core_names, 0, 1}, {"bundle", core_bundle, 1, 1},
        {"payload", core_payload, 0, 0}, {"memory", core_memory, 0, 0}, {0},
    };
    install("_files", files);
    install("_sys", sys);
    install("_math", math);
    install("_random", random);
    install("_bits", bits);
    install("_core", core);
    Value c;
    table_get(&vm.modules, OBJ(text_from("lib:_core")), &c);
    module_set(AS_MODULE(c), "version", OBJ(text_from(BOA_VERSION)));

    uint64_t seed = (uint64_t)time(NULL) * 1000003u ^ (uint64_t)clock() ^ (uint64_t)(uintptr_t)&vm ^ (uint64_t)(uintptr_t)vm.stack;
    FILE *f = fopen("/dev/urandom", "rb");
    if (f) {
        uint64_t extra;
        if (fread(&extra, sizeof extra, 1, f) == 1) seed ^= extra;
        fclose(f);
    }
    random_start(seed);
}
