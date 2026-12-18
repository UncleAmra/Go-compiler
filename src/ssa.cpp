#include "minigo/ssa.h"
#include <map>
#include <queue>
#include <set>
#include <sstream>
#include <stack>

namespace minigo {

std::string SSAPhi::to_string() const {
    std::ostringstream oss;
    oss << "    " << dest << " = phi(";
    for (size_t i = 0; i < incoming.size(); ++i) {
        if (i > 0) oss << ", ";
        oss << "[B" << incoming[i].first << ": " << incoming[i].second << "]";
    }
    oss << ")";
    return oss.str();
}

bool SSABlock::has_predecessor(int p) const {
    for (int pred : preds) {
        if (pred == p) return true;
    }
    return false;
}

bool SSABlock::has_successor(int s) const {
    for (int succ : succs) {
        if (succ == s) return true;
    }
    return false;
}

std::string SSABlock::to_string() const {
    std::ostringstream oss;
    oss << "  B" << id << ":\n    [preds:";
    for (int p : preds) oss << " B" << p;
    oss << " | succs:";
    for (int s : succs) oss << " B" << s;
    oss << "]\n";

    for (const auto &phi : phis) {
        oss << phi.to_string() << "\n";
    }
    for (const auto &ins : instrs) {
        oss << ins.to_string() << "\n";
    }
    return oss.str();
}

SSABlock *SSAFunc::get_block(int id) {
    for (auto &b : blocks) {
        if (b.id == id) return &b;
    }
    return nullptr;
}

const SSABlock *SSAFunc::get_block(int id) const {
    for (const auto &b : blocks) {
        if (b.id == id) return &b;
    }
    return nullptr;
}

std::string SSAFunc::to_string() const {
    std::ostringstream oss;
    oss << "func " << name << "(";
    for (size_t i = 0; i < ssa_params.size(); ++i) {
        if (i > 0) oss << ", ";
        oss << ssa_params[i];
    }
    oss << "):\n";
    for (const auto &b : blocks) {
        oss << b.to_string();
    }
    return oss.str();
}

void SSAProgram::dump(std::ostream &os) const {
    for (const auto &fn : funcs) os << fn.to_string() << "\n";
}

namespace {

struct SSAGenContext {
    const CFGFunc &cfg;
    SSAFunc ssa_func;

    std::map<std::string, std::stack<std::string>> var_stacks;
    std::map<std::string, int> var_counters;

    std::string gen_version(const std::string &var) {
        int c = var_counters[var]++;
        std::string ver = var + "_" + std::to_string(c);
        var_stacks[var].push(ver);
        return ver;
    }

    std::string curr_version(const std::string &var) {
        auto &st = var_stacks[var];
        if (st.empty()) {
            /* No definition on this path: only happens for phi inputs whose value is
             * never used, e.g. a variable declared inside a loop body. */
            return var + "_undef";
        }
        return st.top();
    }

