/* Recursive-descent parser for Mini Go.
 *
 * Statements and declarations are parsed by recursive descent with one token of
 * lookahead; binary expressions use precedence climbing. The parser stops at the
 * first syntax error (later errors are usually consequences of the first one).
 */
#include "minigo/parser.h"

/* ------------------------------------------------------------------ */
/* Growable pointer arrays allocated in the arena                      */
/* ------------------------------------------------------------------ */

typedef struct {
    void **items;
    size_t count;
    size_t cap;
} Vec;

static void vec_push(Arena *a, Vec *v, void *item) {
    if (v->count == v->cap) {
        size_t ncap = v->cap ? v->cap * 2 : 4;
        void **n = (void **)arena_alloc(a, ncap * sizeof(void *));
        if (v->count) memcpy(n, v->items, v->count * sizeof(void *));
        v->items = n;
        v->cap = ncap;
    }
    v->items[v->count++] = item;
}

/* ------------------------------------------------------------------ */
/* Token helpers                                                       */
/* ------------------------------------------------------------------ */

static void advance(Parser *p) {
    p->current = p->peek;
    p->peek = lexer_next_token(&p->lexer);
}

static bool check(Parser *p, TokenType type) {
    return p->current.type == type;
}

static bool match(Parser *p, TokenType type) {
    if (check(p, type)) {
        advance(p);
        return true;
    }
    return false;
}

static void describe_token(const Token *t, char *buf, size_t cap) {
    if (t->type == TOKEN_SEMICOLON && t->is_auto_semicolon) snprintf(buf, cap, "newline");
    else if (t->type == TOKEN_EOF) snprintf(buf, cap, "end of file");
    else if (t->type == TOKEN_IDENT || t->type == TOKEN_INT_LIT || t->type == TOKEN_STRING_LIT)
        snprintf(buf, cap, "%.*s", (int)(t->length > 40 ? 40 : t->length), t->start);
    else snprintf(buf, cap, "%s", token_type_name(t->type));
}

/* Reports a syntax error at the current token. Only the first error is shown. */
static void syntax_error(Parser *p, const char *expected) {
    if (!p->had_error && g_error_count == 0) {
        char got[64];
        describe_token(&p->current, got, sizeof(got));
        report_error(p->current.pos, "syntax error: unexpected %s, expected %s", got, expected);
    }
    p->had_error = true;
}

static Token consume(Parser *p, TokenType type, const char *expected) {
    Token tok = p->current;
    if (check(p, type)) {
        advance(p);
    } else {
        syntax_error(p, expected);
    }
    return tok;
}

/* A statement must be followed by ';' (explicit or inserted at a newline),
 * unless the enclosing block is closed on the same line. */
static void expect_stmt_end(Parser *p) {
    if (match(p, TOKEN_SEMICOLON)) return;
    if (check(p, TOKEN_RBRACE) || check(p, TOKEN_RPAREN)) return;
    syntax_error(p, "newline or ';' after statement");
}

static char *tok_str(Parser *p, const Token *t) {
    return arena_strndup(p->arena, t->start, t->length);
}

void parser_init(Parser *p, const char *filename, const char *source, size_t length, Arena *arena) {
    lexer_init(&p->lexer, filename, source, length);
    p->arena = arena;
    p->had_error = false;
    p->panic_mode = false;
    p->peek = lexer_next_token(&p->lexer);
    advance(p);
}

/* ------------------------------------------------------------------ */
/* Forward declarations                                                */
/* ------------------------------------------------------------------ */

static ASTExpr *parse_expression(Parser *p);
static ASTStmt *parse_statement(Parser *p);
static ASTStmt *parse_block(Parser *p);
static TypeNode *parse_type(Parser *p);

/* ------------------------------------------------------------------ */
/* Types                                                               */
/* ------------------------------------------------------------------ */

