/* syntax.h - tokens and syntax trees, shared by lexer.c, parser.c, compiler.c */
#ifndef BOA_SYNTAX_H
#define BOA_SYNTAX_H

#include "boa.h"

#include <setjmp.h>

typedef enum {
    T_EOF, T_NEWLINE, T_INDENT, T_DEDENT,
    T_NAME, T_NUMBER, T_STRING, T_RAW,
    T_LPAREN, T_RPAREN, T_LBRACKET, T_RBRACKET, T_LBRACE, T_RBRACE,
    T_COMMA, T_COLON, T_DOT, T_DOTS, T_ARROW,
    T_ASSIGN, T_PLUS_EQ, T_MINUS_EQ, T_STAR_EQ, T_SLASH_EQ, T_FLOOR_EQ, T_PERCENT_EQ, T_POWER_EQ,
    T_PLUS, T_MINUS, T_STAR, T_SLASH, T_FLOOR, T_PERCENT, T_POWER,
    T_EQ, T_NE, T_LT, T_LE, T_GT, T_GE,
    /* keywords */
    T_AND, T_AS, T_ASK, T_CATCH, T_CLASS, T_ELSE, T_FAIL, T_FINALLY, T_FN, T_FOR, T_IF, T_IN, T_IS,
    T_NO, T_NONE, T_NOT, T_OR, T_OUTER, T_PASS, T_REPEAT, T_RETURN, T_SAY, T_SKIP, T_STOP, T_SUPER,
    T_TRY, T_USE, T_WHILE, T_YES
} TokenType;

typedef struct {
    TokenType type;
    const char *start;
    int len;
    int line;
    int col;
} Token;

/* Everything one compilation needs. Errors jump back to `failed`. */
typedef struct {
    Module *module;
    Arena *arena;
    struct Fs *current; /* the function being compiled */
    jmp_buf failed;
} Unit;

#if defined(__GNUC__) || defined(__clang__)
#define NORETURN __attribute__((noreturn))
#else
#define NORETURN
#endif

NORETURN void syntax_error(Unit *u, int line, int col, int len, const char *fmt, ...) PRINTF_LIKE(5, 6);
void *arena_alloc(Arena *a, size_t size);

/* `line` and `col` say where `source` starts, for the insides of "{...}". */
Token *tokenize(Unit *u, const char *source, int len, int line, int col, bool inside_text, int *count);

typedef enum {
    /* expressions */
    N_CONST, N_INTERP, N_NAME, N_LIST, N_MAP, N_BINARY, N_AND, N_OR, N_NOT, N_NEG, N_COMPARE,
    N_RANGE, N_CALL, N_ATTR, N_INDEX, N_TERNARY, N_LAMBDA, N_SUPER, N_SPREAD, N_NAMED,
    /* statements */
    N_SAY, N_EXPR, N_ASSIGN, N_AUGMENT, N_APPEND, N_IF, N_WHILE, N_REPEAT, N_FOR, N_FN, N_CLASS,
    N_EXTEND, N_RETURN, N_STOP, N_SKIP, N_PASS, N_FAIL, N_TRY, N_CATCH, N_USE, N_OUTER, N_BLOCK
} NodeType;

typedef struct {
    Node **items;
    int count;
    int cap;
} NodeList;

typedef struct {
    Text *name;
    NodeList params;   /* N_NAME nodes; `a` holds a default, if any */
    bool variadic;     /* the last one collects the rest */
    bool method;       /* has `self` */
    Node *body;        /* N_BLOCK */
} Func;

struct Node {
    NodeType type;
    int line, col, len;
    int op;            /* a TokenType */
    int depth;         /* height of the tree below, to refuse absurd ones */
    Text *name, *name2;
    Value value;
    Node *a, *b, *c;
    NodeList list, list2;
    int *ops;          /* N_COMPARE: one operator between each operand */
    Func *fn;
};

Node *parse(Unit *u, const char *source);

#endif
