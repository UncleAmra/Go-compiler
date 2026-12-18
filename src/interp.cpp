/* AST interpreter for Mini Go (option -interp).
 *
 * This is the big-step operational semantics of lecture 2 written as a program:
 * a judgement  E, M |- e => v  (expression e evaluates to value v in environment E
 * and memory M) becomes the function eval(e), and a judgement for statements
 * E, M |- s => out  becomes exec(s), whose result says whether the statement
 * finished normally or left through break, continue or return.
 *
 * Memory is a graph of cells. A variable is bound to a cell, a pointer value
 * refers to a cell, and a struct value owns one cell per field, so &x, &s.f and
 * new(T) all produce the same kind of pointer. Values returned by eval are
 * fresh copies that share no cell with a variable (Go copies structs on
 * assignment); only pointer values alias.
 *
 * The interpreter does not depend on the back end. It is used as a reference:
 * the test runner checks that the compiled program and the interpreter print
 * the same thing.
 */
#include "minigo/interp.h"

#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace minigo {
namespace {

struct Value;
using Cell = std::shared_ptr<Value>;

struct Value {
    enum Kind { NONE, INT, BOOL, STR, PTR, STRUCT } kind = NONE;
    int64_t i = 0;              /* INT, BOOL (0 / 1) */
    std::string s;              /* STR */
    Cell p;                     /* PTR: target cell, nullptr is nil */
    std::vector<Cell> fields;   /* STRUCT: one cell per field */
};

/* Abrupt termination of the whole program. */
struct Panic { std::string msg; };
struct ExitRequest { int code; };

/* Outcome of executing a statement. */
enum class Flow { Normal, Break, Continue, Return };

Value make_int(int64_t v) { Value r; r.kind = Value::INT; r.i = v; return r; }
Value make_bool(bool b) { Value r; r.kind = Value::BOOL; r.i = b ? 1 : 0; return r; }
Value make_str(std::string s) { Value r; r.kind = Value::STR; r.s = std::move(s); return r; }
Value make_ptr(Cell c) { Value r; r.kind = Value::PTR; r.p = std::move(c); return r; }

/* Two's complement arithmetic on 64 bits, as in Go: overflow wraps around. */
int64_t wrap_add(int64_t a, int64_t b) { return (int64_t)((uint64_t)a + (uint64_t)b); }
int64_t wrap_sub(int64_t a, int64_t b) { return (int64_t)((uint64_t)a - (uint64_t)b); }
int64_t wrap_mul(int64_t a, int64_t b) { return (int64_t)((uint64_t)a * (uint64_t)b); }

const char *MSG_NIL = "panic: runtime error: invalid memory address or nil pointer dereference\n";
const char *MSG_DIV = "panic: runtime error: integer divide by zero\n";
const char *MSG_SHIFT = "panic: runtime error: negative shift amount\n";

/* Deep copy: a struct gets new cells, everything else is copied as is. */
Value copy_value(const Value &v) {
    if (v.kind != Value::STRUCT) return v;
    Value r;
    r.kind = Value::STRUCT;
    for (const Cell &f : v.fields) r.fields.push_back(std::make_shared<Value>(copy_value(*f)));
    return r;
}

/* Stores v into cell c. A struct is stored field by field so that pointers
 * already taken to its fields (&s.f) keep pointing into s. */
void store(const Cell &c, const Value &v) {
    if (v.kind == Value::STRUCT && c->kind == Value::STRUCT && c->fields.size() == v.fields.size()) {
        for (size_t k = 0; k < v.fields.size(); k++) store(c->fields[k], *v.fields[k]);
        return;
    }
    *c = copy_value(v);
}

bool values_equal(const Value &a, const Value &b) {
    switch (a.kind) {
        case Value::INT:
        case Value::BOOL: return a.i == b.i;
        case Value::STR: return a.s == b.s;
        case Value::PTR: return a.p.get() == b.p.get();
        case Value::STRUCT:
            for (size_t k = 0; k < a.fields.size(); k++)
                if (!values_equal(*a.fields[k], *b.fields[k])) return false;
            return true;
        default: return true;
    }
}

class Interpreter {
public:
    explicit Interpreter(const ASTProgram *p) : prog(p) {}

