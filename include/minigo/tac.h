#ifndef MINIGO_TAC_H
#define MINIGO_TAC_H

#include <string>
#include <vector>
#include <iostream>
#include <cstdint>

#include "minigo/ast.h"

namespace minigo {

/* Three-address code. Every value is a 64-bit word: ints, bools (0/1),
 * pointers and strings (pointer to NUL-terminated bytes; NULL means ""). */
enum class TACOp {
    ASSIGN,          /* dest = src1 */
    ADD, SUB, MUL, DIV, MOD,
    BIT_AND, BIT_OR, BIT_XOR, SHL, SHR,
    NEG,             /* dest = -src1 */
    NOT,             /* dest = !src1 (logical) */
    BIT_NOT,         /* dest = ^src1 */
    EQ, NE, LT, LE, GT, GE,
    LABEL,
    JUMP,            /* goto dest */
    JUMP_IF_ZERO,    /* if src1 == 0 goto dest */
    JUMP_IF_NOT_ZERO,/* if src1 != 0 goto dest */
    CALL,            /* [dest =] callee(args...) */
    PRINT,           /* print src1 (print_kind says how) */
    RET,             /* return [src1] */
    PARAM,           /* dest is the next incoming parameter */
    LOAD,            /* dest = *(src1 + imm) */
    STORE,           /* *(src1 + imm) = src2 */
    ALLOC,           /* dest = new zeroed block of imm bytes */
    MEMCPY           /* copy imm bytes from address src2 to address src1 */
};

const char *tac_op_name(TACOp op);

enum class TACOperandKind {
    NONE,
    CONST_INT,
    VAR,      /* source-level variable */
    TEMP,     /* compiler temporary */
    LABEL,
    STRING,   /* address of a string literal; name is its assembly label */
    GLOBAL    /* address of a global variable; name is its assembly label */
};

enum class PrintKind {
    INT,
    BOOL,
    STRING,
    POINTER,      /* fmt style: <nil> or 0x... */
    POINTER_RAW   /* println style: 0x0 or 0x... */
};

struct TACOperand {
    TACOperandKind kind = TACOperandKind::NONE;
    int64_t int_val = 0;
    std::string name;

    static TACOperand make_none() { return TACOperand(); }
    static TACOperand make_int(int64_t val) {
        TACOperand op; op.kind = TACOperandKind::CONST_INT; op.int_val = val; return op;
    }
    static TACOperand make_var(const std::string &n) {
        TACOperand op; op.kind = TACOperandKind::VAR; op.name = n; return op;
    }
    static TACOperand make_temp(const std::string &n) {
        TACOperand op; op.kind = TACOperandKind::TEMP; op.name = n; return op;
    }
    static TACOperand make_label(const std::string &n) {
        TACOperand op; op.kind = TACOperandKind::LABEL; op.name = n; return op;
    }
    static TACOperand make_string(const std::string &label) {
        TACOperand op; op.kind = TACOperandKind::STRING; op.name = label; return op;
    }
    static TACOperand make_global(const std::string &label) {
        TACOperand op; op.kind = TACOperandKind::GLOBAL; op.name = label; return op;
    }

    bool is_none() const { return kind == TACOperandKind::NONE; }
    bool is_const() const { return kind == TACOperandKind::CONST_INT; }
    bool is_var() const { return kind == TACOperandKind::VAR; }
    bool is_temp() const { return kind == TACOperandKind::TEMP; }
    bool is_label() const { return kind == TACOperandKind::LABEL; }
    bool is_address_const() const {
        return kind == TACOperandKind::STRING || kind == TACOperandKind::GLOBAL;
    }
    bool is_variable_or_temp() const { return is_var() || is_temp(); }

    std::string to_string() const;
    bool operator==(const TACOperand &other) const;
    bool operator!=(const TACOperand &other) const { return !(*this == other); }
};

struct TACInstr {
    TACOp op = TACOp::ASSIGN;
    TACOperand dest;
    TACOperand src1;
    TACOperand src2;
    std::vector<TACOperand> args;   /* CALL */
    std::string callee;             /* CALL */
    bool runtime_call = false;      /* CALL to a helper of the runtime (minigo_*) */
    int64_t imm = 0;                /* LOAD/STORE offset, ALLOC/MEMCPY size */
    PrintKind print_kind = PrintKind::INT;

    std::string to_string() const;
    /* Instruction has an effect besides defining dest (cannot be deleted). */
    bool has_side_effect() const;
};

struct TACFunc {
    std::string name;
    std::vector<std::string> params;
    std::vector<TACInstr> instrs;

    std::string to_string() const;
};

struct TACString {
    std::string label;
    std::string bytes;
};

struct TACGlobal {
    std::string label;
    std::string source_name;
    int64_t size = 8;
};

struct TACProgram {
    std::vector<TACFunc> funcs;
    std::vector<TACString> strings;
    std::vector<TACGlobal> globals;

    std::string to_string() const;
    void dump(std::ostream &os) const;
};

/* Lowers a type-checked AST program to three-address code. */
TACProgram lower_ast_to_tac(const ASTProgram *ast);

/* Shared by the IR printers: a printable form of a string literal. */
std::string quote_string(const std::string &bytes);

} // namespace minigo

#endif /* MINIGO_TAC_H */
