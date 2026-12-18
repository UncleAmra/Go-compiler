# Mini Go: the language accepted by minigo

Mini Go is a subset of Go. Every valid Mini Go program is also a valid Go program and
behaves the same way, except for the deviations listed in section 6.

## 1. Lexical structure

- Identifiers: `[A-Za-z_][A-Za-z0-9_]*`
- Keywords: `package import func var const type struct return if else for break continue`
- Integer literals: decimal or hexadecimal (`0x1F`). The value must fit in a 64-bit signed integer
  (`-9223372036854775808` is accepted).
- String literals: `"..."` with the escapes `\n \t \r \a \b \f \v \\ \" \' \xHH \ooo`
- Comments: `// ...` and `/* ... */`
- Operators: `+ - * / % & | ^ << >> && || ! == != < <= > >= = := += -= *= /= %= ++ --`,
  plus the delimiters `( ) { } , . ;`

**Automatic semicolon insertion.** A newline (or the end of the file) ends the statement when
the last token on the line is an identifier, a literal, `return`, `break`, `continue`, `++`, `--`,
`)`, `]` or `}`. This is Go's rule, and it explains why an opening `{` must be on the same line
as its `if`/`for`/`func`.

## 2. Types

| type | values | size |
|---|---|---|
| `int` | 64-bit two's complement, arithmetic wraps around | 8 |
| `bool` | `true`, `false` | 8 |
| `string` | immutable byte strings | 8 (pointer) |
| `*T` | address of a `T`, or `nil` | 8 |
| `struct` (named) | fields laid out in order | sum of the fields |

Structs are declared with `type Name struct { ... }`. They may contain other structs, but a struct
can contain itself only through a pointer. Two struct types are equal only if they have the same
name. Pointer types are equal when their base types are equal.

Every variable starts at its zero value: `0`, `false`, `""`, `nil`, or a struct whose fields are all
zero.

## 3. Grammar (EBNF)

```ebnf
Program      = "package" ident ";" { Import ";" } { TopDecl ";" } .
Import       = "import" ( string | "(" { string ";" } ")" ) .
TopDecl      = FuncDecl | VarDecl | ConstDecl | TypeDecl .

TypeDecl     = "type" ( TypeSpec | "(" { TypeSpec ";" } ")" ) .
TypeSpec     = ident "struct" "{" { IdentList Type ";" } "}" .
Type         = "int" | "bool" | "string" | ident | "*" Type .

VarDecl      = "var" ( VarSpec | "(" { VarSpec ";" } ")" ) .
ConstDecl    = "const" ( VarSpec | "(" { VarSpec ";" } ")" ) .
VarSpec      = IdentList [ Type ] [ "=" ExprList ] .

FuncDecl     = "func" ident "(" [ Params ] ")" [ Type ] Block .
Params       = IdentList Type { "," IdentList Type } .

Block        = "{" { Statement ";" } "}" .
Statement    = VarDecl | ConstDecl | SimpleStmt | Block
             | "return" [ Expr ] | "break" | "continue"
             | IfStmt | ForStmt .
SimpleStmt   = Expr                          (* must be a call *)
             | ExprList "=" ExprList
             | Expr ( "+=" | "-=" | "*=" | "/=" | "%=" ) Expr
             | Expr ( "++" | "--" )
             | IdentList ":=" ExprList .
IfStmt       = "if" [ SimpleStmt ";" ] Expr Block [ "else" ( IfStmt | Block ) ] .
ForStmt      = "for" [ Expr | [ SimpleStmt ] ";" [ Expr ] ";" [ SimpleStmt ] ] Block .

Expr         = UnaryExpr | Expr binop Expr .
binop        = "||" | "&&" | "==" | "!=" | "<" | "<=" | ">" | ">="
             | "+" | "-" | "|" | "^" | "*" | "/" | "%" | "<<" | ">>" | "&" .
UnaryExpr    = Primary | ( "-" | "+" | "!" | "^" | "*" | "&" ) UnaryExpr .
Primary      = int | string | ident | "(" Expr ")"
             | "new" "(" Type ")"
             | Primary "." ident
             | Primary "(" [ ExprList ] ")" .
```

Binary operator precedence, from strongest to weakest (all left-associative):

| level | operators |
|---|---|
| 5 | `*  /  %  <<  >>  &` |
| 4 | `+  -  \|  ^` |
| 3 | `==  !=  <  <=  >  >=` |
| 2 | `&&` |
| 1 | `\|\|` |

## 4. Static semantics (checked by the compiler)

- The package must be `main`, and it must declare `func main()` with no parameters and no result.
- Imports may only be `"fmt"` and `"os"`, and every import must be used.
- Names must be declared before use. Functions, types and globals are visible in the whole
  package. A local is visible from the end of its declaration to the end of its block, and inner
  declarations shadow outer ones.
- A local variable that is declared but never read is an error. So is redeclaring a name in the
  same block, and so is a `:=` with no new variable on its left side.
- Operand types must match exactly: `int` for arithmetic and bit operations, `int` or `string`
  for `+` and ordering, `bool` for `&& || !`. Conditions must be `bool`.
- `==` and `!=` work on `int`, `bool`, `string` and pointers (including `nil`). Comparing structs
  is rejected (see section 6).
- Assignment and argument passing require identical types. `nil` is accepted only where a
  pointer is expected.
- A function with a result must end in a terminating statement (a `return`, an `if`/`else` that
  returns on both branches, or a `for` without condition or `break`). Otherwise the error is
  "missing return".
- `break` and `continue` must be inside a loop.
- A constant divisor of zero and a constant negative shift count are compile-time errors.
- Integer constant expressions are evaluated exactly (on 128 bits) and folded; the result must fit
  in `int`, so `1<<63 - 1` is accepted and `1<<63` is rejected (`constant ... overflows int`).
- An expression statement must be a function call.

## 5. Dynamic semantics

- Execution starts at `main`. The exit status is 0 unless `os.Exit(n)` is called.
- Arguments are evaluated left to right. Structs are passed, returned and assigned by value
  (they are copied).
- `&&` and `||` evaluate their right operand only when needed.
- Integer `/` truncates toward zero and `%` takes the sign of the dividend.
  `-9223372036854775808 / -1` gives `-9223372036854775808`. Shifting by 64 or more gives 0
  (or -1 for `>>` of a negative value).
- Run-time errors panic: they print `panic: runtime error: ...` on stderr and exit with status 2.
  They are division by zero, dereferencing `nil`, and a negative shift count.
- `fmt.Println(a, b, ...)` prints its operands separated by spaces and then a newline.
  `fmt.Print` adds a space between two operands only when neither is a string. Structs are
  printed as `{f1 f2}`, a pointer to a struct as `&{...}`, and `nil` as `<nil>`.
- `println`/`print` are Go's built-ins: `println` separates its operands with spaces and ends
  with a newline, and `print` adds nothing.

## 6. Deviations from Go

- `print` and `println` write to standard output (in Go they write to standard error).
- Struct comparison with `==`, composite literals (`Point{1, 2}`), arrays, slices, maps, methods,
  interfaces, closures, multiple results, `switch`, `range`, `defer` and goroutines are not
  supported.
- Global initializers run in declaration order and may only refer to globals declared before
  them. (Go orders them by dependency.)
- `new` is always the built-in and cannot be redeclared.
- Memory is never freed (there is no garbage collector).
- A named constant must itself fit in `int` (Go only checks this when the constant is used as an
  `int`).