    int run() {
        try {
            /* Package-level variables are initialized in declaration order, before main. */
            for (size_t k = 0; k < prog->decl_count; k++) {
                const ASTDecl *d = prog->decls[k];
                if (d->kind == DECL_VAR) exec_var_spec(d->var);
            }
            for (size_t k = 0; k < prog->decl_count; k++) {
                const ASTDecl *d = prog->decls[k];
                if (d->kind == DECL_FUNC && std::strcmp(d->func.name, "main") == 0) {
                    call(d->func, {});
                    break;
                }
            }
        } catch (const Panic &p) {
            std::fflush(stdout);
            std::fputs(p.msg.c_str(), stderr);
            return 2;
        } catch (const ExitRequest &e) {
            std::fflush(stdout);
            return e.code;
        }
        std::fflush(stdout);
        return 0;
    }

private:
    const ASTProgram *prog;
    std::unordered_map<const Symbol *, Cell> globals;
    std::unordered_map<const Symbol *, Cell> *locals = nullptr; /* current call frame */
    Value ret_value;                                            /* set by `return` */
    int depth = 0;
    std::map<const Value *, uint64_t> fake_addresses;           /* for printing pointers */

    /* Values */

    static Value zero(const TypeNode *t) {
        Value v;
        if (!t) return v;
        switch (t->kind) {
            case TYPE_KIND_INT: return make_int(0);
            case TYPE_KIND_BOOL: return make_bool(false);
            case TYPE_KIND_STRING: return make_str("");
            case TYPE_KIND_POINTER:
            case TYPE_KIND_NIL: return make_ptr(nullptr);
            case TYPE_KIND_STRUCT:
                v.kind = Value::STRUCT;
                for (size_t k = 0; k < t->field_count; k++)
                    v.fields.push_back(std::make_shared<Value>(zero(t->fields[k].type)));
                return v;
            default: return v;
        }
    }

    /* Environment */

    Cell &lookup(const Symbol *s) {
        if (s->is_global) return globals[s];
        return (*locals)[s];
    }

    void define(const Symbol *s, const Value &v) {
        Cell c = std::make_shared<Value>(copy_value(v));
        if (s->is_global) globals[s] = c;
        else (*locals)[s] = c;
    }

    /* Functions */

    Value call(const FuncDecl &f, std::vector<Value> args) {
        if (++depth > 100000) throw Panic{"runtime: goroutine stack exceeds limit\nfatal error: stack overflow\n"};
        std::unordered_map<const Symbol *, Cell> frame;
        auto *saved = locals;
        locals = &frame;
        for (size_t k = 0; k < f.param_count; k++)
            if (f.param_syms && f.param_syms[k]) define(f.param_syms[k], args[k]);
        ret_value = Value();
        exec(f.body);
        Value r = std::move(ret_value);
        ret_value = Value();
        locals = saved;
        --depth;
        return r;
    }

    /* ---------------------------------------------------------- l-values */

    static size_t field_index(const TypeNode *st, const SelectorExpr &sel) {
        if (sel.field && sel.field >= st->fields && sel.field < st->fields + st->field_count)
            return (size_t)(sel.field - st->fields);
        for (size_t k = 0; k < st->field_count; k++)
            if (std::strcmp(st->fields[k].name, sel.field_name) == 0) return k;
        return 0;
    }

    Cell deref(const Value &p) {
        if (!p.p) throw Panic{MSG_NIL};
        return p.p;
    }

    /* The cell an addressable expression denotes: x, e.f, *e. */
    Cell lvalue(const ASTExpr *e) {
        switch (e->kind) {
            case EXPR_IDENT: return lookup(e->sym);
            case EXPR_SELECTOR: {
                const SelectorExpr &sel = e->selector;
                const TypeNode *tt = sel.target->inferred_type;
                Cell base = sel.through_pointer ? deref(eval(sel.target)) : lvalue(sel.target);
                const TypeNode *st = sel.through_pointer ? tt->base : tt;
                return base->fields[field_index(st, sel)];
            }
            case EXPR_UNARY:
                if (e->unary.op == TOKEN_STAR) return deref(eval(e->unary.operand));
                break;
            default: break;
        }
        /* Not addressable (e.g. f().x): evaluate into a temporary cell. */
        return std::make_shared<Value>(eval(e));
    }

