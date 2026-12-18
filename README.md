# minigo: a Mini Go compiler for x86-64

`minigo` is a compiler for a subset of the Go language, written in C++17. It reads one `.go` file, checks it the way the Go compiler would, translates it into x86-64 assembly, and then calls `gcc` to assemble that assembly into machine code and link it into a native executable. It also contains an interpreter that runs the same program directly on its syntax tree, which is used as a reference to test the compiler. The only things it needs are a C++ compiler to build it and `gcc` to link the programs it compiles.

The compiler follows the structure of the course. The source text is cut into tokens (lexical analysis, lecture 3), the tokens are organised into an abstract syntax tree (parsing, lecture 4, using the abstract syntax of lecture 2), the tree is type checked (the typing phase that homework 4 is about), and finally code is generated for the x86-64 processor described in lecture 1. Between the typed tree and the assembly there is a middle end (three-address code, control-flow graph, SSA form and an optional optimizer), which is what a real compiler does to make code generation simple and to allow optimisations.

The rest of this file explains each phase, how it relates to the lectures, and how to run everything. The exact language accepted is specified in [docs/MINI_GO_SPEC.md](docs/MINI_GO_SPEC.md), and the internal data structures are described in [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md).

## The language

Mini Go has the types `int` (64-bit signed), `bool`, `string`, pointers `*T` and named `struct` types, which may be nested and may refer to themselves through pointers. A program can declare global and local variables with `var`, constants with `const` (computed at compile time), and local variables with `:=`. It has multiple assignment such as `a, b = b, a`, the compound assignments `+= -= *= /= %=`, and `++`/`--`. The control structures are `if`/`else` (with an optional init statement), the three forms of `for`, `break` and `continue`. Functions take any number of parameters, return at most one value, and may be recursive or mutually recursive. Expressions use Go's operators with Go's precedence, including the short-circuit `&&` and `||`, bit operators and shifts, `&x`, `*p`, `new(T)` and field access `p.x` (which works through a pointer as well). Strings support literals with escapes, concatenation with `+`, comparison and `len`. Output goes through `fmt.Println`, `fmt.Print`, `println` and `print`, and `os.Exit` sets the exit status.

At run time the program behaves like the same program compiled by Go. Integer overflow wraps around, and division by zero, dereferencing `nil` and shifting by a negative amount stop the program with Go's panic message and exit status 2. Arrays, slices, maps, methods, interfaces, closures, multiple return values, `switch`, `range` and goroutines are not part of the language.

## Lexical analysis (lecture 3)

The lexer, in `src/lexer.cpp`, turns the sequence of characters into a sequence of tokens. Every kind of token is described by a regular expression. For example, identifiers and integer literals are

$$\mathit{ident} = (a|\dots|z|A|\dots|Z|\_)\,(a|\dots|z|A|\dots|Z|\_|0|\dots|9)^\star \qquad \mathit{int} = (0|\dots|9)(0|\dots|9)^\star \;\mid\; 0(x|X)(0|\dots|9|a|\dots|f|A|\dots|F)^{+}$$

and the language of a regular expression is defined as in the lecture, with $L(r_1 r_2) = \{ w_1 w_2 \mid w_1 \in L(r_1),\ w_2 \in L(r_2) \}$, $L(r_1|r_2) = L(r_1) \cup L(r_2)$ and $L(r^\star) = \bigcup_{n \ge 0} L(r^n)$.

The lexer is written by hand, but it is exactly the deterministic finite automaton for the union of all these expressions: each function that reads an identifier, a number, a string or an operator is one group of states, and the current character decides the transition. It resolves ambiguities with the two rules from the lecture. The first is the longest match: the input `forx` is one identifier and not the keyword `for` followed by `x`, because the automaton keeps reading while the characters still belong to an identifier. Formally, if the remaining input is $w$, the lexer picks the longest prefix $u$ of $w$ such that $u \in L(r_i)$ for some token class $r_i$. The second rule is priority: a word such as `for` belongs both to $L(\mathit{ident})$ and to $L(\texttt{for})$, and keywords have priority, so it becomes the keyword token. For the operators the longest match is what separates `<` from `<<` and `<=`, and `:` from `:=`.