static TypeNode *parse_type(Parser *p) {
    SourcePos pos = p->current.pos;
    if (match(p, TOKEN_STAR)) {
        TypeNode *base = parse_type(p);
        TypeNode *t = type_new_pointer(p->arena, base);
        t->pos = pos;
        return t;
    }
    if (check(p, TOKEN_IDENT)) {
        char *name = tok_str(p, &p->current);
        advance(p);
        TypeKind kind = TYPE_KIND_NAME;
        if (strcmp(name, "int") == 0) kind = TYPE_KIND_INT;
        else if (strcmp(name, "bool") == 0) kind = TYPE_KIND_BOOL;
        else if (strcmp(name, "string") == 0) kind = TYPE_KIND_STRING;
        TypeNode *t = type_new_primitive(p->arena, kind, name);
        t->pos = pos;
        return t;
    }
    if (check(p, TOKEN_STRUCT)) {
        syntax_error(p, "type name (anonymous struct types are not supported; use a type declaration)");
        return type_new_primitive(p->arena, TYPE_KIND_INT, "int");
    }
    syntax_error(p, "type");
    return type_new_primitive(p->arena, TYPE_KIND_INT, "int");
}

/* struct { a, b int; next *Node } */
static TypeNode *parse_struct_type(Parser *p, const char *name) {
    SourcePos pos = p->current.pos;
    consume(p, TOKEN_STRUCT, "'struct'");
    consume(p, TOKEN_LBRACE, "'{' after 'struct'");

    Vec fields = {0};
    while (!p->had_error && !check(p, TOKEN_RBRACE) && !check(p, TOKEN_EOF)) {
        if (match(p, TOKEN_SEMICOLON)) continue;
        Vec names = {0};
        do {
            Token t = consume(p, TOKEN_IDENT, "field name");
            if (p->had_error) break;
            FieldDef *f = (FieldDef *)arena_alloc(p->arena, sizeof(FieldDef));
            memset(f, 0, sizeof(*f));
            f->name = tok_str(p, &t);
            f->pos = t.pos;
            vec_push(p->arena, &names, f);
        } while (match(p, TOKEN_COMMA));
        TypeNode *ft = parse_type(p);
        for (size_t i = 0; i < names.count; i++) {
            ((FieldDef *)names.items[i])->type = ft;
            vec_push(p->arena, &fields, names.items[i]);
        }
        expect_stmt_end(p);
    }
    consume(p, TOKEN_RBRACE, "'}' to close struct");

    TypeNode *st = type_new_primitive(p->arena, TYPE_KIND_STRUCT, name);
    st->pos = pos;
    st->size = 0;
    st->field_count = fields.count;
    st->fields = (FieldDef *)arena_alloc(p->arena, (fields.count ? fields.count : 1) * sizeof(FieldDef));
    for (size_t i = 0; i < fields.count; i++) {
        st->fields[i] = *(FieldDef *)fields.items[i];
    }
    return st;
}

/* ------------------------------------------------------------------ */
/* Expressions                                                         */
/* ------------------------------------------------------------------ */

static int binary_precedence(TokenType op) {
    switch (op) {
        case TOKEN_OR_OR:       return 1;
        case TOKEN_AND_AND:     return 2;
        case TOKEN_EQ_EQ:
        case TOKEN_NOT_EQ:
        case TOKEN_LT:
        case TOKEN_LE:
        case TOKEN_GT:
        case TOKEN_GE:          return 3;
        case TOKEN_PLUS:
        case TOKEN_MINUS:
        case TOKEN_PIPE:
        case TOKEN_CARET:       return 4;
        case TOKEN_STAR:
        case TOKEN_SLASH:
        case TOKEN_PERCENT:
        case TOKEN_SHL:
        case TOKEN_SHR:
        case TOKEN_AMP:         return 5;
        default:                return 0;
    }
}

