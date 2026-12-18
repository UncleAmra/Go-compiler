# minigo: a Mini Go compiler for x86-64

`minigo` compiles a subset of Go to x86-64 assembly, then calls `gcc` to turn that assembly into machine code and link an executable. It is written in C++17. It also has an interpreter (`-interp`) that runs the program directly on its syntax tree, which the tests use to check the compiler.

The phases follow the course: lexing (lecture 3), parsing into an abstract syntax tree (lectures 2 and 4), type checking (homework 4), and x86-64 code generation (lecture 1). In between there is a middle end (three-address code, control-flow graph, SSA, optimizer), as in a real compiler.

```
source -> tokens -> AST -> typed AST -> TAC -> CFG -> SSA -> x86-64 asm -> gcc -> .exe
                                    \-> interpreter (-interp)
```

The full language is in [docs/MINI_GO_SPEC.md](docs/MINI_GO_SPEC.md) and the internals in [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md).

## The language

Mini Go has `int` (64-bit), `bool`, `string`, pointers and named structs. It has `var`, `const`, `:=`, multiple assignment, `+=` and friends, `++`/`--`, `if`/`else`, the three kinds of `for`, `break`, `continue`, and recursive functions with one result at most. Output goes through `fmt.Println`, `fmt.Print`, `println` and `print`, and `os.Exit` sets the exit status.

Programs behave as they would under Go: overflow wraps around, and division by zero, a `nil` dereference or a negative shift panics with exit status 2. Arrays, slices, maps, methods, interfaces, closures, `switch` and goroutines are not supported.

## Lexical analysis (lecture 3)

`src/lexer.cpp` turns characters into tokens. Each token kind is a regular expression, for example:

```
ident = [a-zA-Z_][a-zA-Z0-9_]*
int   = [0-9]+  |  0[xX][0-9a-fA-F]+
```

The lexer is hand-written, but it works like the finite automaton for the union of these expressions. Ambiguities are resolved with the two rules from the lecture. Longest match makes `forx` one identifier, and `<=` one token rather than `<` and `=`. Priority makes `for` a keyword rather than an identifier.

Comments are skipped. As in Go, a newline becomes a `;` when the previous token can end a statement (an identifier, a literal, `return`, `break`, `continue`, `++`, `--`, `)`, `]` or `}`). That is why `{` must stay on the same line as `if`.

## Parsing (lecture 4)

`src/parser.cpp` is a top-down recursive-descent parser: one function per non-terminal, choosing a rule by looking at the next token, like an LL(1) parser. For example:

```
Block  -> "{" { Statement ";" } "}"
IfStmt -> "if" [ SimpleStmt ";" ] Expr Block [ "else" ( IfStmt | Block ) ]
```

The grammar `E -> E + E | E * E` is ambiguous, so the lecture splits it into one level per precedence. The parser does the same with precedence climbing, which handles Go's five levels:

```
5   *  /  %  <<  >>  &
4   +  -  |  ^
3   ==  !=  <  <=  >  >=
2   &&
1   ||
```

So `a + b * c` parses as `a + (b * c)`, and `a - b - c` as `(a - b) - c`. On a syntax error the parser reports the position and what it expected, then stops.

## Abstract syntax and semantics (lecture 2)

The tree in `include/minigo/ast.h` keeps only structure: there are no parentheses or semicolons in it. The type checker later adds each expression's type and what each name refers to.

`src/interp.cpp` is the big-step semantics from lecture 2, written as a program. `eval(e)` computes a value and `exec(s)` runs a statement, which ends normally or with `break`, `continue` or `return`. Two of the rules:

```
E, M |- e1 => n1     E, M |- e2 => n2                E, M |- c => true    E, M |- s => break, M'
-------------------------------------                -------------------------------------------
      E, M |- e1 + e2 => n1 (+) n2                         E, M |- for c { s } => normal, M'
```

Here `(+)` is 64-bit addition with wrap-around. The interpreter shares no code with the back end, so the tests check that both give the same output.

## Typing

Typing is needed, and the compiler has a type checker (`src/typecheck.cpp`). Go rejects programs like `"a" - 1` before they run, and code generation needs types: `+` adds `int`s but concatenates `string`s, and a struct copy needs the struct's size.

Homework 4's Algorithm W infers types with no annotations at all. Go does not need it, because every parameter, result and field has a written type. Types flow bottom-up, and `x := e` takes the type of `e`. There are no type variables, so unification is just an equality check, and there is no polymorphism to generalize.

The checker implements rules of the form `Γ |- e : τ` ("in environment Γ, e has type τ"):

```
Γ(x) = τ          Γ |- e1 : int   Γ |- e2 : int        Γ |- e : τ   (e addressable)        Γ |- e : *τ
---------         -----------------------------        ----------------------------        -----------
Γ |- x : τ          Γ |- e1 + e2 : int                       Γ |- &e : *τ                  Γ |- *e : τ
```