Blanks and comments are skipped. Comments `/* ... */` are not nested, so they can be recognised by an automaton, as the lecture explains. Newlines are special in Go, which is one of the languages the lecture mentions where a newline can become a semicolon. The rule is that a newline produces a `;` token when the previous token can end a statement, that is an identifier, a literal, `return`, `break`, `continue`, `++`, `--`, `)`, `]` or `}`. This is why the opening brace of an `if` must be on the same line. The lexer also checks that an integer literal fits in 64 bits, decodes the escape sequences of string literals, and reports illegal characters and unterminated strings with their position. Positions (file, line, column) are attached to every token so that later phases can report errors precisely.

## Parsing (lecture 4)

The parser, in `src/parser.cpp`, checks that the token sequence belongs to the context-free grammar of Mini Go and builds the abstract syntax tree. The full grammar, in EBNF, is in [docs/MINI_GO_SPEC.md](docs/MINI_GO_SPEC.md). For example, a block and an `if` statement are

$$\mathit{Block} \to \texttt{\{}\ \{ \mathit{Statement}\ \texttt{;} \}\ \texttt{\}} \qquad \mathit{IfStmt} \to \texttt{if}\ [\mathit{SimpleStmt}\ \texttt{;}]\ \mathit{Expr}\ \mathit{Block}\ [\texttt{else}\ (\mathit{IfStmt} \mid \mathit{Block})]$$

The parser is top-down, the kind the lecture calls recursive descent: there is one function per non-terminal, and each function looks at the next token to choose which production to apply. Go's grammar is designed so that one token of look-ahead is almost always enough, like an LL(1) grammar, where the choice for a non-terminal $X$ is made with the sets $\mathrm{FIRST}(\alpha)$ of the right-hand sides $X \to \alpha$. For instance a statement starting with `for` can only be a loop, and one starting with `return` can only be a return. The one place where Go is not LL(1) is a simple statement, where `x = 1`, `x := 1`, `x++` and `f(x)` all start with an expression. There the parser first reads an expression list and then decides on the token that follows it.

For expressions, the lecture shows that the natural grammar $E \to E + E \mid E * E \mid \dots$ is ambiguous, and that the fix is to stratify it into one non-terminal per precedence level, with left recursion for left associativity. A top-down parser cannot use left recursion directly, so the parser uses precedence climbing, which is the same stratified grammar written as a loop. Go has five binary precedence levels:

$$\begin{array}{ll} 5 & \texttt{*}\ \ \texttt{/}\ \ \texttt{\%}\ \ \texttt{<<}\ \ \texttt{>>}\ \ \texttt{\&} \\ 4 & \texttt{+}\ \ \texttt{-}\ \ \texttt{|}\ \ \texttt{\^{}} \\ 3 & \texttt{==}\ \ \texttt{!=}\ \ \texttt{<}\ \ \texttt{<=}\ \ \texttt{>}\ \ \texttt{>=} \\ 2 & \texttt{\&\&} \\ 1 & \texttt{||} \end{array}$$

The function `parse_binary(p)` parses a unary expression and then, as long as the next operator has precedence at least $p$, consumes it and parses its right operand with `parse_binary(prec + 1)`. Because the right operand only accepts strictly higher precedence, `a - b - c` is read as `(a - b) - c` (left associative), and `a + b * c` as `a + (b * c)`. The result is the same tree the stratified LR grammar of the lecture would build.

Some constructs are simplified while parsing. `if init; cond { ... }` is turned into the block `{ init; if cond { ... } }`, so that the scope of the variables declared in `init` is correct without any special case later. When the parser meets a syntax error, it reports it with its position and an explanation (for example `unexpected newline, expected { after if clause`) and stops, because errors after the first one are usually only consequences of it.

## Abstract syntax and semantics (lecture 2)