    /* Expressions */

    Value eval(const ASTExpr *e) {
        switch (e->kind) {
            case EXPR_INT_LIT: return make_int(e->int_val);
            case EXPR_STRING_LIT: return make_str(std::string(e->str_val, e->str_len));
            case EXPR_IDENT: {
                const Symbol *s = e->sym;
                if (s->kind == SYM_CONST) return constant(s, e->inferred_type);
                return copy_value(*lookup(s));
            }
            case EXPR_SELECTOR: {
                const SelectorExpr &sel = e->selector;
                const TypeNode *tt = sel.target->inferred_type;
                if (sel.through_pointer) {
                    Cell base = deref(eval(sel.target));
                    return copy_value(*base->fields[field_index(tt->base, sel)]);
                }
                Value v = eval(sel.target);
                return copy_value(*v.fields[field_index(tt, sel)]);
            }
            case EXPR_NEW: return make_ptr(std::make_shared<Value>(zero(e->new_type)));
            case EXPR_UNARY: return eval_unary(e);
            case EXPR_BINARY: return eval_binary(e);
            case EXPR_CALL: return eval_call(e);
        }
        return Value();
    }

    static Value constant(const Symbol *s, const TypeNode *t) {
        const TypeNode *ty = t ? t : s->type;
        switch (ty ? ty->kind : TYPE_KIND_INT) {
            case TYPE_KIND_STRING: return make_str(std::string(s->const_str ? s->const_str : "", s->const_str_len));
            case TYPE_KIND_BOOL: return make_bool(s->const_int != 0);
            case TYPE_KIND_POINTER:
            case TYPE_KIND_NIL: return make_ptr(nullptr);
            default: return make_int(s->const_int);
        }
    }

    Value eval_unary(const ASTExpr *e) {
        switch (e->unary.op) {
            case TOKEN_MINUS: return make_int(wrap_sub(0, eval(e->unary.operand).i));
            case TOKEN_PLUS: return eval(e->unary.operand);
            case TOKEN_CARET: return make_int(~eval(e->unary.operand).i);
            case TOKEN_EXCLAMATION: return make_bool(!eval(e->unary.operand).i);
            case TOKEN_AMP: return make_ptr(lvalue(e->unary.operand));
            case TOKEN_STAR: return copy_value(*deref(eval(e->unary.operand)));
            default: return Value();
        }
    }

    /* Integer operators with Go's run-time rules. */
    static int64_t arith(TokenType op, int64_t a, int64_t b) {
        switch (op) {
            case TOKEN_PLUS: case TOKEN_PLUS_ASSIGN: return wrap_add(a, b);
            case TOKEN_MINUS: case TOKEN_MINUS_ASSIGN: return wrap_sub(a, b);
            case TOKEN_STAR: case TOKEN_STAR_ASSIGN: return wrap_mul(a, b);
            case TOKEN_SLASH: case TOKEN_SLASH_ASSIGN:
                if (b == 0) throw Panic{MSG_DIV};
                return b == -1 ? wrap_sub(0, a) : a / b;      /* MinInt64 / -1 == MinInt64 */
            case TOKEN_PERCENT: case TOKEN_PERCENT_ASSIGN:
                if (b == 0) throw Panic{MSG_DIV};
                return b == -1 ? 0 : a % b;
            case TOKEN_AMP: return a & b;
            case TOKEN_PIPE: return a | b;
            case TOKEN_CARET: return a ^ b;
            case TOKEN_SHL:
                if (b < 0) throw Panic{MSG_SHIFT};
                return b >= 64 ? 0 : (int64_t)((uint64_t)a << b);
            case TOKEN_SHR:
                if (b < 0) throw Panic{MSG_SHIFT};
                return b >= 64 ? (a < 0 ? -1 : 0) : (a >> b);
            default: return 0;
        }
    }

