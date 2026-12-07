/* x86-64 code generation from SSA (AT&T syntax, GNU assembler).
 *
 * 1. Out-of-SSA: phi nodes become copies on the incoming edges. Critical edges
 *    are split first, and the copies of one edge are done as a parallel copy
 *    (through temporaries), so neither the "lost copy" nor the "swap" problem occurs.
 * 2. Every SSA value gets an 8-byte stack slot below %rbp (no register allocation);
 *    instructions are expanded using %rax, %rcx and %rdx as scratch registers.
 * 3. Calls follow the Windows x64 ABI (args in rcx, rdx, r8, r9, then stack; 32-byte
 *    shadow space) or the System V ABI (rdi, rsi, rdx, rcx, r8, r9, then stack).
 * 4. A small runtime (printing, strings, allocation, panics) is emitted as assembly
 *    on top of the C library, so the generated .s file is self-contained.
 */
#include "minigo/codegen_ssa.h"
#include <fstream>
#include <sstream>
#include <map>
#include <set>
#include <vector>
#include <algorithm>

namespace minigo {

namespace {

struct Abi {
    bool win;
    explicit Abi(bool w) : win(w) {}

    int reg_args() const { return win ? 4 : 6; }
    const char *arg(int i) const {
        static const char *w[] = {"%rcx", "%rdx", "%r8", "%r9"};
        static const char *s[] = {"%rdi", "%rsi", "%rdx", "%rcx", "%r8", "%r9"};
        return win ? w[i] : s[i];
    }
    /* Where the caller stores stack argument i (relative to %rsp at the call). */
    int out_stack_arg(int i) const { return win ? 8 * i : 8 * (i - 6); }
    /* Where the callee finds stack argument i (relative to its %rbp). */
    int in_stack_arg(int i) const { return win ? 16 + 8 * i : 16 + 8 * (i - 6); }
    /* Bytes the caller must reserve below %rsp for a call with n arguments. */
    int out_area(int n) const {
        if (win) return 8 * std::max(4, n);
        return 8 * std::max(0, n - 6);
    }
};

std::string sym(const std::string &fn) { return "mg_" + fn; }

std::string block_label(const std::string &fn, int id) {
    return ".Lmg_" + fn + "_B" + std::to_string(id);
}

int block_id_of_label(const std::string &label) {
    if (label.size() > 1 && label[0] == 'B') return std::atoi(label.c_str() + 1);
    return -1;
}

bool fits_imm32(int64_t v) { return v >= INT32_MIN && v <= INT32_MAX; }

bool is_jump(const TACInstr &ins) {
    return ins.op == TACOp::JUMP || ins.op == TACOp::JUMP_IF_ZERO || ins.op == TACOp::JUMP_IF_NOT_ZERO;
}

/* ------------------------------------------------------------------ */
/* Out-of-SSA translation                                              */
/* ------------------------------------------------------------------ */

std::vector<TACInstr> parallel_copy(const std::vector<std::pair<std::string, std::string>> &copies,
                                    int &tmp_counter) {
    std::vector<TACInstr> out;
    auto mk = [](const std::string &d, const std::string &s) {
        TACInstr c;
        c.op = TACOp::ASSIGN;
        c.dest = TACOperand::make_var(d);
        c.src1 = TACOperand::make_var(s);
        return c;
    };
    /* Sequential copies are correct unless some destination is also a source. */
    bool interferes = false;
    for (const auto &d : copies) {
        for (const auto &s : copies) {
            if (d.first == s.second) interferes = true;
        }
    }
    if (!interferes) {
        for (const auto &c : copies) {
            if (c.first != c.second) out.push_back(mk(c.first, c.second));
        }
        return out;
    }
    std::vector<std::string> tmps;
    for (const auto &c : copies) {
        std::string t = "pc." + std::to_string(tmp_counter++);
        tmps.push_back(t);
        out.push_back(mk(t, c.second));
    }
    for (size_t i = 0; i < copies.size(); ++i) out.push_back(mk(copies[i].first, tmps[i]));
    return out;
}

SSAFunc eliminate_phi_nodes(const SSAFunc &src) {
    SSAFunc func = src;
    int next_id = 0;
    for (const auto &b : func.blocks) next_id = std::max(next_id, b.id + 1);
    int tmp_counter = 0;

    /* (pred, succ) -> copies (dest, source) */
    std::map<std::pair<int, int>, std::vector<std::pair<std::string, std::string>>> edges;
    for (const auto &b : func.blocks) {
        for (const auto &phi : b.phis) {
            for (const auto &inc : phi.incoming) edges[{inc.first, b.id}].push_back({phi.dest, inc.second});
        }
    }

    std::vector<SSABlock> split_blocks;
    for (const auto &e : edges) {
        int pred = e.first.first, succ = e.first.second;
        SSABlock *pb = func.get_block(pred);
        if (!pb) continue;
        std::vector<TACInstr> copies = parallel_copy(e.second, tmp_counter);

        if (pb->succs.size() > 1) {
            /* Critical edge: put the copies in a new block on the edge. */
            SSABlock nb;
            nb.id = next_id++;
            nb.label = "B" + std::to_string(nb.id);
            nb.preds = {pred};
            nb.succs = {succ};
            nb.instrs = copies;
            TACInstr j;
            j.op = TACOp::JUMP;
            j.dest = TACOperand::make_label("B" + std::to_string(succ));
            nb.instrs.push_back(j);
            for (auto &ins : pb->instrs) {
                if (is_jump(ins) && block_id_of_label(ins.dest.name) == succ) {
                    ins.dest = TACOperand::make_label(nb.label);
                }
            }
            split_blocks.push_back(nb);
        } else {
            auto pos = pb->instrs.end();
            while (pos != pb->instrs.begin()) {
                auto prev = pos - 1;
                if (is_jump(*prev) || prev->op == TACOp::RET) pos = prev;
                else break;
            }
            pb->instrs.insert(pos, copies.begin(), copies.end());
        }
    }
    for (auto &b : func.blocks) b.phis.clear();
    for (auto &nb : split_blocks) func.blocks.push_back(nb);
    return func;
}

/* ------------------------------------------------------------------ */
/* Function code generation                                            */
/* ------------------------------------------------------------------ */

class FuncGen {
public:
    const SSAFunc &func;
    const CodegenOptions &opts;
    Abi abi;
    std::ostream &out;
    std::map<std::string, int> slots;
    int local_label = 0;
    bool need_nil = false, need_div = false, need_shift = false;