The abstract syntax tree is defined in `include/minigo/ast.h`. As in the lecture, it keeps only the structure of the program and none of the concrete syntax: there are no parentheses, semicolons or braces in the tree. Expressions are literals, identifiers, unary and binary operations, calls, field selections and `new`. Statements are blocks, expression statements, declarations, assignments, `++`/`--`, `return`, `if`, `for`, `break` and `continue`. Every node carries its source position. The type checker later fills in extra fields: the type of each expression, the symbol each identifier refers to, and the field each selection refers to.

Lecture 2 also gives the meaning of a program with an operational semantics, and shows that an interpreter is that semantics written as a program. The file `src/interp.cpp` is such an interpreter for Mini Go, run with the option `-interp`. It uses big-step semantics. A judgement $E, M \vdash e \Rightarrow v$ means that in the environment $E$ (variables to memory cells) and memory $M$ the expression $e$ evaluates to the value $v$, and it becomes the function `eval(e)`. For example the rules for addition and for a variable are

$$\frac{E, M \vdash e_1 \Rightarrow n_1 \qquad E, M \vdash e_2 \Rightarrow n_2}{E, M \vdash e_1 + e_2 \Rightarrow n_1 \oplus n_2} \qquad\qquad \frac{E(x) = \ell}{E, M \vdash x \Rightarrow M(\ell)}$$

where $\oplus$ is 64-bit addition with wrap-around, $n_1 \oplus n_2 = ((n_1 + n_2 + 2^{63}) \bmod 2^{64}) - 2^{63}$. Statements can finish normally or leave early through `break`, `continue` or `return`, so the judgement for a statement produces an outcome $o \in \{\mathit{normal}, \mathit{break}, \mathit{continue}, \mathit{return}\ v\}$, and becomes the function `exec(s)`. The rule for a loop whose body breaks is, for instance,

$$\frac{E, M \vdash c \Rightarrow \mathit{true} \qquad E, M \vdash s \Rightarrow \mathit{break}, M'}{E, M \vdash \texttt{for}\ c\ \{ s \} \Rightarrow \mathit{normal}, M'}$$

Memory is a set of cells. A variable, each field of a struct, and each object made by `new` is a cell, and a pointer is a reference to a cell, so `&x`, `&s.f` and `new(T)` all give the same kind of value. Assigning a struct copies it field by field, which gives Go's value semantics for structs. Integer division follows Go: the quotient is truncated, $a \,\%\, b = a - b \cdot (a / b)$, and dividing by zero raises a panic, which the interpreter prints with the same message and exit status as the compiled program.

The interpreter does not share any code with the back end, so it is an independent definition of what a program should do. The test runner runs every test program both compiled and interpreted, and checks that they print the same output and return the same exit status.

## Typing

Yes, the compiler needs a typing phase, and it has one (`src/typecheck.cpp`). Go is a statically typed language, and the type checker is needed for two reasons. The first is that Go requires it: a program such as `"a" - 1`, or a call with the wrong number of arguments, must be rejected before it runs. The second is that code generation depends on the types. `a + b` is an integer addition for `int` and a call to a concatenation routine for `string`. `a == b` compares numbers for `int` but string contents for `string`. A struct assignment copies a number of bytes that depends on the struct's layout, and `p.x` must know the offset of `x`. Without types the code generator could not choose the instructions.

Homework 4 implemented Algorithm W for mini-ML, where the programmer writes no types and the compiler infers them with type variables, unification and generalisation. Go does not need all of this machinery, because every function parameter, function result and struct field has a type written by the programmer. Types therefore only flow bottom-up through an expression. The type of `x := e` is simply the type computed for `e`, which is what Go calls type inference, and there is never an unknown type that has to be found later. In the vocabulary of the homework, every type is a ground type (it contains no `Tvar`), so `unify(t1, t2)` reduces to checking that `t1` and `t2` are equal, and there is no generalisation because Mini Go has no polymorphism. Two struct types are equal only when they have the same name, and two pointer types are equal when their base types are equal.

The checker is written as a set of typing rules. A judgement $\Gamma \vdash e : \tau$ means that in the environment $\Gamma$ (names to types) the expression $e$ has type $\tau$. Some of the rules are

