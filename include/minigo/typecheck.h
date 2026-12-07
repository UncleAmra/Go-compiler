#ifndef MINIGO_TYPECHECK_H
#define MINIGO_TYPECHECK_H

#ifdef __cplusplus
extern "C" {
#endif

#include "minigo/ast.h"

typedef struct Symbol Symbol;

typedef enum {
    SYM_VAR,
    SYM_CONST,
    SYM_FUNC,
    SYM_TYPE,
    SYM_PACKAGE,
    SYM_BUILTIN
} SymbolKind;

typedef enum {
    BUILTIN_NONE,
    BUILTIN_PRINT,
    BUILTIN_PRINTLN,
    BUILTIN_LEN
} BuiltinKind;

struct Symbol {
    const char *name;
    SymbolKind kind;
    TypeNode *type;          /* variable/constant type, or function result type */
    SourcePos pos;

    bool is_global;
    bool is_param;
    bool used;               /* read somewhere (for "declared and not used") */
    bool address_taken;      /* &x appears: the variable must live in memory */

    /* SYM_CONST */
    int64_t const_int;       /* int and bool constants (bool: 0/1); nil: 0 */
    const char *const_str;   /* string constants */
    size_t const_str_len;

    /* SYM_FUNC */
    ASTDecl *func_decl;

    /* SYM_PACKAGE */
    ImportDecl *import;

    BuiltinKind builtin;
    Symbol *next;
};

typedef struct Scope {
    Symbol *symbols;
    struct Scope *parent;
    bool is_function_scope;
} Scope;

typedef struct {
    Arena *arena;
    Scope *current_scope;
    Scope *global_scope;
    TypeNode *type_int;
    TypeNode *type_bool;
    TypeNode *type_string;
    TypeNode *type_void;
    TypeNode *type_nil;
    TypeNode *current_return;  /* result type of the function being checked */
    int loop_depth;
    bool has_error;
} TypeChecker;

void typechecker_init(TypeChecker *tc, Arena *arena);

/* Resolves names and types, annotates the AST (inferred_type, sym, field offsets,
 * call kinds) and reports every type error. Returns false if any error was found. */
bool typecheck_program(TypeChecker *tc, ASTProgram *prog);

#ifdef __cplusplus
}
#endif

#endif /* MINIGO_TYPECHECK_H */