    Value eval_binary(const ASTExpr *e) {
        TokenType op = e->binary.op;
        if (op == TOKEN_AND_AND) return make_bool(eval(e->binary.left).i && eval(e->binary.right).i);
        if (op == TOKEN_OR_OR) return make_bool(eval(e->binary.left).i || eval(e->binary.right).i);

        Value a = eval(e->binary.left);
        Value b = eval(e->binary.right);
        switch (op) {
            case TOKEN_EQ_EQ: return make_bool(values_equal(a, b));
            case TOKEN_NOT_EQ: return make_bool(!values_equal(a, b));
            default: break;
        }
        if (a.kind == Value::STR) {
            if (op == TOKEN_PLUS) return make_str(a.s + b.s);
            int c = a.s.compare(b.s);
            switch (op) {
                case TOKEN_LT: return make_bool(c < 0);
                case TOKEN_LE: return make_bool(c <= 0);
                case TOKEN_GT: return make_bool(c > 0);
                case TOKEN_GE: return make_bool(c >= 0);
                default: return Value();
            }
        }
        switch (op) {
            case TOKEN_LT: return make_bool(a.i < b.i);
            case TOKEN_LE: return make_bool(a.i <= b.i);
            case TOKEN_GT: return make_bool(a.i > b.i);
            case TOKEN_GE: return make_bool(a.i >= b.i);
            default: return make_int(arith(op, a.i, b.i));
        }
    }

    Value eval_call(const ASTExpr *e) {
        const CallExpr &c = e->call;
        std::vector<Value> args;
        for (size_t k = 0; k < c.arg_count; k++) args.push_back(eval(c.args[k]));
        switch (c.call_kind) {
            case CALL_USER: return call(c.func_sym->func_decl->func, std::move(args));
            case CALL_LEN: return make_int((int64_t)args[0].s.size());
            case CALL_OS_EXIT: throw ExitRequest{(int)args[0].i};
            default: print_call(c, args); return Value();
        }
    }

    /* Printing */

    static void out(const std::string &s) { std::fwrite(s.data(), 1, s.size(), stdout); }

    uint64_t address_of(const Value *cell) {
        auto it = fake_addresses.find(cell);
        if (it != fake_addresses.end()) return it->second;
        uint64_t a = 0xc000010000ULL + 16 * fake_addresses.size();
        fake_addresses[cell] = a;
        return a;
    }

    void print_value(const Value &v, const TypeNode *t, bool fmt_style, bool top_level) {
        char buf[32];
        switch (t->kind) {
            case TYPE_KIND_INT:
                std::snprintf(buf, sizeof buf, "%lld", (long long)v.i);
                out(buf);
                return;
            case TYPE_KIND_BOOL: out(v.i ? "true" : "false"); return;
            case TYPE_KIND_STRING: out(v.s); return;
            case TYPE_KIND_STRUCT:
                out("{");
                for (size_t k = 0; k < t->field_count; k++) {
                    if (k) out(" ");
                    print_value(*v.fields[k], t->fields[k].type, fmt_style, false);
                }
                out("}");
                return;
            case TYPE_KIND_POINTER:
            case TYPE_KIND_NIL:
                if (fmt_style && !v.p) { out("<nil>"); return; }
                if (fmt_style && top_level && t->base && t->base->kind == TYPE_KIND_STRUCT) {
                    out("&");
                    print_value(*v.p, t->base, fmt_style, false);
                    return;
                }
                std::snprintf(buf, sizeof buf, "0x%llx", (unsigned long long)(v.p ? address_of(v.p.get()) : 0));
                out(buf);
                return;
            default: return;
        }
    }

    /* fmt.Println and println separate every operand with a space; fmt.Print only
     * between two operands that are both non-strings; print never. */
    void print_call(const CallExpr &c, const std::vector<Value> &args) {
        bool fmt_style = c.call_kind == CALL_FMT_PRINT || c.call_kind == CALL_FMT_PRINTLN;
        bool newline = c.call_kind == CALL_PRINTLN || c.call_kind == CALL_FMT_PRINTLN;
        for (size_t k = 0; k < args.size(); k++) {
            const TypeNode *t = c.args[k]->inferred_type;
            if (k > 0) {
                bool space = newline;
                if (c.call_kind == CALL_FMT_PRINT)
                    space = t->kind != TYPE_KIND_STRING && c.args[k - 1]->inferred_type->kind != TYPE_KIND_STRING;
                if (space) out(" ");
            }
            print_value(args[k], t, fmt_style, true);
        }
        if (newline) out("\n");
    }

