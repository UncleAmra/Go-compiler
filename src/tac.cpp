/* Lowering from the type-checked AST to three-address code (TAC).
 *
 * Storage of variables:
 *   - scalar locals whose address is never taken live in IR variables (later SSA values);
 *   - scalar locals whose address is taken ("&x") live in a heap cell; the IR variable
 *     holds the cell's address and every access is a LOAD/STORE (escape to the heap);
 *   - struct values always live in memory; an IR value of struct type is the address of
 *     the storage, and value semantics are kept by copying (MEMCPY) on assignment,
 *     declaration, argument passing and return;
 *   - globals live in the data section and are accessed through their label.
 */
#include "minigo/tac.h"
#include "minigo/typecheck.h"
#include <sstream>
#include <map>
#include <cstring>

namespace minigo {

const char *tac_op_name(TACOp op) {
    switch (op) {
        case TACOp::ASSIGN:           return "=";
        case TACOp::ADD:              return "+";
        case TACOp::SUB:              return "-";
        case TACOp::MUL:              return "*";
        case TACOp::DIV:              return "/";
        case TACOp::MOD:              return "%";
        case TACOp::BIT_AND:          return "&";
        case TACOp::BIT_OR:           return "|";
        case TACOp::BIT_XOR:          return "^";
        case TACOp::SHL:              return "<<";
        case TACOp::SHR:              return ">>";
        case TACOp::NEG:              return "neg";
        case TACOp::NOT:              return "not";
        case TACOp::BIT_NOT:          return "bitnot";
        case TACOp::EQ:               return "==";
        case TACOp::NE:               return "!=";
        case TACOp::LT:               return "<";
        case TACOp::LE:               return "<=";
        case TACOp::GT:               return ">";
        case TACOp::GE:               return ">=";
        case TACOp::LABEL:            return "label";
        case TACOp::JUMP:             return "jmp";
        case TACOp::JUMP_IF_ZERO:     return "ifz";
        case TACOp::JUMP_IF_NOT_ZERO: return "ifnz";
        case TACOp::CALL:             return "call";
        case TACOp::PRINT:            return "print";
        case TACOp::RET:              return "ret";
        case TACOp::PARAM:            return "param";
        case TACOp::LOAD:             return "load";
        case TACOp::STORE:            return "store";
        case TACOp::ALLOC:            return "alloc";
        case TACOp::MEMCPY:           return "memcpy";
    }
    return "?";
}

std::string quote_string(const std::string &bytes) {
    std::string out = "\"";
    for (unsigned char c : bytes) {
        if (c == '\n') out += "\\n";
        else if (c == '\t') out += "\\t";
        else if (c == '"') out += "\\\"";
        else if (c == '\\') out += "\\\\";
        else if (c < 32 || c >= 127) {
            char buf[8];
            snprintf(buf, sizeof(buf), "\\x%02x", c);
            out += buf;
        } else out += (char)c;
    }
    return out + "\"";
}

std::string TACOperand::to_string() const {
    switch (kind) {
        case TACOperandKind::NONE:      return "";
        case TACOperandKind::CONST_INT: return std::to_string(int_val);
        case TACOperandKind::VAR:
        case TACOperandKind::TEMP:
        case TACOperandKind::LABEL:     return name;
        case TACOperandKind::STRING:    return "&" + name;
        case TACOperandKind::GLOBAL:    return "&" + name;
    }
    return "";
}

bool TACOperand::operator==(const TACOperand &other) const {
    if (kind != other.kind) return false;
    if (kind == TACOperandKind::CONST_INT) return int_val == other.int_val;
    return name == other.name;
}

static std::string mem_ref(const TACOperand &base, int64_t off) {
    std::string s = "[" + base.to_string();
    if (off) s += " + " + std::to_string(off);
    return s + "]";
}

std::string TACInstr::to_string() const {
    std::ostringstream o;
    switch (op) {
        case TACOp::LABEL:
            o << dest.to_string() << ":";
            break;
        case TACOp::ASSIGN:
            o << "    " << dest.to_string() << " = " << src1.to_string();
            break;
        case TACOp::NEG:
            o << "    " << dest.to_string() << " = -" << src1.to_string();
            break;
        case TACOp::NOT:
            o << "    " << dest.to_string() << " = !" << src1.to_string();
            break;
        case TACOp::BIT_NOT:
            o << "    " << dest.to_string() << " = ^" << src1.to_string();
            break;
        case TACOp::JUMP:
            o << "    jmp " << dest.to_string();
            break;
        case TACOp::JUMP_IF_ZERO:
            o << "    ifz " << src1.to_string() << " goto " << dest.to_string();
            break;
        case TACOp::JUMP_IF_NOT_ZERO:
            o << "    ifnz " << src1.to_string() << " goto " << dest.to_string();
            break;
        case TACOp::CALL:
            o << "    ";
            if (!dest.is_none()) o << dest.to_string() << " = ";
            o << "call " << (runtime_call ? "@" : "") << callee << "(";
            for (size_t i = 0; i < args.size(); ++i) {
                if (i) o << ", ";
                o << args[i].to_string();
            }
            o << ")";
            break;
        case TACOp::PRINT: {
            const char *k = "int";
            switch (print_kind) {
                case PrintKind::INT: k = "int"; break;
                case PrintKind::BOOL: k = "bool"; break;
                case PrintKind::STRING: k = "string"; break;
                case PrintKind::POINTER: k = "ptr"; break;
                case PrintKind::POINTER_RAW: k = "rawptr"; break;
            }
            o << "    print." << k << " " << src1.to_string();
            break;
        }
        case TACOp::RET:
            o << "    ret";
            if (!src1.is_none()) o << " " << src1.to_string();
            break;
        case TACOp::PARAM:
            o << "    param " << dest.to_string();
            break;
        case TACOp::LOAD:
            o << "    " << dest.to_string() << " = load " << mem_ref(src1, imm);
            break;
        case TACOp::STORE:
            o << "    store " << mem_ref(src1, imm) << " = " << src2.to_string();
            break;
        case TACOp::ALLOC:
            o << "    " << dest.to_string() << " = alloc " << imm;
            break;
        case TACOp::MEMCPY:
            o << "    memcpy " << mem_ref(src1, 0) << " <- " << mem_ref(src2, 0) << ", " << imm;
            break;
        default:
            o << "    " << dest.to_string() << " = " << src1.to_string() << " " << tac_op_name(op) << " "
              << src2.to_string();
            break;
    }
    return o.str();
}

bool TACInstr::has_side_effect() const {
    switch (op) {
        case TACOp::CALL:
        case TACOp::PRINT:
        case TACOp::RET:
        case TACOp::PARAM:
        case TACOp::STORE:
        case TACOp::MEMCPY:
        case TACOp::LABEL:
        case TACOp::JUMP:
        case TACOp::JUMP_IF_ZERO:
        case TACOp::JUMP_IF_NOT_ZERO:
            return true;
        case TACOp::DIV:
        case TACOp::MOD:  /* may panic: division by zero */
            return !(src2.is_const() && src2.int_val != 0);
        case TACOp::SHL:
        case TACOp::SHR:  /* may panic: negative shift count */
            return !(src2.is_const() && src2.int_val >= 0);
        default:
            return false;
    }
}

std::string TACFunc::to_string() const {
    std::ostringstream o;
    o << "func " << name << "(";
    for (size_t i = 0; i < params.size(); ++i) {
        if (i) o << ", ";
        o << params[i];
    }
    o << "):\n";
    for (const auto &ins : instrs) o << ins.to_string() << "\n";
    return o.str();
}

std::string TACProgram::to_string() const {
    std::ostringstream o;
    for (const auto &g : globals) {
        o << "global " << g.label << " (" << g.source_name << "), " << g.size << " bytes\n";
    }
    for (const auto &s : strings) {
        o << "string " << s.label << " = " << quote_string(s.bytes) << "\n";
    }
    if (!globals.empty() || !strings.empty()) o << "\n";
    for (const auto &fn : funcs) o << fn.to_string() << "\n";
    return o.str();
}

void TACProgram::dump(std::ostream &os) const {
    os << to_string();
}

namespace {

struct Addr {
    TACOperand base;
    int64_t off = 0;
};

bool is_struct(const TypeNode *t) { return t && t->kind == TYPE_KIND_STRUCT; }
int64_t size_of(const TypeNode *t) {
    if (is_struct(t)) return t->size > 0 ? t->size : 8;
    return 8;
}

class Lowering {
public:
    TACProgram &prog;
    TACFunc func;
    int temp_counter = 0;
    int label_counter = 0;
    std::map<const Symbol *, std::string> sym_names;
    std::map<std::string, int> name_uses;
    std::vector<std::pair<std::string, std::string>> loops; /* (continue label, break label) */
    std::map<std::string, std::string> &string_labels;