    SSAGenContext(const CFGFunc &c) : cfg(c) {}
};

/* Renaming (Cytron et al.): walk the dominator tree keeping a stack of versions per variable. */
void rename_block_dfs(SSAGenContext &ctx, int block_id) {
    const BasicBlock *cblock = ctx.cfg.get_block(block_id);
    SSABlock *sblock = ctx.ssa_func.get_block(block_id);
    if (!cblock || !sblock) return;

    std::vector<std::string> pushed_vars;

    for (auto &phi : sblock->phis) {
        phi.dest = ctx.gen_version(phi.original_var);
        pushed_vars.push_back(phi.original_var);
    }

    for (auto &ins : sblock->instrs) {
        if (ins.src1.is_variable_or_temp()) ins.src1.name = ctx.curr_version(ins.src1.name);
        if (ins.src2.is_variable_or_temp()) ins.src2.name = ctx.curr_version(ins.src2.name);
        for (auto &arg : ins.args) {
            if (arg.is_variable_or_temp()) arg.name = ctx.curr_version(arg.name);
        }
        /* PARAM keeps its name: parameters got their first version at function entry. */
        if (ins.dest.is_variable_or_temp() && ins.op != TACOp::PARAM) {
            pushed_vars.push_back(ins.dest.name);
            ins.dest.name = ctx.gen_version(ins.dest.name);
        }
    }

    for (int succ_id : sblock->succs) {
        SSABlock *succ_block = ctx.ssa_func.get_block(succ_id);
        if (!succ_block) continue;
        for (auto &phi : succ_block->phis) phi.incoming.push_back({block_id, ctx.curr_version(phi.original_var)});
    }

    for (int child_id : cblock->dom_children) rename_block_dfs(ctx, child_id);

    for (const auto &v : pushed_vars) ctx.var_stacks[v].pop();
}

} // anonymous namespace

SSAProgram convert_cfg_to_ssa(const CFGProgram &cfg_prog) {
    SSAProgram ssa_prog;
    ssa_prog.strings = cfg_prog.strings;
    ssa_prog.globals = cfg_prog.globals;

    for (const auto &cfunc : cfg_prog.funcs) {
        if (cfunc.blocks.empty()) {
            SSAFunc fn;
            fn.name = cfunc.name;
            fn.params = cfunc.params;
            ssa_prog.funcs.push_back(fn);
            continue;
        }

        SSAGenContext ctx(cfunc);
        ctx.ssa_func.name = cfunc.name;
        ctx.ssa_func.params = cfunc.params;
        ctx.ssa_func.entry_block_id = cfunc.entry_block_id;

        for (const auto &cb : cfunc.blocks) {
            SSABlock sb;
            sb.id = cb.id;
            sb.label = cb.label;
            sb.preds = cb.preds;
            sb.succs = cb.succs;
            sb.instrs = cb.instrs;
            ctx.ssa_func.blocks.push_back(sb);
        }

        /* Every name, and the blocks that define it (parameters are defined in the entry). */
        std::set<std::string> all_vars;
        std::map<std::string, std::set<int>> defs;

        for (const auto &p : cfunc.params) {
            all_vars.insert(p);
            defs[p].insert(0);
        }

        for (const auto &cb : cfunc.blocks) {
            for (const auto &ins : cb.instrs) {
                if (ins.dest.is_variable_or_temp()) {
                    all_vars.insert(ins.dest.name);
                    defs[ins.dest.name].insert(cb.id);
                }
                if (ins.src1.is_variable_or_temp()) all_vars.insert(ins.src1.name);
                if (ins.src2.is_variable_or_temp()) all_vars.insert(ins.src2.name);
                for (const auto &arg : ins.args) {
                    if (arg.is_variable_or_temp()) all_vars.insert(arg.name);
                }
            }
        }

        /* Phi placement at the iterated dominance frontier of the defining blocks. Names
         * defined in a single block never need a phi (semi-pruned SSA). */
        for (const auto &v : all_vars) {
            if (defs[v].size() <= 1) continue;

            std::set<int> has_phi;
            std::queue<int> worklist;
            for (int d : defs[v]) {
                worklist.push(d);
            }

            while (!worklist.empty()) {
                int x = worklist.front();
                worklist.pop();

                const BasicBlock *xb = cfunc.get_block(x);
                if (!xb) continue;

                for (int y : xb->dom_frontier) {
                    if (has_phi.find(y) == has_phi.end()) {
                        SSABlock *yb = ctx.ssa_func.get_block(y);
                        if (yb && yb->preds.size() >= 2) {
                            SSAPhi phi;
                            phi.original_var = v;
                            yb->phis.push_back(phi);
                            has_phi.insert(y);

                            if (defs[v].find(y) == defs[v].end()) {
                                defs[v].insert(y);
                                worklist.push(y);
                            }
                        }
                    }
                }
            }
        }

        for (const auto &p : cfunc.params) ctx.ssa_func.ssa_params.push_back(ctx.gen_version(p));
        rename_block_dfs(ctx, 0);

        ssa_prog.funcs.push_back(ctx.ssa_func);
    }

    return ssa_prog;
}

} // namespace minigo