static int hex_value(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* Decodes the escapes of a string literal token (without the quotes). */
static char *decode_string(Parser *p, const Token *t, size_t *out_len) {
    const char *s = t->start + 1;
    size_t n = t->length >= 2 ? t->length - 2 : 0;
    char *buf = (char *)arena_alloc(p->arena, n + 1);
    size_t o = 0;
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        if (c != '\\') { buf[o++] = c; continue; }
        if (i + 1 >= n) break;
        char e = s[++i];
        switch (e) {
            case 'n': buf[o++] = '\n'; break;
            case 't': buf[o++] = '\t'; break;
            case 'r': buf[o++] = '\r'; break;
            case 'a': buf[o++] = '\a'; break;
            case 'b': buf[o++] = '\b'; break;
            case 'f': buf[o++] = '\f'; break;
            case 'v': buf[o++] = '\v'; break;
            case '\\': buf[o++] = '\\'; break;
            case '"': buf[o++] = '"'; break;
            case '\'': buf[o++] = '\''; break;
            case 'x': {
                int h1 = (i + 1 < n) ? hex_value(s[i + 1]) : -1;
                int h2 = (i + 2 < n) ? hex_value(s[i + 2]) : -1;
                if (h1 < 0 || h2 < 0) {
                    report_error(t->pos, "invalid \\x escape in string literal");
                    p->had_error = true;
                } else {
                    buf[o++] = (char)(h1 * 16 + h2);
                    i += 2;
                }
                break;
            }
            default:
                if (e >= '0' && e <= '7' && i + 2 < n &&
                    s[i + 1] >= '0' && s[i + 1] <= '7' && s[i + 2] >= '0' && s[i + 2] <= '7') {
                    buf[o++] = (char)((e - '0') * 64 + (s[i + 1] - '0') * 8 + (s[i + 2] - '0'));
                    i += 2;
                } else {
                    report_error(t->pos, "unknown escape sequence '\\%c'", e);
                    p->had_error = true;
                }
                break;
        }
    }
    buf[o] = '\0';
    *out_len = o;
    return buf;
}

static ASTExpr *parse_call_args(Parser *p, ASTExpr *callee) {
    ASTExpr *call = expr_new(p->arena, EXPR_CALL, callee->pos);
    call->call.callee = callee;
    Vec args = {0};
    if (!check(p, TOKEN_RPAREN)) {
        do {
            if (check(p, TOKEN_RPAREN)) break; /* trailing comma */
            vec_push(p->arena, &args, parse_expression(p));
        } while (!p->had_error && match(p, TOKEN_COMMA));
    }
    consume(p, TOKEN_RPAREN, "')' after call arguments");
    call->call.args = (ASTExpr **)args.items;
    call->call.arg_count = args.count;
    return call;
}

static ASTExpr *parse_operand(Parser *p) {
    SourcePos pos = p->current.pos;

    if (check(p, TOKEN_INT_LIT)) {
        if (p->current.int_val == INT64_MIN) {
            report_error(pos, "integer literal overflows int");
            p->had_error = true;
        }
        ASTExpr *e = expr_new(p->arena, EXPR_INT_LIT, pos);
        e->int_val = p->current.int_val;
        advance(p);
        return e;
    }
    if (check(p, TOKEN_STRING_LIT)) {
        ASTExpr *e = expr_new(p->arena, EXPR_STRING_LIT, pos);
        e->str_val = decode_string(p, &p->current, &e->str_len);
        advance(p);
        return e;
    }
    if (check(p, TOKEN_IDENT)) {
        /* new(T) is parsed specially because its argument is a type */
        if (p->current.length == 3 && memcmp(p->current.start, "new", 3) == 0 &&
            p->peek.type == TOKEN_LPAREN) {
            advance(p);
            advance(p);
            ASTExpr *e = expr_new(p->arena, EXPR_NEW, pos);
            e->new_type = parse_type(p);
            consume(p, TOKEN_RPAREN, "')' after type in new(...)");
            return e;
        }
        ASTExpr *e = expr_new(p->arena, EXPR_IDENT, pos);
        e->ident_name = tok_str(p, &p->current);
        advance(p);
        return e;
    }
    if (match(p, TOKEN_LPAREN)) {
        ASTExpr *e = parse_expression(p);
        consume(p, TOKEN_RPAREN, "')'");
        return e;
    }
    syntax_error(p, "expression");
    if (!check(p, TOKEN_EOF)) advance(p);
    ASTExpr *e = expr_new(p->arena, EXPR_INT_LIT, pos);
    return e;
}

/* Operand followed by any number of selectors (.f) and calls (args). */
static ASTExpr *parse_primary(Parser *p) {
    ASTExpr *e = parse_operand(p);
    while (!p->had_error) {
        if (match(p, TOKEN_DOT)) {
            Token f = consume(p, TOKEN_IDENT, "field or function name after '.'");
            ASTExpr *s = expr_new(p->arena, EXPR_SELECTOR, e->pos);
            s->selector.target = e;
            s->selector.field_name = tok_str(p, &f);
            s->selector.field_pos = f.pos;
            e = s;
        } else if (match(p, TOKEN_LPAREN)) {
            e = parse_call_args(p, e);
        } else {
            break;
        }
    }
    return e;
}