$$\frac{\Gamma(x) = \tau}{\Gamma \vdash x : \tau} \qquad \frac{}{\Gamma \vdash n : \mathtt{int}} \qquad \frac{\Gamma \vdash e_1 : \mathtt{int} \quad \Gamma \vdash e_2 : \mathtt{int}}{\Gamma \vdash e_1 + e_2 : \mathtt{int}} \qquad \frac{\Gamma \vdash e_1 : \mathtt{string} \quad \Gamma \vdash e_2 : \mathtt{string}}{\Gamma \vdash e_1 + e_2 : \mathtt{string}}$$

$$\frac{\Gamma \vdash e_1 : \tau \quad \Gamma \vdash e_2 : \tau \quad \tau \text{ comparable}}{\Gamma \vdash e_1 == e_2 : \mathtt{bool}} \qquad \frac{\Gamma \vdash e : \tau \quad e \text{ addressable}}{\Gamma \vdash \&e : {*\tau}} \qquad \frac{\Gamma \vdash e : {*\tau}}{\Gamma \vdash {*e} : \tau} \qquad \frac{\Gamma \vdash e : S \text{ or } {*S} \quad (f : \tau) \in \mathrm{fields}(S)}{\Gamma \vdash e.f : \tau}$$

$$\frac{\Gamma(f) = (\tau_1, \dots, \tau_n) \to \tau \qquad \Gamma \vdash e_i : \tau_i \ \ (1 \le i \le n)}{\Gamma \vdash f(e_1, \dots, e_n) : \tau}$$

and for statements, where $\tau_r$ is the result type of the current function,

$$\frac{\Gamma \vdash e : \tau \qquad \Gamma, x : \tau \vdash s}{\Gamma \vdash x \texttt{ := } e;\ s} \qquad \frac{\Gamma \vdash e : \mathtt{bool} \quad \Gamma \vdash s_1 \quad \Gamma \vdash s_2}{\Gamma \vdash \texttt{if } e\ s_1 \texttt{ else } s_2} \qquad \frac{\Gamma \vdash e : \tau_r}{\Gamma \vdash \texttt{return } e}$$

The environment $\Gamma$ is implemented as a chain of scopes (universe, package, function, then one per block). Like `Smap` in the homework, entering a block extends the environment and leaving it restores the old one, so an inner declaration hides an outer one. The checker works in passes, so that the order of declarations in the file does not matter: first all type names, then struct layouts (field offsets and sizes, and the rejection of a struct that contains itself without a pointer), then function signatures, then global variables, then function bodies.

Besides the typing rules, the checker enforces Go's other static rules: names must be declared, a variable or import must be used, a function with a result must end with a `return`, `break` and `continue` must be inside a loop, `main` must exist and take no arguments, and `nil` cannot be used without a pointer type. Constant expressions are computed at compile time. As in Go, they are computed exactly: the checker evaluates them on 128 bits, reports `constant ... overflows int` if the final value does not fit in 64 bits, and otherwise replaces the expression by its value. So `1<<63 - 1` is accepted even though `1<<63` alone would overflow. Every error is reported with `file:line:col`, errors are sorted by position, and an expression that already has an error does not cause further errors.

## From the typed tree to assembly

The typed tree is first translated into three-address code (`src/tac.cpp`, shown with `-dump-tac`). This is a list of simple instructions with at most one operator each, such as `t3 = t1 + t2`, with explicit labels and jumps. Here `&&` and `||` become branches, which implements short-circuit evaluation. Local variables whose address is never taken become plain IR variables, while variables whose address is taken (`&x`), and all structs, are placed in memory. String operations become calls to small runtime routines.

The code is then split into basic blocks connected into a control-flow graph (`src/cfg.cpp`, `-dump-cfg`). A block $d$ dominates a block $n$ when every path from the entry to $n$ passes through $d$. The dominator sets are the solution of the data-flow equations

$$\mathrm{Dom}(\mathit{entry}) = \{\mathit{entry}\} \qquad \mathrm{Dom}(n) = \{n\} \cup \bigcap_{p \in \mathrm{pred}(n)} \mathrm{Dom}(p)$$