    Lowering(TACProgram &p, std::map<std::string, std::string> &sl) : prog(p), string_labels(sl) {}

    /* ---------------- helpers ---------------- */

    TACOperand new_temp() { return TACOperand::make_temp("t" + std::to_string(temp_counter++)); }

    std::string new_label(const char *prefix) {
        return std::string(prefix) + "_" + std::to_string(label_counter++);
    }

    void emit(const TACInstr &ins) { func.instrs.push_back(ins); }

    void emit_label(const std::string &l) {
        TACInstr i; i.op = TACOp::LABEL; i.dest = TACOperand::make_label(l); emit(i);
    }
    void emit_jump(const std::string &l) {
        TACInstr i; i.op = TACOp::JUMP; i.dest = TACOperand::make_label(l); emit(i);
    }
    void emit_branch(TACOp op, const TACOperand &c, const std::string &l) {
        TACInstr i; i.op = op; i.src1 = c; i.dest = TACOperand::make_label(l); emit(i);
    }
    void emit_assign(const TACOperand &d, const TACOperand &s) {
        TACInstr i; i.op = TACOp::ASSIGN; i.dest = d; i.src1 = s; emit(i);
    }
    TACOperand emit_binary(TACOp op, const TACOperand &a, const TACOperand &b) {
        TACOperand t = new_temp();
        TACInstr i; i.op = op; i.dest = t; i.src1 = a; i.src2 = b; emit(i);
        return t;
    }
    TACOperand emit_unary(TACOp op, const TACOperand &a) {
        TACOperand t = new_temp();
        TACInstr i; i.op = op; i.dest = t; i.src1 = a; emit(i);
        return t;
    }
    TACOperand emit_load(const TACOperand &base, int64_t off) {
        TACOperand t = new_temp();
        TACInstr i; i.op = TACOp::LOAD; i.dest = t; i.src1 = base; i.imm = off; emit(i);
        return t;
    }
    void emit_store(const TACOperand &base, int64_t off, const TACOperand &v) {
        TACInstr i; i.op = TACOp::STORE; i.src1 = base; i.src2 = v; i.imm = off; emit(i);
    }
    TACOperand emit_alloc(int64_t size, const TACOperand &dest) {
        TACInstr i; i.op = TACOp::ALLOC; i.dest = dest; i.imm = size; emit(i);
        return dest;
    }
    void emit_memcpy(const TACOperand &dst, const TACOperand &src, int64_t size) {
        TACInstr i; i.op = TACOp::MEMCPY; i.src1 = dst; i.src2 = src; i.imm = size; emit(i);
    }
    TACOperand emit_runtime_call(const char *name, std::vector<TACOperand> args, bool has_result) {
        TACInstr i;
        i.op = TACOp::CALL;
        i.callee = name;
        i.runtime_call = true;
        i.args = std::move(args);
        if (has_result) i.dest = new_temp();
        emit(i);
        return i.dest;
    }
    void emit_print(const TACOperand &v, PrintKind k) {
        TACInstr i; i.op = TACOp::PRINT; i.src1 = v; i.print_kind = k; emit(i);
    }

