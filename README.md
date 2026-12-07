# minigo: a Mini Go compiler for x86-64

`minigo` compiles a subset of Go to x86-64 assembly and links it into a native
executable with GCC. It is written in C (front end) and C++ (middle and back end)
with no dependencies other than a C/C++ compiler.

```
source.go → lexer → parser → type checker → TAC → CFG → SSA → optimizer (-O1) → x86-64 asm → gcc
```

The report in [docs/report.pdf](docs/report.pdf) explains every stage. The language accepted is
specified in [docs/MINI_GO_SPEC.md](docs/MINI_GO_SPEC.md), and the internals are described in
[docs/ARCHITECTURE.md](docs/ARCHITECTURE.md).

## What it supports

- `int` (64-bit), `bool`, `string`, pointers `*T`, named `struct` types (nested structs, recursive
  types through pointers)
- local and global `var`, `const` (folded at compile time), `:=`, multiple assignment `a, b = b, a`,
  `+= -= *= /= %=`, `++`/`--`
- `if`/`else` (with an init statement), all three `for` forms, `break`, `continue`
- functions with any number of parameters, recursion and mutual recursion
- operators: arithmetic, comparison, `&& || !` with short-circuit evaluation, `& | ^ << >>`, unary `^ - + & *`
- `new(T)`, `&x` (the variable is moved to the heap), field access through pointers (`p.x`)
- strings: literals with escapes, `+`, comparisons, `len`
- output: `fmt.Println`, `fmt.Print`, `println`, `print`. `os.Exit` sets the exit status
- Go run-time behaviour: integer division by zero, nil dereference and negative shift counts
  panic (exit status 2); overflow wraps around

Programs are checked the way the Go compiler checks them. Type errors, undefined names,
unused variables and imports, a missing `return`, and `break` outside a loop are all
reported with `file:line:col`, and the compiler exits with status 1.

Arrays, slices, maps, methods, interfaces, closures, multiple return values, `switch`,
`range` and goroutines are not supported.

## Building

You need `gcc`/`g++` and `make`. On Windows, use MSYS2 MinGW-w64 and `mingw32-make`.

```
mingw32-make          # Windows   (Linux: make)
mingw32-make test     # lexer unit tests + integration tests
```

This produces `build/minigo.exe` (on Linux, `build/minigo`). CMake also works:
`cmake -B build-cmake && cmake --build build-cmake`.

## Using it

```
.\build\minigo.exe examples\05_structs.go -o structs.exe
.\structs.exe
```

| option | effect |
|---|---|
| `-o <file>` | output executable (or assembly file with `-S`) |
| `-S` | write assembly instead of linking (to stdout when no `-o`) |
| `-O1` | run the SSA optimizer (constant/copy propagation, branch folding, dead code) |
| `--parse-only`, `--type-only` | stop after parsing / type checking |
| `-dump-tokens`, `-dump-ast` | show the tokens / syntax tree |
| `-dump-tac`, `-dump-cfg`, `-dump-ssa` | show the intermediate representations |
| `-O1 -dump-ssa` | SSA before and after optimization, with statistics |
| `-target windows\|linux` | calling convention of the generated assembly (default: host) |

Exit status: 0 on success, 1 for an error in the program, 2 for an internal or tool failure.

Examples of looking at each stage:

```
.\build\minigo.exe -dump-ast examples\04_functions.go
.\build\minigo.exe -dump-tac examples\03_control_flow.go
.\build\minigo.exe -dump-cfg examples\03_control_flow.go
.\build\minigo.exe -O1 -dump-ssa examples\08_primes.go
.\build\minigo.exe -O1 -S -o primes.s examples\08_primes.go
```

## Tests

`make test` runs:

- `tests/test_lexer.c`: unit tests for the lexer (tokens, literals, semicolon insertion)
- `tests/test_runner.py`, which runs:
  - every program in `examples/` and `tests/run/`, compiled at `-O0` and at `-O1`, with stdout
    compared to the `.out` file next to it (including programs that are expected to panic or
    call `os.Exit`)
  - every program in `tests/errors/`, each of which must be rejected with the error message and
    line written in its first line
  - every IR dump option on every example

To add a test, put a `.go` file in `tests/run/` and run `python tests/test_runner.py --update` once
to record its output. Check that the output is correct before committing it.

## Layout

```
include/minigo/   headers
src/lexer.c       tokens, automatic semicolon insertion
src/parser.c      recursive descent + precedence climbing → AST
src/typecheck.c   scopes, types, struct layout, constants, Go's static rules
src/tac.cpp       AST → three-address code (memory model, struct copies, short-circuit)
src/cfg.cpp       basic blocks, dominators, dominance frontiers
src/ssa.cpp       phi placement and renaming (Cytron et al.)
src/opt.cpp       -O1 passes
src/codegen_ssa.cpp  out-of-SSA, x86-64 code, runtime support
src/main.cpp      driver
examples/  tests/  docs/
```
