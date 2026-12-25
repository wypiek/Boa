# How Boa works

Boa is put together like Python: a core in C, and everything else in the
language itself.

## From text to a running program

1. **`core/lexer.c`** cuts the source into tokens and turns indentation into
   "indent" and "dedent" tokens.
2. **`core/parser.c`** builds a syntax tree. The parts of `"{...}"` are parsed
   here too.
3. **`core/compiler.c`** turns the tree into bytecode, one 32-bit word per
   instruction (see `core/opcodes.h`). Names are worked out at this point:
   every name must be a local, a name from an enclosing function, a name in the
   file, or a built-in. That is why a misspelt name is found before the program
   starts.
4. **`core/vm.c`** runs the bytecode on a stack.

The other files in `core/`:

| File | What it is for |
|---|---|
| `value.c` | truth, equality, ordering, turning values into text |
| `number.c` | arithmetic, including whole numbers of any size |
| `table.c` | the hash table behind maps, methods and names |
| `object.c`, `gc.c` | making objects, and clearing away unused ones |
| `builtins.c` | the built-in types and their few functions in C |
| `natives.c` | files, clock and processes; finding and loading modules |
| `error.c` | raising, locating and explaining errors; suggestions |
| `main.c` | loads the prelude, then starts `lib/cli.boa` |

## What is in Boa

`lib/prelude.boa` is loaded before anything else and becomes the built-in
names. Most list, map and text functions are there, added with `extend`. The
`boa` command (`cli.boa`), the prompt (`repl.boa`) and the test runner
(`test.boa`) are ordinary Boa programs.

Something belongs in C only if Boa can't do it (opening a file) or if it is
needed so often that its speed shows (splitting text). C-only modules start
with `_`, and only the library may use them.

## Building in two stages

The finished `boa` has the library inside it, and Boa does that itself:

1. `make` compiles the core into `build/boa-first`, which reads `lib/` from
   disk.
2. `build/boa-first` runs `tools/embed.boa`, which writes the library into
   `build/library.c`.
3. The core is compiled again with that file into `build/boa`.

Set `BOA_LIB=lib` to make a finished `boa` use the files in `lib/` instead of
its own copies. That way you can change the library without building again.

`boa build program.boa` makes a copy of `boa` with the program's files attached
to the end. When `boa` starts, it looks for such files before anything else.

## Things to know before changing the core

- **Garbage collection only happens between instructions**, at calls and at the
  end of loops (`SAFE_POINT` in `vm.c`). C code can make objects without
  protecting them, *unless* it calls back into Boa with `vm_call` or
  `vm_invoke`. Anything it still needs after that must be reachable, for
  example from the VM's stack.
- **C functions return `false` after raising an error**, and every caller passes
  that on. Nothing jumps, so free what you allocated on the way out.
- **Before calling anything that may raise or collect**, the run loop has to
  `SYNC()`. `TRY(...)` does it for you.
- **Errors inside the library are shown at the line of the program that called
  it.** Set `BOA_DEBUG=1` to see where they really happened.
- **Messages are part of the language.** Say what went wrong in plain words and,
  if you can, what to write instead. `tests/messages_test.boa` keeps them
  honest.

## Testing

`make test` runs the tests with the finished program. `make test-memory` runs
them with the C compiler's checks for memory mistakes, and then again
collecting garbage at every opportunity. Run it after any change to `core/`.

The code in these documents is tested as well: `tests/docs_test.boa` runs every
example with a `# shows` note and compares the results.

## Known limits

- One thing happens at a time: there are no threads and there is no `async`.
- There is no networking library yet.
- `upper()` and `lower()` know the Latin, Greek and Cyrillic alphabets.
- A character is one Unicode code point, so some emoji count as several.