    TACOperand string_const(const std::string &bytes) {
        auto it = string_labels.find(bytes);
        if (it != string_labels.end()) return TACOperand::make_string(it->second);
        std::string label = ".LS" + std::to_string(prog.strings.size());
        prog.strings.push_back({label, bytes});
        string_labels[bytes] = label;
        return TACOperand::make_string(label);
    }

    void print_text(const char *s) { emit_print(string_const(s), PrintKind::STRING); }

    /* Address of a pointer-sized value, offset folded into a new temp if needed. */
    TACOperand addr_value(const Addr &a) {
        if (a.off == 0) return a.base;
        return emit_binary(TACOp::ADD, a.base, TACOperand::make_int(a.off));
    }

    /* ---------------- variables ---------------- */

    static std::string global_label(const Symbol *s) { return std::string("G_") + s->name; }

    bool in_memory_scalar(const Symbol *s) const {
        return !is_struct(s->type) && s->address_taken;
    }

    std::string ir_name(const Symbol *s) {
        auto it = sym_names.find(s);
        if (it != sym_names.end()) return it->second;
        int n = name_uses[s->name]++;
        std::string name = n == 0 ? std::string(s->name) : std::string(s->name) + "." + std::to_string(n);
        sym_names[s] = name;
        return name;
    }

