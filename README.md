# solv

A general purpose programming language with static types, written in C.

```
struct Dog { name: string, age = 0, owner: string? = nil }

def Dog.greet(self, greeting: string) = greeting + ", " + self.name;

def oldest(dogs: [Dog]) -> Dog? {
  def oldest: Dog? = nil;
  for dog in dogs {
    if oldest == nil or dog.age > oldest.age { oldest = dog; }
  }
  oldest
}

def dog = oldest([Dog { name: "Rex", age: 3 }, Dog { name: "Bo" }]);
if dog != nil { print(dog.greet("Hello")); }    // Hello, Rex
```

## Building and running

It needs CMake, a C11 compiler and the headers of libcurl, which std.http makes its requests
with. macOS has them already. On Linux:

```sh
sudo apt install libcurl4-openssl-dev    # Debian, Ubuntu
sudo dnf install libcurl-devel           # Fedora, RHEL
sudo pacman -S curl                      # Arch
sudo apk add curl-dev                    # Alpine
```

libcurl is loaded only when a program makes its first request, so other programs don't wait
for it, and a machine without it runs every program that doesn't make requests.

```sh
cmake -S . -B build && cmake --build build

bin/solv program.slv          # checks the types of the whole program, then runs it
bin/solv program.slv a b      # the same, and std.system.args() gives ["a", "b"]
bin/solv check program.slv    # only checks it
bin/solv                      # reads and runs one line after the other
bin/solv lsp                  # a language server for editors, on stdin and stdout
ctest --test-dir build        # runs the tests
```

If there is a mistake in a type, in any file of the program, nothing of it runs, and the exit
code is 65:

```
[line 1] '+' adds two numbers or two strings. The left side is a number, but this is a string
    print(1 + "one");
              ^^^^^
```

An error while the program runs, such as a position outside a list, gives 70.

## The language

There is more of everything below in [examples](examples), and each of those programs runs.

### Variables

The first value of a variable gives it its type, and that type stays. It can also be written.

```
def count = 1;
def price: number = 2.5;
def names: [string] = [];               // a list
def ages: {string: number} = {"Bo": 5}; // a map; its keys are strings, numbers or bools
```

The types are `number`, `string`, `bool`, `[T]`, `{K: V}`, `def(A, B) -> R`, `T?`, `any`,
`nil`, and the structs and enums of the program. There are no conversions between them.

Numbers have `+`, `-`, `*`, `/` and `%`, the remainder of a division. It has the sign of the left
side, so `-7 % 3` is `-1`. Very large and very small ones can be written with an exponent, as in
`1e21` or `2.5e-7`. `print` shows the shortest text that reads back as the same number:

```
print(1234567.25);     // 1234567.25
print(0.1 + 0.2);      // 0.30000000000000004
print(6 / 2);          // 3
print(1e20 * 10);      // 1e21: with an exponent from here on, and below 1e-6
```

### Strings

A string can go over several lines. A backslash starts what is hard to type or to see: `\n` for
a new line, `\t` for a tab, `\r` for a carriage return, `\\`, `\"`, and `\u{1F600}` for the
character with this number, in hexadecimal. Any other backslash is an error.

```
print("one\ntwo");              // in two lines
print(["one\ntwo", "\"hi\""]);  // ["one\ntwo", "\"hi\""]
print("apple" < "banana");      // True
```

`<`, `<=`, `>` and `>=` compare two numbers or two strings. Strings are ordered by the code
points of their characters.

### Functions

Parameters need a type. After `=` comes an expression, and its type is that of the result.

```
def area(width: number, height: number) = width * height;
```

A function with `{ }` gives back a value only if there is a `->`. That value comes from
`return`, or it is the last line of the block, which has no `;` then.

```
def abs(n: number) -> number {
  if n < 0 { return -n; }
  n
}
def log(text: string) { print("log: " + text); }  // gives nothing back
```

`needs` is checked on each call, and stops the program if it isn't true.

```
def withdraw(balance: number, amount: number) -> number
  needs amount <= balance { balance - amount }
```

Functions are values, and keep the variables around them. Where the type is known from
elsewhere, a function written in place doesn't have to repeat it.

```
def twice(f: def(number) -> number, n: number) = f(f(n));
print(twice(def(n) = n * n, 3));    // 81
```

### Loops

```
while count > 0 { count = count - 1; }
for def i = 0; i < 3; i = i + 1 { print(i); }
for name in ["Asha", "Ravi"] { print(name); }   // over a list, or the keys of a map

while true {
  def line = next();
  if line == nil { break; }       // ends the loop
  if line == "" { continue; }     // goes on with the next pass, in a `for` with its step
  print(line);
}
```

`break` and `continue` mean the innermost loop, and stand in its block, not in its condition
or step. They can also be one side of an `if` or `match` that gives a value.

### nil

Only a type with a `?` can hold `nil`, and has to be checked before it is used as anything
else. The checker remembers what an `if`, a `while`, a `match`, `and` and `or` find out.

```
def nickname: string? = nil;
print(nickname or "none");
if nickname != nil { print(nickname + "!"); }
```