    FuncGen(const SSAFunc &f, const CodegenOptions &o, std::ostream &os)
        : func(f), opts(o), abi(o.is_windows_target), out(os) {}

    std::string fresh_label() { return ".Lmg_" + func.name + "_k" + std::to_string(local_label++); }
    std::string nil_label() const { return ".Lmg_" + func.name + "_nil"; }
    std::string div_label() const { return ".Lmg_" + func.name + "_div0"; }
    std::string shift_label() const { return ".Lmg_" + func.name + "_shift"; }

    void line(const std::string &s) { out << "    " << s << "\n"; }

    std::string slot(const std::string &name) {
        return std::to_string(slots.at(name)) + "(%rbp)";
    }

    void load(const TACOperand &op, const char *reg) {
        switch (op.kind) {
            case TACOperandKind::CONST_INT:
                if (op.int_val == 0) line(std::string("xorl ") + reg32(reg) + ", " + reg32(reg));
                else if (fits_imm32(op.int_val)) line("movq $" + std::to_string(op.int_val) + ", " + reg);
                else line("movabsq $" + std::to_string(op.int_val) + ", " + reg);
                break;
            case TACOperandKind::VAR:
            case TACOperandKind::TEMP:
                out << "    movq " << slot(op.name) << ", " << reg;
                if (opts.verbose_comments) out << "\t# " << op.name;
                out << "\n";
                break;
            case TACOperandKind::STRING:
            case TACOperandKind::GLOBAL:
                line("leaq " + op.name + "(%rip), " + reg);
                break;
            default:
                line(std::string("xorl ") + reg32(reg) + ", " + reg32(reg));
                break;
        }
    }

    static std::string reg32(const char *r) {
        std::string s(r);
        if (s == "%rax") return "%eax";
        if (s == "%rcx") return "%ecx";
        if (s == "%rdx") return "%edx";
        if (s == "%rdi") return "%edi";
        if (s == "%rsi") return "%esi";
        if (s == "%r8") return "%r8d";
        if (s == "%r9") return "%r9d";
        if (s == "%r10") return "%r10d";
        return s;
    }