    /* The address where a variable lives (globals, struct storage, heap cells). */
    Addr var_addr(const Symbol *s) {
        Addr a;
        if (s->is_global) a.base = TACOperand::make_global(global_label(s));
        else a.base = TACOperand::make_var(ir_name(s));
        return a;
    }

    /* Creates the storage of a newly declared variable and stores its initial value
     * (value may be NONE for the zero value). */
    void define_var(const Symbol *s, const TACOperand &value) {
        if (!s) return;
        if (s->is_global) {
            Addr a = var_addr(s);
            if (value.is_none()) return; /* .bss is already zero */
            if (is_struct(s->type)) emit_memcpy(a.base, value, size_of(s->type));
            else emit_store(a.base, 0, value);
            return;
        }
        TACOperand v = TACOperand::make_var(ir_name(s));
        if (is_struct(s->type)) {
            emit_alloc(size_of(s->type), v);
            if (!value.is_none()) emit_memcpy(v, value, size_of(s->type));
        } else if (in_memory_scalar(s)) {
            emit_alloc(8, v);
            emit_store(v, 0, value.is_none() ? TACOperand::make_int(0) : value);
        } else {
            emit_assign(v, value.is_none() ? TACOperand::make_int(0) : value);
        }
    }

    /* ---------------- expressions ---------------- */

    /* Address of an addressable expression (or of any struct-valued expression). */
    Addr lower_addr(const ASTExpr *e) {
        switch (e->kind) {
            case EXPR_IDENT:
                return var_addr(e->sym);
            case EXPR_SELECTOR: {
                const SelectorExpr &s = e->selector;
                Addr a;
                if (s.through_pointer) {
                    a.base = lower_expr(s.target);
                    a.off = 0;
                } else {
                    a = lower_addr(s.target);
                }
                a.off += s.field->offset;
                return a;
            }
            case EXPR_UNARY:
                if (e->unary.op == TOKEN_STAR) {
                    Addr a;
                    a.base = lower_expr(e->unary.operand);
                    return a;
                }
                break;
            default:
                break;
        }
        Addr a; /* struct-valued temporary (e.g. call result): its value is its address */
        a.base = lower_expr(e);
        return a;
    }

    /* Reads a value of type t stored at address a. Structs are not loaded: their
     * value is their address. */
    TACOperand read_at(const Addr &a, const TypeNode *t) {
        if (is_struct(t)) return addr_value(a);
        return emit_load(a.base, a.off);
    }

    TACOperand lower_expr(const ASTExpr *e) {
        switch (e->kind) {
            case EXPR_INT_LIT:
                return TACOperand::make_int(e->int_val);

            case EXPR_STRING_LIT:
                return string_const(std::string(e->str_val, e->str_len));

            case EXPR_IDENT: {
                const Symbol *s = e->sym;
                if (s->kind == SYM_CONST) {
                    if (s->type && s->type->kind == TYPE_KIND_STRING) {
                        return string_const(std::string(s->const_str ? s->const_str : "", s->const_str_len));
                    }
                    return TACOperand::make_int(s->const_int);
                }
                if (s->is_global) return read_at(var_addr(s), s->type);
                if (is_struct(s->type)) return TACOperand::make_var(ir_name(s));
                if (in_memory_scalar(s)) return emit_load(TACOperand::make_var(ir_name(s)), 0);
                return TACOperand::make_var(ir_name(s));
            }

            case EXPR_SELECTOR:
                return read_at(lower_addr(e), e->inferred_type);

            case EXPR_NEW: {
                TACOperand t = new_temp();
                return emit_alloc(size_of(e->new_type), t);
            }

            case EXPR_UNARY: {
                switch (e->unary.op) {
                    case TOKEN_MINUS:       return emit_unary(TACOp::NEG, lower_expr(e->unary.operand));
                    case TOKEN_PLUS:        return lower_expr(e->unary.operand);
                    case TOKEN_CARET:       return emit_unary(TACOp::BIT_NOT, lower_expr(e->unary.operand));
                    case TOKEN_EXCLAMATION: return emit_unary(TACOp::NOT, lower_expr(e->unary.operand));
                    case TOKEN_AMP:         return addr_value(lower_addr(e->unary.operand));
                    case TOKEN_STAR:        return read_at(lower_addr(e), e->inferred_type);
                    default: break;
                }
                break;
            }

            case EXPR_BINARY:
                return lower_binary(e);

            case EXPR_CALL:
                return lower_call(e);
        }
        return TACOperand::make_int(0);
    }

