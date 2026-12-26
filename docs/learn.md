# Learn Boa

This is the whole language. Put programs in a file ending in `.boa` and run
them with `boa file.boa`, or type `boa` on its own to try things one line at a
time.

A line starting with `#` is a note for people; Boa skips it. In the examples
here, `# shows` marks what a line puts on the screen.

## Saying and asking

```boa
say "Hello!"            # shows Hello!
say "2 + 2 is", 2 + 2   # shows 2 + 2 is 4
```

`ask` waits for someone to type an answer:

```boa
name = ask "What's your name? "
age = ask_number("How old are you? ")
if ask_yes_no("Shall we go on? ")
    say "Let's go, {name}!"
```

`ask` always gives text. Use `ask_number` when you want a number.

## Names

A name keeps a value. Write the name, `=`, and the value:

```boa
score = 10
score = score + 5
score += 5          # the same, but shorter
say score           # shows 20

left, right = 1, 2
left, right = right, left
say left, right     # shows 2 1
```

## Numbers

```boa
say 7 + 3 * 2       # shows 13
say (7 + 3) * 2     # shows 20
say 7 / 2, 6 / 2    # shows 3.5 3
say 7 // 2, 7 % 2   # shows 3 1
say 2 ** 10         # shows 1024
say round(3.14159, 2)   # shows 3.14
say 1_000_000       # shows 1000000
```

`//` divides and drops the fraction, `%` is what is left over, and `**` is "to
the power of". Whole numbers can be as large as you like.

Numbers with a fraction are very slightly rounded, as in nearly every
language, so `0.1 + 0.2` is `0.30000000000000004`. Use `round(x, 2)` to tidy a
number, or `fixed(x, 2)` to always show two places: `fixed(3, 2)` is `"3.00"`.

## Text

Text goes in quotes, `"like this"` or `'like this'`. Anything inside `{}` is
worked out and put in:

```boa
name = "Sam"
say "Hi {name}, 2 + 2 is {2 + 2}"   # shows Hi Sam, 2 + 2 is 4
say len(name)                       # shows 3
say name.upper(), name[0]           # shows SAM S
say "am" in name                    # shows yes
say "=" * 10                        # shows ==========
say "a, b, c".split(", ")           # shows ["a", "b", "c"]
```

In text, `\n` starts a new line, `\"` is a quote, `\\` is a backslash and `\{`
is a plain `{`. Text in three quotes can take up several lines. Text in
`` `backquotes` `` is kept exactly as you type it.

`text(5)` turns a number into text, and `number("5")` turns text into a number.

## Yes, no and none

Something is either `yes` or `no`. `none` means there is no value.

```boa
hungry = yes
food = none
say hungry and food is none     # shows yes
say 5 > 3, 5 == 3, 5 != 3       # shows yes no yes
say 1 < 5 < 10                  # shows yes
say not hungry                  # shows no
```

Use `==` to ask whether two things are equal; a single `=` stores a value.
`and`, `or` and `not` combine answers.

In a choice, `no`, `none`, `0` and anything empty count as no. Everything else
counts as yes.

## Choices

The lines that belong to an `if` are moved in by 4 spaces.

```boa
age = 15
if age < 13
    say "child"
else if age < 20
    say "teenager"      # shows teenager
else
    say "grown-up"

say "old" if age > 90 else "young"      # shows young
```

## Loops

```boa
repeat 2
    say "Hip hip!"      # shows Hip hip!

for i in 1 to 3
    say i               # shows 1

for i in 10 to 0 by -5
    say i               # shows 10

for pet in ["cat", "dog"]
    say pet             # shows cat

for i, letter in "hi"
    say i, letter       # shows 0 h

n = 1
while n < 100
    n = n * 2
say n                   # shows 128
```

`stop` leaves a loop, and `skip` goes on to the next round. `repeat` with
nothing after it goes on until a `stop`:

```boa
n = 0
repeat
    n += 1
    if n % 2 == 0
        skip
    if n > 5
        stop
say n                   # shows 7
```

## Lists

A list keeps things in order. Counting starts at 0, and `-1` is the last one.

```boa
pets = ["cat", "dog", "fish"]
pets.add("bird")
pets[0] = "lion"
say pets[0], pets[-1]       # shows lion bird
say pets[1 to 2]            # shows ["dog", "fish"]
say len(pets)               # shows 4
say "dog" in pets           # shows yes
pets.remove("dog")
say pets.sorted()           # shows ["bird", "fish", "lion"]
```

You can make a new list out of another one:

```boa
numbers = [3, 1, 2]
say [n * 10 for n in numbers]           # shows [30, 10, 20]
say [n for n in numbers if n > 1]       # shows [3, 2]
say numbers.map(n => n * 10)            # shows [30, 10, 20]
say sum(numbers), max(numbers)          # shows 6 3
```

## Maps

A map keeps values under names.

```boa
person = {name: "Sam", age: 12}
person.age += 1
person.pet = "cat"
say person.name, person.age         # shows Sam 13
say person.get("shoe size", 0)      # shows 0
say "pet" in person                 # shows yes

for key, value in person
    say "{key}: {value}"            # shows name: Sam
```

