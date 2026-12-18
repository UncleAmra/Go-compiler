/* Semantic analysis for Mini Go: name resolution, type checking, struct layout,
 * constant evaluation and the Go-specific static rules (unused variables and
 * imports, missing return, break outside a loop, ...).
 *
 * Every error is reported; an expression whose type could not be determined gets
 * the type NULL, and checks involving a NULL type are skipped so that one mistake
 * does not produce a cascade of follow-up errors.
 */
#include "minigo/typecheck.h"

static void error_at(TypeChecker *tc, SourcePos pos, const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    char buf[512];
    vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    report_error(pos, "%s", buf);
    tc->has_error = true;
}

/* Scopes */

static void scope_push(TypeChecker *tc) {
    Scope *s = (Scope *)arena_alloc(tc->arena, sizeof(Scope));
    s->symbols = NULL;
    s->parent = tc->current_scope;
    tc->current_scope = s;
}

/* Leaves a scope and reports its unused locals (diagnostics are sorted later). */
static void scope_pop(TypeChecker *tc) {
    Scope *s = tc->current_scope;
    for (Symbol *sym = s->symbols; sym; sym = sym->next) {
        if (sym->kind == SYM_VAR && !sym->is_global && !sym->is_param && !sym->used)
            error_at(tc, sym->pos, "declared and not used: %s", sym->name);
    }
    tc->current_scope = s->parent;
}

static Symbol *scope_find_local(Scope *s, const char *name) {
    for (Symbol *sym = s->symbols; sym; sym = sym->next) {
        if (strcmp(sym->name, name) == 0) return sym;
    }
    return NULL;
}

static Symbol *scope_lookup(TypeChecker *tc, const char *name) {
    for (Scope *s = tc->current_scope; s; s = s->parent) {
        Symbol *sym = scope_find_local(s, name);
        if (sym) return sym;
    }
    return NULL;
}

static Symbol *declare(TypeChecker *tc, const char *name, SymbolKind kind, TypeNode *type, SourcePos pos) {
    Symbol *prev = scope_find_local(tc->current_scope, name);
    if (prev) {
        error_at(tc, pos, "%s redeclared in this block (previous declaration at line %d)", name, prev->pos.line);
    }
    Symbol *sym = (Symbol *)arena_alloc(tc->arena, sizeof(Symbol));
    memset(sym, 0, sizeof(Symbol));
    sym->name = name;
    sym->kind = kind;
    sym->type = type;
    sym->pos = pos;
    sym->is_global = (tc->current_scope == tc->global_scope);
    sym->next = tc->current_scope->symbols;
    tc->current_scope->symbols = sym;
    return sym;
}

static bool is_blank(const char *name) {
    return name[0] == '_' && name[1] == '\0';
}

/* Types */

static bool same_type(const TypeNode *a, const TypeNode *b) {
    if (a == b) return true;
    if (!a || !b) return false;
    if (a->kind != b->kind) return false;
    switch (a->kind) {
        case TYPE_KIND_POINTER: return same_type(a->base, b->base);
        case TYPE_KIND_STRUCT:  return false; /* named types: identity */
        default:                return true;
    }
}

/* Can a value of type `v` be assigned to a location of type `t`? */
static bool assignable(const TypeNode *v, const TypeNode *t) {
    if (!v || !t) return true;
    if (v->kind == TYPE_KIND_NIL) return t->kind == TYPE_KIND_POINTER;
    return same_type(v, t);
}

static bool is_kind(const TypeNode *t, TypeKind k) {
    return t && t->kind == k;
}

/* Replaces type names by the declared struct types. Returns the resolved type
 * (NULL if the name is unknown). Pointer nodes are updated in place. */
static TypeNode *resolve_type(TypeChecker *tc, TypeNode *t) {
    if (!t) return NULL;
    if (t->kind == TYPE_KIND_POINTER) {
        TypeNode *b = resolve_type(tc, t->base);
        if (!b) return NULL;
        t->base = b;
        return t;
    }
    if (t->kind != TYPE_KIND_NAME) return t;
    Symbol *sym = scope_lookup(tc, t->name);
    if (!sym) {
        error_at(tc, t->pos, "undefined: %s", t->name);
        return NULL;
    }
    if (sym->kind != SYM_TYPE) {
        error_at(tc, t->pos, "%s is not a type", t->name);
        return NULL;
    }
    return sym->type;
}

/* Computes field offsets and the size of a struct; rejects recursive value types. */
static void layout_struct(TypeChecker *tc, TypeNode *st) {
    if (st->layout_state == 2) return;
    if (st->layout_state == 1) {
        error_at(tc, st->pos, "invalid recursive type %s", st->name ? st->name : "struct");
        return;
    }
    st->layout_state = 1;
    int64_t offset = 0;
    for (size_t i = 0; i < st->field_count; i++) {
        FieldDef *f = &st->fields[i];
        for (size_t j = 0; j < i; j++) {
            if (strcmp(st->fields[j].name, f->name) == 0) {
                error_at(tc, f->pos, "duplicate field %s in struct %s", f->name, st->name ? st->name : "");
            }
        }
        TypeNode *ft = resolve_type(tc, f->type);
        if (!ft) ft = tc->type_int;
        f->type = ft;
        if (ft->kind == TYPE_KIND_STRUCT) {
            layout_struct(tc, ft);
        }
        f->offset = offset;
        offset += (ft->kind == TYPE_KIND_STRUCT) ? ft->size : 8;
    }
    st->size = offset;
    st->layout_state = 2;
}

/* Constant expressions */

typedef struct {
    int64_t i;
    const char *s;
    size_t len;
    bool is_string;
} ConstVal;

__extension__ typedef __int128 wide_t;
static bool eval_const_wide(const ASTExpr *e, wide_t *out, bool *too_big);

/* Evaluates a constant expression (literals, constants and operators on them).
 * Must be called after the expression has been type checked. */