    TACOperand lower_binary(const ASTExpr *e) {
        TokenType op = e->binary.op;

        /* Short-circuit evaluation */
        if (op == TOKEN_AND_AND || op == TOKEN_OR_OR) {
            TACOperand result = new_temp();
            std::string end = new_label(op == TOKEN_AND_AND ? "L_and_end" : "L_or_end");
            emit_assign(result, lower_expr(e->binary.left));
            emit_branch(op == TOKEN_AND_AND ? TACOp::JUMP_IF_ZERO : TACOp::JUMP_IF_NOT_ZERO, result, end);
            emit_assign(result, lower_expr(e->binary.right));
            emit_label(end);
            return result;
        }

        const TypeNode *lt = e->binary.left->inferred_type;
        TACOperand a = lower_expr(e->binary.left);
        TACOperand b = lower_expr(e->binary.right);

        if (lt && lt->kind == TYPE_KIND_STRING) {
            if (op == TOKEN_PLUS) return emit_runtime_call("minigo_strcat", {a, b}, true);
            TACOperand c = emit_runtime_call("minigo_strcmp", {a, b}, true);
            a = c;
            b = TACOperand::make_int(0);
        }

        TACOp top = TACOp::ADD;
        switch (op) {
            case TOKEN_PLUS:    top = TACOp::ADD; break;
            case TOKEN_MINUS:   top = TACOp::SUB; break;
            case TOKEN_STAR:    top = TACOp::MUL; break;
            case TOKEN_SLASH:   top = TACOp::DIV; break;
            case TOKEN_PERCENT: top = TACOp::MOD; break;
            case TOKEN_AMP:     top = TACOp::BIT_AND; break;
            case TOKEN_PIPE:    top = TACOp::BIT_OR; break;
            case TOKEN_CARET:   top = TACOp::BIT_XOR; break;
            case TOKEN_SHL:     top = TACOp::SHL; break;
            case TOKEN_SHR:     top = TACOp::SHR; break;
            case TOKEN_EQ_EQ:   top = TACOp::EQ; break;
            case TOKEN_NOT_EQ:  top = TACOp::NE; break;
            case TOKEN_LT:      top = TACOp::LT; break;
            case TOKEN_LE:      top = TACOp::LE; break;
            case TOKEN_GT:      top = TACOp::GT; break;
            case TOKEN_GE:      top = TACOp::GE; break;
            default: break;
        }
        return emit_binary(top, a, b);
    }

    /* A fresh copy of a struct value (for passing and returning by value). */
    TACOperand copy_struct(const TACOperand &src, const TypeNode *t) {
        TACOperand dst = emit_alloc(size_of(t), new_temp());
        emit_memcpy(dst, src, size_of(t));
        return dst;
    }

    /* Prints one value the way fmt (fmt_style) or the println builtin does. */
    void print_value(const TACOperand &v, const TypeNode *t, bool fmt_style, bool top_level) {
        switch (t->kind) {
            case TYPE_KIND_INT:    emit_print(v, PrintKind::INT); return;
            case TYPE_KIND_BOOL:   emit_print(v, PrintKind::BOOL); return;
            case TYPE_KIND_STRING: emit_print(v, PrintKind::STRING); return;
            case TYPE_KIND_STRUCT:
                print_text("{");
                for (size_t i = 0; i < t->field_count; i++) {
                    const FieldDef &f = t->fields[i];
                    if (i) print_text(" ");
                    Addr a; a.base = v; a.off = f.offset;
                    print_value(read_at(a, f.type), f.type, fmt_style, false);
                }
                print_text("}");
                return;
            case TYPE_KIND_POINTER:
                if (fmt_style && top_level && is_struct(t->base)) {
                    /* fmt prints a pointer to a struct as &{...} */
                    std::string lnil = new_label("L_pnil");
                    std::string lend = new_label("L_pend");
                    emit_branch(TACOp::JUMP_IF_ZERO, v, lnil);
                    print_text("&");
                    print_value(v, t->base, fmt_style, false);
                    emit_jump(lend);
                    emit_label(lnil);
                    print_text("<nil>");
                    emit_label(lend);
                    return;
                }
                emit_print(v, fmt_style ? PrintKind::POINTER : PrintKind::POINTER_RAW);
                return;
            default:
                return;
        }
    }

