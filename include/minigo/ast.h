#ifndef MINIGO_AST_H
#define MINIGO_AST_H

#ifdef __cplusplus
extern "C" {
#endif

#include "minigo/common.h"
#include "minigo/token.h"

/* Filled in by the type checker (see typecheck.h). */
struct Symbol;

/* ------------------------------------------------------------------ */
/* Types                                                               */
/* ------------------------------------------------------------------ */

typedef enum {
    TYPE_KIND_VOID,
    TYPE_KIND_INT,
    TYPE_KIND_BOOL,
    TYPE_KIND_STRING,
    TYPE_KIND_POINTER,
    TYPE_KIND_STRUCT,
    TYPE_KIND_NIL,  /* type of the untyped constant `nil` */
    TYPE_KIND_NAME  /* unresolved type name, replaced by the type checker */
} TypeKind;

typedef struct TypeNode TypeNode;

typedef struct {
    const char *name;
    TypeNode *type;
    SourcePos pos;
    int64_t offset;   /* byte offset inside the struct (set by the type checker) */
} FieldDef;

struct TypeNode {
    TypeKind kind;
    const char *name;     /* struct name, or the name of a TYPE_KIND_NAME */
    SourcePos pos;
    TypeNode *base;       /* pointer: *base */
    FieldDef *fields;     /* struct fields */
    size_t field_count;
    int64_t size;         /* size in bytes (structs: set by the type checker) */
    int layout_state;     /* 0 = not laid out, 1 = in progress, 2 = done */
};

/* ------------------------------------------------------------------ */
/* Expressions                                                         */
/* ------------------------------------------------------------------ */

typedef enum {
    EXPR_INT_LIT,
    EXPR_STRING_LIT,
    EXPR_IDENT,
    EXPR_BINARY,
    EXPR_UNARY,
    EXPR_CALL,
    EXPR_SELECTOR,   /* x.f  (struct field, or fmt.Println as callee) */
    EXPR_NEW         /* new(T) */
} ExprKind;

typedef struct ASTExpr ASTExpr;

typedef struct {
    TokenType op;
    ASTExpr *left;
    ASTExpr *right;
} BinaryExpr;

typedef struct {
    TokenType op;
    ASTExpr *operand;
} UnaryExpr;

typedef enum {
    CALL_USER,          /* call to a function declared in the program */
    CALL_PRINT,         /* builtin print */
    CALL_PRINTLN,       /* builtin println */
    CALL_LEN,           /* builtin len(string) */
    CALL_FMT_PRINT,     /* fmt.Print */
    CALL_FMT_PRINTLN,   /* fmt.Println */
    CALL_OS_EXIT        /* os.Exit */
} CallKind;

typedef struct {
    ASTExpr *callee;    /* EXPR_IDENT or EXPR_SELECTOR (pkg.Func) */
    ASTExpr **args;
    size_t arg_count;
    CallKind call_kind; /* set by the type checker */
    struct Symbol *func_sym; /* CALL_USER: the called function */
} CallExpr;

typedef struct {
    ASTExpr *target;
    const char *field_name;
    SourcePos field_pos;
    FieldDef *field;    /* resolved field (set by the type checker) */
    bool through_pointer; /* target has type *struct: implicit dereference */
} SelectorExpr;

struct ASTExpr {
    ExprKind kind;
    SourcePos pos;
    TypeNode *inferred_type;    /* set by the type checker */
    const char *str_val;        /* EXPR_STRING_LIT: decoded bytes, NUL-terminated */
    size_t str_len;
    const char *ident_name;     /* EXPR_IDENT */
    struct Symbol *sym;         /* EXPR_IDENT: resolved symbol (set by the type checker) */
    union {
        int64_t int_val;
        BinaryExpr binary;
        UnaryExpr unary;
        CallExpr call;
        SelectorExpr selector;
        TypeNode *new_type;        /* EXPR_NEW */
    };
};

/* ------------------------------------------------------------------ */
/* Statements                                                          */
/* ------------------------------------------------------------------ */

typedef enum {
    STMT_BLOCK,
    STMT_EXPR,
    STMT_VAR_DECL,       /* var a, b T = e1, e2  (also used for const) */
    STMT_SHORT_VAR_DECL, /* a, b := e1, e2 */
    STMT_ASSIGN,         /* a, b = e1, e2   and   a op= e */
    STMT_INC_DEC,        /* a++ / a-- */
    STMT_RETURN,
    STMT_IF,
    STMT_FOR,
    STMT_BREAK,
    STMT_CONTINUE
} StmtKind;

typedef struct ASTStmt ASTStmt;

typedef struct {
    ASTStmt **stmts;
    size_t count;
} BlockStmt;

/* One `var` or `const` specification: names, optional type, optional values. */
typedef struct {
    bool is_const;
    const char **names;
    SourcePos *name_pos;
    size_t name_count;
    TypeNode *type;          /* NULL if omitted */
    ASTExpr **values;
    size_t value_count;      /* 0 or name_count */
    struct Symbol **syms;    /* set by the type checker */
} VarSpec;

typedef struct {
    const char **names;
    SourcePos *name_pos;
    size_t name_count;
    ASTExpr **values;
    size_t value_count;
    struct Symbol **syms;    /* set by the type checker */
    bool *is_new;            /* which names are newly declared */
} ShortVarDeclStmt;

typedef struct {
    TokenType op;            /* TOKEN_ASSIGN, or a compound op like TOKEN_PLUS_ASSIGN */
    ASTExpr **lhs;
    size_t lhs_count;
    ASTExpr **rhs;
    size_t rhs_count;
} AssignStmt;

typedef struct {
    TokenType op;            /* TOKEN_INC or TOKEN_DEC */
    ASTExpr *target;
} IncDecStmt;

typedef struct {
    ASTExpr *value;          /* nullable */
} ReturnStmt;

typedef struct {
    ASTExpr *cond;
    ASTStmt *then_branch;
    ASTStmt *else_branch;    /* nullable: block or another if */
} IfStmt;

typedef struct {
    ASTStmt *init;           /* nullable */
    ASTExpr *cond;           /* nullable: infinite loop */
    ASTStmt *post;           /* nullable */
    ASTStmt *body;
} ForStmt;

struct ASTStmt {
    StmtKind kind;
    SourcePos pos;
    union {
        BlockStmt block;
        ASTExpr *expr_stmt;
        VarSpec var_decl;
        ShortVarDeclStmt short_var_decl;
        AssignStmt assign;
        IncDecStmt inc_dec;
        ReturnStmt ret;
        IfStmt if_stmt;
        ForStmt for_stmt;
    };
};

/* ------------------------------------------------------------------ */
/* Top-level declarations                                              */
/* ------------------------------------------------------------------ */

typedef struct {
    const char *name;
    TypeNode *type;
    SourcePos pos;
} ParamDef;

typedef enum {
    DECL_FUNC,
    DECL_VAR,    /* global var or const spec */
    DECL_TYPE
} DeclKind;

typedef struct {
    const char *name;
    ParamDef *params;
    size_t param_count;
    TypeNode *return_type;       /* TYPE_KIND_VOID if none */
    ASTStmt *body;
    struct Symbol **param_syms;  /* set by the type checker */
    struct Symbol *sym;
} FuncDecl;

typedef struct {
    DeclKind kind;
    SourcePos pos;
    union {
        FuncDecl func;
        VarSpec var;
        struct {
            const char *name;
            TypeNode *type;
        } type_decl;
    };
} ASTDecl;

typedef struct {
    const char *path;   /* "fmt", "os" */
    SourcePos pos;
    bool used;
} ImportDecl;

typedef struct {
    const char *package_name;
    ImportDecl *imports;
    size_t import_count;
    ASTDecl **decls;
    size_t decl_count;
} ASTProgram;

/* Constructors */
TypeNode *type_new_primitive(Arena *arena, TypeKind kind, const char *name);
TypeNode *type_new_pointer(Arena *arena, TypeNode *base);
ASTExpr *expr_new(Arena *arena, ExprKind kind, SourcePos pos);
ASTStmt *stmt_new(Arena *arena, StmtKind kind, SourcePos pos);

/* Human-readable type name, e.g. "*Point". Returned string lives in a static buffer
 * rotated over a few slots, so up to 4 results can be used in one printf call. */
const char *type_to_string(const TypeNode *t);

void ast_dump(const ASTProgram *prog, FILE *out);

#ifdef __cplusplus
}
#endif

#endif /* MINIGO_AST_H */