static bool eval_const(TypeChecker *tc, const ASTExpr *e, ConstVal *out) {
    if (!e) return false;
    if (e->kind == EXPR_UNARY || e->kind == EXPR_BINARY) {
        /* integer and boolean operators: exact evaluation (see eval_const_wide) */
        wide_t w = 0;
        bool too_big = false;
        if (eval_const_wide(e, &w, &too_big) && !too_big && w >= INT64_MIN && w <= INT64_MAX) {
            out->i = (int64_t)w;
            out->is_string = false;
            return true;
        }
    }
    switch (e->kind) {
        case EXPR_INT_LIT:
            out->i = e->int_val; out->is_string = false;
            return true;
        case EXPR_STRING_LIT:
            out->s = e->str_val; out->len = e->str_len; out->is_string = true;
            return true;
        case EXPR_IDENT:
            if (!e->sym || e->sym->kind != SYM_CONST) return false;
            if (is_kind(e->sym->type, TYPE_KIND_NIL)) return false;
            if (is_kind(e->sym->type, TYPE_KIND_STRING)) {
                out->s = e->sym->const_str; out->len = e->sym->const_str_len; out->is_string = true;
            } else {
                out->i = e->sym->const_int; out->is_string = false;
            }
            return true;
        case EXPR_UNARY: {
            ConstVal a;
            if (e->unary.op == TOKEN_AMP || e->unary.op == TOKEN_STAR) return false;
            if (!eval_const(tc, e->unary.operand, &a) || a.is_string) return false;
            uint64_t u = (uint64_t)a.i;
            out->is_string = false;
            switch (e->unary.op) {
                case TOKEN_MINUS:       out->i = (int64_t)(0 - u); return true;
                case TOKEN_PLUS:        out->i = a.i; return true;
                case TOKEN_CARET:       out->i = (int64_t)~u; return true;
                case TOKEN_EXCLAMATION: out->i = !a.i; return true;
                default: return false;
            }
        }
        case EXPR_BINARY: {
            ConstVal a, b;
            if (!eval_const(tc, e->binary.left, &a) || !eval_const(tc, e->binary.right, &b)) return false;
            if (a.is_string != b.is_string) return false;
            out->is_string = false;
            if (a.is_string) {
                int c = strcmp(a.s, b.s);
                switch (e->binary.op) {
                    case TOKEN_PLUS: {
                        char *buf = (char *)arena_alloc(tc->arena, a.len + b.len + 1);
                        memcpy(buf, a.s, a.len);
                        memcpy(buf + a.len, b.s, b.len);
                        buf[a.len + b.len] = '\0';
                        out->s = buf; out->len = a.len + b.len; out->is_string = true;
                        return true;
                    }
                    case TOKEN_EQ_EQ:  out->i = c == 0; return true;
                    case TOKEN_NOT_EQ: out->i = c != 0; return true;
                    case TOKEN_LT:     out->i = c < 0;  return true;
                    case TOKEN_LE:     out->i = c <= 0; return true;
                    case TOKEN_GT:     out->i = c > 0;  return true;
                    case TOKEN_GE:     out->i = c >= 0; return true;
                    default: return false;
                }
            }
            uint64_t x = (uint64_t)a.i, y = (uint64_t)b.i;
            switch (e->binary.op) {
                case TOKEN_PLUS:    out->i = (int64_t)(x + y); return true;
                case TOKEN_MINUS:   out->i = (int64_t)(x - y); return true;
                case TOKEN_STAR:    out->i = (int64_t)(x * y); return true;
                case TOKEN_SLASH:
                case TOKEN_PERCENT:
                    if (b.i == 0) return false;
                    if (b.i == -1) { out->i = e->binary.op == TOKEN_SLASH ? (int64_t)(0 - x) : 0; return true; }
                    out->i = e->binary.op == TOKEN_SLASH ? a.i / b.i : a.i % b.i;
                    return true;
                case TOKEN_AMP:     out->i = (int64_t)(x & y); return true;
                case TOKEN_PIPE:    out->i = (int64_t)(x | y); return true;
                case TOKEN_CARET:   out->i = (int64_t)(x ^ y); return true;
                case TOKEN_SHL:
                    if (b.i < 0) return false;
                    out->i = b.i >= 64 ? 0 : (int64_t)(x << b.i); return true;
                case TOKEN_SHR:
                    if (b.i < 0) return false;
                    out->i = b.i >= 64 ? (a.i < 0 ? -1 : 0) : (a.i >> b.i); return true;
                case TOKEN_EQ_EQ:   out->i = a.i == b.i; return true;
                case TOKEN_NOT_EQ:  out->i = a.i != b.i; return true;
                case TOKEN_LT:      out->i = a.i < b.i;  return true;
                case TOKEN_LE:      out->i = a.i <= b.i; return true;
                case TOKEN_GT:      out->i = a.i > b.i;  return true;
                case TOKEN_GE:      out->i = a.i >= b.i; return true;
                case TOKEN_AND_AND: out->i = a.i && b.i; return true;
                case TOKEN_OR_OR:   out->i = a.i || b.i; return true;
                default: return false;
            }
        }
        default:
            return false;
    }
}

/* Expressions */

static TypeNode *check_expr(TypeChecker *tc, ASTExpr *e);
static TypeNode *check_call(TypeChecker *tc, ASTExpr *e);

/* Short description of an expression for error messages. */
static const char *expr_desc(const ASTExpr *e) {
    static char bufs[2][64];
    static int next = 0;
    char *buf = bufs[next];
    next ^= 1;
    switch (e->kind) {
        case EXPR_IDENT: return e->ident_name;
        case EXPR_INT_LIT:
            snprintf(buf, 64, "%lld", (long long)e->int_val);
            return buf;
        case EXPR_STRING_LIT:
            snprintf(buf, 64, "\"%.40s%s\"", e->str_val, e->str_len > 40 ? "..." : "");
            return buf;
        case EXPR_CALL: return "function call";
        case EXPR_SELECTOR:
            snprintf(buf, 64, "%s.%s", e->selector.target->kind == EXPR_IDENT ? e->selector.target->ident_name : "(...)",
                     e->selector.field_name);
            return buf;
        default: return "expression";
    }
}

/* Checks a value used in an expression context: must have a type, not be void. */
static TypeNode *check_value(TypeChecker *tc, ASTExpr *e) {
    TypeNode *t = check_expr(tc, e);
    if (t && t->kind == TYPE_KIND_VOID) {
        error_at(tc, e->pos, "function call (no value) used as value");
        return NULL;
    }
    return t;
}

/* Resolves x.f once the type of x is known. */
static TypeNode *resolve_selector(TypeChecker *tc, ASTExpr *e, TypeNode *target_t) {
    if (!target_t) return NULL;
    TypeNode *st = target_t;
    e->selector.through_pointer = false;
    if (st->kind == TYPE_KIND_POINTER && st->base && st->base->kind == TYPE_KIND_STRUCT) {
        st = st->base;
        e->selector.through_pointer = true;
    }
    if (st->kind != TYPE_KIND_STRUCT) {
        error_at(tc, e->selector.field_pos, "%s.%s undefined (type %s has no field %s)",
                 expr_desc(e->selector.target), e->selector.field_name,
                 type_to_string(target_t), e->selector.field_name);
        return NULL;
    }
    for (size_t i = 0; i < st->field_count; i++) {
        if (strcmp(st->fields[i].name, e->selector.field_name) == 0) {
            e->selector.field = &st->fields[i];
            e->inferred_type = st->fields[i].type;
            return st->fields[i].type;
        }
    }
    error_at(tc, e->selector.field_pos, "%s.%s undefined (type %s has no field %s)",
             expr_desc(e->selector.target), e->selector.field_name,
             type_to_string(st), e->selector.field_name);
    return NULL;
}

/* Checks an expression that must denote a memory location or variable.
 * `reading` is true for &x (counts as a use), false for an assignment target. */
