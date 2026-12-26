# Boa

A programming language made to be the easiest one to learn, read and write.

```boa
name = ask "What's your name? "
say "Hello, {name}!"

for i in 1 to 3
    say "{i}..."
say "Liftoff!"
```

No semicolons, no colons, no imports to get started, no types to declare. When
something goes wrong, Boa says what happened and how to fix it:

```
There's a problem in party.boa on line 2:

     2 | say "{gests} people are coming"
       |       ^^^^^

I don't know what "gests" is. Did you mean "guests"?
```

## Getting it

You need a C compiler and `make`; nothing else.

```bash
make            # builds build/boa
make test       # runs all the tests
sudo make install
```

`boa` is one small file with its whole library inside.

## Using it

```bash
boa program.boa          # run a program
boa                      # try things out, one line at a time
boa check program.boa    # look for mistakes without running it
boa test                 # run every check in the tests folder
boa build program.boa    # turn it into an app that runs without Boa
```

## A quick look

```boa
# Lists and maps
scores = {sam: 12, kim: 30, lou: 7}
scores.sam += 5

for name, score in scores
    if score > 10
        say "{name} did well with {score}"

best = scores.keys().sorted(name => -scores[name])
say best[0]                         # shows kim

# Functions
fn greet(name, greeting = "Hello")
    return "{greeting}, {name}!"

say greet("Sam", greeting = "Hi")   # shows Hi, Sam!

# Your own kinds of things
class Pet(name, sound)
    fn speak()
        say "{self.name} says {self.sound}"

class Dog(name) is Pet(name, "woof")

Dog("Rex").speak()                  # shows Rex says woof

# When things go wrong
try
    say 10 / 0
catch err
    say err                         # shows You can't divide by zero.

# Numbers just work
say 6 / 2, 7 / 2, 2 ** 100          # shows 3 3.5 1267650600228229401496703205376
```

- **[Learn Boa](docs/learn.md)**: the whole language, from the beginning
- **[The library](docs/library.md)**: everything that comes with it
- **[How Boa works](docs/how-boa-works.md)**: for people who want to change it
- **[examples/](examples)**: games, tools and small programs to take apart

## How it is made

Boa is built the way Python is. A small core written in C reads programs and
runs them, and everything that can be written in Boa is written in Boa.

| Folder | Language | What is in it |
|---|---|---|
| `core/` | C | the lexer, parser, compiler, virtual machine and garbage collector |
| `lib/` | Boa | the standard library, the prompt, the test runner and the `boa` command itself |
| `tools/` | Boa | the build step that puts `lib/` inside the finished program |
| `tests/` | Boa | the tests |

## Coming from Boa 0.2

Boa 1.0 is a new language with the same name. Version 0.2 tried to be shorter
than Python and used symbols to get there; 1.0 tries to be easier, and uses
words.

| Boa 0.2 | Boa 1.0 |
|---|---|
| `out x` | `say x` |
| `ret x` | `return x` |
| `cls Dog(Animal):` | `class Dog is Animal` |
| `fn __init__(s, name: s):` | `fn init(name)` |
| `ef` | `else if` |
| `nil` | `none` |
| `for x ~ items:` | `for x in items` |
| `a && b`, `a \|\| b`, `!a` | `a and b`, `a or b`, `not a` |
| `x ==: nil`, `x !==: nil` | `x is none`, `x is not none` |
| `f"Hello, {name}"` | `"Hello, {name}"` |
| `..` | `pass` |
| `name: s = "Sam"` | `name = "Sam"` |
| `afn`, `aw` | gone |

`fn`, `ask`, `use`, `yes` and `no` are the same as before.

## License

MIT
