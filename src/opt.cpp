/* SSA optimizations (-O1): constant propagation and folding, branch folding,
 * unreachable-block removal and dead-code elimination, iterated to a fixed point.
 *
 * Folding follows Go semantics for int (64-bit two's complement, wrapping):
 * operations that would panic at run time (division by zero, negative shift
 * counts) are left alone so the program still panics.
 */
#include "minigo/opt.h"
#include <map>
#include <set>
#include <queue>
#include <vector>
#include <cstdlib>

namespace minigo {

namespace {

struct OptimizationStats {
    int constants_folded = 0;
    int instructions_eliminated = 0;
    int branches_folded = 0;
    int phi_nodes_eliminated = 0;
    int blocks_removed = 0;
    int copies_propagated = 0;
};

bool fold_binary(TACOp op, int64_t a, int64_t b, int64_t &res) {
    uint64_t x = (uint64_t)a, y = (uint64_t)b;
    switch (op) {
        case TACOp::ADD:     res = (int64_t)(x + y); return true;
        case TACOp::SUB:     res = (int64_t)(x - y); return true;
        case TACOp::MUL:     res = (int64_t)(x * y); return true;
        case TACOp::DIV:
            if (b == 0) return false;
            res = (b == -1) ? (int64_t)(0 - x) : a / b;
            return true;
        case TACOp::MOD:
            if (b == 0) return false;
            res = (b == -1) ? 0 : a % b;
            return true;
        case TACOp::BIT_AND: res = (int64_t)(x & y); return true;
        case TACOp::BIT_OR:  res = (int64_t)(x | y); return true;
        case TACOp::BIT_XOR: res = (int64_t)(x ^ y); return true;
        case TACOp::SHL:
            if (b < 0) return false;
            res = b >= 64 ? 0 : (int64_t)(x << b);
            return true;
        case TACOp::SHR:
            if (b < 0) return false;
            res = b >= 64 ? (a < 0 ? -1 : 0) : (a >> b);
            return true;
        case TACOp::EQ: res = a == b; return true;
        case TACOp::NE: res = a != b; return true;
        case TACOp::LT: res = a < b;  return true;
        case TACOp::LE: res = a <= b; return true;
        case TACOp::GT: res = a > b;  return true;
        case TACOp::GE: res = a >= b; return true;
        default: return false;
    }
}

bool is_jump(const TACInstr &ins) {
    return ins.op == TACOp::JUMP || ins.op == TACOp::JUMP_IF_ZERO || ins.op == TACOp::JUMP_IF_NOT_ZERO;
}

int block_id_of_label(const std::string &label) {
    if (label.size() > 1 && label[0] == 'B') return std::atoi(label.c_str() + 1);
    return -1;
}

bool pass_constant_folding(SSAFunc &func, OptimizationStats &stats) {
    bool changed = false;
    std::map<std::string, int64_t> constants;

    /* Constants defined anywhere (SSA: one definition per name, so a constant
     * definition is valid at every use). */
    for (const auto &blk : func.blocks) {
        for (const auto &ins : blk.instrs) {
            if (ins.op == TACOp::ASSIGN && ins.dest.is_variable_or_temp() && ins.src1.is_const()) {
                constants[ins.dest.name] = ins.src1.int_val;
            }
        }
    }

    /* A phi whose inputs are all the same constant becomes that constant. */
    for (auto &blk : func.blocks) {
        for (auto it = blk.phis.begin(); it != blk.phis.end();) {
            bool all_const = !it->incoming.empty();
            int64_t value = 0;
            for (size_t i = 0; i < it->incoming.size() && all_const; ++i) {
                auto c = constants.find(it->incoming[i].second);
                if (c == constants.end() || (i > 0 && c->second != value)) all_const = false;
                else value = c->second;
            }
            if (all_const) {
                TACInstr copy;
                copy.op = TACOp::ASSIGN;
                copy.dest = TACOperand::make_var(it->dest);
                copy.src1 = TACOperand::make_int(value);
                blk.instrs.insert(blk.instrs.begin(), copy);
                constants[it->dest] = value;
                it = blk.phis.erase(it);
                stats.constants_folded++;
                stats.phi_nodes_eliminated++;
                changed = true;
            } else {
                ++it;
            }
        }
    }

    auto subst = [&](TACOperand &op) {
        if (op.is_variable_or_temp()) {
            auto c = constants.find(op.name);
            if (c != constants.end()) {
                op = TACOperand::make_int(c->second);
                changed = true;
            }
        }
    };

    for (auto &blk : func.blocks) {
        std::vector<TACInstr> out;
        for (auto ins : blk.instrs) {
            subst(ins.src1);
            subst(ins.src2);
            for (auto &a : ins.args) subst(a);

            if (ins.dest.is_variable_or_temp() && ins.op != TACOp::ASSIGN) {
                int64_t res;
                bool folded = false;
                if (ins.src1.is_const() && ins.src2.is_const() &&
                    fold_binary(ins.op, ins.src1.int_val, ins.src2.int_val, res)) {
                    folded = true;
                } else if (ins.src1.is_const() && ins.src2.is_none()) {
                    int64_t a = ins.src1.int_val;
                    if (ins.op == TACOp::NEG) { res = (int64_t)(0 - (uint64_t)a); folded = true; }
                    else if (ins.op == TACOp::NOT) { res = a == 0; folded = true; }
                    else if (ins.op == TACOp::BIT_NOT) { res = (int64_t)~(uint64_t)a; folded = true; }
                }
                if (folded) {
                    ins.op = TACOp::ASSIGN;
                    ins.src1 = TACOperand::make_int(res);
                    ins.src2 = TACOperand::make_none();
                    constants[ins.dest.name] = res;
                    stats.constants_folded++;
                    changed = true;
                }
            }

            /* Branch on a constant: becomes an unconditional jump or disappears. */
            if ((ins.op == TACOp::JUMP_IF_ZERO || ins.op == TACOp::JUMP_IF_NOT_ZERO) && ins.src1.is_const()) {
                bool taken = (ins.op == TACOp::JUMP_IF_ZERO) == (ins.src1.int_val == 0);
                stats.branches_folded++;
                changed = true;
                if (taken) {
                    ins.op = TACOp::JUMP;
                    ins.src1 = TACOperand::make_none();
                    out.push_back(ins);
                    break; /* the rest of the block is unreachable */
                }
                continue;
            }
            out.push_back(ins);
        }
        blk.instrs = out;
    }
    return changed;
}

/* x = y with y an SSA name: every use of x becomes y (the copy is then dead).
 * Safe because phi elimination later uses parallel copies on split edges. */
bool pass_copy_propagation(SSAFunc &func, OptimizationStats &stats) {
    std::map<std::string, std::string> copy_of;
    for (const auto &b : func.blocks) {
        for (const auto &ins : b.instrs) {
            if (ins.op == TACOp::ASSIGN && ins.dest.is_variable_or_temp() && ins.src1.is_variable_or_temp() &&
                ins.dest.name != ins.src1.name) {
                copy_of[ins.dest.name] = ins.src1.name;
            }
        }
    }
    if (copy_of.empty()) return false;
    auto root = [&](std::string n) {
        for (int guard = 0; guard < 1000; ++guard) {
            auto it = copy_of.find(n);
            if (it == copy_of.end()) break;
            n = it->second;
        }
        return n;
    };
    bool changed = false;
    auto rewrite = [&](TACOperand &op) {
        if (!op.is_variable_or_temp() || !copy_of.count(op.name)) return;
        std::string r = root(op.name);
        op.name = r;
        stats.copies_propagated++;
        changed = true;
    };
    for (auto &b : func.blocks) {
        for (auto &phi : b.phis) {
            for (auto &inc : phi.incoming) {
                if (copy_of.count(inc.second)) {
                    inc.second = root(inc.second);
                    stats.copies_propagated++;
                    changed = true;
                }
            }
        }
        for (auto &ins : b.instrs) {
            if (ins.op == TACOp::ASSIGN && ins.dest.is_variable_or_temp() && copy_of.count(ins.dest.name)) {
                continue; /* the copy itself stays until DCE removes it */
            }
            rewrite(ins.src1);
            rewrite(ins.src2);
            for (auto &a : ins.args) rewrite(a);
        }
    }
    return changed;
}

/* Recomputes edges from the jumps, deletes blocks that can no longer be reached and
 * removes phi inputs from deleted edges (a phi left with one input becomes a copy). */
bool pass_simplify_cfg(SSAFunc &func, OptimizationStats &stats) {
    bool changed = false;
    std::map<int, SSABlock *> by_id;
    for (auto &b : func.blocks) by_id[b.id] = &b;

    for (auto &b : func.blocks) {
        b.succs.clear();
        b.preds.clear();
    }
    for (auto &b : func.blocks) {
        for (const auto &ins : b.instrs) {
            if (!is_jump(ins)) continue;
            int t = block_id_of_label(ins.dest.name);
            if (by_id.count(t) && !b.has_successor(t)) b.succs.push_back(t);
        }
    }

    std::set<int> reachable;
    std::queue<int> q;
    q.push(func.entry_block_id);
    reachable.insert(func.entry_block_id);
    while (!q.empty()) {
        int id = q.front();
        q.pop();
        for (int s : by_id[id]->succs) {
            if (reachable.insert(s).second) q.push(s);
        }
    }

    std::vector<SSABlock> kept;
    for (auto &b : func.blocks) {
        if (reachable.count(b.id)) kept.push_back(b);
        else { stats.blocks_removed++; changed = true; }
    }
    func.blocks = kept;

    by_id.clear();
    for (auto &b : func.blocks) by_id[b.id] = &b;
    for (auto &b : func.blocks) {
        for (int s : b.succs) by_id[s]->preds.push_back(b.id);
    }

    for (auto &b : func.blocks) {
        std::vector<TACInstr> copies;
        for (auto it = b.phis.begin(); it != b.phis.end();) {
            std::vector<std::pair<int, std::string>> inc;
            for (auto &p : it->incoming) {
                if (b.has_predecessor(p.first)) inc.push_back(p);
            }
            if (inc.size() != it->incoming.size()) changed = true;
            it->incoming = inc;
            if (inc.size() <= 1) {
                if (inc.size() == 1) {
                    TACInstr c;
                    c.op = TACOp::ASSIGN;
                    c.dest = TACOperand::make_var(it->dest);
                    c.src1 = TACOperand::make_var(inc[0].second);
                    copies.push_back(c);
                }
                it = b.phis.erase(it);
                stats.phi_nodes_eliminated++;
                changed = true;
            } else {
                ++it;
            }
        }
        if (!copies.empty()) b.instrs.insert(b.instrs.begin(), copies.begin(), copies.end());
    }
    return changed;
}

bool pass_dead_code_elimination(SSAFunc &func, OptimizationStats &stats) {
    bool changed = false;
    std::map<std::string, const TACInstr *> def_instr;
    std::map<std::string, const SSAPhi *> def_phi;
    for (const auto &b : func.blocks) {
        for (const auto &phi : b.phis) def_phi[phi.dest] = &phi;
        for (const auto &ins : b.instrs) {
            if (ins.dest.is_variable_or_temp()) def_instr[ins.dest.name] = &ins;
        }
    }

    std::set<std::string> live;
    std::queue<std::string> work;
    auto mark = [&](const std::string &name) {
        if (live.insert(name).second) work.push(name);
    };
    auto mark_op = [&](const TACOperand &op) {
        if (op.is_variable_or_temp()) mark(op.name);
    };

    for (const auto &b : func.blocks) {
        for (const auto &ins : b.instrs) {
            if (!ins.has_side_effect()) continue;
            mark_op(ins.src1);
            mark_op(ins.src2);
            for (const auto &a : ins.args) mark_op(a);
        }
    }
    while (!work.empty()) {
        std::string v = work.front();
        work.pop();
        auto di = def_instr.find(v);
        if (di != def_instr.end()) {
            mark_op(di->second->src1);
            mark_op(di->second->src2);
            for (const auto &a : di->second->args) mark_op(a);
            continue;
        }
        auto dp = def_phi.find(v);
        if (dp != def_phi.end()) {
            for (const auto &inc : dp->second->incoming) mark(inc.second);
        }
    }

    for (auto &b : func.blocks) {
        for (auto it = b.phis.begin(); it != b.phis.end();) {
            if (!live.count(it->dest)) {
                it = b.phis.erase(it);
                stats.instructions_eliminated++;
                stats.phi_nodes_eliminated++;
                changed = true;
            } else {
                ++it;
            }
        }
        std::vector<TACInstr> out;
        for (const auto &ins : b.instrs) {
            if (!ins.has_side_effect() && ins.dest.is_variable_or_temp() && !live.count(ins.dest.name)) {
                stats.instructions_eliminated++;
                changed = true;
                continue;
            }
            out.push_back(ins);
        }
        b.instrs = out;
    }
    return changed;
}

void optimize_function(SSAFunc &func, OptimizationStats &stats) {
    for (int iter = 0; iter < 32; ++iter) {
        bool progress = false;
        if (pass_constant_folding(func, stats)) progress = true;
        if (pass_copy_propagation(func, stats)) progress = true;
        if (pass_simplify_cfg(func, stats)) progress = true;
        if (pass_dead_code_elimination(func, stats)) progress = true;
        if (!progress) break;
    }
}

} // namespace

void optimize_program(SSAProgram &prog, bool verbose, std::ostream &log_out) {
    if (verbose) {
        log_out << "==================== SSA before optimization ====================\n";
        prog.dump(log_out);
    }
    OptimizationStats stats;
    for (auto &fn : prog.funcs) optimize_function(fn, stats);
    if (verbose) {
        log_out << "==================== SSA after optimization =====================\n";
        prog.dump(log_out);
        log_out << "=================================================================\n";
        log_out << "constants folded:            " << stats.constants_folded << "\n";
        log_out << "copies propagated:           " << stats.copies_propagated << "\n";
        log_out << "branches folded:             " << stats.branches_folded << "\n";
        log_out << "unreachable blocks removed:  " << stats.blocks_removed << "\n";
        log_out << "dead instructions removed:   " << stats.instructions_eliminated << "\n";
        log_out << "phi nodes removed:           " << stats.phi_nodes_eliminated << "\n";
    }
}

} // namespace minigo