`nil` is also a type of its own, which has only that value, as in `Result<nil, string>`.

### Structs, enums and match

A `match` has to cover every value there can be, and tells which one is missing.

```
enum Shape { Circle(radius: number), Rect(width: number, height: number), Empty }

def Shape.area(self) = match self {
  Shape.Circle(r)            => 3.14 * r * r,
  Shape.Rect(w, h) if w == h => w * w,
  Shape.Rect(w, h)           => w * h,
  Shape.Empty                => 0,
};
```

`if`, `match` and blocks are values, too, and `if` needs an `else` then.

### Type parameters and any

A name in `< >` stands for any type. What it is in each place comes from the values there.

```
struct Stack<T> { items: [T] = [] }
def Stack.push(self, value: T) { push(self.items, value); }

def map<T, U>(list: [T], f: def(T) -> U) -> [U] {
  def result = [];
  for x in list { push(result, f(x)); }
  result
}
print(map(["a", "bcd"], def(text) = len(text)));    // [1, 3]
```

A place of type `any` takes every value. To use one, `match` finds out what it is.

```
def describe(x: any) = match x {
  n: number => if n > 0 { "positive" } else { "not positive" },
  d: Dog    => d.name,
  nil       => "nothing",
  _         => "something else",
};
```

### Built in