static ASTExpr *parse_unary(Parser *p) {
    if (check(p, TOKEN_MINUS) || check(p, TOKEN_PLUS) || check(p, TOKEN_EXCLAMATION) ||
        check(p, TOKEN_CARET) || check(p, TOKEN_STAR) || check(p, TOKEN_AMP)) {
        TokenType op = p->current.type;
        SourcePos pos = p->current.pos;
        advance(p);
        if (op == TOKEN_MINUS && check(p, TOKEN_INT_LIT) && p->current.int_val == INT64_MIN) {
            /* -9223372036854775808: the one literal that only fits once negated */
            ASTExpr *lit = expr_new(p->arena, EXPR_INT_LIT, pos);
            lit->int_val = INT64_MIN;
            advance(p);
            return lit;
        }
        ASTExpr *e = expr_new(p->arena, EXPR_UNARY, pos);
        e->unary.op = op;
        e->unary.operand = parse_unary(p);
        return e;
    }
    return parse_primary(p);
}

static ASTExpr *parse_binary(Parser *p, int min_prec) {
    ASTExpr *left = parse_unary(p);
    while (!p->had_error) {
        TokenType op = p->current.type;
        int prec = binary_precedence(op);
        if (prec == 0 || prec < min_prec) break;
        SourcePos pos = p->current.pos;
        advance(p);
        ASTExpr *right = parse_binary(p, prec + 1);
        ASTExpr *e = expr_new(p->arena, EXPR_BINARY, pos);
        e->binary.op = op;
        e->binary.left = left;
        e->binary.right = right;
        left = e;
    }
    return left;
}

static ASTExpr *parse_expression(Parser *p) {
    return parse_binary(p, 1);
}

static Vec parse_expression_list(Parser *p) {
    Vec v = {0};
    do {
        vec_push(p->arena, &v, parse_expression(p));
    } while (!p->had_error && match(p, TOKEN_COMMA));
    return v;
}

/* ------------------------------------------------------------------ */
/* Statements                                                          */
/* ------------------------------------------------------------------ */

static bool is_assign_op(TokenType t) {
    return t == TOKEN_ASSIGN || t == TOKEN_PLUS_ASSIGN || t == TOKEN_MINUS_ASSIGN ||
           t == TOKEN_STAR_ASSIGN || t == TOKEN_SLASH_ASSIGN || t == TOKEN_PERCENT_ASSIGN;
}

/* SimpleStmt: expression statement, x++ / x--, assignment, or short var decl.
 * Does not consume the terminating ';'. */
static ASTStmt *parse_simple_stmt(Parser *p) {
    SourcePos pos = p->current.pos;
    Vec lhs = parse_expression_list(p);
    if (p->had_error) return stmt_new(p->arena, STMT_BLOCK, pos);

    if (check(p, TOKEN_COLON_ASSIGN)) {
        SourcePos op_pos = p->current.pos;
        advance(p);
        ASTStmt *s = stmt_new(p->arena, STMT_SHORT_VAR_DECL, op_pos);
        s->short_var_decl.name_count = lhs.count;
        s->short_var_decl.names = (const char **)arena_alloc(p->arena, lhs.count * sizeof(char *));
        s->short_var_decl.name_pos = (SourcePos *)arena_alloc(p->arena, lhs.count * sizeof(SourcePos));
        for (size_t i = 0; i < lhs.count; i++) {
            ASTExpr *e = (ASTExpr *)lhs.items[i];
            if (e->kind != EXPR_IDENT) {
                if (!p->had_error) report_error(e->pos, "non-name on left side of :=");
                p->had_error = true;
                return s;
            }
            s->short_var_decl.names[i] = e->ident_name;
            s->short_var_decl.name_pos[i] = e->pos;
        }
        Vec rhs = parse_expression_list(p);
        s->short_var_decl.values = (ASTExpr **)rhs.items;
        s->short_var_decl.value_count = rhs.count;
        return s;
    }

    if (is_assign_op(p->current.type)) {
        TokenType op = p->current.type;
        SourcePos op_pos = p->current.pos;
        advance(p);
        ASTStmt *s = stmt_new(p->arena, STMT_ASSIGN, op_pos);
        s->assign.op = op;
        s->assign.lhs = (ASTExpr **)lhs.items;
        s->assign.lhs_count = lhs.count;
        Vec rhs = parse_expression_list(p);
        s->assign.rhs = (ASTExpr **)rhs.items;
        s->assign.rhs_count = rhs.count;
        return s;
    }

    if (check(p, TOKEN_INC) || check(p, TOKEN_DEC)) {
        ASTStmt *s = stmt_new(p->arena, STMT_INC_DEC, p->current.pos);
        s->inc_dec.op = p->current.type;
        advance(p);
        if (lhs.count != 1) {
            report_error(pos, "syntax error: ++/-- applies to a single operand");
            p->had_error = true;
        }
        s->inc_dec.target = (ASTExpr *)lhs.items[0];
        return s;
    }

    if (lhs.count != 1) {
        syntax_error(p, ":= or = or comma");
    }
    ASTStmt *s = stmt_new(p->arena, STMT_EXPR, pos);
    s->expr_stmt = (ASTExpr *)lhs.items[0];
    return s;
}