    void store(const TACOperand &dest, const char *reg) {
        if (!dest.is_variable_or_temp()) return;
        out << "    movq " << reg << ", " << slot(dest.name);
        if (opts.verbose_comments) out << "\t# " << dest.name;
        out << "\n";
    }

    /* Loads an address operand into reg and panics if it is nil. */
    void load_pointer(const TACOperand &op, const char *reg) {
        load(op, reg);
        if (!op.is_address_const()) {
            line(std::string("testq ") + reg + ", " + reg);
            line("je " + nil_label());
            need_nil = true;
        }
    }

    void call(const std::string &target) { line("call " + target); }

    void collect_slots() {
        std::set<std::string> names;
        for (const auto &p : func.ssa_params) names.insert(p);
        for (const auto &b : func.blocks) {
            for (const auto &ins : b.instrs) {
                if (ins.dest.is_variable_or_temp() && ins.op != TACOp::PARAM) names.insert(ins.dest.name);
                if (ins.src1.is_variable_or_temp()) names.insert(ins.src1.name);
                if (ins.src2.is_variable_or_temp()) names.insert(ins.src2.name);
                for (const auto &a : ins.args) {
                    if (a.is_variable_or_temp()) names.insert(a.name);
                }
            }
        }
        int n = 0;
        for (const auto &v : names) slots[v] = -8 * (++n);
    }

    int outgoing_area() const {
        int area = abi.out_area(3); /* runtime helpers take up to 3 arguments */
        for (const auto &b : func.blocks) {
            for (const auto &ins : b.instrs) {
                if (ins.op == TACOp::CALL) area = std::max(area, abi.out_area((int)ins.args.size()));
            }
        }
        return area;
    }

    void emit_arith(const TACInstr &ins, const char *mnemonic) {
        load(ins.src1, "%rax");
        if (ins.src2.is_const() && fits_imm32(ins.src2.int_val)) {
            line(std::string(mnemonic) + " $" + std::to_string(ins.src2.int_val) + ", %rax");
        } else {
            load(ins.src2, "%rcx");
            line(std::string(mnemonic) + " %rcx, %rax");
        }
        store(ins.dest, "%rax");
    }

    void emit_divmod(const TACInstr &ins) {
        bool is_div = ins.op == TACOp::DIV;
        load(ins.src1, "%rax");
        load(ins.src2, "%rcx");
        bool known = ins.src2.is_const() && ins.src2.int_val != 0 && ins.src2.int_val != -1;
        if (known) {
            line("cqto");
            line("idivq %rcx");
        } else {
            /* Go semantics: x/0 panics; MinInt64 / -1 == MinInt64 (idiv would fault). */
            std::string normal = fresh_label(), done = fresh_label();
            line("testq %rcx, %rcx");
            line("je " + div_label());
            need_div = true;
            line("cmpq $-1, %rcx");
            line("jne " + normal);
            line("negq %rax");
            line("xorl %edx, %edx");
            line("jmp " + done);
            out << normal << ":\n";
            line("cqto");
            line("idivq %rcx");
            out << done << ":\n";
        }
        store(ins.dest, is_div ? "%rax" : "%rdx");
    }

    void emit_shift(const TACInstr &ins) {
        bool left = ins.op == TACOp::SHL;
        const char *mn = left ? "salq" : "sarq";
        load(ins.src1, "%rax");
        if (ins.src2.is_const() && ins.src2.int_val >= 0) {
            int64_t n = ins.src2.int_val;
            if (n >= 64) {
                if (left) line("xorl %eax, %eax");
                else line("sarq $63, %rax");
            } else if (n > 0) {
                line(std::string(mn) + " $" + std::to_string(n) + ", %rax");
            }
        } else {
            /* Go semantics: negative count panics; counts >= 64 shift everything out. */
            std::string small = fresh_label(), done = fresh_label();
            load(ins.src2, "%rcx");
            line("testq %rcx, %rcx");
            line("js " + shift_label());
            need_shift = true;
            line("cmpq $63, %rcx");
            line("jbe " + small);
            if (left) line("xorl %eax, %eax");
            else line("sarq $63, %rax");
            line("jmp " + done);
            out << small << ":\n";
            line(std::string(mn) + " %cl, %rax");
            out << done << ":\n";
        }
        store(ins.dest, "%rax");
    }