static TypeNode *check_lvalue(TypeChecker *tc, ASTExpr *e, bool reading, bool *is_blank_out) {
    if (is_blank_out) *is_blank_out = false;
    switch (e->kind) {
        case EXPR_IDENT: {
            if (is_blank(e->ident_name)) {
                if (is_blank_out && !reading) { *is_blank_out = true; return NULL; }
                error_at(tc, e->pos, "cannot use _ as value");
                return NULL;
            }
            Symbol *sym = scope_lookup(tc, e->ident_name);
            if (!sym) {
                error_at(tc, e->pos, "undefined: %s", e->ident_name);
                return NULL;
            }
            e->sym = sym;
            if (sym->kind != SYM_VAR) {
                error_at(tc, e->pos, "cannot %s %s (not a variable)", reading ? "take the address of" : "assign to",
                         e->ident_name);
                return NULL;
            }
            if (reading) sym->used = true;
            e->inferred_type = sym->type;
            return sym->type;
        }
        case EXPR_SELECTOR: {
            ASTExpr *target = e->selector.target;
            if (target->kind == EXPR_IDENT) {
                Symbol *sym = scope_lookup(tc, target->ident_name);
                if (sym && sym->kind == SYM_PACKAGE) {
                    error_at(tc, e->pos, "cannot assign to %s.%s", target->ident_name, e->selector.field_name);
                    return NULL;
                }
            }
            TypeNode *tt;
            if (target->kind == EXPR_IDENT || target->kind == EXPR_SELECTOR ||
                (target->kind == EXPR_UNARY && target->unary.op == TOKEN_STAR)) {
                /* x.f where x is a struct variable: x itself is the location.
                 * If x is a pointer, x is read instead. Find out which first. */
                if (target->kind == EXPR_IDENT) {
                    Symbol *sym = scope_lookup(tc, target->ident_name);
                    if (sym && sym->kind == SYM_VAR && is_kind(sym->type, TYPE_KIND_POINTER)) {
                        tt = check_value(tc, target);
                    } else {
                        tt = check_lvalue(tc, target, reading, NULL);
                    }
                } else if (target->kind == EXPR_SELECTOR) {
                    tt = check_lvalue(tc, target, reading, NULL);
                } else {
                    tt = check_lvalue(tc, target, reading, NULL);
                }
            } else {
                tt = check_value(tc, target);
                if (tt && tt->kind != TYPE_KIND_POINTER) {
                    error_at(tc, e->pos, "cannot assign to field of a temporary value");
                    return NULL;
                }
            }
            return resolve_selector(tc, e, tt);
        }
        case EXPR_UNARY:
            if (e->unary.op == TOKEN_STAR) {
                TypeNode *pt = check_value(tc, e->unary.operand);
                if (!pt) return NULL;
                if (pt->kind != TYPE_KIND_POINTER) {
                    error_at(tc, e->pos, "invalid indirect of %s (type %s)", expr_desc(e->unary.operand),
                             type_to_string(pt));
                    return NULL;
                }
                e->inferred_type = pt->base;
                return pt->base;
            }
            break;
        default:
            break;
    }
    if (reading) error_at(tc, e->pos, "cannot take the address of this expression");
    else error_at(tc, e->pos, "cannot assign to this expression");
    return NULL;
}

static bool is_printable(const TypeNode *t, bool allow_struct) {
    if (!t) return true;
    switch (t->kind) {
        case TYPE_KIND_INT:
        case TYPE_KIND_BOOL:
        case TYPE_KIND_STRING:
        case TYPE_KIND_POINTER:
            return true;
        case TYPE_KIND_STRUCT:
            return allow_struct;
        default:
            return false;
    }
}

static TypeNode *check_binary(TypeChecker *tc, ASTExpr *e) {
    TypeNode *lt = check_value(tc, e->binary.left);
    TypeNode *rt = check_value(tc, e->binary.right);
    TokenType op = e->binary.op;
    const char *ops = token_type_name(op);
    if (!lt || !rt) return NULL;

    switch (op) {
        case TOKEN_AND_AND:
        case TOKEN_OR_OR:
            if (lt->kind != TYPE_KIND_BOOL || rt->kind != TYPE_KIND_BOOL) {
                error_at(tc, e->pos, "invalid operation: operator %s not defined on %s and %s (need bool)",
                         ops, type_to_string(lt), type_to_string(rt));
                return NULL;
            }
            return tc->type_bool;

        case TOKEN_EQ_EQ:
        case TOKEN_NOT_EQ: {
            if (lt->kind == TYPE_KIND_NIL && rt->kind == TYPE_KIND_NIL) {
                error_at(tc, e->pos, "invalid operation: nil %s nil", ops);
                return NULL;
            }
            if (!assignable(lt, rt) && !assignable(rt, lt)) {
                error_at(tc, e->pos, "invalid operation: mismatched types %s and %s",
                         type_to_string(lt), type_to_string(rt));
                return NULL;
            }
            if (lt->kind == TYPE_KIND_STRUCT) {
                error_at(tc, e->pos, "invalid operation: comparison of struct values is not supported");
                return NULL;
            }
            return tc->type_bool;
        }

        case TOKEN_LT:
        case TOKEN_LE:
        case TOKEN_GT:
        case TOKEN_GE:
            if (!same_type(lt, rt)) {
                error_at(tc, e->pos, "invalid operation: mismatched types %s and %s",
                         type_to_string(lt), type_to_string(rt));
                return NULL;
            }
            if (lt->kind != TYPE_KIND_INT && lt->kind != TYPE_KIND_STRING) {
                error_at(tc, e->pos, "invalid operation: operator %s not defined on %s", ops, type_to_string(lt));
                return NULL;
            }
            return tc->type_bool;

        case TOKEN_PLUS:
            if (same_type(lt, rt) && (lt->kind == TYPE_KIND_INT || lt->kind == TYPE_KIND_STRING)) return lt;
            break;

        default: /* - * / % & | ^ << >> */
            if (lt->kind == TYPE_KIND_INT && rt->kind == TYPE_KIND_INT) {
                ConstVal c;
                if ((op == TOKEN_SLASH || op == TOKEN_PERCENT) && eval_const(tc, e->binary.right, &c) && c.i == 0) {
                    error_at(tc, e->pos, "invalid operation: division by zero");
                    return NULL;
                }
                if ((op == TOKEN_SHL || op == TOKEN_SHR) && eval_const(tc, e->binary.right, &c) && c.i < 0) {
                    error_at(tc, e->pos, "invalid shift count %lld (must be non-negative)", (long long)c.i);
                    return NULL;
                }
                return tc->type_int;
            }
            break;
    }
    if (!same_type(lt, rt)) {
        error_at(tc, e->pos, "invalid operation: mismatched types %s and %s", type_to_string(lt), type_to_string(rt));
    } else {
        error_at(tc, e->pos, "invalid operation: operator %s not defined on %s", ops, type_to_string(lt));
    }
    return NULL;
}