Γ is a chain of scopes (universe, package, function, block), so inner names hide outer ones. The checker also enforces Go's other rules: no unused variables or imports, a `return` at the end of functions that have a result, and `break` only inside a loop.

Constant expressions are computed exactly (on 128 bits) and must fit in `int`, as in Go. So `1<<63 - 1` is fine, but `1<<63` is a compile error.

## Middle end

The typed tree becomes three-address code (`src/tac.cpp`): simple instructions like `t3 = t1 + t2`, with labels and jumps. Then it becomes a control-flow graph of basic blocks (`src/cfg.cpp`) with dominators:

```
Dom(entry) = { entry }
Dom(n)     = { n } ∪ ⋂ Dom(p)   over every predecessor p of n
```

`src/ssa.cpp` puts the code in SSA form, where each variable is assigned once and `x3 = φ(x1, x2)` merges values at join points. With `-O1`, `src/opt.cpp` runs constant folding, copy propagation, branch folding and dead-code elimination until nothing changes.

## Code generation (lecture 1)

`src/codegen_ssa.cpp` turns φ-functions back into copies, then writes AT&T-syntax x86-64. Every value has a stack slot under `%rbp`, and instructions go through `%rax` and `%rcx`. That is simple and always correct, but slow, because there is no register allocator.

Arguments follow the platform's calling convention: `%rcx %rdx %r8 %r9` on Windows, `%rdi %rsi %rdx %rcx %r8 %r9` on Linux. Division checks for zero and for `-2^63 / -1` before `idivq`, and memory accesses check for `nil`. A small assembly runtime is appended to every file for printing, strings, allocation and panics. It uses only the C library.

## Assembly to machine code: gcc

Unless you pass `-S`, `minigo` writes `<output>.minigo.s` and runs:

```
gcc -o <output> <output>.minigo.s
```

`gcc` runs the assembler, which turns each instruction into machine code, and then the linker, which adds the C start-up code and `printf`/`calloc`. On Windows it also passes `-Wl,--stack,268435456` (a 256 MB stack instead of 1 MB) so deep recursion works. On Linux it adds `-no-pie`.

## Building

You need a C++17 compiler, `gcc` and `make`. On Windows, use MSYS2 MinGW-w64 and run `mingw32-make` from PowerShell; on Linux, use `make`. Python 3 is only needed for the tests.

```powershell
mingw32-make
```

```powershell
mingw32-make test
```

```powershell
mingw32-make clean
```

This builds `build\minigo.exe`. CMake also works:

```powershell
cmake -S . -B build-cmake -G "MinGW Makefiles"
```

```powershell
cmake --build build-cmake
```

## Command guide

Usage is `minigo [options] file.go`. The exit status is 0 on success, 1 for an error in the program, and 2 for anything else (missing file, `gcc` failure).

Compile and run:

```powershell
.\build\minigo.exe examples\05_structs.go -o structs.exe
```

```powershell
.\structs.exe
```

Compile with the optimizer:

```powershell
.\build\minigo.exe -O1 examples\08_primes.go -o primes.exe
```

Run with the interpreter instead:

```powershell
.\build\minigo.exe -interp examples\06_recursion.go
```

Only check the program (`--parse-only` stops even earlier):

```powershell
.\build\minigo.exe --type-only tests\errors\type_mismatch.go
```

Print the output of one phase:

```powershell
.\build\minigo.exe -dump-tokens examples\01_hello.go
```

```powershell
.\build\minigo.exe -dump-ast examples\04_functions.go
```

```powershell
.\build\minigo.exe -dump-tac examples\03_control_flow.go
```

```powershell
.\build\minigo.exe -dump-cfg examples\03_control_flow.go
```

```powershell
.\build\minigo.exe -O1 -dump-ssa examples\08_primes.go
```

Write the assembly, then assemble, link and run it yourself:

```powershell
.\build\minigo.exe -S -o hello.s examples\01_hello.go
```

```powershell
gcc -o hello.exe hello.s "-Wl,--stack,268435456"
```

```powershell
.\hello.exe
```

See the machine code `gcc` produced:

```powershell
objdump -d hello.exe
```

Generate Linux assembly on Windows (to read it, not to link it):

```powershell
.\build\minigo.exe -S -target linux examples\04_functions.go
```

All options:

```powershell
.\build\minigo.exe --help
```

## Tests

`mingw32-make test` runs the lexer unit tests and `tests/test_runner.py`. The runner compiles each program in `examples/` and `tests/run/` at `-O0` and `-O1`, and runs it with `-interp`. All three must print the expected `.out` file. Every program in `tests/errors/` must fail with the error written on its first line.

To add a test, put a `.go` file in `tests/run/`, then record its output (check that it is correct):

```powershell
python tests\test_runner.py --update
```