    void emit_compare(const TACInstr &ins) {
        load(ins.src1, "%rax");
        if (ins.src2.is_const() && fits_imm32(ins.src2.int_val)) {
            line("cmpq $" + std::to_string(ins.src2.int_val) + ", %rax");
        } else {
            load(ins.src2, "%rcx");
            line("cmpq %rcx, %rax");
        }
        const char *cc = "e";
        switch (ins.op) {
            case TACOp::EQ: cc = "e"; break;
            case TACOp::NE: cc = "ne"; break;
            case TACOp::LT: cc = "l"; break;
            case TACOp::LE: cc = "le"; break;
            case TACOp::GT: cc = "g"; break;
            case TACOp::GE: cc = "ge"; break;
            default: break;
        }
        line(std::string("set") + cc + " %al");
        line("movzbq %al, %rax");
        store(ins.dest, "%rax");
    }

    void emit_call(const TACInstr &ins) {
        int n = (int)ins.args.size();
        for (int i = abi.reg_args(); i < n; ++i) {
            load(ins.args[i], "%rax");
            line("movq %rax, " + std::to_string(abi.out_stack_arg(i)) + "(%rsp)");
        }
        for (int i = 0; i < n && i < abi.reg_args(); ++i) load(ins.args[i], abi.arg(i));
        call(ins.runtime_call ? ins.callee : sym(ins.callee));
        store(ins.dest, "%rax");
    }

    void emit_instr(const TACInstr &ins, int next_block_id) {
        switch (ins.op) {
            case TACOp::LABEL:
            case TACOp::PARAM:
                break;
            case TACOp::ASSIGN:
                load(ins.src1, "%rax");
                store(ins.dest, "%rax");
                break;
            case TACOp::ADD:     emit_arith(ins, "addq"); break;
            case TACOp::SUB:     emit_arith(ins, "subq"); break;
            case TACOp::MUL:     emit_arith(ins, "imulq"); break;
            case TACOp::BIT_AND: emit_arith(ins, "andq"); break;
            case TACOp::BIT_OR:  emit_arith(ins, "orq"); break;
            case TACOp::BIT_XOR: emit_arith(ins, "xorq"); break;
            case TACOp::DIV:
            case TACOp::MOD:     emit_divmod(ins); break;
            case TACOp::SHL:
            case TACOp::SHR:     emit_shift(ins); break;
            case TACOp::NEG:
                load(ins.src1, "%rax");
                line("negq %rax");
                store(ins.dest, "%rax");
                break;
            case TACOp::BIT_NOT:
                load(ins.src1, "%rax");
                line("notq %rax");
                store(ins.dest, "%rax");
                break;
            case TACOp::NOT:
                load(ins.src1, "%rax");
                line("testq %rax, %rax");
                line("sete %al");
                line("movzbq %al, %rax");
                store(ins.dest, "%rax");
                break;
            case TACOp::EQ:
            case TACOp::NE:
            case TACOp::LT:
            case TACOp::LE:
            case TACOp::GT:
            case TACOp::GE:
                emit_compare(ins);
                break;
            case TACOp::JUMP: {
                int target = block_id_of_label(ins.dest.name);
                if (target != next_block_id) line("jmp " + block_label(func.name, target));
                break;
            }
            case TACOp::JUMP_IF_ZERO:
            case TACOp::JUMP_IF_NOT_ZERO:
                load(ins.src1, "%rax");
                line("testq %rax, %rax");
                line(std::string(ins.op == TACOp::JUMP_IF_ZERO ? "je " : "jne ") +
                     block_label(func.name, block_id_of_label(ins.dest.name)));
                break;
            case TACOp::CALL:
                emit_call(ins);
                break;
            case TACOp::PRINT: {
                const char *fn = "minigo_print_int";
                switch (ins.print_kind) {
                    case PrintKind::INT:         fn = "minigo_print_int"; break;
                    case PrintKind::BOOL:        fn = "minigo_print_bool"; break;
                    case PrintKind::STRING:      fn = "minigo_print_str"; break;
                    case PrintKind::POINTER:     fn = "minigo_print_ptr"; break;
                    case PrintKind::POINTER_RAW: fn = "minigo_print_rawptr"; break;
                }
                load(ins.src1, abi.arg(0));
                call(fn);
                break;
            }
            case TACOp::RET:
                if (ins.src1.is_none()) line("xorl %eax, %eax");
                else load(ins.src1, "%rax");
                line("jmp .Lmg_" + func.name + "_ret");
                break;
            case TACOp::LOAD:
                load_pointer(ins.src1, "%rax");
                line("movq " + std::to_string(ins.imm) + "(%rax), %rax");
                store(ins.dest, "%rax");
                break;
            case TACOp::STORE:
                load_pointer(ins.src1, "%rax");
                load(ins.src2, "%rcx");
                line("movq %rcx, " + std::to_string(ins.imm) + "(%rax)");
                break;
            case TACOp::ALLOC:
                line("movq $" + std::to_string(ins.imm) + ", " + abi.arg(0));
                call("minigo_alloc");
                store(ins.dest, "%rax");
                break;
            case TACOp::MEMCPY:
                load_pointer(ins.src1, "%rax");
                load_pointer(ins.src2, "%rcx");
                for (int64_t off = 0; off < ins.imm; off += 8) {
                    line("movq " + std::to_string(off) + "(%rcx), %rdx");
                    line("movq %rdx, " + std::to_string(off) + "(%rax)");
                }
                break;
        }
    }