    void lower_print_call(const ASTExpr *e) {
        const CallExpr &c = e->call;
        bool fmt_style = c.call_kind == CALL_FMT_PRINT || c.call_kind == CALL_FMT_PRINTLN;
        bool newline = c.call_kind == CALL_PRINTLN || c.call_kind == CALL_FMT_PRINTLN;

        /* Evaluate all arguments first, then print them. */
        std::vector<TACOperand> vals;
        for (size_t i = 0; i < c.arg_count; i++) vals.push_back(lower_expr(c.args[i]));

        for (size_t i = 0; i < c.arg_count; i++) {
            const TypeNode *t = c.args[i]->inferred_type;
            if (i > 0) {
                bool space = false;
                if (newline) space = true; /* println and fmt.Println always separate */
                else if (c.call_kind == CALL_FMT_PRINT) {
                    const TypeNode *pt = c.args[i - 1]->inferred_type;
                    space = t->kind != TYPE_KIND_STRING && pt->kind != TYPE_KIND_STRING;
                }
                if (space) print_text(" ");
            }
            print_value(vals[i], t, fmt_style, true);
        }
        if (newline) print_text("\n");
    }

    TACOperand lower_call(const ASTExpr *e) {
        const CallExpr &c = e->call;
        switch (c.call_kind) {
            case CALL_PRINT:
            case CALL_PRINTLN:
            case CALL_FMT_PRINT:
            case CALL_FMT_PRINTLN:
                lower_print_call(e);
                return TACOperand::make_none();
            case CALL_LEN:
                return emit_runtime_call("minigo_strlen", {lower_expr(c.args[0])}, true);
            case CALL_OS_EXIT:
                emit_runtime_call("minigo_exit", {lower_expr(c.args[0])}, false);
                return TACOperand::make_none();
            case CALL_USER:
                break;
        }

        const FuncDecl &fd = c.func_sym->func_decl->func;
        std::vector<TACOperand> args;
        for (size_t i = 0; i < c.arg_count; i++) {
            TACOperand v = lower_expr(c.args[i]);
            if (is_struct(fd.params[i].type)) v = copy_struct(v, fd.params[i].type);
            args.push_back(v);
        }
        TACInstr ins;
        ins.op = TACOp::CALL;
        ins.callee = fd.name;
        ins.args = args;
        if (fd.return_type && fd.return_type->kind != TYPE_KIND_VOID) ins.dest = new_temp();
        emit(ins);
        return ins.dest;
    }

    /* ---------------- statements ---------------- */

    /* Stores v into the location denoted by the assignable expression target. */
    void assign_to(const ASTExpr *target, const TACOperand &v) {
        if (target->kind == EXPR_IDENT && !target->sym) return; /* blank identifier _ */
        const TypeNode *t = target->inferred_type;
        if (target->kind == EXPR_IDENT) {
            const Symbol *s = target->sym;
            if (!s->is_global && !is_struct(s->type) && !in_memory_scalar(s)) {
                emit_assign(TACOperand::make_var(ir_name(s)), v);
                return;
            }
        }
        Addr a = lower_addr(target);
        if (is_struct(t)) emit_memcpy(addr_value(a), v, size_of(t));
        else emit_store(a.base, a.off, v);
    }

    /* Value that stays valid while other assignments of the same statement run. */
    TACOperand snapshot(const TACOperand &v, const TypeNode *t) {
        if (is_struct(t)) return copy_struct(v, t);
        if (v.is_var()) {
            TACOperand tmp = new_temp();
            emit_assign(tmp, v);
            return tmp;
        }
        return v;
    }

    static TACOp compound_op(TokenType t) {
        switch (t) {
            case TOKEN_PLUS_ASSIGN:    return TACOp::ADD;
            case TOKEN_MINUS_ASSIGN:   return TACOp::SUB;
            case TOKEN_STAR_ASSIGN:    return TACOp::MUL;
            case TOKEN_SLASH_ASSIGN:   return TACOp::DIV;
            case TOKEN_PERCENT_ASSIGN: return TACOp::MOD;
            default:                   return TACOp::ADD;
        }
    }