/* var x, y T = a, b   |   const N = 10 */
static void parse_var_spec(Parser *p, VarSpec *v, bool is_const) {
    memset(v, 0, sizeof(*v));
    v->is_const = is_const;
    Vec names = {0};
    Vec poss = {0};
    do {
        Token t = consume(p, TOKEN_IDENT, is_const ? "constant name" : "variable name");
        if (p->had_error) return;
        vec_push(p->arena, &names, tok_str(p, &t));
        SourcePos *sp = (SourcePos *)arena_alloc(p->arena, sizeof(SourcePos));
        *sp = t.pos;
        vec_push(p->arena, &poss, sp);
    } while (match(p, TOKEN_COMMA));

    v->name_count = names.count;
    v->names = (const char **)names.items;
    v->name_pos = (SourcePos *)arena_alloc(p->arena, names.count * sizeof(SourcePos));
    for (size_t i = 0; i < poss.count; i++) v->name_pos[i] = *(SourcePos *)poss.items[i];

    if (!check(p, TOKEN_ASSIGN) && !check(p, TOKEN_SEMICOLON) && !check(p, TOKEN_RPAREN)) {
        v->type = parse_type(p);
    }
    if (match(p, TOKEN_ASSIGN)) {
        Vec vals = parse_expression_list(p);
        v->values = (ASTExpr **)vals.items;
        v->value_count = vals.count;
    }
}

/* Parses `var ...` / `const ...` (after the keyword), single or grouped.
 * Each spec becomes one statement; a group becomes several. */
static void parse_var_decl_group(Parser *p, bool is_const, Vec *out_specs) {
    if (match(p, TOKEN_LPAREN)) {
        while (!p->had_error && !check(p, TOKEN_RPAREN) && !check(p, TOKEN_EOF)) {
            if (match(p, TOKEN_SEMICOLON)) continue;
            VarSpec *v = (VarSpec *)arena_alloc(p->arena, sizeof(VarSpec));
            SourcePos *pos = (SourcePos *)arena_alloc(p->arena, sizeof(SourcePos));
            *pos = p->current.pos;
            parse_var_spec(p, v, is_const);
            vec_push(p->arena, out_specs, v);
            vec_push(p->arena, out_specs, pos);
            expect_stmt_end(p);
        }
        consume(p, TOKEN_RPAREN, "')' to close declaration group");
    } else {
        VarSpec *v = (VarSpec *)arena_alloc(p->arena, sizeof(VarSpec));
        SourcePos *pos = (SourcePos *)arena_alloc(p->arena, sizeof(SourcePos));
        *pos = p->current.pos;
        parse_var_spec(p, v, is_const);
        vec_push(p->arena, out_specs, v);
        vec_push(p->arena, out_specs, pos);
    }
}

static ASTStmt *make_block(Parser *p, SourcePos pos, Vec *stmts) {
    ASTStmt *b = stmt_new(p->arena, STMT_BLOCK, pos);
    b->block.stmts = (ASTStmt **)stmts->items;
    b->block.count = stmts->count;
    return b;
}