static TypeNode *check_unary(TypeChecker *tc, ASTExpr *e) {
    TokenType op = e->unary.op;
    if (op == TOKEN_AMP) {
        TypeNode *t = check_lvalue(tc, e->unary.operand, true, NULL);
        if (!t) return NULL;
        /* Mark the variable at the root of &x / &x.f as living in memory. */
        ASTExpr *root = e->unary.operand;
        while (root->kind == EXPR_SELECTOR && !root->selector.through_pointer) root = root->selector.target;
        if (root->kind == EXPR_IDENT && root->sym) root->sym->address_taken = true;
        return type_new_pointer(tc->arena, t);
    }
    if (op == TOKEN_STAR) {
        TypeNode *t = check_value(tc, e->unary.operand);
        if (!t) return NULL;
        if (t->kind != TYPE_KIND_POINTER) {
            error_at(tc, e->pos, "invalid indirect of %s (type %s)", expr_desc(e->unary.operand), type_to_string(t));
            return NULL;
        }
        return t->base;
    }
    TypeNode *t = check_value(tc, e->unary.operand);
    if (!t) return NULL;
    if (op == TOKEN_EXCLAMATION) {
        if (t->kind != TYPE_KIND_BOOL) {
            error_at(tc, e->pos, "invalid operation: operator ! not defined on %s", type_to_string(t));
            return NULL;
        }
        return tc->type_bool;
    }
    if (t->kind != TYPE_KIND_INT) {
        error_at(tc, e->pos, "invalid operation: operator %s not defined on %s", token_type_name(op), type_to_string(t));
        return NULL;
    }
    return tc->type_int;
}

static TypeNode *check_expr(TypeChecker *tc, ASTExpr *e) {
    TypeNode *t = NULL;
    switch (e->kind) {
        case EXPR_INT_LIT:
            t = tc->type_int;
            break;
        case EXPR_STRING_LIT:
            t = tc->type_string;
            break;
        case EXPR_IDENT: {
            if (is_blank(e->ident_name)) {
                error_at(tc, e->pos, "cannot use _ as value");
                break;
            }
            Symbol *sym = scope_lookup(tc, e->ident_name);
            if (!sym) {
                error_at(tc, e->pos, "undefined: %s", e->ident_name);
                break;
            }
            e->sym = sym;
            switch (sym->kind) {
                case SYM_VAR:
                case SYM_CONST:
                    sym->used = true;
                    t = sym->type;
                    break;
                case SYM_FUNC:
                    error_at(tc, e->pos, "function %s used as a value (function values are not supported)", sym->name);
                    break;
                case SYM_TYPE:
                    error_at(tc, e->pos, "%s (type) is not an expression", sym->name);
                    break;
                case SYM_PACKAGE:
                    error_at(tc, e->pos, "use of package %s without selector", sym->name);
                    break;
                case SYM_BUILTIN:
                    error_at(tc, e->pos, "%s (built-in function) must be called", sym->name);
                    break;
            }
            break;
        }
        case EXPR_BINARY:
            t = check_binary(tc, e);
            break;
        case EXPR_UNARY:
            t = check_unary(tc, e);
            break;
        case EXPR_CALL:
            t = check_call(tc, e);
            break;
        case EXPR_SELECTOR: {
            ASTExpr *target = e->selector.target;
            if (target->kind == EXPR_IDENT) {
                Symbol *sym = scope_lookup(tc, target->ident_name);
                if (sym && sym->kind == SYM_PACKAGE) {
                    error_at(tc, e->pos, "%s.%s must be called", target->ident_name, e->selector.field_name);
                    break;
                }
            }
            TypeNode *tt = check_value(tc, target);
            t = resolve_selector(tc, e, tt);
            break;
        }
        case EXPR_NEW: {
            TypeNode *nt = resolve_type(tc, e->new_type);
            if (nt) {
                e->new_type = nt;
                t = type_new_pointer(tc->arena, nt);
            }
            break;
        }
    }
    e->inferred_type = t;
    return t;
}

static void check_print_args(TypeChecker *tc, ASTExpr *e, bool allow_struct, const char *fname) {
    for (size_t i = 0; i < e->call.arg_count; i++) {
        ASTExpr *a = e->call.args[i];
        TypeNode *t = check_value(tc, a);
        if (!t) continue;
        if (t->kind == TYPE_KIND_NIL) {
            error_at(tc, a->pos, "use of untyped nil in argument to %s", fname);
        } else if (!is_printable(t, allow_struct)) {
            error_at(tc, a->pos, "cannot print a value of type %s with %s", type_to_string(t), fname);
        }
    }
}

/* Returns the result type of a call: type_void for calls without a result. */
static TypeNode *check_call(TypeChecker *tc, ASTExpr *e) {
    ASTExpr *callee = e->call.callee;

    /* fmt.Println / fmt.Print / os.Exit */
    if (callee->kind == EXPR_SELECTOR && callee->selector.target->kind == EXPR_IDENT) {
        Symbol *pkg = scope_lookup(tc, callee->selector.target->ident_name);
        if (pkg && pkg->kind == SYM_PACKAGE) {
            pkg->import->used = true;
            const char *path = pkg->import->path;
            const char *fn = callee->selector.field_name;
            if (strcmp(path, "fmt") == 0 && strcmp(fn, "Println") == 0) {
                e->call.call_kind = CALL_FMT_PRINTLN;
                check_print_args(tc, e, true, "fmt.Println");
                return tc->type_void;
            }
            if (strcmp(path, "fmt") == 0 && strcmp(fn, "Print") == 0) {
                e->call.call_kind = CALL_FMT_PRINT;
                check_print_args(tc, e, true, "fmt.Print");
                return tc->type_void;
            }
            if (strcmp(path, "os") == 0 && strcmp(fn, "Exit") == 0) {
                e->call.call_kind = CALL_OS_EXIT;
                if (e->call.arg_count != 1) {
                    error_at(tc, e->pos, "wrong number of arguments in call to os.Exit: have %zu, want 1",
                             e->call.arg_count);
                    for (size_t i = 0; i < e->call.arg_count; i++) check_value(tc, e->call.args[i]);
                    return tc->type_void;
                }
                TypeNode *t = check_value(tc, e->call.args[0]);
                if (t && t->kind != TYPE_KIND_INT) {
                    error_at(tc, e->call.args[0]->pos, "cannot use %s value as int in argument to os.Exit",
                             type_to_string(t));
                }
                return tc->type_void;
            }
            error_at(tc, callee->selector.field_pos, "undefined: %s.%s (not supported by this compiler)",
                     callee->selector.target->ident_name, fn);
            for (size_t i = 0; i < e->call.arg_count; i++) check_expr(tc, e->call.args[i]);
            return NULL;
        }
    }

    if (callee->kind != EXPR_IDENT) {
        error_at(tc, e->pos, "invalid call: only named functions can be called");
        return NULL;
    }

    Symbol *sym = scope_lookup(tc, callee->ident_name);
    if (!sym) {
        error_at(tc, callee->pos, "undefined: %s", callee->ident_name);
        for (size_t i = 0; i < e->call.arg_count; i++) check_expr(tc, e->call.args[i]);
        return NULL;
    }
    callee->sym = sym;

    if (sym->kind == SYM_BUILTIN) {
        switch (sym->builtin) {
            case BUILTIN_PRINT:
            case BUILTIN_PRINTLN:
                e->call.call_kind = sym->builtin == BUILTIN_PRINT ? CALL_PRINT : CALL_PRINTLN;
                check_print_args(tc, e, false, sym->name);
                return tc->type_void;
            case BUILTIN_LEN: {
                e->call.call_kind = CALL_LEN;
                if (e->call.arg_count != 1) {
                    error_at(tc, e->pos, "wrong number of arguments for len: have %zu, want 1", e->call.arg_count);
                    return NULL;
                }
                TypeNode *t = check_value(tc, e->call.args[0]);
                if (t && t->kind != TYPE_KIND_STRING) {
                    error_at(tc, e->call.args[0]->pos, "invalid argument: len of %s (only strings are supported)",
                             type_to_string(t));
                }
                return tc->type_int;
            }
            default:
                break;
        }
    }

    if (sym->kind != SYM_FUNC) {
        error_at(tc, callee->pos, "invalid operation: cannot call non-function %s", callee->ident_name);
        for (size_t i = 0; i < e->call.arg_count; i++) check_expr(tc, e->call.args[i]);
        return NULL;
    }

    FuncDecl *fd = &sym->func_decl->func;
    e->call.call_kind = CALL_USER;
    e->call.func_sym = sym;
    if (e->call.arg_count != fd->param_count) {
        error_at(tc, e->pos, "%s arguments in call to %s: have %zu, want %zu",
                 e->call.arg_count < fd->param_count ? "not enough" : "too many",
                 fd->name, e->call.arg_count, fd->param_count);
    }
    for (size_t i = 0; i < e->call.arg_count; i++) {
        TypeNode *at = check_value(tc, e->call.args[i]);
        if (i < fd->param_count && at && fd->params[i].type && !assignable(at, fd->params[i].type)) {
            error_at(tc, e->call.args[i]->pos, "cannot use %s (type %s) as %s value in argument to %s",
                     expr_desc(e->call.args[i]), type_to_string(at), type_to_string(fd->params[i].type), fd->name);
        }
    }
    return sym->type;
}

