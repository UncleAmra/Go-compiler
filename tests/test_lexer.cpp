/* Unit tests for the lexer: keywords, operators, literals and automatic
 * semicolon insertion. Run by `make test`. */
#include <stdio.h>
#include <string.h>
#include <assert.h>
#include "minigo/lexer.h"

static void expect_tokens(const char *name, const char *src, const TokenType *want, size_t n) {
    Lexer l;
    lexer_init(&l, name, src, strlen(src));
    for (size_t i = 0; i < n; i++) {
        Token t = lexer_next_token(&l);
        if (t.type != want[i]) {
            fprintf(stderr, "%s: token %zu: got %s, want %s\n", name, i, token_type_name(t.type),
                    token_type_name(want[i]));
            assert(0);
        }
    }
    printf("[PASS] %s\n", name);
}

static void test_keywords_and_asi(void) {
    const char *src = "package main\nfunc foo() {\nreturn 42\n}\n";
    TokenType want[] = {
        TOKEN_PACKAGE, TOKEN_IDENT, TOKEN_SEMICOLON,
        TOKEN_FUNC, TOKEN_IDENT, TOKEN_LPAREN, TOKEN_RPAREN, TOKEN_LBRACE,
        TOKEN_RETURN, TOKEN_INT_LIT, TOKEN_SEMICOLON,
        TOKEN_RBRACE, TOKEN_SEMICOLON, TOKEN_EOF
    };
    expect_tokens("keywords and semicolon insertion", src, want, sizeof(want) / sizeof(want[0]));

    Lexer l;
    lexer_init(&l, "asi", src, strlen(src));
    lexer_next_token(&l);
    lexer_next_token(&l);
    Token semi = lexer_next_token(&l);
    assert(semi.is_auto_semicolon);
}

static void test_operators(void) {
    const char *src = "x := a + b * (c - 10) == 0 && !d || e != f << 2 >> 1 & g | h ^ i";
    TokenType want[] = {
        TOKEN_IDENT, TOKEN_COLON_ASSIGN, TOKEN_IDENT, TOKEN_PLUS, TOKEN_IDENT, TOKEN_STAR,
        TOKEN_LPAREN, TOKEN_IDENT, TOKEN_MINUS, TOKEN_INT_LIT, TOKEN_RPAREN, TOKEN_EQ_EQ,
        TOKEN_INT_LIT, TOKEN_AND_AND, TOKEN_EXCLAMATION, TOKEN_IDENT, TOKEN_OR_OR, TOKEN_IDENT,
        TOKEN_NOT_EQ, TOKEN_IDENT, TOKEN_SHL, TOKEN_INT_LIT, TOKEN_SHR, TOKEN_INT_LIT, TOKEN_AMP,
        TOKEN_IDENT, TOKEN_PIPE, TOKEN_IDENT, TOKEN_CARET, TOKEN_IDENT
    };
    expect_tokens("operators", src, want, sizeof(want) / sizeof(want[0]));
}

static void test_compound_assignment(void) {
    const char *src = "x += 1\ny *= 2; z %= 3\nf(a)\nw--\n/* multi\nline */ q /= 0x1F";
    TokenType want[] = {
        TOKEN_IDENT, TOKEN_PLUS_ASSIGN, TOKEN_INT_LIT, TOKEN_SEMICOLON,
        TOKEN_IDENT, TOKEN_STAR_ASSIGN, TOKEN_INT_LIT, TOKEN_SEMICOLON,
        TOKEN_IDENT, TOKEN_PERCENT_ASSIGN, TOKEN_INT_LIT, TOKEN_SEMICOLON,
        TOKEN_IDENT, TOKEN_LPAREN, TOKEN_IDENT, TOKEN_RPAREN, TOKEN_SEMICOLON,
        TOKEN_IDENT, TOKEN_DEC, TOKEN_SEMICOLON,
        TOKEN_IDENT, TOKEN_SLASH_ASSIGN, TOKEN_INT_LIT, TOKEN_SEMICOLON,
        TOKEN_EOF
    };
    expect_tokens("compound assignment, ++/--, block comments", src, want, sizeof(want) / sizeof(want[0]));
}

static void test_no_asi_after_operator(void) {
    /* a newline after a binary operator does not end the statement */
    const char *src = "x := a +\n b\n";
    TokenType want[] = {
        TOKEN_IDENT, TOKEN_COLON_ASSIGN, TOKEN_IDENT, TOKEN_PLUS, TOKEN_IDENT, TOKEN_SEMICOLON, TOKEN_EOF
    };
    expect_tokens("no semicolon after a trailing operator", src, want, sizeof(want) / sizeof(want[0]));
}

static void test_literals(void) {
    const char *src = "0x1F 42 9223372036854775807 \"a\\n\\\"b\"";
    Lexer l;
    lexer_init(&l, "literals", src, strlen(src));
    Token t = lexer_next_token(&l);
    assert(t.type == TOKEN_INT_LIT && t.int_val == 31);
    t = lexer_next_token(&l);
    assert(t.type == TOKEN_INT_LIT && t.int_val == 42);
    t = lexer_next_token(&l);
    assert(t.type == TOKEN_INT_LIT && t.int_val == INT64_MAX);
    t = lexer_next_token(&l);
    assert(t.type == TOKEN_STRING_LIT && t.length == 8);
    printf("[PASS] literals\n");
}

int main(void) {
    test_keywords_and_asi();
    test_operators();
    test_compound_assignment();
    test_no_asi_after_operator();
    test_literals();
    printf("all lexer tests passed\n");
    return 0;
}