static ASTStmt *parse_if(Parser *p) {
    SourcePos pos = p->current.pos;
    consume(p, TOKEN_IF, "'if'");

    ASTStmt *init = NULL;
    ASTExpr *cond = NULL;
    ASTStmt *first = parse_simple_stmt(p);
    if (check(p, TOKEN_SEMICOLON) && p->current.is_auto_semicolon) {
        syntax_error(p, "{ after if clause");
    } else if (match(p, TOKEN_SEMICOLON)) {
        init = first;
        cond = parse_expression(p);
    } else if (first->kind == STMT_EXPR) {
        cond = first->expr_stmt;
    } else {
        syntax_error(p, "condition in if statement");
    }

    ASTStmt *s = stmt_new(p->arena, STMT_IF, pos);
    s->if_stmt.cond = cond;
    s->if_stmt.then_branch = parse_block(p);
    if (match(p, TOKEN_ELSE)) {
        if (check(p, TOKEN_IF)) s->if_stmt.else_branch = parse_if(p);
        else if (check(p, TOKEN_LBRACE)) s->if_stmt.else_branch = parse_block(p);
        else syntax_error(p, "'if' or '{' after 'else'");
    }

    if (init) {
        /* if init; cond {...}  ==>  { init; if cond {...} }  (init is scoped to the if) */
        Vec v = {0};
        vec_push(p->arena, &v, init);
        vec_push(p->arena, &v, s);
        return make_block(p, pos, &v);
    }
    return s;
}

static ASTStmt *parse_for(Parser *p) {
    SourcePos pos = p->current.pos;
    consume(p, TOKEN_FOR, "'for'");
    ASTStmt *s = stmt_new(p->arena, STMT_FOR, pos);

    if (check(p, TOKEN_LBRACE)) {
        /* for { } */
    } else {
        ASTStmt *first = NULL;
        if (!check(p, TOKEN_SEMICOLON)) first = parse_simple_stmt(p);
        if (check(p, TOKEN_SEMICOLON) && p->current.is_auto_semicolon) {
            syntax_error(p, "{ after for clause");
        } else if (match(p, TOKEN_SEMICOLON)) {
            /* for init; cond; post { } */
            s->for_stmt.init = first;
            if (!check(p, TOKEN_SEMICOLON)) s->for_stmt.cond = parse_expression(p);
            consume(p, TOKEN_SEMICOLON, "';' after for-loop condition");
            if (!check(p, TOKEN_LBRACE)) s->for_stmt.post = parse_simple_stmt(p);
        } else if (first && first->kind == STMT_EXPR) {
            s->for_stmt.cond = first->expr_stmt;
        } else {
            syntax_error(p, "for-loop condition");
        }
    }
    s->for_stmt.body = parse_block(p);
    return s;
}

/* Parses one statement including its terminating ';'. May return NULL for an
 * empty statement. Declaration groups return a block-less list via `extra`. */
static void parse_statement_into(Parser *p, Vec *out) {
    SourcePos pos = p->current.pos;

    if (check(p, TOKEN_VAR) || check(p, TOKEN_CONST)) {
        bool is_const = check(p, TOKEN_CONST);
        advance(p);
        Vec specs = {0};
        parse_var_decl_group(p, is_const, &specs);
        for (size_t i = 0; i + 1 < specs.count; i += 2) {
            ASTStmt *s = stmt_new(p->arena, STMT_VAR_DECL, *(SourcePos *)specs.items[i + 1]);
            s->var_decl = *(VarSpec *)specs.items[i];
            vec_push(p->arena, out, s);
        }
        expect_stmt_end(p);
        return;
    }
    if (check(p, TOKEN_TYPE)) {
        syntax_error(p, "statement (type declarations are only allowed at top level)");
        return;
    }
    vec_push(p->arena, out, parse_statement(p));
    (void)pos;
}

static ASTStmt *parse_statement(Parser *p) {
    SourcePos pos = p->current.pos;

    if (check(p, TOKEN_LBRACE)) {
        ASTStmt *b = parse_block(p);
        expect_stmt_end(p);
        return b;
    }
    if (match(p, TOKEN_RETURN)) {
        ASTStmt *s = stmt_new(p->arena, STMT_RETURN, pos);
        if (!check(p, TOKEN_SEMICOLON) && !check(p, TOKEN_RBRACE)) {
            s->ret.value = parse_expression(p);
            if (check(p, TOKEN_COMMA)) {
                report_error(p->current.pos, "multiple return values are not supported");
                p->had_error = true;
            }
        }
        expect_stmt_end(p);
        return s;
    }
    if (match(p, TOKEN_BREAK)) {
        expect_stmt_end(p);
        return stmt_new(p->arena, STMT_BREAK, pos);
    }
    if (match(p, TOKEN_CONTINUE)) {
        expect_stmt_end(p);
        return stmt_new(p->arena, STMT_CONTINUE, pos);
    }
    if (check(p, TOKEN_IF)) {
        ASTStmt *s = parse_if(p);
        expect_stmt_end(p);
        return s;
    }
    if (check(p, TOKEN_FOR)) {
        ASTStmt *s = parse_for(p);
        expect_stmt_end(p);
        return s;
    }
    ASTStmt *s = parse_simple_stmt(p);
    expect_stmt_end(p);
    return s;
}