    /* Statements */

    void exec_var_spec(const VarSpec &v) {
        if (v.is_const) return; /* constants were folded by the type checker */
        std::vector<Value> vals;
        for (size_t k = 0; k < v.value_count; k++) vals.push_back(eval(v.values[k]));
        for (size_t k = 0; k < v.name_count; k++) {
            const Symbol *s = v.syms ? v.syms[k] : nullptr;
            if (!s) continue;
            define(s, k < vals.size() ? vals[k] : zero(s->type));
        }
    }

    static bool is_blank(const ASTExpr *e) {
        return e->kind == EXPR_IDENT && e->ident_name && std::strcmp(e->ident_name, "_") == 0;
    }

    Flow exec(const ASTStmt *s) {
        if (!s) return Flow::Normal;
        switch (s->kind) {
            case STMT_BLOCK:
                for (size_t k = 0; k < s->block.count; k++) {
                    Flow f = exec(s->block.stmts[k]);
                    if (f != Flow::Normal) return f;
                }
                return Flow::Normal;

            case STMT_EXPR:
                eval(s->expr_stmt);
                return Flow::Normal;

            case STMT_VAR_DECL:
                exec_var_spec(s->var_decl);
                return Flow::Normal;

            case STMT_SHORT_VAR_DECL: {
                const ShortVarDeclStmt &d = s->short_var_decl;
                std::vector<Value> vals;
                for (size_t k = 0; k < d.value_count; k++) vals.push_back(eval(d.values[k]));
                for (size_t k = 0; k < d.name_count; k++) {
                    const Symbol *sym = d.syms[k];
                    if (!sym) continue;
                    if (d.is_new[k]) define(sym, vals[k]);
                    else store(lookup(sym), vals[k]);
                }
                return Flow::Normal;
            }

            case STMT_ASSIGN: {
                const AssignStmt &a = s->assign;
                if (a.op != TOKEN_ASSIGN) {          /* x op= e */
                    Value r = eval(a.rhs[0]);
                    Cell c = lvalue(a.lhs[0]);
                    if (c->kind == Value::STR) c->s += r.s;
                    else c->i = arith(a.op, c->i, r.i);
                    return Flow::Normal;
                }
                /* Every right-hand side is evaluated before anything is assigned. */
                std::vector<Value> vals;
                for (size_t k = 0; k < a.rhs_count; k++) vals.push_back(eval(a.rhs[k]));
                for (size_t k = 0; k < a.lhs_count; k++) {
                    if (is_blank(a.lhs[k])) continue;
                    store(lvalue(a.lhs[k]), vals[k]);
                }
                return Flow::Normal;
            }

            case STMT_INC_DEC: {
                Cell c = lvalue(s->inc_dec.target);
                c->i = s->inc_dec.op == TOKEN_INC ? wrap_add(c->i, 1) : wrap_sub(c->i, 1);
                return Flow::Normal;
            }

            case STMT_RETURN:
                ret_value = s->ret.value ? eval(s->ret.value) : Value();
                return Flow::Return;

            case STMT_IF:
                if (eval(s->if_stmt.cond).i) return exec(s->if_stmt.then_branch);
                return exec(s->if_stmt.else_branch);

            case STMT_FOR: {
                const ForStmt &f = s->for_stmt;
                exec(f.init);
                for (;;) {
                    if (f.cond && !eval(f.cond).i) break;
                    Flow fl = exec(f.body);
                    if (fl == Flow::Break) break;
                    if (fl == Flow::Return) return fl;
                    exec(f.post);
                }
                return Flow::Normal;
            }

            case STMT_BREAK: return Flow::Break;
            case STMT_CONTINUE: return Flow::Continue;
        }
        return Flow::Normal;
    }
};

} // namespace

int interpret_program(const ASTProgram *prog) {
    Interpreter in(prog);
    return in.run();
}

} // namespace minigo