    /* x op= y: the location of x is computed once. */
    void lower_compound(const ASTExpr *target, TACOp op, const TACOperand &rhs, bool is_string) {
        if (target->kind == EXPR_IDENT) {
            const Symbol *s = target->sym;
            if (!s->is_global && !in_memory_scalar(s)) {
                TACOperand var = TACOperand::make_var(ir_name(s));
                TACOperand r = is_string ? emit_runtime_call("minigo_strcat", {var, rhs}, true)
                                         : emit_binary(op, var, rhs);
                emit_assign(var, r);
                return;
            }
        }
        Addr a = lower_addr(target);
        TACOperand old = emit_load(a.base, a.off);
        TACOperand r = is_string ? emit_runtime_call("minigo_strcat", {old, rhs}, true)
                                 : emit_binary(op, old, rhs);
        emit_store(a.base, a.off, r);
    }

    void lower_var_spec(const VarSpec &v) {
        if (v.is_const) return; /* constants are substituted at their uses */
        std::vector<TACOperand> vals;
        for (size_t i = 0; i < v.value_count; i++) {
            TACOperand val = lower_expr(v.values[i]);
            if (v.value_count > 1) val = snapshot(val, v.values[i]->inferred_type);
            vals.push_back(val);
        }
        for (size_t i = 0; i < v.name_count; i++) {
            if (!v.syms[i]) continue;
            define_var(v.syms[i], i < vals.size() ? vals[i] : TACOperand::make_none());
        }
    }

    void lower_stmt(const ASTStmt *s) {
        if (!s) return;
        switch (s->kind) {
            case STMT_BLOCK:
                for (size_t i = 0; i < s->block.count; i++) lower_stmt(s->block.stmts[i]);
                break;

            case STMT_EXPR:
                lower_expr(s->expr_stmt);
                break;

            case STMT_VAR_DECL:
                lower_var_spec(s->var_decl);
                break;

            case STMT_SHORT_VAR_DECL: {
                const ShortVarDeclStmt &d = s->short_var_decl;
                std::vector<TACOperand> vals;
                for (size_t i = 0; i < d.value_count; i++) {
                    TACOperand val = lower_expr(d.values[i]);
                    if (d.value_count > 1) val = snapshot(val, d.values[i]->inferred_type);
                    vals.push_back(val);
                }
                for (size_t i = 0; i < d.name_count; i++) {
                    const Symbol *sym = d.syms[i];
                    if (!sym) continue;
                    if (d.is_new[i]) {
                        define_var(sym, vals[i]);
                    } else {
                        ASTExpr fake;
                        memset(&fake, 0, sizeof(fake));
                        fake.kind = EXPR_IDENT;
                        fake.sym = const_cast<Symbol *>(sym);
                        fake.ident_name = sym->name;
                        fake.inferred_type = sym->type;
                        assign_to(&fake, vals[i]);
                    }
                }
                break;
            }

            case STMT_ASSIGN: {
                const AssignStmt &a = s->assign;
                if (a.op != TOKEN_ASSIGN) {
                    const TypeNode *t = a.lhs[0]->inferred_type;
                    bool is_string = t && t->kind == TYPE_KIND_STRING;
                    TACOperand rhs = lower_expr(a.rhs[0]);
                    lower_compound(a.lhs[0], compound_op(a.op), rhs, is_string);
                    break;
                }
                if (a.lhs_count == 1) {
                    assign_to(a.lhs[0], lower_expr(a.rhs[0]));
                    break;
                }
                /* Parallel assignment: evaluate every right-hand side first. */
                std::vector<TACOperand> vals;
                for (size_t i = 0; i < a.rhs_count; i++) {
                    vals.push_back(snapshot(lower_expr(a.rhs[i]), a.rhs[i]->inferred_type));
                }
                for (size_t i = 0; i < a.lhs_count; i++) assign_to(a.lhs[i], vals[i]);
                break;
            }

            case STMT_INC_DEC:
                lower_compound(s->inc_dec.target, s->inc_dec.op == TOKEN_INC ? TACOp::ADD : TACOp::SUB,
                               TACOperand::make_int(1), false);
                break;

            case STMT_RETURN: {
                TACInstr ins;
                ins.op = TACOp::RET;
                if (s->ret.value) {
                    TACOperand v = lower_expr(s->ret.value);
                    if (is_struct(s->ret.value->inferred_type)) v = copy_struct(v, s->ret.value->inferred_type);
                    ins.src1 = v;
                }
                emit(ins);
                break;
            }

            case STMT_IF: {
                std::string else_l = new_label("L_else");
                std::string end_l = new_label("L_endif");
                TACOperand c = lower_expr(s->if_stmt.cond);
                emit_branch(TACOp::JUMP_IF_ZERO, c, else_l);
                lower_stmt(s->if_stmt.then_branch);
                emit_jump(end_l);
                emit_label(else_l);
                if (s->if_stmt.else_branch) lower_stmt(s->if_stmt.else_branch);
                emit_label(end_l);
                break;
            }

            case STMT_FOR: {
                std::string cond_l = new_label("L_for_cond");
                std::string post_l = new_label("L_for_post");
                std::string end_l = new_label("L_for_end");
                if (s->for_stmt.init) lower_stmt(s->for_stmt.init);
                emit_label(cond_l);
                if (s->for_stmt.cond) {
                    TACOperand c = lower_expr(s->for_stmt.cond);
                    emit_branch(TACOp::JUMP_IF_ZERO, c, end_l);
                }
                loops.push_back({post_l, end_l});
                lower_stmt(s->for_stmt.body);
                loops.pop_back();
                emit_label(post_l);
                if (s->for_stmt.post) lower_stmt(s->for_stmt.post);
                emit_jump(cond_l);
                emit_label(end_l);
                break;
            }

            case STMT_BREAK:
                emit_jump(loops.back().second);
                break;

            case STMT_CONTINUE:
                emit_jump(loops.back().first);
                break;
        }
    }