When the key is in a variable, or isn't a plain word, use `[ ]`:

```boa
key = "favourite color"
person = {"favourite color": "red"}
person[key] = "blue"
say person[key]                     # shows blue
say {(key): 1}                      # shows {"favourite color": 1}
```

## Functions

A function is a piece of program with a name. `return` gives back a value.

```boa
fn area(width, height = 1)
    return width * height

say area(3, 4)              # shows 12
say area(3)                 # shows 3
say area(height = 2, width = 5)     # shows 10

fn total(numbers...)
    return sum(numbers)

say total(1, 2, 3)          # shows 6
say total([4, 5]...)        # shows 9
```

Very short functions can be written `x => x * 2`, or `(a, b) => a + b`. They
are handy to give to other functions:

```boa
words = ["pear", "fig", "banana"]
say words.sorted(word => len(word))     # shows ["fig", "pear", "banana"]
```

A function has its own names, and can look at the ones outside it. To *change*
one from outside, say so with `outer`:

```boa
score = 0

fn win()
    outer score
    score += 1

win()
win()
say score                   # shows 2
```

## Classes

A class is a new kind of thing, with its own values and functions. Inside it,
`self` is the thing itself.

```boa
class Dog(name)
    tricks = []

    fn learn(trick)
        self.tricks.add(trick)

    fn show_off()
        say "{self.name} can {self.tricks.join(" and ")}"

rex = Dog("Rex")
rex.learn("sit")
rex.learn("roll")
rex.show_off()              # shows Rex can sit and roll
say rex.name                # shows Rex
```

`class Dog(name)` says what a new dog needs. `tricks = []` gives every new dog
its own empty list.

A class can be a special kind of another one with `is`. `super` is the parent's
version of a function:

```boa
class Animal(name, sound)
    fn speak()
        return "{self.name} says {self.sound}"

class Cat(name) is Animal(name, "meow")
    fn speak()
        return super.speak() + "!"

tom = Cat("Tom")
say tom.speak()             # shows Tom says meow!
say tom is Animal           # shows yes
```

If setting up takes more work, write `fn init(...)` instead of putting the
names after the class:

```boa
class Circle
    fn init(size)
        self.radius = size / 2

say Circle(10).radius       # shows 5
```

Some functions have a special meaning when you write them in a class:

| Function | Used for |
|---|---|
| `text()` | `say thing` and `"{thing}"` |
| `length()` | `len(thing)` |
| `each()` | `for x in thing`; return a list |
| `has(x)` | `x in thing` |
| `+(other)`, and `-` `*` `/` `//` `%` `**` | sums |
| `==(other)`, `<(other)` | comparing and sorting |
| `[](key)`, `[]=(key, value)` | `thing[key]`, `thing[key] = value` |
| `negate()` | `-thing` |

```boa
class Money(amount)
    fn +(other)
        return Money(self.amount + other.amount)
    fn text()
        return "£{fixed(self.amount, 2)}"

say Money(1.5) + Money(2)       # shows £3.50
```

`extend` adds functions to a class that already exists, even a built-in one:

```boa
extend text
    fn shout()
        return self.upper() + "!"

say "hello".shout()             # shows HELLO!
```

## When things go wrong

`try` runs some lines, and `catch` says what to do if they fail:

```boa
try
    age = number("twelve")
catch err
    say "Oops: {err}"       # shows Oops: I can't turn "twelve" into a number.
```

Use `fail` to report a problem yourself. `finally` runs at the end either way.

```boa
fn withdraw(balance, amount)
    if amount > balance
        fail "You only have {balance}."
    return balance - amount

try
    withdraw(10, 50)
catch err
    say err                 # shows You only have 10.
finally
    say "Goodbye."          # shows Goodbye.
```

Errors have kinds, so you can catch only some of them, and make your own:

```boa
class TooHot(degrees) is Error("{degrees} degrees is too hot")

try
    fail TooHot(45)
catch err is TooHot
    say err, err.degrees    # shows 45 degrees is too hot 45
catch err is MathError
    say "bad sum"
```

The built-in kinds are `TypeError`, `ValueError`, `NameError`, `IndexError`,
`KeyError`, `MathError`, `FileError`, `InputError`, `SyntaxError` and
`RecursionError`. They are all kinds of `Error`.

## Using libraries and other files

`use` brings in a library:

```boa
use math
use random: pick, shuffle
use time as clock

say math.sqrt(16)           # shows 4
```

It works for your own files too. `use helpers` finds `helpers.boa` next to your
program, and `use games.snake` finds `games/snake.boa`. See
[the library](library.md) for everything that comes with Boa.

## Checking your program

Put files ending in `_test.boa` in a folder called `tests`, and run `boa test`:

```boa
use test: check, check_fails

check(1 + 1, 2)
check("cat".upper(), "CAT")
check_fails(() => number("cat"), ValueError)
```

## All the special words

`and` `as` `ask` `catch` `class` `else` `fail` `finally` `fn` `for` `if` `in`
`is` `no` `none` `not` `or` `outer` `pass` `repeat` `return` `say` `skip`
`stop` `super` `try` `use` `while` `yes`

`pass` does nothing, for when a block has to have something in it.