`print(x)`, `len(x)` for lists, maps and strings, `push(list, x)` and `has(map, key)`.
Everything else is in the [standard library](#the-standard-library).

### Modules

Each file is a module. What stands after `pub` can be used in other files, and everything else
is private to its file. Methods need a `pub` of their own.

```
// shapes.slv
def pi = 3.14;
pub struct Circle { r: number }
pub def Circle.area(self) = pi * self.r * self.r;
```

`use` stands at the top of a file, before all other code:

```
// main.slv
use shapes;               // shapes.slv, next to main.slv
use games.chess;          // games/chess.slv, used as chess
use games.go as board;    // with another name
use tools { max, Pair };  // takes single names out, and only those

def bigger(c: shapes.Circle) = shapes.Circle { r: c.r + 1 };
print(max(bigger(shapes.Circle { r: 1 }).area(), 5));
```

- Paths start at the folder of the main file, also inside modules. Names that start with `std`
  belong to Solv: they are the [standard library](#the-standard-library).
- The code of a module runs once, before that of the first file that uses it. Files can't use
  each other in a circle.
- All fields of a `pub` struct and all variants of a `pub` enum can be used. A type that isn't
  `pub` can't be part of something that is.
- Other files can read a `pub` variable, but only its own file can change it. Methods can only
  be added in the file of their struct or enum.
- What a file uses isn't passed on to the files that use it.

Errors in other files than the main one tell which file they are in:

```
[line 3 of games/chess.slv] ...
```

[examples/modules](examples/modules) is a program in several files.

## The standard library

Its nine modules are used as any other, and all of it is functions:

```
use std.strings;
use std.math { sqrt, max };
use std.result { Result };

print(strings.trim("  hi  "));          // hi
print(max(sqrt(16), 3));                // 4
```

`nil` means that something isn't there: no number in a text, nothing left in a list. A
`Result` means that something went wrong, and tells why. Wrong use that types can't catch,
such as a position outside a list, stops the program with the name of the function and the
value. Positions count characters, as `len` does, and have to be whole numbers.

- **std.result**: `enum Result<T, E> { Ok(value: T), Err(error: E) }`; `or_else(r, default)`,
  `map(r, f)` and `then(r, f)`, where `f` can go wrong too.
- **std.strings**: `from(x)`, the text that `print` shows; `to_number(s) -> number?`, written as
  in a program, with spaces around it allowed; `split(s, separator)`, `join(parts, separator)`;
  `trim`, `upper` and `lower` (of a to z); `find(s, part) -> number?`; `replace(s, old, new)`,
  everywhere; `slice(s, start, end)`, with start and without end, as far as the string goes.
- **std.lists**: `pop(list) -> T?` and `insert(list, index, x)` and `remove(list, index)`, in
  place; `slice(list, start, end)`, `sort(list, less)` (stable), `reverse`, `map`, `filter`,
  `fold(list, start, f)`, which make new lists or values; `find(list, f) -> T?`; `range(start, end)`.
- **std.maps**: `keys(map)` and `values(map)`, in the order they were put in; `remove(map, key)
  -> V?`, in place.
- **std.math**: `pi`, `sqrt`, `pow`, `floor`, `round` (halves away from 0), `abs`, `min`, `max`,
  `sin`, `cos`, `log` (natural) and `random()`, from 0 up to 1 and without 1.
- **std.files**: `read(path)`, `write(path, text)`, `append(path, text)`, `delete(path)`, and
  `list(folder)`, its names sorted, each give a `Result` with why it went wrong;
  `exists(path) -> bool`. Paths start where solv was started.
- **std.system**: `ask(prompt) -> string?`, a line of the input, nil at its end; `args()`, what
  comes after the file name; `exit(code)`.
- **std.time**: `now()`, seconds since 1970; `sleep(seconds)`.
- **std.tasks**: lightweight tasks on one thread, see below.
- **std.http**: requests, and a server, see below.

[examples/library](examples/library) reads names from a file, and sorts and counts them.

### Tasks

A task is a function that runs next to the others. They take turns on one thread: one goes
on while another waits, in `time.sleep`, `system.ask`, or for a task or a channel. A long loop
gives the others a turn now and then, too.

```
use std.tasks { Task, Channel };
use std.tasks;

def a: Task<number> = tasks.spawn(def() = slow(1));   // starts at once, and the caller goes on
print(tasks.wait(a));                                  // Result.Ok(...), or Err with the error

def c: Channel<number> = tasks.channel(10);           // room for 10; 0 means send waits for a receive
tasks.spawn(def() { tasks.send(c, 1); tasks.close(c); });
for n in c { print(n); }                               // until it is closed and empty
```

- `spawn(f) -> Task<T>`; `wait(task) -> Result<T, string>`, with the message of the error
  that ended it.
- `channel(capacity) -> Channel<T>`; `send(c, value)` waits while it is full;
  `receive(c) -> Result<T, string>` waits while it is empty, and gives `Ok` with each value
  (`Ok(nil)` too, on a `Channel<T?>`) and `Err` once it is closed and empty; `close(c)`. Sending on a closed channel, or closing it twice, is an error.
- An error ends only its own task. If nothing waits for that task, the error is shown when the
  program ends. The program ends once every task has, and stops with an error if every task
  waits and nothing can wake them.
- Reading and writing files still stops every task while it lasts.

[examples/tasks.slv](examples/tasks.slv) runs three slow jobs at the same time.

### HTTP

```
use std.http { Request, Response, Router };
use std.http;

def r = http.get("https://example.com");                  // Result<Response, string>
def p = http.post("http://localhost:8080/users", "name=a", {"Content-Type": "text/plain"});

def app: Router = http.router();
app.get("/users/:id", def(req: Request) -> Response = http.text(200, "user " + req.params["id"]));
app.post("/echo", def(req: Request) -> Response = http.text(200, req.body));
http.serve(app, "127.0.0.1", 8080);                       // until Ctrl-C, then Ok(nil)
```

- `get(url)`, `post(url, body, headers)` and `request(method, url, headers, body)` give
  `Result<Response, string>`, and take a timeout in seconds as the last argument, which can be
  left out. A request lets only its own task wait. They follow up to 10 redirects, and take
  `http://` and `https://`. An answer such as 404 or 500 is still Ok; Err is for an answer that
  never came, such as `could not reach localhost:9999: connection refused`.
- `struct Response { status: number, headers: {string: string}, body: string }`, made with
  `text(status, body)` or `response(status, headers, body)`.
- `struct Request { method, path, params, query, headers, body }`, where `params` has the
  parts of the route such as `:id`, and `query` what comes after `?` in the URL. `path`, the
  params and the query have each `%XX` as what it stands for.
- The names of headers that come in, in a Request or a Response, are in small letters. Two with
  the same name are joined with `", "`. In a query, the last of two with the same name counts.
- A Router has `get`, `post`, `put`, `delete` and `patch`. The first route that fits a request
  wins; a GET route answers HEAD, too. A path that no route fits gets 404, and one whose routes
  have other methods gets 405.
- `serve(app, host, port) -> Result<nil, string>`. `listen(app, host, port) -> Result<Server,
  string>` listens without answering yet: `server.port` is the port, which the system picks for
  port 0, `server.serve()` answers until `server.stop()` or Ctrl-C, and a second Ctrl-C ends the
  program at once.
- Each connection runs in a task of its own, and so does each handler: a handler that fails
  gives 500, and its error is printed, and the server goes on. A broken request gets 400, and
  so does HTTP/1.1 without a Host. The limits are fields of the Router: `max_header` (16384
  bytes, or 431), `max_body` (10485760 bytes, or 413) and `timeout` (30 seconds to send a
  request, or to take an answer). It keeps connections open, takes chunked bodies and answers
  `Expect: 100-continue`.

## The REPL

Each line is checked before it runs, and one with an error changes nothing. The next lines
know the types of those before them. Defining a name again makes a new variable, function,
struct or enum, and functions from before that keep using the old one.

`use` works there, too, and its paths start at the current folder. If a module has an error,
the line changes nothing.

A line can start tasks, and they go on while the REPL waits for the next one.

## Editors

`solv lsp` is a language server: it speaks the Language Server Protocol on stdin and stdout.
It shows the errors `solv check` gives while you type, and gives completion, the type of the
name under the cursor and where a name is defined, also in std. `solv lsp --log <file>` writes
what it does to a file. [solv.nvim](https://github.com/Goutham-AR/solv.nvim) and
[solv-vscode](https://github.com/Goutham-AR/solv-vscode) start it for `.slv` files.

To show where something in std is defined, it writes std's files once to
`$XDG_CACHE_HOME/solv/std`, or `~/.cache/solv/std` (`$SOLV_CACHE` takes the place of
`~/.cache/solv`).