    void lower_function(const ASTDecl *d, const ASTProgram *ast) {
        const FuncDecl &fd = d->func;
        func.name = fd.name;

        std::vector<std::pair<const Symbol *, std::string>> cells;
        for (size_t i = 0; i < fd.param_count; i++) {
            const Symbol *s = fd.param_syms[i];
            std::string pname;
            if (!s) {
                pname = "_p" + std::to_string(i);
            } else if (in_memory_scalar(s)) {
                pname = std::string(s->name) + ".in";
                cells.push_back({s, pname});
            } else {
                pname = ir_name(s);
            }
            func.params.push_back(pname);
            TACInstr p;
            p.op = TACOp::PARAM;
            p.dest = TACOperand::make_var(pname);
            emit(p);
        }
        /* Parameters whose address is taken are moved into heap cells. */
        for (auto &c : cells) define_var(c.first, TACOperand::make_var(c.second));

        /* Global variable initializers run at the start of main. */
        if (strcmp(fd.name, "main") == 0) {
            for (size_t i = 0; i < ast->decl_count; i++) {
                const ASTDecl *g = ast->decls[i];
                if (g->kind == DECL_VAR) lower_var_spec(g->var);
            }
        }

        lower_stmt(fd.body);

        if (func.instrs.empty() || func.instrs.back().op != TACOp::RET) {
            TACInstr r;
            r.op = TACOp::RET;
            emit(r);
        }
    }
};

} // anonymous namespace

TACProgram lower_ast_to_tac(const ASTProgram *ast) {
    TACProgram prog;
    if (!ast) return prog;
    std::map<std::string, std::string> string_labels;

    for (size_t i = 0; i < ast->decl_count; i++) {
        const ASTDecl *d = ast->decls[i];
        if (d->kind != DECL_VAR || d->var.is_const) continue;
        for (size_t n = 0; n < d->var.name_count; n++) {
            const Symbol *s = d->var.syms[n];
            if (!s) continue;
            TACGlobal g;
            g.label = std::string("G_") + s->name;
            g.source_name = s->name;
            g.size = size_of(s->type);
            prog.globals.push_back(g);
        }
    }

    for (size_t i = 0; i < ast->decl_count; i++) {
        const ASTDecl *d = ast->decls[i];
        if (d->kind != DECL_FUNC) continue;
        Lowering l(prog, string_labels);
        l.lower_function(d, ast);
        prog.funcs.push_back(l.func);
    }
    return prog;
}

} // namespace minigo
