#include "minigo/ast.h"

TypeNode *type_new_primitive(Arena *arena, TypeKind kind, const char *name) {
    TypeNode *t = (TypeNode *)arena_alloc(arena, sizeof(TypeNode));
    memset(t, 0, sizeof(TypeNode));
    t->kind = kind;
    t->name = name ? arena_strdup(arena, name) : NULL;
    t->size = 8;
    return t;
}

TypeNode *type_new_pointer(Arena *arena, TypeNode *base) {
    TypeNode *t = (TypeNode *)arena_alloc(arena, sizeof(TypeNode));
    memset(t, 0, sizeof(TypeNode));
    t->kind = TYPE_KIND_POINTER;
    t->base = base;
    t->size = 8;
    return t;
}

ASTExpr *expr_new(Arena *arena, ExprKind kind, SourcePos pos) {
    ASTExpr *e = (ASTExpr *)arena_alloc(arena, sizeof(ASTExpr));
    memset(e, 0, sizeof(ASTExpr));
    e->kind = kind;
    e->pos = pos;
    return e;
}

ASTStmt *stmt_new(Arena *arena, StmtKind kind, SourcePos pos) {
    ASTStmt *s = (ASTStmt *)arena_alloc(arena, sizeof(ASTStmt));
    memset(s, 0, sizeof(ASTStmt));
    s->kind = kind;
    s->pos = pos;
    return s;
}

static void type_write(const TypeNode *t, char *buf, size_t cap) {
    if (!t) { snprintf(buf, cap, "?"); return; }
    switch (t->kind) {
        case TYPE_KIND_VOID:   snprintf(buf, cap, "void"); return;
        case TYPE_KIND_INT:    snprintf(buf, cap, "int"); return;
        case TYPE_KIND_BOOL:   snprintf(buf, cap, "bool"); return;
        case TYPE_KIND_STRING: snprintf(buf, cap, "string"); return;
        case TYPE_KIND_NIL:    snprintf(buf, cap, "nil"); return;
        case TYPE_KIND_NAME:   snprintf(buf, cap, "%s", t->name ? t->name : "?"); return;
        case TYPE_KIND_STRUCT: snprintf(buf, cap, "%s", t->name ? t->name : "struct{...}"); return;
        case TYPE_KIND_POINTER:
            if (cap > 1) {
                buf[0] = '*';
                type_write(t->base, buf + 1, cap - 1);
            }
            return;
    }
    snprintf(buf, cap, "?");
}

const char *type_to_string(const TypeNode *t) {
    static char bufs[4][128];
    static int next = 0;
    char *buf = bufs[next];
    next = (next + 1) % 4;
    type_write(t, buf, sizeof(bufs[0]));
    return buf;
}

/* ------------------------------------------------------------------ */
/* AST dump (-dump-ast)                                                */
/* ------------------------------------------------------------------ */

static void indent_by(FILE *out, int n) {
    for (int i = 0; i < n; i++) fputs("  ", out);
}

static void dump_expr(const ASTExpr *e, FILE *out, int ind);

static void dump_string(const char *s, size_t len, FILE *out) {
    fputc('"', out);
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == '\n') fputs("\\n", out);
        else if (c == '\t') fputs("\\t", out);
        else if (c == '"') fputs("\\\"", out);
        else if (c == '\\') fputs("\\\\", out);
        else if (c < 32 || c >= 127) fprintf(out, "\\x%02x", c);
        else fputc(c, out);
    }
    fputc('"', out);
}

static void dump_expr(const ASTExpr *e, FILE *out, int ind) {
    indent_by(out, ind);
    if (!e) { fprintf(out, "<null>\n"); return; }
    switch (e->kind) {
        case EXPR_INT_LIT:
            fprintf(out, "Int %lld\n", (long long)e->int_val);
            break;
        case EXPR_STRING_LIT:
            fprintf(out, "String ");
            dump_string(e->str_val, e->str_len, out);
            fputc('\n', out);
            break;
        case EXPR_IDENT:
            fprintf(out, "Ident %s\n", e->ident_name);
            break;
        case EXPR_BINARY:
            fprintf(out, "Binary %s\n", token_type_name(e->binary.op));
            dump_expr(e->binary.left, out, ind + 1);
            dump_expr(e->binary.right, out, ind + 1);
            break;
        case EXPR_UNARY:
            fprintf(out, "Unary %s\n", token_type_name(e->unary.op));
            dump_expr(e->unary.operand, out, ind + 1);
            break;
        case EXPR_CALL:
            fprintf(out, "Call (%zu args)\n", e->call.arg_count);
            dump_expr(e->call.callee, out, ind + 1);
            for (size_t i = 0; i < e->call.arg_count; i++) {
                dump_expr(e->call.args[i], out, ind + 1);
            }
            break;
        case EXPR_SELECTOR:
            fprintf(out, "Selector .%s\n", e->selector.field_name);
            dump_expr(e->selector.target, out, ind + 1);
            break;
        case EXPR_NEW:
            fprintf(out, "New %s\n", type_to_string(e->new_type));
            break;
    }
}