static ASTStmt *parse_block(Parser *p) {
    SourcePos pos = p->current.pos;
    consume(p, TOKEN_LBRACE, "'{'");
    Vec stmts = {0};
    while (!p->had_error && !check(p, TOKEN_RBRACE) && !check(p, TOKEN_EOF)) {
        if (match(p, TOKEN_SEMICOLON)) continue;
        parse_statement_into(p, &stmts);
    }
    consume(p, TOKEN_RBRACE, "'}'");
    return make_block(p, pos, &stmts);
}

/* ------------------------------------------------------------------ */
/* Top level                                                           */
/* ------------------------------------------------------------------ */

static ASTDecl *parse_func_decl(Parser *p) {
    SourcePos pos = p->current.pos;
    consume(p, TOKEN_FUNC, "'func'");
    Token name_tok = consume(p, TOKEN_IDENT, "function name");
    consume(p, TOKEN_LPAREN, "'(' after function name");

    /* Parameters: Go allows grouping, as in (a, b int, s string). */
    Vec params = {0};
    size_t pending_from = 0;
    while (!p->had_error && !check(p, TOKEN_RPAREN)) {
        Token pt = consume(p, TOKEN_IDENT, "parameter name");
        if (p->had_error) break;
        ParamDef *pd = (ParamDef *)arena_alloc(p->arena, sizeof(ParamDef));
        pd->name = tok_str(p, &pt);
        pd->pos = pt.pos;
        pd->type = NULL;
        vec_push(p->arena, &params, pd);
        if (!check(p, TOKEN_COMMA) && !check(p, TOKEN_RPAREN)) {
            TypeNode *t = parse_type(p);
            for (size_t i = pending_from; i < params.count; i++) ((ParamDef *)params.items[i])->type = t;
            pending_from = params.count;
        }
        if (!match(p, TOKEN_COMMA)) break;
    }
    if (!p->had_error && pending_from != params.count) {
        report_error(((ParamDef *)params.items[pending_from])->pos, "missing type for parameter '%s'",
                     ((ParamDef *)params.items[pending_from])->name);
        p->had_error = true;
    }
    consume(p, TOKEN_RPAREN, "')' after parameters");

    TypeNode *ret_type;
    if (!check(p, TOKEN_LBRACE)) {
        if (check(p, TOKEN_LPAREN)) {
            if (!p->had_error) report_error(p->current.pos, "multiple return values are not supported");
            p->had_error = true;
        }
        ret_type = parse_type(p);
    } else {
        ret_type = type_new_primitive(p->arena, TYPE_KIND_VOID, "void");
    }
    ASTStmt *body = parse_block(p);

    ASTDecl *d = (ASTDecl *)arena_alloc(p->arena, sizeof(ASTDecl));
    memset(d, 0, sizeof(*d));
    d->kind = DECL_FUNC;
    d->pos = pos;
    d->func.name = tok_str(p, &name_tok);
    d->func.param_count = params.count;
    d->func.params = (ParamDef *)arena_alloc(p->arena, (params.count ? params.count : 1) * sizeof(ParamDef));
    for (size_t i = 0; i < params.count; i++) d->func.params[i] = *(ParamDef *)params.items[i];
    d->func.return_type = ret_type;
    d->func.body = body;
    return d;
}

static ASTDecl *parse_type_spec(Parser *p) {
    SourcePos pos = p->current.pos;
    Token name_tok = consume(p, TOKEN_IDENT, "type name");
    char *name = tok_str(p, &name_tok);
    TypeNode *t;
    if (check(p, TOKEN_STRUCT)) {
        t = parse_struct_type(p, name);
    } else {
        if (!p->had_error) report_error(p->current.pos, "only struct type declarations are supported");
        p->had_error = true;
        t = type_new_primitive(p->arena, TYPE_KIND_INT, "int");
    }
    ASTDecl *d = (ASTDecl *)arena_alloc(p->arena, sizeof(ASTDecl));
    memset(d, 0, sizeof(*d));
    d->kind = DECL_TYPE;
    d->pos = pos;
    d->type_decl.name = name;
    d->type_decl.type = t;
    return d;
}