/* Statements */

static void check_stmt(TypeChecker *tc, ASTStmt *s);

static void check_block_stmts(TypeChecker *tc, ASTStmt *block) {
    for (size_t i = 0; i < block->block.count; i++) {
        check_stmt(tc, block->block.stmts[i]);
    }
}

static void check_scoped_block(TypeChecker *tc, ASTStmt *block) {
    scope_push(tc);
    check_block_stmts(tc, block);
    scope_pop(tc);
}

/* var / const specification (local or global). */
static void check_var_spec(TypeChecker *tc, VarSpec *v, SourcePos pos) {
    TypeNode *declared = NULL;
    if (v->type) {
        declared = resolve_type(tc, v->type);
        v->type = declared;
    }
    v->syms = (struct Symbol **)arena_alloc(tc->arena, (v->name_count ? v->name_count : 1) * sizeof(Symbol *));

    if (v->value_count != 0 && v->value_count != v->name_count) {
        error_at(tc, pos, "assignment mismatch: %zu variable%s but %zu value%s", v->name_count,
                 v->name_count == 1 ? "" : "s", v->value_count, v->value_count == 1 ? "" : "s");
    }
    if (v->is_const && v->value_count == 0) {
        error_at(tc, pos, "missing init expr for const declaration");
    }
    if (!v->is_const && v->value_count == 0 && !v->type) {
        error_at(tc, pos, "syntax error: missing variable type or initialization");
    }

    /* Values are checked before the names come into scope (var x = x is an error). */
    TypeNode **vtypes = (TypeNode **)arena_alloc(tc->arena, (v->value_count ? v->value_count : 1) * sizeof(TypeNode *));
    for (size_t i = 0; i < v->value_count; i++) {
        vtypes[i] = check_value(tc, v->values[i]);
    }

    for (size_t i = 0; i < v->name_count; i++) {
        TypeNode *vt = (i < v->value_count) ? vtypes[i] : NULL;
        TypeNode *t = declared ? declared : vt;
        if (declared && vt && !assignable(vt, declared)) {
            error_at(tc, v->values[i]->pos, "cannot use value of type %s as %s value in %s declaration",
                     type_to_string(vt), type_to_string(declared), v->is_const ? "constant" : "variable");
        }
        if (!declared && vt && vt->kind == TYPE_KIND_NIL) {
            error_at(tc, v->values[i]->pos, "use of untyped nil in %s declaration", v->is_const ? "constant" : "variable");
            t = NULL;
        }

        if (is_blank(v->names[i]) && !v->is_const) {
            v->syms[i] = NULL;
            continue;
        }

        Symbol *sym = declare(tc, v->names[i], v->is_const ? SYM_CONST : SYM_VAR, t, v->name_pos[i]);
        v->syms[i] = sym;
        if (!t) {
            sym->used = true; /* avoid a second error about an already broken declaration */
            continue;
        }
        if (v->is_const) {
            ConstVal cv;
            if (t->kind != TYPE_KIND_INT && t->kind != TYPE_KIND_BOOL && t->kind != TYPE_KIND_STRING) {
                error_at(tc, v->name_pos[i], "invalid constant type %s", type_to_string(t));
            } else if (i < v->value_count && eval_const(tc, v->values[i], &cv)) {
                sym->const_int = cv.i;
                sym->const_str = cv.s;
                sym->const_str_len = cv.len;
            } else if (i < v->value_count) {
                error_at(tc, v->values[i]->pos, "%s (value of type %s) is not constant",
                         expr_desc(v->values[i]), type_to_string(t));
            }
        }
    }
}

static void check_short_var_decl(TypeChecker *tc, ASTStmt *s) {
    ShortVarDeclStmt *d = &s->short_var_decl;
    d->syms = (struct Symbol **)arena_alloc(tc->arena, d->name_count * sizeof(Symbol *));
    d->is_new = (bool *)arena_alloc(tc->arena, d->name_count * sizeof(bool));

    TypeNode **vtypes = (TypeNode **)arena_alloc(tc->arena, (d->value_count ? d->value_count : 1) * sizeof(TypeNode *));
    for (size_t i = 0; i < d->value_count; i++) vtypes[i] = check_value(tc, d->values[i]);

    if (d->value_count != d->name_count) {
        error_at(tc, s->pos, "assignment mismatch: %zu variable%s but %zu value%s", d->name_count,
                 d->name_count == 1 ? "" : "s", d->value_count, d->value_count == 1 ? "" : "s");
    }

    bool any_new = false;
    for (size_t i = 0; i < d->name_count; i++) {
        const char *name = d->names[i];
        d->syms[i] = NULL;
        d->is_new[i] = false;
        TypeNode *vt = i < d->value_count ? vtypes[i] : NULL;
        if (vt && vt->kind == TYPE_KIND_NIL) {
            error_at(tc, d->values[i]->pos, "use of untyped nil in assignment");
            vt = NULL;
        }
        if (is_blank(name)) continue;
        for (size_t j = 0; j < i; j++) {
            if (strcmp(d->names[j], name) == 0) {
                error_at(tc, d->name_pos[i], "%s repeated on left side of :=", name);
            }
        }
        Symbol *existing = scope_find_local(tc->current_scope, name);
        if (existing && existing->kind == SYM_VAR) {
            d->syms[i] = existing;
            if (vt && existing->type && !assignable(vt, existing->type)) {
                error_at(tc, d->values[i]->pos, "cannot use value of type %s as %s value in assignment",
                         type_to_string(vt), type_to_string(existing->type));
            }
            continue;
        }
        any_new = true;
        d->is_new[i] = true;
        Symbol *sym = declare(tc, name, SYM_VAR, vt, d->name_pos[i]);
        if (!vt) sym->used = true;
        d->syms[i] = sym;
    }
    if (!any_new) {
        error_at(tc, s->pos, "no new variables on left side of :=");
    }
}