computed by iterating until nothing changes. From them the compiler computes the dominance frontier of each block, $\mathrm{DF}(n) = \{ y \mid n \text{ dominates a predecessor of } y \text{ and } n \text{ does not strictly dominate } y \}$, which is where control-flow paths from different definitions meet.

Next the program is put in static single assignment form (`src/ssa.cpp`, `-dump-ssa`), where every variable is assigned exactly once. Where two definitions of a variable meet, a $\phi$-function chooses between them, for example $x_3 = \phi(x_1, x_2)$ at the head of a loop. The $\phi$-functions are placed at the iterated dominance frontiers of the blocks that define the variable, and the variables are then renamed by walking the dominator tree (the algorithm of Cytron et al.). With `-O1`, the optimizer (`src/opt.cpp`) then repeats constant propagation and folding, copy propagation, folding of branches whose condition is known, and dead-code elimination until nothing changes. It never folds an operation that must panic at run time, such as a division by a constant zero inside code that is not executed.

## Code generation (lecture 1)

The back end (`src/codegen_ssa.cpp`) first leaves SSA form by turning each $\phi$-function into copies at the end of the predecessor blocks. It splits critical edges and performs the copies of one edge in parallel, which avoids the two classic bugs of this step (the lost copy and the swap problem). It then writes x86-64 assembly in AT&T syntax, the syntax used in lecture 1.

Every value has an 8-byte slot in the function's stack frame, addressed relative to `%rbp`. Each instruction loads its operands into `%rax` and `%rcx`, computes, and stores the result back in its slot. This is simple and always correct, at the cost of speed, because there is no register allocator. Each function starts with the usual prologue `pushq %rbp; movq %rsp, %rbp; subq $N, %rsp`, where $N$ is rounded up to a multiple of 16 so that `%rsp` stays aligned for calls, and ends with `leave; ret`. Arguments are passed according to the platform's calling convention: on Windows the first four go in `%rcx, %rdx, %r8, %r9` with 32 bytes of shadow space, and on Linux (System V) the first six go in `%rdi, %rsi, %rdx, %rcx, %r8, %r9`. The rest go on the stack, and the result comes back in `%rax`. Division uses `cqto` and `idivq`, and the generated code checks the divisor first, because `idivq` would crash on a zero divisor and on $-2^{63} / -1$, whereas Go defines the first to panic and the second to wrap around. Shifts by a count that is negative or at least 64 are handled the same way. Before a memory access through a pointer the code tests the pointer for `nil`.

A small runtime, also written in assembly, is appended to every output file. It provides printing (through `printf`), memory allocation (through `calloc`), string concatenation and comparison, `len`, the panic routine (which flushes the output, writes the message to standard error and exits with status 2) and `os.Exit`. User functions are renamed `mg_<name>` so they cannot collide with C library functions, and a C `main` calls `mg_main`. The output `.s` file therefore only depends on the C library.

## From assembly to machine code: gcc

Turning assembly into machine code and producing an executable is left to `gcc`, as planned. Unless `-S` is given, `minigo` writes the assembly to a temporary file `<output>.minigo.s` and runs

```
gcc -o <output> <output>.minigo.s            (Linux: gcc -no-pie ...)
```

`gcc` calls the assembler `as`, which encodes each instruction as machine code in an object file, and then the linker `ld`, which adds the C start-up code and links in `printf`, `calloc` and the other C library functions used by the runtime. On Windows `minigo` also passes `-Wl,--stack,268435456`. This reserves 256 MB of stack instead of the default 1 MB, because Go programs may recurse much deeper than C programs usually do. The temporary `.s` file is deleted afterwards. The same steps can be done by hand, which is useful to look at or modify the assembly (see below).

## Building

You need a C++17 compiler, `gcc` and `make`. On Windows, install MSYS2 with the MinGW-w64 toolchain and use `mingw32-make` from PowerShell. On Linux, use `make`. Python 3 is only needed for the tests. On Windows the compiler is linked statically, so it does not pick up a different `libstdc++-6.dll` from the `PATH` (Git for Windows ships an incompatible one, which used to make the compiler crash when it was run from Git Bash).

Build the compiler (this produces `build\minigo.exe`, or `build/minigo` on Linux):

