/* main.c - starts the interpreter and hands over to lib/cli.boa. */
#include "boa.h"

#ifdef _WIN32
#include <windows.h>
#endif

#ifdef BOA_BOOTSTRAP
/* The first-stage interpreter reads lib/ from disk; it exists only to run
 * tools/embed.boa, which generates this table for the real one. */
const LibFile boa_lib_files[] = {{0}};
#endif

int main(int argc, char **argv) {
#ifdef _WIN32
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);
#endif
    vm_init(argc, argv);
    Value result = NONE;
    bool ok = load_prelude();
    if (ok) {
        Module *start = module_new(text_from("cli"), text_from("lib:cli"));
        start->is_lib = true;
        ok = vm_run_module(start, "use cli\ncli.main()\n", false, &result);
    }
    if (!ok) report_error();
    fflush(stdout);
    vm_free();
    return ok ? 0 : 1;
}