static void parse_import_spec(Parser *p, ASTProgram *prog, Vec *imports) {
    Token t = consume(p, TOKEN_STRING_LIT, "import path string");
    if (p->had_error) return;
    ImportDecl *imp = (ImportDecl *)arena_alloc(p->arena, sizeof(ImportDecl));
    imp->path = arena_strndup(p->arena, t.start + 1, t.length >= 2 ? t.length - 2 : 0);
    imp->pos = t.pos;
    imp->used = false;
    vec_push(p->arena, imports, imp);
    (void)prog;
}

ASTProgram *parser_parse_program(Parser *p) {
    ASTProgram *prog = (ASTProgram *)arena_alloc(p->arena, sizeof(ASTProgram));
    memset(prog, 0, sizeof(*prog));

    while (match(p, TOKEN_SEMICOLON)) {}
    consume(p, TOKEN_PACKAGE, "'package' clause");
    Token pkg = consume(p, TOKEN_IDENT, "package name");
    if (!p->had_error) prog->package_name = tok_str(p, &pkg);
    expect_stmt_end(p);

    Vec imports = {0};
    while (!p->had_error && check(p, TOKEN_IMPORT)) {
        advance(p);
        if (match(p, TOKEN_LPAREN)) {
            while (!p->had_error && !check(p, TOKEN_RPAREN) && !check(p, TOKEN_EOF)) {
                if (match(p, TOKEN_SEMICOLON)) continue;
                parse_import_spec(p, prog, &imports);
                expect_stmt_end(p);
            }
            consume(p, TOKEN_RPAREN, "')' after import list");
        } else {
            parse_import_spec(p, prog, &imports);
        }
        expect_stmt_end(p);
        while (match(p, TOKEN_SEMICOLON)) {}
    }
    prog->import_count = imports.count;
    prog->imports = (ImportDecl *)arena_alloc(p->arena, (imports.count ? imports.count : 1) * sizeof(ImportDecl));
    for (size_t i = 0; i < imports.count; i++) prog->imports[i] = *(ImportDecl *)imports.items[i];

    Vec decls = {0};
    while (!p->had_error && !check(p, TOKEN_EOF)) {
        if (match(p, TOKEN_SEMICOLON)) continue;
        if (check(p, TOKEN_FUNC)) {
            vec_push(p->arena, &decls, parse_func_decl(p));
            expect_stmt_end(p);
        } else if (check(p, TOKEN_TYPE)) {
            advance(p);
            if (match(p, TOKEN_LPAREN)) {
                while (!p->had_error && !check(p, TOKEN_RPAREN) && !check(p, TOKEN_EOF)) {
                    if (match(p, TOKEN_SEMICOLON)) continue;
                    vec_push(p->arena, &decls, parse_type_spec(p));
                    expect_stmt_end(p);
                }
                consume(p, TOKEN_RPAREN, "')' after type group");
            } else {
                vec_push(p->arena, &decls, parse_type_spec(p));
            }
            expect_stmt_end(p);
        } else if (check(p, TOKEN_VAR) || check(p, TOKEN_CONST)) {
            bool is_const = check(p, TOKEN_CONST);
            advance(p);
            Vec specs = {0};
            parse_var_decl_group(p, is_const, &specs);
            for (size_t i = 0; i + 1 < specs.count; i += 2) {
                ASTDecl *d = (ASTDecl *)arena_alloc(p->arena, sizeof(ASTDecl));
                memset(d, 0, sizeof(*d));
                d->kind = DECL_VAR;
                d->pos = *(SourcePos *)specs.items[i + 1];
                d->var = *(VarSpec *)specs.items[i];
                vec_push(p->arena, &decls, d);
            }
            expect_stmt_end(p);
        } else if (check(p, TOKEN_IMPORT)) {
            syntax_error(p, "declaration (imports must come before other declarations)");
        } else {
            syntax_error(p, "'func', 'var', 'const' or 'type' at top level");
        }
    }
    prog->decls = (ASTDecl **)decls.items;
    prog->decl_count = decls.count;
    return prog;
}
