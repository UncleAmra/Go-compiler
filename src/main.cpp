/* minigo driver: runs the pipeline and stops at the stage asked for on the command line.
 *
 *   source -> tokens -> AST -> typed AST -> TAC -> CFG -> SSA -> (O1) -> x86-64 asm -> gcc
 *                                         \-> interpreter (-interp)
 *
 * Exit status: 0 success, 1 error in the source program, 2 internal/tool failure.
 */
#include <iostream>
#include <fstream>
#include <string>
#include <cstdlib>
#include <cstring>

#include "minigo/common.h"
#include "minigo/lexer.h"
#include "minigo/parser.h"
#include "minigo/typecheck.h"
#include "minigo/interp.h"
#include "minigo/tac.h"
#include "minigo/cfg.h"
#include "minigo/ssa.h"
#include "minigo/opt.h"
#include "minigo/codegen_ssa.h"

static void print_usage(const char *prog) {
    std::cout <<
        "minigo - a compiler for a subset of Go, targeting x86-64\n"
        "\n"
        "usage: " << prog << " [options] file.go\n"
        "\n"
        "  -o <file>       output file (executable, or assembly with -S)\n"
        "  -S              stop after code generation, write assembly (stdout if no -o)\n"
        "  -O0 / -O1       disable / enable SSA optimizations (default -O0)\n"
        "  -target <os>    calling convention of the generated code: windows or linux\n"
        "                  (default: the host; linking requires target == host)\n"
        "  --parse-only    stop after parsing\n"
        "  --type-only     stop after type checking (also: -typecheck)\n"
        "  -interp         run the program with the AST interpreter instead of compiling it\n"
        "  -dump-tokens    print the token stream\n"
        "  -dump-ast       print the abstract syntax tree\n"
        "  -dump-tac       print the three-address code\n"
        "  -dump-cfg       print the control-flow graph with dominator information\n"
        "  -dump-ssa       print the SSA form (with -O1: before and after optimization)\n"
        "  -h, --help      show this help\n"
        "\n"
        "exit status: 0 ok, 1 error in the program, 2 internal or tool error\n"
        "(with -interp: the exit status of the program itself)\n";
}

struct Cleanup {
    Arena *arena = nullptr;
    char *source = nullptr;
    ~Cleanup() {
        if (arena) arena_free_all(arena);
        free(source);
    }
};