```powershell
mingw32-make
```

Build and run all the tests:

```powershell
mingw32-make test
```

Remove the build directory:

```powershell
mingw32-make clean
```

CMake also works, if you prefer it:

```powershell
cmake -S . -B build-cmake -G "MinGW Makefiles"
```

```powershell
cmake --build build-cmake
```

## Command guide

The general form is `minigo [options] file.go`. The exit status of `minigo` is 0 on success, 1 if the program contains an error (it is then printed as `file:line:col: error: ...`), and 2 if something else failed, such as a missing file or a `gcc` error.

Compile a program to an executable and run it:

```powershell
.\build\minigo.exe examples\05_structs.go -o structs.exe
```

```powershell
.\structs.exe
```

Without `-o`, the executable is called `a.exe` (`a.out` on Linux). Add `-O1` to turn on the SSA optimizer:

```powershell
.\build\minigo.exe -O1 examples\08_primes.go -o primes.exe
```

Run a program with the interpreter instead of compiling it. Its exit status is the program's own exit status:

```powershell
.\build\minigo.exe -interp examples\06_recursion.go
```

Only check a program, without generating code. `--parse-only` stops after parsing and `--type-only` after type checking:

```powershell
.\build\minigo.exe --type-only tests\errors\type_mismatch.go
```

Look at the result of each phase. Each of these options prints that stage's output and stops:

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
.\build\minigo.exe -dump-ssa examples\08_primes.go
```

With `-O1`, `-dump-ssa` shows the SSA form before and after optimisation, with statistics:

```powershell
.\build\minigo.exe -O1 -dump-ssa examples\08_primes.go
```

Write the assembly instead of an executable. Without `-o` it goes to the screen:

```powershell
.\build\minigo.exe -S examples\01_hello.go
```

```powershell
.\build\minigo.exe -S -o hello.s examples\01_hello.go
```

Then assemble and link it with `gcc` yourself, exactly as `minigo` would:

```powershell
gcc -o hello.exe hello.s "-Wl,--stack,268435456"
```

```powershell
.\hello.exe
```

To see the machine code `gcc` produced from the assembly, disassemble the executable:

```powershell
objdump -d hello.exe
```

By default the assembly uses the calling convention of the machine `minigo` runs on. `-target linux` or `-target windows` chooses it explicitly, which is useful to read the Linux version of the code on Windows with `-S` (the result can only be linked on a matching system):

```powershell
.\build\minigo.exe -S -target linux examples\04_functions.go
```

The full list of options is printed by:

```powershell
.\build\minigo.exe --help
```

## Tests

`mingw32-make test` runs two test programs. `tests/test_lexer.cpp` contains unit tests for the lexer (keywords, operators, literals and semicolon insertion). `tests/test_runner.py` runs the integration tests. Each program in `examples/` and `tests/run/` is compiled at `-O0` and at `-O1` and executed, and its output must equal the `.out` file next to it, including the programs that are expected to panic or to call `os.Exit`. Each one is also run with `-interp`, which must give the same output and exit status. Each program in `tests/errors/` must be rejected, with the message and line written in its first line (for example `// ERROR 7: constant 9223372036854775808 overflows int`). Finally, every dump option is run on every example.

To add a test, put a `.go` file in `tests/run/` and record its output once. Check that the recorded output is correct before keeping it:

```powershell
python tests\test_runner.py --update
```

## Source layout

The headers are in `include/minigo/` and the sources in `src/`. `lexer.cpp` and `token.cpp` are the lexer, `parser.cpp` the parser, `ast.cpp` the syntax tree and its printer, and `typecheck.cpp` the type checker. `interp.cpp` is the interpreter, `tac.cpp` the translation to three-address code, `cfg.cpp` the control-flow graph and dominators, `ssa.cpp` the SSA construction, `opt.cpp` the optimizer and `codegen_ssa.cpp` the x86-64 code generator with its runtime. `common.cpp` holds the memory arena and error reporting, and `main.cpp` is the driver that runs the phases and calls `gcc`. Example programs are in `examples/`, tests in `tests/`, and further documentation in `docs/`.