    void emit() {
        collect_slots();
        int locals = 8 * (int)slots.size();
        int frame = locals + outgoing_area();
        frame = (frame + 15) / 16 * 16;

        out << "\n    .globl " << sym(func.name) << "\n";
        out << sym(func.name) << ":\n";
        line("pushq %rbp");
        line("movq %rsp, %rbp");
        if (frame > 0) line("subq $" + std::to_string(frame) + ", %rsp");

        for (size_t i = 0; i < func.ssa_params.size(); ++i) {
            const std::string &p = func.ssa_params[i];
            if ((int)i < abi.reg_args()) {
                line(std::string("movq ") + abi.arg((int)i) + ", " + slot(p));
            } else {
                line("movq " + std::to_string(abi.in_stack_arg((int)i)) + "(%rbp), %rax");
                line("movq %rax, " + slot(p));
            }
        }

        for (size_t bi = 0; bi < func.blocks.size(); ++bi) {
            const SSABlock &b = func.blocks[bi];
            int next = bi + 1 < func.blocks.size() ? func.blocks[bi + 1].id : -1;
            out << block_label(func.name, b.id) << ":\n";
            for (const auto &ins : b.instrs) emit_instr(ins, next);
        }

        out << ".Lmg_" << func.name << "_ret:\n";
        line("leave");
        line("ret");

        if (need_nil) {
            out << nil_label() << ":\n";
            line(std::string("leaq .Lmsg_nil(%rip), ") + abi.arg(0));
            call("minigo_panic");
        }
        if (need_div) {
            out << div_label() << ":\n";
            line(std::string("leaq .Lmsg_div(%rip), ") + abi.arg(0));
            call("minigo_panic");
        }
        if (need_shift) {
            out << shift_label() << ":\n";
            line(std::string("leaq .Lmsg_shift(%rip), ") + abi.arg(0));
            call("minigo_panic");
        }
    }
};

/* ------------------------------------------------------------------ */
/* Runtime support (emitted once per program)                          */
/* ------------------------------------------------------------------ */

std::string asm_string(const std::string &bytes) {
    std::string s = "\"";
    for (unsigned char c : bytes) {
        if (c == '"' || c == '\\') { s += '\\'; s += (char)c; }
        else if (c >= 32 && c < 127) s += (char)c;
        else {
            char buf[8];
            snprintf(buf, sizeof(buf), "\\%03o", c);
            s += buf;
        }
    }
    return s + "\"";
}

void emit_runtime(std::ostream &o, const Abi &abi) {
    const char *A0 = abi.arg(0), *A1 = abi.arg(1), *A2 = abi.arg(2);
    std::string a0 = A0, a1 = A1, a2 = A2;
    const char *write_fn = abi.win ? "_write" : "write";

    auto fn = [&](const char *name, int frame) {
        o << "\n    .globl " << name << "\n" << name << ":\n"
          << "    pushq %rbp\n    movq %rsp, %rbp\n    subq $" << frame << ", %rsp\n";
    };
    auto ret = [&]() { o << "    leave\n    ret\n"; };

    o << "\n# ---------------- minigo runtime ----------------\n";

    fn("minigo_print_int", 48);
    o << "    movq " << a0 << ", " << a1 << "\n"
      << "    leaq .Lfmt_int(%rip), " << a0 << "\n"
      << "    xorl %eax, %eax\n    call printf\n";
    ret();

    fn("minigo_print_bool", 48);
    o << "    leaq .Lstr_true(%rip), %rax\n"
      << "    leaq .Lstr_false(%rip), %r10\n"
      << "    testq " << a0 << ", " << a0 << "\n"
      << "    cmoveq %r10, %rax\n"
      << "    movq %rax, " << a1 << "\n"
      << "    leaq .Lfmt_str(%rip), " << a0 << "\n"
      << "    xorl %eax, %eax\n    call printf\n";
    ret();

    fn("minigo_print_str", 48);
    o << "    testq " << a0 << ", " << a0 << "\n"
      << "    jne 1f\n"
      << "    leaq .Lstr_empty(%rip), " << a0 << "\n"
      << "1:  movq " << a0 << ", " << a1 << "\n"
      << "    leaq .Lfmt_str(%rip), " << a0 << "\n"
      << "    xorl %eax, %eax\n    call printf\n";
    ret();

    fn("minigo_print_ptr", 48);
    o << "    testq " << a0 << ", " << a0 << "\n"
      << "    jne 1f\n"
      << "    leaq .Lstr_nil(%rip), " << a1 << "\n"
      << "    leaq .Lfmt_str(%rip), " << a0 << "\n"
      << "    jmp 2f\n"
      << "1:  movq " << a0 << ", " << a1 << "\n"
      << "    leaq .Lfmt_ptr(%rip), " << a0 << "\n"
      << "2:  xorl %eax, %eax\n    call printf\n";
    ret();

    fn("minigo_print_rawptr", 48);
    o << "    movq " << a0 << ", " << a1 << "\n"
      << "    leaq .Lfmt_ptr(%rip), " << a0 << "\n"
      << "    xorl %eax, %eax\n    call printf\n";
    ret();

    fn("minigo_alloc", 48);
    o << "    movq " << a0 << ", " << a1 << "\n"
      << "    movq $1, " << a0 << "\n"
      << "    call calloc\n"
      << "    testq %rax, %rax\n"
      << "    jne 1f\n"
      << "    leaq .Lmsg_oom(%rip), " << a0 << "\n"
      << "    call minigo_panic\n"
      << "1:\n";
    ret();

    fn("minigo_strlen", 48);
    o << "    xorl %eax, %eax\n"
      << "    testq " << a0 << ", " << a0 << "\n"
      << "    je 1f\n"
      << "    call strlen\n"
      << "1:\n";
    ret();

    fn("minigo_strcmp", 48);
    o << "    testq " << a0 << ", " << a0 << "\n"
      << "    jne 1f\n"
      << "    leaq .Lstr_empty(%rip), " << a0 << "\n"
      << "1:  testq " << a1 << ", " << a1 << "\n"
      << "    jne 2f\n"
      << "    leaq .Lstr_empty(%rip), " << a1 << "\n"
      << "2:  call strcmp\n"
      << "    movslq %eax, %rax\n";
    ret();

    /* strcat(a, b): new string a+b. Locals: a, b, len(a), len(b), result. */
    fn("minigo_strcat", 80);
    o << "    movq " << a0 << ", -8(%rbp)\n"
      << "    movq " << a1 << ", -16(%rbp)\n"
      << "    call minigo_strlen\n"
      << "    movq %rax, -24(%rbp)\n"
      << "    movq -16(%rbp), " << a0 << "\n"
      << "    call minigo_strlen\n"
      << "    movq %rax, -32(%rbp)\n"
      << "    movq -24(%rbp), " << a0 << "\n"
      << "    addq -32(%rbp), " << a0 << "\n"
      << "    addq $1, " << a0 << "\n"
      << "    call malloc\n"
      << "    testq %rax, %rax\n"
      << "    jne 1f\n"
      << "    leaq .Lmsg_oom(%rip), " << a0 << "\n"
      << "    call minigo_panic\n"
      << "1:  movq %rax, -40(%rbp)\n"
      << "    movq -24(%rbp), " << a2 << "\n"
      << "    testq " << a2 << ", " << a2 << "\n"
      << "    je 2f\n"
      << "    movq -8(%rbp), " << a1 << "\n"
      << "    movq -40(%rbp), " << a0 << "\n"
      << "    call memcpy\n"
      << "2:  movq -32(%rbp), " << a2 << "\n"
      << "    testq " << a2 << ", " << a2 << "\n"
      << "    je 3f\n"
      << "    movq -16(%rbp), " << a1 << "\n"
      << "    movq -40(%rbp), " << a0 << "\n"
      << "    addq -24(%rbp), " << a0 << "\n"
      << "    call memcpy\n"
      << "3:  movq -40(%rbp), %rax\n"
      << "    addq -24(%rbp), %rax\n"
      << "    addq -32(%rbp), %rax\n"
      << "    movb $0, (%rax)\n"
      << "    movq -40(%rbp), %rax\n";
    ret();

    /* panic(msg): flush stdout, write msg to stderr, exit with status 2 (like Go). */
    fn("minigo_panic", 48);
    o << "    movq " << a0 << ", -8(%rbp)\n"
      << "    xorl %ecx, %ecx\n    xorl %edi, %edi\n"
      << "    call fflush\n"
      << "    movq -8(%rbp), " << a0 << "\n"
      << "    call strlen\n"
      << "    movq %rax, " << a2 << "\n"
      << "    movq -8(%rbp), " << a1 << "\n"
      << "    movq $2, " << a0 << "\n"
      << "    call " << write_fn << "\n"
      << "    movq $2, " << a0 << "\n"
      << "    call exit\n";

    /* exit(code): os.Exit */
    fn("minigo_exit", 48);
    o << "    movq " << a0 << ", -8(%rbp)\n"
      << "    xorl %ecx, %ecx\n    xorl %edi, %edi\n"
      << "    call fflush\n"
      << "    movq -8(%rbp), " << a0 << "\n"
      << "    call exit\n";

    /* C entry point */
    o << "\n    .globl main\nmain:\n"
      << "    pushq %rbp\n    movq %rsp, %rbp\n    subq $32, %rsp\n"
      << "    call mg_main\n"
      << "    xorl %eax, %eax\n";
    ret();
}

void emit_rodata(std::ostream &o, const SSAProgram &prog, const Abi &abi) {
    o << (abi.win ? "    .section .rdata,\"dr\"\n" : "    .section .rodata\n");
    o << ".Lfmt_int:   .asciz \"%lld\"\n";
    o << ".Lfmt_str:   .asciz \"%s\"\n";
    o << ".Lfmt_ptr:   .asciz \"0x%llx\"\n";
    o << ".Lstr_true:  .asciz \"true\"\n";
    o << ".Lstr_false: .asciz \"false\"\n";
    o << ".Lstr_nil:   .asciz \"<nil>\"\n";
    o << ".Lstr_empty: .asciz \"\"\n";
    o << ".Lmsg_nil:   .asciz \"panic: runtime error: invalid memory address or nil pointer dereference\\n\"\n";
    o << ".Lmsg_div:   .asciz \"panic: runtime error: integer divide by zero\\n\"\n";
    o << ".Lmsg_shift: .asciz \"panic: runtime error: negative shift amount\\n\"\n";
    o << ".Lmsg_oom:   .asciz \"fatal error: out of memory\\n\"\n";
    for (const auto &s : prog.strings) {
        o << s.label << ": .asciz " << asm_string(s.bytes) << "\n";
    }
    if (!prog.globals.empty()) {
        o << "\n    .bss\n    .balign 8\n";
        for (const auto &g : prog.globals) {
            o << g.label << ":\t# var " << g.source_name << "\n    .zero " << g.size << "\n";
        }
    }
}

} // anonymous namespace

bool generate_x86_assembly(const SSAProgram &ssa_prog, std::ostream &out, const CodegenOptions &opts) {
    Abi abi(opts.is_windows_target);
    out << "# Generated by minigo (" << (abi.win ? "Windows x64 ABI" : "System V AMD64 ABI") << ")\n";
    emit_rodata(out, ssa_prog, abi);
    out << "\n    .text\n";
    for (const auto &fn : ssa_prog.funcs) {
        SSAFunc lowered = eliminate_phi_nodes(fn);
        FuncGen g(lowered, opts, out);
        g.emit();
    }
    emit_runtime(out, abi);
    if (!abi.win) out << "\n    .section .note.GNU-stack,\"\",@progbits\n";
    return out.good();
}

bool generate_x86_assembly_file(const SSAProgram &ssa_prog, const std::string &filepath,
                                const CodegenOptions &opts) {
    std::ofstream ofs(filepath);
    if (!ofs.is_open()) return false;
    return generate_x86_assembly(ssa_prog, ofs, opts);
}

} // namespace minigo