int main(int argc, char **argv) {
    const char *source_path = nullptr;
    const char *output_path = nullptr;
    bool dump_tokens = false, dump_ast = false, parse_only = false, type_only = false;
    bool dump_tac = false, dump_cfg = false, dump_ssa = false;
    bool optimize = false, emit_assembly = false, interpret = false;
#if defined(_WIN32) || defined(__CYGWIN__)
    bool target_windows = true;
#else
    bool target_windows = false;
#endif

    for (int i = 1; i < argc; ++i) {
        const char *a = argv[i];
        if (!strcmp(a, "-dump-tokens")) dump_tokens = true;
        else if (!strcmp(a, "-dump-ast")) dump_ast = true;
        else if (!strcmp(a, "--parse-only")) parse_only = true;
        else if (!strcmp(a, "--type-only") || !strcmp(a, "-typecheck")) type_only = true;
        else if (!strcmp(a, "-interp")) interpret = true;
        else if (!strcmp(a, "-dump-tac")) dump_tac = true;
        else if (!strcmp(a, "-dump-cfg")) dump_cfg = true;
        else if (!strcmp(a, "-dump-ssa")) dump_ssa = true;
        else if (!strcmp(a, "-O1") || !strcmp(a, "-opt")) optimize = true;
        else if (!strcmp(a, "-O0")) optimize = false;
        else if (!strcmp(a, "-S")) emit_assembly = true;
        else if (!strcmp(a, "-target")) {
            if (i + 1 >= argc || (strcmp(argv[i + 1], "windows") && strcmp(argv[i + 1], "linux"))) {
                std::cerr << "minigo: -target expects 'windows' or 'linux'\n";
                return 2;
            }
            target_windows = !strcmp(argv[++i], "windows");
        }
        else if (!strcmp(a, "-o")) {
            if (i + 1 >= argc) {
                std::cerr << "minigo: -o requires an argument\n";
                return 2;
            }
            output_path = argv[++i];
        } else if (!strcmp(a, "-h") || !strcmp(a, "--help")) {
            print_usage(argv[0]);
            return 0;
        } else if (a[0] == '-') {
            std::cerr << "minigo: unknown option " << a << "\n";
            print_usage(argv[0]);
            return 2;
        } else {
            source_path = a;
        }
    }
    if (!source_path) {
        print_usage(argv[0]);
        return 2;
    }

    Cleanup cleanup;
    size_t source_len = 0;
    cleanup.source = read_file_to_string(source_path, &source_len);
    if (!cleanup.source) {
        std::cerr << "minigo: cannot open " << source_path << "\n";
        return 2;
    }
    const char *source = cleanup.source;

    /* 1. Lexical analysis */
    if (dump_tokens) {
        Lexer lexer;
        lexer_init(&lexer, source_path, source, source_len);
        for (;;) {
            Token tok = lexer_next_token(&lexer);
            token_print(&tok);
            if (tok.type == TOKEN_EOF) break;
        }
        return g_error_count ? 1 : 0;
    }

    /* 2. Parsing */
    Arena arena;
    arena_init(&arena, 64 * 1024);
    cleanup.arena = &arena;
    Parser parser;
    parser_init(&parser, source_path, source, source_len, &arena);
    ASTProgram *ast = parser_parse_program(&parser);
    if (parser.had_error || g_error_count) return 1;
    if (dump_ast) {
        ast_dump(ast, stdout);
        return 0;
    }
    if (parse_only) return 0;

    /* 3. Semantic analysis */
    TypeChecker tc;
    typechecker_init(&tc, &arena);
    diag_begin_buffering();
    bool typed_ok = typecheck_program(&tc, ast);
    diag_flush();
    if (!typed_ok || g_error_count) return 1;
    if (type_only) return 0;

    /* Alternative back end: evaluate the typed AST directly (lecture 2). */
    if (interpret) return minigo::interpret_program(ast);

    /* 4. Three-address code */
    minigo::TACProgram tac = minigo::lower_ast_to_tac(ast);
    if (dump_tac) {
        tac.dump(std::cout);
        return 0;
    }

    /* 5. Control-flow graph and dominators */
    minigo::CFGProgram cfg = minigo::build_cfg(tac);
    if (dump_cfg) {
        cfg.dump(std::cout);
        return 0;
    }

    /* 6. SSA construction and 7. optimization */
    minigo::SSAProgram ssa = minigo::convert_cfg_to_ssa(cfg);
    if (optimize) minigo::optimize_program(ssa, dump_ssa, std::cout);
    if (dump_ssa) {
        if (!optimize) ssa.dump(std::cout);
        return 0;
    }

    /* 8. x86-64 code generation */
    minigo::CodegenOptions cg;
    cg.is_windows_target = target_windows;

    if (emit_assembly) {
        if (output_path) {
            if (!minigo::generate_x86_assembly_file(ssa, output_path, cg)) {
                std::cerr << "minigo: cannot write " << output_path << "\n";
                return 2;
            }
        } else {
            minigo::generate_x86_assembly(ssa, std::cout, cg);
        }
        return 0;
    }

    /* 9. Assemble and link with gcc */
#if defined(_WIN32) || defined(__CYGWIN__)
    std::string bin_out = output_path ? output_path : "a.exe";
    /* Windows gives a thread 1 MB of stack by default; Go programs expect to recurse
     * much deeper, so reserve 256 MB (address space only, committed on demand). */
    const char *link_flags = " -Wl,--stack,268435456";
#else
    std::string bin_out = output_path ? output_path : "a.out";
    const char *link_flags = " -no-pie";
#endif
    std::string asm_path = bin_out + ".minigo.s";
    if (!minigo::generate_x86_assembly_file(ssa, asm_path, cg)) {
        std::cerr << "minigo: cannot write " << asm_path << "\n";
        return 2;
    }
    std::string cmd = std::string("gcc") + link_flags + " -o \"" + bin_out + "\" \"" + asm_path + "\"";
    int rc = system(cmd.c_str());
    remove(asm_path.c_str());
    if (rc != 0) {
        std::cerr << "minigo: assembler/linker (gcc) failed\n";
        return 2;
    }
    return 0;
}