static void check_assign(TypeChecker *tc, ASTStmt *s) {
    AssignStmt *a = &s->assign;
    if (a->op != TOKEN_ASSIGN) {
        if (a->lhs_count != 1 || a->rhs_count != 1) {
            error_at(tc, s->pos, "assignment operation %s requires single-valued expressions", token_type_name(a->op));
            return;
        }
        /* x op= y reads x as well */
        TypeNode *lt = check_lvalue(tc, a->lhs[0], false, NULL);
        TypeNode *rt = check_value(tc, a->rhs[0]);
        if (!lt || !rt) return;
        bool ok = same_type(lt, rt) &&
                  (lt->kind == TYPE_KIND_INT || (lt->kind == TYPE_KIND_STRING && a->op == TOKEN_PLUS_ASSIGN));
        if (!ok) {
            error_at(tc, s->pos, "invalid operation: operator %s not defined on %s and %s",
                     token_type_name(a->op), type_to_string(lt), type_to_string(rt));
        }
        if ((a->op == TOKEN_SLASH_ASSIGN || a->op == TOKEN_PERCENT_ASSIGN)) {
            ConstVal c;
            if (eval_const(tc, a->rhs[0], &c) && !c.is_string && c.i == 0) {
                error_at(tc, s->pos, "invalid operation: division by zero");
            }
        }
        return;
    }

    if (a->lhs_count != a->rhs_count) {
        error_at(tc, s->pos, "assignment mismatch: %zu variable%s but %zu value%s", a->lhs_count,
                 a->lhs_count == 1 ? "" : "s", a->rhs_count, a->rhs_count == 1 ? "" : "s");
    }
    TypeNode **lts = (TypeNode **)arena_alloc(tc->arena, a->lhs_count * sizeof(TypeNode *));
    bool *blank = (bool *)arena_alloc(tc->arena, a->lhs_count * sizeof(bool));
    for (size_t i = 0; i < a->lhs_count; i++) {
        lts[i] = check_lvalue(tc, a->lhs[i], false, &blank[i]);
    }
    for (size_t i = 0; i < a->rhs_count; i++) {
        TypeNode *rt = check_value(tc, a->rhs[i]);
        if (i >= a->lhs_count || !rt) continue;
        if (blank[i]) {
            if (rt->kind == TYPE_KIND_NIL) error_at(tc, a->rhs[i]->pos, "use of untyped nil in assignment");
            continue;
        }
        if (lts[i] && !assignable(rt, lts[i])) {
            error_at(tc, a->rhs[i]->pos, "cannot use value of type %s as %s value in assignment",
                     type_to_string(rt), type_to_string(lts[i]));
        }
    }
}

static void check_stmt(TypeChecker *tc, ASTStmt *s) {
    if (!s) return;
    switch (s->kind) {
        case STMT_BLOCK:
            check_scoped_block(tc, s);
            break;

        case STMT_EXPR: {
            ASTExpr *e = s->expr_stmt;
            if (e->kind != EXPR_CALL) {
                TypeNode *t = check_expr(tc, e);
                if (t) error_at(tc, e->pos, "%s (value of type %s) is not used", expr_desc(e), type_to_string(t));
                break;
            }
            TypeNode *t = check_call(tc, e);
            e->inferred_type = t;
            if (e->call.call_kind == CALL_LEN) {
                error_at(tc, e->pos, "len(...) (value of type int) is not used");
            }
            break;
        }

        case STMT_VAR_DECL:
            check_var_spec(tc, &s->var_decl, s->pos);
            break;

        case STMT_SHORT_VAR_DECL:
            check_short_var_decl(tc, s);
            break;

        case STMT_ASSIGN:
            check_assign(tc, s);
            break;

        case STMT_INC_DEC: {
            TypeNode *t = check_lvalue(tc, s->inc_dec.target, false, NULL);
            if (t && t->kind != TYPE_KIND_INT) {
                error_at(tc, s->pos, "invalid operation: %s (non-numeric type %s)",
                         token_type_name(s->inc_dec.op), type_to_string(t));
            }
            break;
        }

        case STMT_RETURN: {
            TypeNode *want = tc->current_return;
            if (s->ret.value) {
                TypeNode *t = check_value(tc, s->ret.value);
                if (want->kind == TYPE_KIND_VOID) {
                    error_at(tc, s->ret.value->pos, "too many return values");
                } else if (t && !assignable(t, want)) {
                    error_at(tc, s->ret.value->pos, "cannot use value of type %s as %s value in return statement",
                             type_to_string(t), type_to_string(want));
                }
            } else if (want->kind != TYPE_KIND_VOID) {
                error_at(tc, s->pos, "not enough return values (want %s)", type_to_string(want));
            }
            break;
        }

        case STMT_IF: {
            TypeNode *ct = check_value(tc, s->if_stmt.cond);
            if (ct && ct->kind != TYPE_KIND_BOOL) {
                error_at(tc, s->if_stmt.cond->pos, "non-boolean condition in if statement (type %s)", type_to_string(ct));
            }
            check_scoped_block(tc, s->if_stmt.then_branch);
            if (s->if_stmt.else_branch) check_stmt(tc, s->if_stmt.else_branch);
            break;
        }

        case STMT_FOR: {
            scope_push(tc);
            if (s->for_stmt.init) check_stmt(tc, s->for_stmt.init);
            if (s->for_stmt.cond) {
                TypeNode *ct = check_value(tc, s->for_stmt.cond);
                if (ct && ct->kind != TYPE_KIND_BOOL) {
                    error_at(tc, s->for_stmt.cond->pos, "non-boolean condition in for statement (type %s)",
                             type_to_string(ct));
                }
            }
            if (s->for_stmt.post) {
                if (s->for_stmt.post->kind == STMT_SHORT_VAR_DECL) {
                    error_at(tc, s->for_stmt.post->pos, "cannot declare in post statement of for loop");
                } else {
                    check_stmt(tc, s->for_stmt.post);
                }
            }
            tc->loop_depth++;
            check_scoped_block(tc, s->for_stmt.body);
            tc->loop_depth--;
            scope_pop(tc);
            break;
        }

        case STMT_BREAK:
        case STMT_CONTINUE:
            if (tc->loop_depth == 0) {
                error_at(tc, s->pos, "%s is not in a loop", s->kind == STMT_BREAK ? "break" : "continue");
            }
            break;
    }
}

/* Terminating statements (Go spec) for "missing return" */

static bool has_break(const ASTStmt *s) {
    if (!s) return false;
    switch (s->kind) {
        case STMT_BREAK: return true;
        case STMT_BLOCK:
            for (size_t i = 0; i < s->block.count; i++) {
                if (has_break(s->block.stmts[i])) return true;
            }
            return false;
        case STMT_IF:
            return has_break(s->if_stmt.then_branch) || has_break(s->if_stmt.else_branch);
        default:
            return false; /* a break inside a nested for belongs to that loop */
    }
}

