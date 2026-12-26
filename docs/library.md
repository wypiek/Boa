# The Boa library

Everything here is written in Boa, in [`lib/`](../lib), and is there to read.

## Always there

These need no `use`.

| Function | What it does |
|---|---|
| `ask_number(question)`, `ask_yes_no(question)` | ask until the answer makes sense |
| `write(text)` | like `say`, but stays on the same line |
| `len(x)` | how many characters, items or entries |
| `number(x)`, `text(x)`, `bool(x)`, `list(x)`, `map(x)` | turn one kind of value into another |
| `type(x)` | what kind of value it is |
| `min(...)`, `max(...)`, `sum(list)` | of some values or a list |
| `abs(x)`, `round(x, places)`, `fixed(x, places)` | tidy numbers; `fixed` gives text |
| `zip(a, b)` | pairs up lists |
| `code("A")`, `char(65)` | a character's number, and back |

### Text

`upper()` `lower()` `capitalize()` `title()` `trim()` `trim_start(part)`
`trim_end(part)` `split(at)` `words()` `lines()` `chars()` `bytes()`
`replace(old, new)` `find(part, from)` `find_all(part)` `count(part)`
`starts_with(part)` `ends_with(part)` `first(n)` `last(n)` `skip(n)`
`slice(from, to)` `reversed()` `pad_left(width, with)` `pad_right(width, with)`
`center(width, with)` `is_digits()` `is_letters()` `is_space()` `is_number()`
`map(fn)` `filter(fn)`

`find` gives the position, or `none`. `slice(from, to)` stops just before `to`,
while `text[from to to]` includes it.

### Lists

Changing the list: `add(x)` `add_all(list)` `insert(at, x)` `pop(at)`
`remove(x)` `clear()` `sort(by)` `reverse()`

Making something new: `map(fn)` `filter(fn)` `sorted(by)` `reversed()`
`unique()` `first(n)` `last(n)` `skip(n)` `slice(from, to)` `chunks(size)`
`flat()` `copy()` `join(between)` `group_by(fn)` `tally()`

Finding out: `find(x)` `find_where(test)` `count(x)` `any(test)` `all(test)`
`sum()` `min()` `max()` `reduce(fn, start)` `each(fn)`

```boa
words = ["apple", "avocado", "bean"]
say words.group_by(w => w[0])       # shows {a: ["apple", "avocado"], b: ["bean"]}
say "banana".chars().tally()        # shows {b: 1, a: 3, n: 2}
say [1, 2, 3, 4].reduce((a, b) => a * b)    # shows 24
```

### Maps

`get(key, otherwise)` `keys()` `values()` `pairs()` `remove(key)` `clear()`
`copy()` `merge(map)` `map(fn)` `filter(fn)` `sorted(by)` `flipped()`

## Libraries

### math

`sqrt` `whole_root` `floor` `ceil` `whole` `sin` `cos` `tan` `asin` `acos`
`atan` `atan2` `exp` `log(x, base)` `degrees` `radians` `hypot` `sign`
`clamp(x, low, high)` `close(a, b)` `gcd` `lcm` `factorial` `choose(n, k)`
`is_prime` `primes(n)` `factors(n)` `power_mod` `pi` `e` `infinity`

```boa
use math
say math.factors(360)       # shows [2, 2, 2, 3, 3, 5]
```

### random

`whole(low, high)` `fraction(low, high)` `chance(likelihood)` `pick(items)`
`sample(items, count)` `shuffle(list)` `shuffled(items)`
`normal(middle, spread)` `seed(number)`

These are for games and simulations, not for passwords or secrets.

### time

`wait(seconds)` `now()` `today()` `seconds()` `measure(fn)`
`Date(year, month, day, hour, minute, second)` `read_date(text)`
`from_seconds(n)` `is_leap_year(year)` `days_in_month(year, month)`

A date has `year`, `month`, `day`, `hour`, `minute` and `second`, and
`add_days(n)` `add_months(n)` `days_until(date)` `day_name()` `month_name()`
`seconds()` `format(pattern)`.

```boa
use time
party = time.Date(2026, 4, 9)
say party.format("DAY D MONTH")     # shows Thursday 9 April
say party.add_days(30)              # shows 2026-05-09
```

### files

`read(path)` `write(path, text)` `append(path, text)` `lines(path)`
`write_lines(path, list)` `read_bytes` `write_bytes` `exists` `is_file`
`is_folder` `size` `changed` `names(folder)` `all(folder)` `make_folder`
`copy(from, to)` `move(from, to)` `delete` `here()` `join(parts...)`
`name_of` `folder_of` `ending_of`

`write` replaces a file that is already there, and `delete` only removes a
folder when it is empty.

### json and csv

```boa
use json
use csv

person = json.read(`{"name": "Sam", "pets": ["cat"]}`)
say person.pets[0]                      # shows cat
say json.write({name: "Kim", age: 30})  # shows {"name": "Kim", "age": 30}

for row in csv.read_maps("name,age\nSam,12\n")
    say row.name, row.age               # shows Sam 12
```

`json.write(value, 2)` spreads the result over lines. `csv.read(text)` gives a
list of rows and `csv.write(rows)` turns rows, or a list of maps, into text.

### collections

- `Set(items)`: different things, quick to look up. `add` `remove` `union`
  `shared` `without` `is_inside`
- `Queue(items)`: first in, first out. `add` `add_first` `next`
- `PriorityQueue(by)`: smallest first. `add` `next`

```boa
use collections: Set
colours = Set(["red", "blue", "red"])
say len(colours), "red" in colours      # shows 2 yes
```

### regex

`find(pattern, text)` `find_all(pattern, text)` `matches(pattern, text)`
`replace(pattern, text, with)` `split(pattern, text)`

Write patterns in backquotes, so that `\` and `{` are left alone.

```boa
use regex
say regex.find_all(`\d+`, "3 cats, 12 dogs")            # shows ["3", "12"]
say regex.matches(`\w+@\w+\.com`, "sam@mail.com")       # shows yes
```

`find` gives a match with `text`, `start`, `end()` and `groups`.

### The rest

- **stats**: `average` `median` `most_common` `spread` `variance`
  `percentile(numbers, percent)`
- **bits**: `binary` `hex` `in_base(n, base)` `from_base(text, base)` `both`
  `either` `differ` `left` `right` `count_ones`
- **base64**: `encode` `decode` `decode_bytes` `text_from_bytes`
- **hash**: `sha256`
- **colors**: `red` `green` `yellow` `blue` `purple` `cyan` `gray` `bold`
  `underline` `clear_screen()`
- **system**: `args()` `env(name)` `platform()` `run(command)`
  `try_run(command)` `program()` `exit(code)`
- **test**: `check(got, wanted)` `check_fails(fn, kind, saying)`
- **boa**: `version` `problem(source)` `run(source)` `libraries()`

`system.run` hands the command to the computer's shell, so never build one out
of text that somebody else typed.
