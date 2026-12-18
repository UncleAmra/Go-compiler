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

```math
\begin{aligned}
\mathit{ident} &= (a \mid \dots \mid z \mid A \mid \dots \mid Z \mid \_)\,(a \mid \dots \mid z \mid A \mid \dots \mid Z \mid \_ \mid 0 \mid \dots \mid 9)^{*} \\
\mathit{int} &= (0 \mid \dots \mid 9)^{+} \;\mid\; 0\,(x \mid X)\,(0 \mid \dots \mid 9 \mid a \mid \dots \mid f \mid A \mid \dots \mid F)^{+}
\end{aligned}
```

The lexer is hand-written, but it works like the finite automaton for the union of these expressions. Ambiguities are resolved with the two rules from the lecture. Longest match makes `forx` one identifier, and `<=` one token rather than `<` and `=`. Priority makes `for` a keyword rather than an identifier.

Comments are skipped. As in Go, a newline becomes a `;` when the previous token can end a statement (an identifier, a literal, `return`, `break`, `continue`, `++`, `--`, `)`, `]` or `}`). That is why `{` must stay on the same line as `if`.

## Parsing (lecture 4)

`src/parser.cpp` is a top-down recursive-descent parser: one function per non-terminal, choosing a rule by looking at the next token, like an LL(1) parser. For example:

```math
\begin{aligned}
\mathit{Block} &\to \mathtt{\{}\ \{\, \mathit{Statement}\ \mathtt{;} \,\}\ \mathtt{\}} \\
\mathit{IfStmt} &\to \mathtt{if}\ [\, \mathit{SimpleStmt}\ \mathtt{;} \,]\ \mathit{Expr}\ \mathit{Block}\ [\, \mathtt{else}\ (\mathit{IfStmt} \mid \mathit{Block}) \,]
\end{aligned}
```

The grammar $`E \to E + E \mid E * E`$ is ambiguous, so the lecture splits it into one level per precedence. The parser does the same with precedence climbing, which handles Go's five levels:

| precedence | operators |
|---|---|
| 5 | `*` `/` `%` `<<` `>>` `&` |
| 4 | `+` `-` `\|` `^` |
| 3 | `==` `!=` `<` `<=` `>` `>=` |
| 2 | `&&` |
| 1 | `\|\|` |

So `a + b * c` parses as `a + (b * c)`, and `a - b - c` as `(a - b) - c`. On a syntax error the parser reports the position and what it expected, then stops.

## Abstract syntax and semantics (lecture 2)

The tree in `include/minigo/ast.h` keeps only structure: there are no parentheses or semicolons in it. The type checker later adds each expression's type and what each name refers to.

`src/interp.cpp` is the big-step semantics from lecture 2, written as a program. `eval(e)` computes a value and `exec(s)` runs a statement, which ends normally or with `break`, `continue` or `return`. Two of the rules:

```math
\frac{E, M \vdash e_1 \Rightarrow n_1 \qquad E, M \vdash e_2 \Rightarrow n_2}{E, M \vdash e_1 + e_2 \Rightarrow n_1 \oplus n_2}
\qquad\qquad
\frac{E, M \vdash c \Rightarrow \mathit{true} \qquad E, M \vdash s \Rightarrow \mathit{break}, M'}{E, M \vdash \mathtt{for}\ c\ \{\, s \,\} \Rightarrow \mathit{normal}, M'}
```

Here $`\oplus`$ is 64-bit addition with wrap-around: $`n_1 \oplus n_2 = ((n_1 + n_2 + 2^{63}) \bmod 2^{64}) - 2^{63}`$. The interpreter shares no code with the back end, so the tests check that both give the same output.

## Typing

Typing is needed, and the compiler has a type checker (`src/typecheck.cpp`). Go rejects programs like `"a" - 1` before they run, and code generation needs types: `+` adds `int`s but concatenates `string`s, and a struct copy needs the struct's size.

Homework 4's Algorithm W infers types with no annotations at all. Go does not need it, because every parameter, result and field has a written type. Types flow bottom-up, and `x := e` takes the type of `e`. There are no type variables, so unification is just an equality check, and there is no polymorphism to generalize.

The checker implements rules of the form $`\Gamma \vdash e : \tau`$, read "in environment $`\Gamma`$, $`e`$ has type $`\tau`$":

```math
\frac{\Gamma(x) = \tau}{\Gamma \vdash x : \tau}
\qquad
\frac{\Gamma \vdash e_1 : \mathtt{int} \quad \Gamma \vdash e_2 : \mathtt{int}}{\Gamma \vdash e_1 + e_2 : \mathtt{int}}
\qquad
\frac{\Gamma \vdash e : \tau \quad e \text{ addressable}}{\Gamma \vdash \&e : {*}\tau}
\qquad
\frac{\Gamma \vdash e : {*}\tau}{\Gamma \vdash {*}e : \tau}
```

```math
\frac{\Gamma(f) = (\tau_1, \dots, \tau_n) \to \tau \qquad \Gamma \vdash e_i : \tau_i \quad (1 \le i \le n)}{\Gamma \vdash f(e_1, \dots, e_n) : \tau}
\qquad
\frac{\Gamma \vdash e : \tau \qquad \Gamma, x : \tau \vdash s}{\Gamma \vdash x \mathbin{:=} e;\ s}
```

$`\Gamma`$ is a chain of scopes (universe, package, function, block), so inner names hide outer ones. The checker also enforces Go's other rules: no unused variables or imports, a `return` at the end of functions that have a result, and `break` only inside a loop.

Constant expressions are computed exactly (on 128 bits) and must fit in `int`, as in Go. So `1<<63 - 1` is fine, but `1<<63` is a compile error.

## Middle end

The typed tree becomes three-address code (`src/tac.cpp`): simple instructions like `t3 = t1 + t2`, with labels and jumps. Then it becomes a control-flow graph of basic blocks (`src/cfg.cpp`) with dominators:

```math
\mathrm{Dom}(\mathit{entry}) = \{\mathit{entry}\}
\qquad
\mathrm{Dom}(n) = \{n\} \cup \bigcap_{p \,\in\, \mathrm{pred}(n)} \mathrm{Dom}(p)
```

`src/ssa.cpp` puts the code in SSA form, where each variable is assigned once and $`x_3 = \phi(x_1, x_2)`$ merges values at join points. With `-O1`, `src/opt.cpp` runs constant folding, copy propagation, branch folding and dead-code elimination until nothing changes.

## Code generation (lecture 1)

`src/codegen_ssa.cpp` turns φ-functions back into copies, then writes AT&T-syntax x86-64. Every value has a stack slot under `%rbp`, and instructions go through `%rax` and `%rcx`. That is simple and always correct, but slow, because there is no register allocator.

Arguments follow the platform's calling convention: `%rcx %rdx %r8 %r9` on Windows, `%rdi %rsi %rdx %rcx %r8 %r9` on Linux. Division checks for zero and for $`-2^{63} / (-1)`$ before `idivq`, and memory accesses check for `nil`. A small assembly runtime is appended to every file for printing, strings, allocation and panics. It uses only the C library.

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