static bool is_terminating(const ASTStmt *s) {
    if (!s) return false;
    switch (s->kind) {
        case STMT_RETURN: return true;
        case STMT_BLOCK:
            return s->block.count > 0 && is_terminating(s->block.stmts[s->block.count - 1]);
        case STMT_IF:
            return s->if_stmt.else_branch && is_terminating(s->if_stmt.then_branch) &&
                   is_terminating(s->if_stmt.else_branch);
        case STMT_FOR:
            return s->for_stmt.cond == NULL && !has_break(s->for_stmt.body);
        default:
            return false;
    }
}

/* Program */

void typechecker_init(TypeChecker *tc, Arena *arena) {
    memset(tc, 0, sizeof(*tc));
    tc->arena = arena;
    tc->type_int = type_new_primitive(arena, TYPE_KIND_INT, "int");
    tc->type_bool = type_new_primitive(arena, TYPE_KIND_BOOL, "bool");
    tc->type_string = type_new_primitive(arena, TYPE_KIND_STRING, "string");
    tc->type_void = type_new_primitive(arena, TYPE_KIND_VOID, "void");
    tc->type_nil = type_new_primitive(arena, TYPE_KIND_NIL, "nil");

    /* Universe scope: predeclared identifiers */
    scope_push(tc);
    SourcePos none = { "<builtin>", 0, 0 };
    Symbol *s;
    s = declare(tc, "true", SYM_CONST, tc->type_bool, none);  s->const_int = 1;
    s = declare(tc, "false", SYM_CONST, tc->type_bool, none); s->const_int = 0;
    s = declare(tc, "nil", SYM_CONST, tc->type_nil, none);    s->const_int = 0;
    s = declare(tc, "print", SYM_BUILTIN, NULL, none);   s->builtin = BUILTIN_PRINT;
    s = declare(tc, "println", SYM_BUILTIN, NULL, none); s->builtin = BUILTIN_PRINTLN;
    s = declare(tc, "len", SYM_BUILTIN, NULL, none);     s->builtin = BUILTIN_LEN;

    /* Package scope */
    scope_push(tc);
    tc->global_scope = tc->current_scope;
}

static void check_function(TypeChecker *tc, ASTDecl *d) {
    FuncDecl *fd = &d->func;
    tc->current_return = fd->return_type ? fd->return_type : tc->type_void;
    tc->loop_depth = 0;

    scope_push(tc);
    fd->param_syms = (struct Symbol **)arena_alloc(tc->arena, (fd->param_count ? fd->param_count : 1) * sizeof(Symbol *));
    for (size_t i = 0; i < fd->param_count; i++) {
        ParamDef *pd = &fd->params[i];
        if (is_blank(pd->name)) {
            fd->param_syms[i] = NULL;
            continue;
        }
        Symbol *sym = declare(tc, pd->name, SYM_VAR, pd->type, pd->pos);
        sym->is_param = true;
        fd->param_syms[i] = sym;
    }
    /* Parameters and the outermost statements of the body share one scope. */
    check_block_stmts(tc, fd->body);
    scope_pop(tc);

    if (tc->current_return->kind != TYPE_KIND_VOID && !is_terminating(fd->body)) {
        error_at(tc, d->pos, "missing return at end of function %s", fd->name);
    }
}

/* Representability of integer constants */

/* In Go, constant expressions are evaluated exactly and only the final value has
 * to fit in its type: 1<<63 - 1 is a valid int, 1<<63 is not. eval_const above
 * wraps around on 64 bits, so it cannot see the difference. This second evaluator
 * works on 128 bits and reports when the exact value leaves that range. */
__extension__ typedef unsigned __int128 uwide_t;

static bool eval_const_wide(const ASTExpr *e, wide_t *out, bool *too_big) {
    switch (e->kind) {
        case EXPR_INT_LIT: *out = e->int_val; return true;
        case EXPR_IDENT:
            if (!e->sym || e->sym->kind != SYM_CONST) return false;
            if (!is_kind(e->sym->type, TYPE_KIND_INT) && !is_kind(e->sym->type, TYPE_KIND_BOOL)) return false;
            *out = e->sym->const_int;
            return true;
        case EXPR_UNARY: {
            wide_t a;
            if (!eval_const_wide(e->unary.operand, &a, too_big)) return false;
            switch (e->unary.op) {
                case TOKEN_MINUS:       *out = -a; return true;
                case TOKEN_PLUS:        *out = a; return true;
                case TOKEN_CARET:       *out = ~a; return true;
                case TOKEN_EXCLAMATION: *out = !a; return true;
                default: return false;
            }
        }
        case EXPR_BINARY: {
            wide_t a, b;
            if (!eval_const_wide(e->binary.left, &a, too_big)) return false;
            if (!eval_const_wide(e->binary.right, &b, too_big)) return false;
            switch (e->binary.op) {
                case TOKEN_PLUS:  if (__builtin_add_overflow(a, b, out)) *too_big = true; return true;
                case TOKEN_MINUS: if (__builtin_sub_overflow(a, b, out)) *too_big = true; return true;
                case TOKEN_STAR:  if (__builtin_mul_overflow(a, b, out)) *too_big = true; return true;
                case TOKEN_SLASH:   if (b == 0) return false; *out = a / b; return true;
                case TOKEN_PERCENT: if (b == 0) return false; *out = a % b; return true;
                case TOKEN_AMP:   *out = a & b; return true;
                case TOKEN_PIPE:  *out = a | b; return true;
                case TOKEN_CARET: *out = a ^ b; return true;
                case TOKEN_SHL:
                    if (b < 0) return false;
                    if (a != 0 && (b >= 126 || (a > 0 ? a : -a) > ((wide_t)1 << (126 - (int)b)))) *too_big = true;
                    else *out = a << (int)b;
                    return true;
                case TOKEN_SHR:
                    if (b < 0) return false;
                    *out = b >= 127 ? (a < 0 ? -1 : 0) : a >> (int)b;
                    return true;
                case TOKEN_EQ_EQ:   *out = a == b; return true;
                case TOKEN_NOT_EQ:  *out = a != b; return true;
                case TOKEN_LT:      *out = a < b;  return true;
                case TOKEN_LE:      *out = a <= b; return true;
                case TOKEN_GT:      *out = a > b;  return true;
                case TOKEN_GE:      *out = a >= b; return true;
                case TOKEN_AND_AND: *out = a && b; return true;
                case TOKEN_OR_OR:   *out = a || b; return true;
                default: return false;
            }
        }
        default: return false;
    }
}

static const char *wide_to_string(wide_t v) {
    static char buf[64];
    char tmp[64];
    int n = 0;
    bool neg = v < 0;
    uwide_t u = neg ? -(uwide_t)v : (uwide_t)v;
    do { tmp[n++] = (char)('0' + (int)(u % 10)); u /= 10; } while (u);
    int k = 0;
    if (neg) buf[k++] = '-';
    while (n) buf[k++] = tmp[--n];
    buf[k] = '\0';
    return buf;
}

static void check_const_ranges_expr(TypeChecker *tc, ASTExpr *e);

/* Walks an expression. Every maximal constant integer sub-expression must fit in
 * int; when it does, it is folded in place into an integer literal, so the back
 * ends (which compute on 64 bits) see the exact value. */