static void dump_spec(const VarSpec *v, FILE *out, int ind) {
    indent_by(out, ind);
    fprintf(out, "%s", v->is_const ? "Const" : "Var");
    for (size_t i = 0; i < v->name_count; i++) {
        fprintf(out, "%s%s", i ? ", " : " ", v->names[i]);
    }
    if (v->type) fprintf(out, " : %s", type_to_string(v->type));
    fputc('\n', out);
    for (size_t i = 0; i < v->value_count; i++) {
        dump_expr(v->values[i], out, ind + 1);
    }
}

static void dump_stmt(const ASTStmt *s, FILE *out, int ind) {
    if (!s) return;
    switch (s->kind) {
        case STMT_BLOCK:
            indent_by(out, ind);
            fprintf(out, "Block\n");
            for (size_t i = 0; i < s->block.count; i++) dump_stmt(s->block.stmts[i], out, ind + 1);
            break;
        case STMT_EXPR:
            indent_by(out, ind);
            fprintf(out, "ExprStmt\n");
            dump_expr(s->expr_stmt, out, ind + 1);
            break;
        case STMT_VAR_DECL:
            dump_spec(&s->var_decl, out, ind);
            break;
        case STMT_SHORT_VAR_DECL:
            indent_by(out, ind);
            fprintf(out, "ShortVarDecl");
            for (size_t i = 0; i < s->short_var_decl.name_count; i++) {
                fprintf(out, "%s%s", i ? ", " : " ", s->short_var_decl.names[i]);
            }
            fputc('\n', out);
            for (size_t i = 0; i < s->short_var_decl.value_count; i++) {
                dump_expr(s->short_var_decl.values[i], out, ind + 1);
            }
            break;
        case STMT_ASSIGN:
            indent_by(out, ind);
            fprintf(out, "Assign %s\n", token_type_name(s->assign.op));
            for (size_t i = 0; i < s->assign.lhs_count; i++) dump_expr(s->assign.lhs[i], out, ind + 1);
            for (size_t i = 0; i < s->assign.rhs_count; i++) dump_expr(s->assign.rhs[i], out, ind + 1);
            break;
        case STMT_INC_DEC:
            indent_by(out, ind);
            fprintf(out, "IncDec %s\n", token_type_name(s->inc_dec.op));
            dump_expr(s->inc_dec.target, out, ind + 1);
            break;
        case STMT_RETURN:
            indent_by(out, ind);
            fprintf(out, "Return\n");
            if (s->ret.value) dump_expr(s->ret.value, out, ind + 1);
            break;
        case STMT_IF:
            indent_by(out, ind);
            fprintf(out, "If\n");
            dump_expr(s->if_stmt.cond, out, ind + 1);
            dump_stmt(s->if_stmt.then_branch, out, ind + 1);
            if (s->if_stmt.else_branch) {
                indent_by(out, ind);
                fprintf(out, "Else\n");
                dump_stmt(s->if_stmt.else_branch, out, ind + 1);
            }
            break;
        case STMT_FOR:
            indent_by(out, ind);
            fprintf(out, "For\n");
            if (s->for_stmt.init) { indent_by(out, ind + 1); fprintf(out, "init:\n"); dump_stmt(s->for_stmt.init, out, ind + 2); }
            if (s->for_stmt.cond) { indent_by(out, ind + 1); fprintf(out, "cond:\n"); dump_expr(s->for_stmt.cond, out, ind + 2); }
            if (s->for_stmt.post) { indent_by(out, ind + 1); fprintf(out, "post:\n"); dump_stmt(s->for_stmt.post, out, ind + 2); }
            dump_stmt(s->for_stmt.body, out, ind + 1);
            break;
        case STMT_BREAK:
            indent_by(out, ind);
            fprintf(out, "Break\n");
            break;
        case STMT_CONTINUE:
            indent_by(out, ind);
            fprintf(out, "Continue\n");
            break;
    }
}

void ast_dump(const ASTProgram *prog, FILE *out) {
    if (!prog) return;
    fprintf(out, "Package %s\n", prog->package_name ? prog->package_name : "?");
    for (size_t i = 0; i < prog->import_count; i++) {
        fprintf(out, "  Import \"%s\"\n", prog->imports[i].path);
    }
    for (size_t i = 0; i < prog->decl_count; i++) {
        const ASTDecl *d = prog->decls[i];
        switch (d->kind) {
            case DECL_FUNC:
                fprintf(out, "  Func %s(", d->func.name);
                for (size_t p = 0; p < d->func.param_count; p++) {
                    fprintf(out, "%s%s %s", p ? ", " : "", d->func.params[p].name,
                            type_to_string(d->func.params[p].type));
                }
                fprintf(out, ")");
                if (d->func.return_type && d->func.return_type->kind != TYPE_KIND_VOID) {
                    fprintf(out, " %s", type_to_string(d->func.return_type));
                }
                fputc('\n', out);
                dump_stmt(d->func.body, out, 2);
                break;
            case DECL_VAR:
                dump_spec(&d->var, out, 1);
                break;
            case DECL_TYPE: {
                const TypeNode *t = d->type_decl.type;
                fprintf(out, "  Type %s struct\n", d->type_decl.name);
                if (t && t->kind == TYPE_KIND_STRUCT) {
                    for (size_t f = 0; f < t->field_count; f++) {
                        fprintf(out, "    Field %s %s\n", t->fields[f].name, type_to_string(t->fields[f].type));
                    }
                }
                break;
            }
        }
    }
}
