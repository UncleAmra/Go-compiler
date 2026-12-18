# minigo internals

```
 .go ─► Lexer ─► Parser ─► Type checker ─► TAC lowering ─► CFG ─► SSA ─► Optimizer ─► Code gen ─► gcc
        tokens    AST       typed AST        TAC            blocks  phi    (-O1)        .s file    .exe
```

Each stage has a dump option (`-dump-tokens`, `-dump-ast`, `-dump-tac`, `-dump-cfg`,
`-dump-ssa`, `-S`), so the output of every stage can be inspected separately.

## Front end (C++)

**Memory.** All AST nodes, types and symbols are allocated in an arena (`common.cpp`) and freed
together at the end.

**Lexer** (`lexer.cpp`). A hand-written scanner. It implements Go's automatic semicolon insertion:
on a newline, a `;` token is produced if the previous token can end a statement. Integer
literals are checked for overflow.

**Parser** (`parser.cpp`). Recursive descent for declarations and statements, and precedence
climbing for binary operators (five levels, as in Go). Some constructs are rewritten in the
parser: `if init; cond {}` becomes `{ init; if cond {} }`, so the scope of `init` is correct
without any special case later. The parser reports the first syntax error and stops.

**Type checker** (`typecheck.cpp`). It works in passes over the package: type names, then struct
layouts (field offsets, sizes, rejection of recursive value types), then function signatures,
then globals, then function bodies. Scopes are a linked list of symbol tables: universe (`true`,
`false`, `nil`, `print`, `println`, `len`), package, function, and blocks. The checker annotates
the AST in place. It sets each expression's type, links each identifier to its `Symbol`, resolves
each field access to a field and offset, and classifies each call (user function, `fmt.Println`,
...). It also records two facts that the back end needs:

- `Symbol.address_taken`, set when `&x` appears. The variable must then live in memory.
- the values of constants, evaluated at compile time. Integer constant expressions are evaluated
  exactly on 128 bits, checked to fit in `int`, and folded into literals in the AST.

All errors are reported; an expression with an error gets type `NULL`, which suppresses errors
that would only be consequences of the first one. Errors are printed sorted by position.

**Interpreter** (`interp.cpp`, `-interp`). Runs the typed AST directly, without the back end. It is
the big-step semantics of the language: `eval` for expressions, `exec` for statements (which
returns normal / break / continue / return). Memory is a graph of reference-counted cells; a
variable, a struct field and a `new(T)` object are each a cell, and a pointer is a reference to
a cell. The test runner checks that it agrees with the compiled program on every test.

## Middle end (C++)

**TAC** (`tac.cpp`). Three-address code with integer temporaries. Every value is 64 bits wide.
The interesting part is the memory model:

| variable | storage | access |
|---|---|---|
| scalar local, address never taken | IR variable (becomes an SSA value) | direct |
| scalar local whose address is taken | heap cell (`alloc 8`) | `load` / `store` |
| struct (local, parameter, temporary) | heap block; the IR value is its address | `load`/`store` at field offsets |
| global | `.bss` label | `load`/`store` through the label |

Structs have value semantics. A struct is copied (`memcpy`) when it is assigned, declared,
passed as an argument and returned, so the callee can never change the caller's struct. `&&`
and `||` are lowered to branches (short-circuit). A multiple assignment first evaluates every
right-hand side into a temporary. String operations become calls to the runtime.

**CFG** (`cfg.cpp`). The code is split into basic blocks at labels and after jumps, every
fall-through becomes an explicit jump, and unreachable blocks are dropped. Dominators are
computed with the iterative data-flow algorithm. The immediate dominator is the strict dominator
with the largest dominator set, and dominance frontiers are computed with the Cooper-Harvey-Kennedy
"runner" method.

**SSA** (`ssa.cpp`). Phi functions are placed at iterated dominance frontiers for every variable
defined in more than one block (semi-pruned SSA). Variables are then renamed in a depth-first walk
of the dominator tree with one stack of versions per variable (Cytron et al. 1991).

**Optimizer** (`opt.cpp`, `-O1`). These passes run until nothing changes:

1. constant propagation and folding, including phis whose inputs are all the same constant.
   Folding uses Go's wrapping semantics and never folds an operation that must panic at run time
   (`x/0`, negative shift).
2. copy propagation.
3. branch folding and CFG cleanup. A branch on a constant becomes a jump, unreachable blocks are
   deleted, and phi inputs from deleted edges are removed.
4. dead code elimination (mark and sweep from the instructions with side effects).

The test suite runs every program at `-O0` and `-O1` and requires identical output. There was
also a one-off differential test: 20 random programs with 150 expressions each were compared
against a Python model of Go integer arithmetic.

## Back end (C++)

**Out of SSA** (`codegen_ssa.cpp`). Each phi becomes copies at the end of its predecessors.
Two classic problems are avoided:

- *lost copy*: an edge from a block with several successors (a critical edge) is split by a new
  block, so the copies run only on that edge.
- *swap*: the copies of one edge are done in parallel (`a,b ← b,a` through temporaries).

Both matter once copy propagation has run (for example, swapping two variables inside a loop).

**Code generation.** Every SSA value gets an 8-byte stack slot under `%rbp`, and every
instruction loads its operands into `%rax`/`%rcx`, computes, and stores the result. There is no
register allocator; correctness was preferred over speed. The frame is aligned to 16 bytes and
reserves an area for outgoing stack arguments.

| | Windows x64 | System V (Linux) |
|---|---|---|
| argument registers | `rcx rdx r8 r9` | `rdi rsi rdx rcx r8 r9` |
| more arguments | on the stack after 32 bytes of shadow space | on the stack |
| result | `rax` | `rax` |

Run-time checks are emitted inline: nil test before each memory access, zero and -1 tests
before `idiv`, and range tests on shift counts. User functions are named `mg_<name>` so they
cannot clash with C library functions. A C `main` calls `mg_main`.

**Runtime.** A small runtime written in assembly is appended to every output file, so the `.s`
file needs nothing but the C library. It provides printing, `minigo_alloc` (calloc),
`minigo_strcat`, `minigo_strcmp`, `minigo_strlen`, `minigo_panic` (flush stdout, message on
stderr, exit 2) and `minigo_exit`. Memory is never freed.

**Linking.** Unless `-S` is given, the driver writes the assembly next to the output file and runs
`gcc` on it to assemble and link.