static void check_const_ranges_expr(TypeChecker *tc, ASTExpr *e) {
    if (!e) return;
    if ((e->kind == EXPR_BINARY || e->kind == EXPR_UNARY) && is_kind(e->inferred_type, TYPE_KIND_INT)) {
        wide_t v = 0;
        bool too_big = false;
        if (eval_const_wide(e, &v, &too_big)) {
            if (too_big) error_at(tc, e->pos, "constant expression overflows int");
            else if (v > INT64_MAX || v < INT64_MIN)
                error_at(tc, e->pos, "constant %s overflows int", wide_to_string(v));
            else {
                e->kind = EXPR_INT_LIT;
                e->int_val = (int64_t)v;
            }
            return;
        }
    }
    switch (e->kind) {
        case EXPR_BINARY:
            check_const_ranges_expr(tc, e->binary.left);
            check_const_ranges_expr(tc, e->binary.right);
            break;
        case EXPR_UNARY: check_const_ranges_expr(tc, e->unary.operand); break;
        case EXPR_SELECTOR: check_const_ranges_expr(tc, e->selector.target); break;
        case EXPR_CALL:
            for (size_t i = 0; i < e->call.arg_count; i++) check_const_ranges_expr(tc, e->call.args[i]);
            break;
        default: break;
    }
}

static void check_const_ranges_stmt(TypeChecker *tc, const ASTStmt *s) {
    if (!s) return;
    switch (s->kind) {
        case STMT_BLOCK:
            for (size_t i = 0; i < s->block.count; i++) check_const_ranges_stmt(tc, s->block.stmts[i]);
            break;
        case STMT_EXPR: check_const_ranges_expr(tc, s->expr_stmt); break;
        case STMT_VAR_DECL:
            for (size_t i = 0; i < s->var_decl.value_count; i++) check_const_ranges_expr(tc, s->var_decl.values[i]);
            break;
        case STMT_SHORT_VAR_DECL:
            for (size_t i = 0; i < s->short_var_decl.value_count; i++)
                check_const_ranges_expr(tc, s->short_var_decl.values[i]);
            break;
        case STMT_ASSIGN:
            for (size_t i = 0; i < s->assign.lhs_count; i++) check_const_ranges_expr(tc, s->assign.lhs[i]);
            for (size_t i = 0; i < s->assign.rhs_count; i++) check_const_ranges_expr(tc, s->assign.rhs[i]);
            break;
        case STMT_INC_DEC: check_const_ranges_expr(tc, s->inc_dec.target); break;
        case STMT_RETURN: check_const_ranges_expr(tc, s->ret.value); break;
        case STMT_IF:
            check_const_ranges_expr(tc, s->if_stmt.cond);
            check_const_ranges_stmt(tc, s->if_stmt.then_branch);
            check_const_ranges_stmt(tc, s->if_stmt.else_branch);
            break;
        case STMT_FOR:
            check_const_ranges_stmt(tc, s->for_stmt.init);
            check_const_ranges_expr(tc, s->for_stmt.cond);
            check_const_ranges_stmt(tc, s->for_stmt.post);
            check_const_ranges_stmt(tc, s->for_stmt.body);
            break;
        default: break;
    }
}

bool typecheck_program(TypeChecker *tc, ASTProgram *prog) {
    if (!prog) return false;

    if (!prog->package_name || strcmp(prog->package_name, "main") != 0) {
        SourcePos pos = { NULL, 1, 1 };
        if (prog->decl_count) pos = prog->decls[0]->pos;
        error_at(tc, pos, "package %s is not an executable program (use 'package main')",
                 prog->package_name ? prog->package_name : "?");
    }

    /* Imports */
    for (size_t i = 0; i < prog->import_count; i++) {
        ImportDecl *imp = &prog->imports[i];
        if (strcmp(imp->path, "fmt") != 0 && strcmp(imp->path, "os") != 0) {
            error_at(tc, imp->pos, "package \"%s\" is not supported (only \"fmt\" and \"os\")", imp->path);
            imp->used = true;
            continue;
        }
        Symbol *sym = declare(tc, imp->path, SYM_PACKAGE, NULL, imp->pos);
        sym->import = imp;
    }

    /* Pass 1: type names */
    for (size_t i = 0; i < prog->decl_count; i++) {
        ASTDecl *d = prog->decls[i];
        if (d->kind == DECL_TYPE) {
            declare(tc, d->type_decl.name, SYM_TYPE, d->type_decl.type, d->pos);
        }
    }
    /* Pass 2: struct layouts (resolves field types) */
    for (size_t i = 0; i < prog->decl_count; i++) {
        ASTDecl *d = prog->decls[i];
        if (d->kind == DECL_TYPE && d->type_decl.type->kind == TYPE_KIND_STRUCT) {
            layout_struct(tc, d->type_decl.type);
        }
    }
    /* Pass 3: function signatures */
    Symbol *main_sym = NULL;
    for (size_t i = 0; i < prog->decl_count; i++) {
        ASTDecl *d = prog->decls[i];
        if (d->kind != DECL_FUNC) continue;
        FuncDecl *fd = &d->func;
        for (size_t p = 0; p < fd->param_count; p++) {
            TypeNode *t = resolve_type(tc, fd->params[p].type);
            fd->params[p].type = t;
        }
        if (fd->return_type->kind != TYPE_KIND_VOID) {
            TypeNode *rt = resolve_type(tc, fd->return_type);
            fd->return_type = rt ? rt : tc->type_int;
        }
        Symbol *sym = declare(tc, fd->name, SYM_FUNC, fd->return_type, d->pos);
        sym->func_decl = d;
        fd->sym = sym;
        if (strcmp(fd->name, "main") == 0) {
            main_sym = sym;
            if (fd->param_count != 0 || fd->return_type->kind != TYPE_KIND_VOID) {
                error_at(tc, d->pos, "func main must have no arguments and no return values");
            }
        }
    }
    /* Pass 4: global variables and constants, in declaration order */
    for (size_t i = 0; i < prog->decl_count; i++) {
        ASTDecl *d = prog->decls[i];
        if (d->kind == DECL_VAR) check_var_spec(tc, &d->var, d->pos);
    }
    /* Pass 5: function bodies */
    for (size_t i = 0; i < prog->decl_count; i++) {
        ASTDecl *d = prog->decls[i];
        if (d->kind == DECL_FUNC) check_function(tc, d);
    }

    if (!main_sym) {
        SourcePos pos = { NULL, 1, 1 };
        error_at(tc, pos, "function main is undeclared in the main package");
    }
    for (size_t i = 0; i < prog->import_count; i++) {
        if (!prog->imports[i].used) {
            error_at(tc, prog->imports[i].pos, "\"%s\" imported and not used", prog->imports[i].path);
        }
    }
    /* Pass 6: integer constants must be representable as int */
    if (!tc->has_error) {
        for (size_t i = 0; i < prog->decl_count; i++) {
            ASTDecl *d = prog->decls[i];
            if (d->kind == DECL_FUNC) check_const_ranges_stmt(tc, d->func.body);
            else if (d->kind == DECL_VAR)
                for (size_t k = 0; k < d->var.value_count; k++) check_const_ranges_expr(tc, d->var.values[k]);
        }
    }
    return !tc->has_error;
}
