/* parser.c - turns tokens into a syntax tree.
 *
 * Nearly every message here is something a beginner will read, so each says
 * what is wrong and, where possible, what to write instead. */
#include "syntax.h"

#include <ctype.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

#define MAX_NESTING 200
#define MAX_TREE 1500

typedef struct {
    Unit *u;
    Token *tokens;
    int at, count;
    int nesting;
} Parser;

static Node *expression(Parser *p);
static Node *statement(Parser *p);
static Node *block(Parser *p, const char *what);

/* ------------------------------------------------------------------ helpers */

static Token *peek(Parser *p) { return &p->tokens[p->at]; }
static Token *ahead(Parser *p, int n) {
    int i = p->at + n;
    return &p->tokens[i < p->count ? i : p->count - 1];
}
static Token *advance(Parser *p) {
    Token *t = &p->tokens[p->at];
    if (p->at < p->count - 1) p->at++;
    return t;
}
static bool match(Parser *p, TokenType type) {
    if (peek(p)->type != type) return false;
    advance(p);
    return true;
}
static bool is_word(Token *t, const char *word) {
    return t->type == T_NAME && t->len == (int)strlen(word) && memcmp(t->start, word, (size_t)t->len) == 0;
}

#define FAIL_AT(t, ...) syntax_error(p->u, (t)->line, (t)->col, (t)->len, __VA_ARGS__)

static void check_foreign(Parser *p, Token *t) {
    if (t->type != T_NAME) return;
    const char *hint = foreign_hint(t->start, t->len);
    if (hint) FAIL_AT(t, "%s", hint);
}

NORETURN static void unexpected(Parser *p, const char *wanted) {
    Token *t = peek(p);
    if (t->type == T_ASSIGN)
        FAIL_AT(t, "One = stores a value. To check whether two things are equal, use ==");
    if (t->type == T_NEWLINE || t->type == T_EOF || t->type == T_INDENT || t->type == T_DEDENT)
        FAIL_AT(t, "This line stops too early. I expected %s.", wanted);
    check_foreign(p, t);
    FAIL_AT(t, "I didn't expect \"%.*s\" here. I expected %s.", t->len > 40 ? 40 : t->len, t->start, wanted);
}

static Token *expect(Parser *p, TokenType type, const char *wanted) {
    if (peek(p)->type != type) unexpected(p, wanted);
    return advance(p);
}

static void end_of_line(Parser *p) {
    Token *t = peek(p);
    if (t->type == T_EOF || t->type == T_DEDENT) return;
    if (t->type == T_NEWLINE) {
        advance(p);
        return;
    }
    if (p->at > 0) {
        Token *before = &p->tokens[p->at - 1];
        if (before->type == T_NAME) check_foreign(p, before);
        if (t->type == T_ELSE || t->type == T_CATCH || t->type == T_FINALLY)
            FAIL_AT(t, "`%.*s` needs to go on its own line.", t->len, t->start);
        if ((before->type == T_NAME || before->type == T_STRING || before->type == T_NUMBER) &&
            (t->type == T_NAME || t->type == T_STRING || t->type == T_NUMBER))
            FAIL_AT(t, "Something is missing before this. Did you forget a comma, an operator or brackets?");
    }
    unexpected(p, "the line to end here");
}

static Node *new_node(Parser *p, NodeType type, Token *t) {
    Node *n = arena_alloc(p->u->arena, sizeof(Node));
    memset(n, 0, sizeof *n);
    n->type = type;
    n->line = t->line;
    n->col = t->col;
    n->len = t->len;
    n->value = NONE;
    return n;
}

/* Makes a node cover the source from its start to the last token read. */
static Node *finish(Parser *p, Node *n) {
    Token *last = &p->tokens[p->at > 0 ? p->at - 1 : 0];
    if (last->line == n->line && last->col + last->len > n->col + n->len) n->len = last->col + last->len - n->col;
    return n;
}

static void push(Parser *p, NodeList *l, Node *n) {
    if (l->count == l->cap) {
        int cap = l->cap ? l->cap * 2 : 4;
        Node **more = arena_alloc(p->u->arena, sizeof(Node *) * (size_t)cap);
        if (l->count) memcpy(more, l->items, sizeof(Node *) * (size_t)l->count);
        l->items = more;
        l->cap = cap;
    }
    l->items[l->count++] = n;
}

static Text *token_text(Token *t) { return text_intern(t->start, t->len); }

/* Long chains such as a + b + c + ... make deep trees. */
static Node *deepen(Parser *p, Node *n, Node *child) {
    n->depth = child->depth + 1;
    if (n->depth > MAX_TREE)
        syntax_error(p->u, n->line, n->col, 1, "This is too long for one step. Split it into smaller steps.");
    return n;
}

static void enter(Parser *p) {
    if (++p->nesting > MAX_NESTING) FAIL_AT(peek(p), "There is too much nested inside other things here.");
}

static Text *hidden_name(Parser *p, const char *name) {
    (void)p;
    return text_intern_c(name);
}

/* --------------------------------------------------------------------- text */

static Text *unescape(Parser *p, Token *t, const char *s, const char *end) {
    Buffer b = {0};
    while (s < end) {
        if (*s == '\r') { /* Windows line endings read like any other */
            s++;
            continue;
        }
        if (*s != '\\') {
            buf_char(&b, *s++);
            continue;
        }
        s++;
        char c = *s++;
        switch (c) {
        case 'n': buf_char(&b, '\n'); break;
        case 't': buf_char(&b, '\t'); break;
        case 'r': buf_char(&b, '\r'); break;
        case '0': buf_char(&b, '\0'); break;
        case 'e': buf_char(&b, 27); break;
        case '\n': break; /* a backslash at the end joins two lines */
        case '\r': break;
        case '\\': case '"': case '\'': case '{': case '}': case '`': buf_char(&b, c); break;
        case 'u': {
            uint32_t code = 0;
            int digits = 0;
            if (s < end && *s == '{') {
                s++;
                while (s < end && isxdigit((unsigned char)*s) && digits < 7) {
                    int d = tolower((unsigned char)*s++);
                    code = code * 16 + (uint32_t)(d <= '9' ? d - '0' : d - 'a' + 10);
                    digits++;
                }
            }
            if (!digits || s >= end || *s != '}' || code > 0x10FFFF || (code >= 0xD800 && code < 0xE000)) {
                buf_free(&b);
                FAIL_AT(t, "A \\u character looks like this: \\u{1F40D}");
            }
            s++;
            char out[4];
            buf_add(&b, out, utf8_encode(code, out));
            break;
        }
        default:
            buf_free(&b);
            FAIL_AT(t, "I don't know \\%c. For a plain backslash, write \\\\ or use `backquotes`.", c);
        }
    }
    Text *text = text_intern(b.data ? b.data : "", b.len);
    buf_free(&b);
    return text;
}

static const char *skip_nested(const char *s, const char *end) {
    /* The lexer has already checked that everything here is closed. */
    char quote = *s;
    bool triple = quote != '`' && end - s >= 3 && s[1] == quote && s[2] == quote;
    s += triple ? 3 : 1;
    while (s < end) {
        if (quote != '`' && *s == '\\') {
            s += s + 2 < end && s[1] == 'u' && s[2] == '{' ? 3 : 2;
        } else if (triple ? end - s >= 3 && s[0] == quote && s[1] == quote && s[2] == quote : *s == quote) {
            return s + (triple ? 3 : 1);
        } else if (quote != '`' && *s == '{') {
            int depth = 0;
            for (;;) {
                if (*s == '"' || *s == '\'' || *s == '`') {
                    s = skip_nested(s, end);
                    continue;
                }
                if (*s == '{') depth++;
                if (*s == '}' && --depth == 0) break;
                s++;
            }
            s++;
        } else {
            s++;
        }
    }
    return end;
}

static Node *text_literal(Parser *p) {
    Token *t = advance(p);
    const char *s = t->start, *end = t->start + t->len;
    Node *whole = new_node(p, N_CONST, t);
    if (t->type == T_RAW) {
        Buffer b = {0};
        for (const char *c = s + 1; c < end - 1; c++)
            if (*c != '\r') buf_char(&b, *c);
        whole->value = OBJ(text_intern(b.data ? b.data : "", b.len));
        buf_free(&b);
        return whole;
    }
    bool triple = t->len >= 6 && s[1] == s[0] && s[2] == s[0];
    s += triple ? 3 : 1;
    end -= triple ? 3 : 1;
    int line = t->line, col = t->col + (triple ? 3 : 1);
    /* A long text may start on the line after its quotes. */
    if (triple && s < end && *s == '\r') s++;
    if (triple && s < end && *s == '\n') {
        s++;
        line++;
        col = 1;
    }

    NodeList parts = {0};
    const char *piece = s;
    while (s < end) {
        if (*s == '\\') {
            if (s + 1 < end && s[1] == '\n') line++, col = 0;
            bool code = s + 2 < end && s[1] == 'u' && s[2] == '{';
            s += 2;
            col += 2;
            while (code && s < end && *s != '}') s++, col++;
            continue;
        }
        if (*s != '{') {
            if (*s == '\n') line++, col = 1;
            else if (((unsigned char)*s & 0xC0) != 0x80) col++;
            s++;
            continue;
        }
        if (s > piece) {
            Node *text = new_node(p, N_CONST, t);
            text->value = OBJ(unescape(p, t, piece, s));
            push(p, &parts, text);
        }
        const char *start = ++s;
        col++;
        int depth = 1;
        for (;;) {
            if (*s == '"' || *s == '\'' || *s == '`') {
                s = skip_nested(s, end);
                continue;
            }
            if (*s == '{') depth++;
            if (*s == '}' && --depth == 0) break;
            s++;
        }
        Parser inner = {.u = p->u, .nesting = p->nesting + 1};
        inner.tokens = tokenize(p->u, start, (int)(s - start), line, col, true, &inner.count);
        if (inner.count == 1)
            syntax_error(p->u, line, col - 1, 2, "There's nothing inside these {}. To show { in text, write \\{ instead.");
        Node *value = expression(&inner);
        if (peek(&inner)->type != T_EOF) {
            Token *extra = peek(&inner);
            syntax_error(p->u, extra->line, extra->col, extra->len,
                         "I can't understand this part inside {...}. To show { in text, write \\{ instead.");
        }
        push(p, &parts, value);
        for (const char *c = start; c <= s; c++) {
            if (*c == '\n') line++, col = 1;
            else if (((unsigned char)*c & 0xC0) != 0x80) col++;
        }
        piece = ++s;
    }
    if (parts.count == 0) {
        whole->value = OBJ(unescape(p, t, piece, end));
        return whole;
    }
    if (end > piece) {
        Node *text = new_node(p, N_CONST, t);
        text->value = OBJ(unescape(p, t, piece, end));
        push(p, &parts, text);
    }
    whole->type = N_INTERP;
    whole->list = parts;
    return whole;
}

/* -------------------------------------------------------------- expressions */

static void skip_newlines(Parser *p) {
    while (peek(p)->type == T_NEWLINE) advance(p);
}

static Node *lambda(Parser *p) {
    Token *start = peek(p);
    Func *fn = arena_alloc(p->u->arena, sizeof(Func));
    memset(fn, 0, sizeof *fn);
    fn->name = text_intern_c("=>");
    if (match(p, T_LPAREN)) {
        while (peek(p)->type != T_RPAREN) {
            Token *t = expect(p, T_NAME, "a name");
            Node *param = new_node(p, N_NAME, t);
            param->name = token_text(t);
            push(p, &fn->params, param);
            if (!match(p, T_COMMA)) break;
        }
        expect(p, T_RPAREN, ") after the names");
    } else {
        Token *t = advance(p);
        Node *param = new_node(p, N_NAME, t);
        param->name = token_text(t);
        push(p, &fn->params, param);
    }
    expect(p, T_ARROW, "=>");
    Node *result = new_node(p, N_RETURN, peek(p));
    if (peek(p)->type == T_SAY) {
        Token *say = advance(p);
        result = new_node(p, N_SAY, say);
        push(p, &result->list, expression(p));
    } else {
        result->a = expression(p);
    }
    fn->body = new_node(p, N_BLOCK, start);
    push(p, &fn->body->list, result);
    Node *n = new_node(p, N_LAMBDA, start);
    n->fn = fn;
    return finish(p, n);
}

/* Is this "(" the start of (a, b) => ...? */
static bool lambda_ahead(Parser *p) {
    int i = p->at + 1;
    while (p->tokens[i].type == T_NAME || p->tokens[i].type == T_COMMA) i++;
    return p->tokens[i].type == T_RPAREN && p->tokens[i + 1].type == T_ARROW;
}

/* [value for x in items if test] becomes a small function that is called
 * straight away, so x does not leak out. */
static Node *comprehension(Parser *p, Token *start, Node *value) {
    Token *t = advance(p); /* for */
    Text *input = hidden_name(p, "%items"), *output = hidden_name(p, "%result");
    Node *loop = new_node(p, N_FOR, t);
    Token *name = expect(p, T_NAME, "a name for each item");
    loop->name = token_text(name);
    if (match(p, T_COMMA)) loop->name2 = token_text(expect(p, T_NAME, "a second name"));
    expect(p, T_IN, "`in`");
    Node *items = expression(p);
    loop->a = new_node(p, N_NAME, t);
    loop->a->name = input;
    Node *append = new_node(p, N_APPEND, start);
    append->name = output;
    append->a = value;
    Node *body = new_node(p, N_BLOCK, t);
    if (peek(p)->type == T_IF) {
        Node *test = new_node(p, N_IF, advance(p));
        test->a = expression(p);
        test->b = new_node(p, N_BLOCK, t);
        push(p, &test->b->list, append);
        push(p, &body->list, test);
    } else {
        push(p, &body->list, append);
    }
    loop->b = body;
    skip_newlines(p);
    expect(p, T_RBRACKET, "] to close the list");

    Func *fn = arena_alloc(p->u->arena, sizeof(Func));
    memset(fn, 0, sizeof *fn);
    fn->name = text_intern_c("[...]");
    Node *param = new_node(p, N_NAME, t);
    param->name = input;
    push(p, &fn->params, param);
    fn->body = new_node(p, N_BLOCK, t);
    Node *assign = new_node(p, N_ASSIGN, start), *target = new_node(p, N_NAME, start);
    target->name = output;
    push(p, &assign->list, target);
    assign->a = new_node(p, N_LIST, start);
    push(p, &fn->body->list, assign);
    push(p, &fn->body->list, loop);
    Node *give = new_node(p, N_RETURN, start);
    give->a = new_node(p, N_NAME, start);
    give->a->name = output;
    push(p, &fn->body->list, give);
    Node *call = new_node(p, N_CALL, start);
    call->a = new_node(p, N_LAMBDA, start);
    call->a->fn = fn;
    push(p, &call->list, items);
    return finish(p, call);
}

static Node *list_literal(Parser *p) {
    Token *start = advance(p);
    Node *n = new_node(p, N_LIST, start);
    while (peek(p)->type != T_RBRACKET) {
        Node *item = expression(p);
        if (peek(p)->type == T_FOR && n->list.count == 0) return comprehension(p, start, item);
        push(p, &n->list, item);
        if (!match(p, T_COMMA)) break;
    }
    expect(p, T_RBRACKET, "a comma or ]");
    return finish(p, n);
}

static Node *map_literal(Parser *p) {
    Token *start = advance(p);
    Node *n = new_node(p, N_MAP, start);
    while (peek(p)->type != T_RBRACE) {
        Token *t = peek(p);
        Node *key;
        if (ahead(p, 1)->type == T_COLON && (t->type == T_NAME || (t->type >= T_AND && t->type <= T_YES))) {
            /* {name: "Sam"}: a bare word is a text key. */
            advance(p);
            key = new_node(p, N_CONST, t);
            key->value = OBJ(token_text(t));
        } else {
            key = expression(p);
        }
        expect(p, T_COLON, "a : between the key and its value");
        push(p, &n->list, key);
        push(p, &n->list2, expression(p));
        if (!match(p, T_COMMA)) break;
    }
    expect(p, T_RBRACE, "a comma or }");
    return finish(p, n);
}

static void arguments(Parser *p, Node *call) {
    while (peek(p)->type != T_RPAREN) {
        Token *t = peek(p);
        Node *arg;
        if (t->type == T_NAME && ahead(p, 1)->type == T_ASSIGN) {
            advance(p);
            advance(p);
            arg = new_node(p, N_NAMED, t);
            arg->name = token_text(t);
            arg->a = expression(p);
            call->op = 1; /* needs the general calling sequence */
        } else {
            arg = expression(p);
            if (peek(p)->type == T_DOTS) {
                Node *spread = new_node(p, N_SPREAD, advance(p));
                spread->a = arg;
                arg = spread;
                call->op = 1;
            } else if (call->op && call->list.items[call->list.count - 1]->type == N_NAMED) {
                FAIL_AT(t, "Values with a name (like size = 3) must come last.");
            }
        }
        push(p, &call->list, arg);
        if (!match(p, T_COMMA)) break;
    }
    expect(p, T_RPAREN, "a comma or )");
    if (call->list.count > MAX_ARGS) call->op = 1;
}

static bool is_keyword(Token *t) { return t->type >= T_AND && t->type <= T_YES; }

static Text *member_name(Parser *p) {
    Token *t = peek(p);
    if (t->type != T_NAME && !is_keyword(t)) unexpected(p, "a name after the dot");
    advance(p);
    return token_text(t);
}

static Node *primary(Parser *p) {
    Token *t = peek(p);
    Node *n;
    switch (t->type) {
    case T_NUMBER:
        advance(p);
        n = new_node(p, N_CONST, t);
        if (!parse_number(t->start, t->len, &n->value)) FAIL_AT(t, "This isn't a number I can read.");
        return n;
    case T_STRING:
    case T_RAW:
        return text_literal(p);
    case T_YES:
    case T_NO:
        advance(p);
        n = new_node(p, N_CONST, t);
        n->value = BOOL(t->type == T_YES);
        return n;
    case T_NONE:
        advance(p);
        return new_node(p, N_CONST, t);
    case T_NAME:
        if (ahead(p, 1)->type == T_ARROW) return lambda(p);
        advance(p);
        n = new_node(p, N_NAME, t);
        n->name = token_text(t);
        return n;
    case T_LPAREN: {
        if (lambda_ahead(p)) return lambda(p);
        advance(p);
        n = expression(p);
        if (peek(p)->type == T_COMMA) FAIL_AT(peek(p), "To keep several values together, use a list: [1, 2, 3]");
        expect(p, T_RPAREN, ")");
        return n;
    }
    case T_LBRACKET:
        return list_literal(p);
    case T_LBRACE:
        return map_literal(p);
    case T_SUPER:
        advance(p);
        n = new_node(p, N_SUPER, t);
        if (peek(p)->type != T_DOT) unexpected(p, "a method, like super.init()");
        advance(p);
        n->name = member_name(p);
        if (peek(p)->type != T_LPAREN) unexpected(p, "( to call the parent's method");
        return n;
    case T_ASK:
        FAIL_AT(t, "Put `ask` in brackets here: (ask \"...\")");
    case T_FN:
        FAIL_AT(t, "Short functions in Boa look like this: x => x * 2. For longer ones, write the fn on its own first.");
    default:
        unexpected(p, "a value");
    }
}

static Node *postfix(Parser *p) {
    Token *start = peek(p);
    Node *n = primary(p);
    for (;;) {
        Token *t = peek(p);
        Node *outer;
        if (t->type == T_LPAREN) {
            advance(p);
            outer = new_node(p, N_CALL, start);
            outer->a = n;
            arguments(p, outer);
        } else if (t->type == T_LBRACKET) {
            advance(p);
            outer = new_node(p, N_INDEX, start);
            outer->a = n;
            outer->b = expression(p);
            if (peek(p)->type == T_COLON) FAIL_AT(peek(p), "To take several items in Boa, use `to`: items[0 to 2]");
            expect(p, T_RBRACKET, "]");
        } else if (t->type == T_DOT) {
            advance(p);
            Token *name = peek(p);
            outer = new_node(p, N_ATTR, start);
            outer->a = n;
            outer->name = member_name(p);
            outer->line = name->line; /* long chains span several lines */
            outer->col = name->line == start->line ? start->col : name->col;
        } else {
            return n;
        }
        finish(p, outer);
        n = deepen(p, outer, n);
    }
}

static Node *unary(Parser *p);

static Node *power(Parser *p) {
    Node *left = postfix(p);
    if (peek(p)->type != T_POWER) return left;
    Token *t = advance(p);
    Node *n = new_node(p, N_BINARY, t);
    n->op = T_POWER;
    n->a = left;
    n->b = unary(p); /* so 2 ** -1 works, and ** groups to the right */
    return deepen(p, n, n->a->depth > n->b->depth ? n->a : n->b);
}

static Node *sum(Parser *p);

static Node *unary(Parser *p) {
    Token *t = peek(p);
    if (t->type == T_MINUS || t->type == T_PLUS) {
        enter(p);
        advance(p);
        Node *inner = unary(p);
        p->nesting--;
        if (t->type == T_PLUS) return inner;
        if (inner->type == N_CONST && IS_NUMBER(inner->value) && inner->line == t->line) {
            num_neg(inner->value, &inner->value);
            return inner;
        }
        Node *n = new_node(p, N_NEG, t);
        n->a = inner;
        return finish(p, n);
    }
    if (t->type == T_ASK) {
        /* ask "Name? " is the same as ask("Name? ") */
        enter(p);
        advance(p);
        Node *call = new_node(p, N_CALL, t);
        call->a = new_node(p, N_NAME, t);
        call->a->name = text_intern_c("ask");
        TokenType next = peek(p)->type;
        if (next == T_LPAREN) {
            advance(p);
            arguments(p, call);
        } else if (next != T_NEWLINE && next != T_EOF && next != T_RPAREN && next != T_COMMA && next != T_RBRACKET) {
            push(p, &call->list, sum(p));
        }
        p->nesting--;
        return finish(p, call);
    }
    return power(p);
}

static Node *binary(Parser *p, TokenType op, Token *t, Node *a, Node *b) {
    Node *n = new_node(p, N_BINARY, t);
    n->op = (int)op;
    n->a = a;
    n->b = b;
    return deepen(p, n, a->depth > b->depth ? a : b);
}

static Node *product(Parser *p) {
    Node *left = unary(p);
    for (;;) {
        Token *t = peek(p);
        if (t->type != T_STAR && t->type != T_SLASH && t->type != T_FLOOR && t->type != T_PERCENT) return left;
        advance(p);
        left = binary(p, t->type, t, left, unary(p));
    }
}

static Node *sum(Parser *p) {
    Node *left = product(p);
    for (;;) {
        Token *t = peek(p);
        if (t->type != T_PLUS && t->type != T_MINUS) return left;
        advance(p);
        left = binary(p, t->type, t, left, product(p));
    }
}

/* `to` and `by` only mean something between two values, so they stay free
 * to use as names. */
static Node *range(Parser *p) {
    Node *left = sum(p);
    if (!is_word(peek(p), "to")) return left;
    Node *n = new_node(p, N_RANGE, advance(p));
    n->a = left;
    n->b = sum(p);
    if (is_word(peek(p), "by")) {
        advance(p);
        n->c = sum(p);
    }
    return n;
}

static int comparison_operator(Parser *p) {
    Token *t = peek(p);
    switch (t->type) {
    case T_EQ: case T_NE: case T_LT: case T_LE: case T_GT: case T_GE: case T_IN:
        advance(p);
        return (int)t->type;
    case T_IS:
        advance(p);
        if (match(p, T_NOT)) return -(int)T_IS;
        return (int)T_IS;
    case T_NOT:
        if (ahead(p, 1)->type != T_IN) return 0;
        advance(p);
        advance(p);
        return -(int)T_IN;
    default:
        return 0;
    }
}

static Node *comparison(Parser *p) {
    Node *first = range(p);
    Token *t = peek(p);
    int op = comparison_operator(p);
    if (!op) return first;
    Node *n = new_node(p, N_COMPARE, t);
    int ops[16];
    int count = 0;
    push(p, &n->list, first);
    while (op) {
        if (count == 16) FAIL_AT(t, "There are too many comparisons in a row here.");
        ops[count++] = op;
        push(p, &n->list, range(p));
        op = comparison_operator(p);
    }
    n->ops = arena_alloc(p->u->arena, sizeof(int) * (size_t)count);
    memcpy(n->ops, ops, sizeof(int) * (size_t)count);
    return n;
}

static Node *negation(Parser *p) {
    if (peek(p)->type != T_NOT) return comparison(p);
    enter(p);
    Node *n = new_node(p, N_NOT, advance(p));
    n->a = negation(p);
    p->nesting--;
    return n;
}

static Node *both(Parser *p) {
    Node *left = negation(p);
    while (peek(p)->type == T_AND) {
        Node *n = new_node(p, N_AND, advance(p));
        n->a = left;
        n->b = negation(p);
        left = deepen(p, n, left);
    }
    return left;
}

static Node *either(Parser *p) {
    Node *left = both(p);
    while (peek(p)->type == T_OR) {
        Token *t = advance(p), *next = peek(p);
        Node *n = new_node(p, N_OR, t);
        n->a = left;
        n->b = both(p);
        /* x == 1 or 2 is always yes, which nobody means. */
        if (left->type == N_COMPARE && left->ops[0] == T_EQ && n->b->type == N_CONST &&
            (IS_TEXT(n->b->value) || IS_NUMBER(n->b->value)))
            FAIL_AT(next, "Each side of `or` needs its own comparison, like: x == 1 or x == 2. You can also write: x in [1, 2]");
        left = deepen(p, n, left);
    }
    return left;
}

/* `x if test else y`. In a comprehension's items, `if` starts the filter
 * instead, so only claim it when an `else` follows. */
static bool else_ahead(Parser *p) {
    int depth = 0;
    for (int i = p->at + 1; i < p->count; i++) {
        switch (p->tokens[i].type) {
        case T_LPAREN: case T_LBRACKET: case T_LBRACE: depth++; break;
        case T_RPAREN: case T_RBRACKET: case T_RBRACE:
            if (depth-- == 0) return false;
            break;
        case T_ELSE:
            if (depth == 0) return true;
            break;
        case T_NEWLINE: case T_EOF: return false;
        case T_COMMA:
            if (depth == 0) return false;
            break;
        default: break;
        }
    }
    return false;
}

static Node *expression(Parser *p) {
    enter(p);
    Node *value = either(p);
    if (peek(p)->type == T_IF && else_ahead(p)) {
        Node *n = new_node(p, N_TERNARY, advance(p));
        n->b = value;
        n->a = either(p);
        expect(p, T_ELSE, "`else`");
        n->c = expression(p);
        value = n;
    }
    p->nesting--;
    return value;
}

/* --------------------------------------------------------------- statements */

static Node *simple_statement(Parser *p);

/* The indented lines under a statement. A colon is allowed but not needed;
 * after a colon, one short step may share the line. */
static Node *block(Parser *p, const char *what) {
    Node *n = new_node(p, N_BLOCK, peek(p));
    bool colon = match(p, T_COLON);
    if (peek(p)->type != T_NEWLINE) {
        if (!colon) unexpected(p, "the line to end here");
        push(p, &n->list, simple_statement(p));
        return n;
    }
    Token *line_end = advance(p);
    if (peek(p)->type != T_INDENT) {
        Token *t = peek(p);
        if (t->type == T_EOF || t->type == T_DEDENT) t = line_end;
        FAIL_AT(t, "The steps inside %s need to be indented. Put 4 spaces before them.", what);
    }
    advance(p);
    enter(p);
    while (peek(p)->type != T_DEDENT && peek(p)->type != T_EOF) push(p, &n->list, statement(p));
    p->nesting--;
    match(p, T_DEDENT);
    return n;
}

static void parameters(Parser *p, Func *fn) {
    bool optional = false;
    while (peek(p)->type != T_RPAREN) {
        Token *t = expect(p, T_NAME, "a name");
        Node *param = new_node(p, N_NAME, t);
        param->name = token_text(t);
        for (int i = 0; i < fn->params.count; i++)
            if (fn->params.items[i]->name == param->name) FAIL_AT(t, "The name \"%s\" is used twice here.", param->name->data);
        if (fn->variadic) FAIL_AT(t, "The name with ... has to be the last one.");
        if (peek(p)->type == T_COLON) FAIL_AT(peek(p), "Boa works out types by itself. Just write the name.");
        if (match(p, T_DOTS)) {
            fn->variadic = true;
        } else if (match(p, T_ASSIGN)) {
            param->a = expression(p);
            optional = true;
        } else if (optional) {
            FAIL_AT(t, "\"%s\" needs a usual value too, because the one before it has one.", param->name->data);
        }
        push(p, &fn->params, param);
        if (!match(p, T_COMMA)) break;
    }
    expect(p, T_RPAREN, "a comma or )");
    if (fn->params.count > 100) FAIL_AT(peek(p), "This has too many inputs. Put them in a map instead.");
}

/* The name of a function; inside a class it may also be an operator. */
static Text *function_name(Parser *p, bool method) {
    Token *t = peek(p);
    if (t->type == T_NAME || (method && is_keyword(t))) {
        advance(p);
        return token_text(t);
    }
    if (method) {
        switch (t->type) {
        case T_PLUS: case T_MINUS: case T_STAR: case T_SLASH: case T_FLOOR: case T_PERCENT: case T_POWER:
        case T_EQ: case T_LT:
            advance(p);
            return token_text(t);
        case T_LBRACKET:
            advance(p);
            expect(p, T_RBRACKET, "]");
            if (match(p, T_ASSIGN)) return text_intern_c("[]=");
            return text_intern_c("[]");
        case T_GT: case T_LE: case T_GE: case T_NE:
            FAIL_AT(t, "Boa works out %.*s from `fn <` and `fn ==`. Write those instead.", t->len, t->start);
        default: break;
        }
    }
    if (is_keyword(t)) FAIL_AT(t, "\"%.*s\" is a special word in Boa. Pick another name.", t->len, t->start);
    unexpected(p, "a name for the function");
}

static Node *function(Parser *p, bool method) {
    Token *start = advance(p);
    Node *n = new_node(p, N_FN, start);
    Func *fn = arena_alloc(p->u->arena, sizeof(Func));
    memset(fn, 0, sizeof *fn);
    Token *name = peek(p);
    if (name->type == T_LPAREN) FAIL_AT(name, "This function needs a name: fn greet(name)");
    n->name = fn->name = function_name(p, method);
    n->line = name->line;
    n->col = name->col;
    n->len = name->len;
    fn->method = method;
    /* Brackets are optional when there is nothing to put in them. */
    if (match(p, T_LPAREN)) {
        if (method && peek(p)->type == T_NAME && is_word(peek(p), "self"))
            FAIL_AT(peek(p), "You don't need to list `self` in Boa. It's always there inside a class.");
        parameters(p, fn);
    } else if (peek(p)->type == T_NAME) {
        FAIL_AT(peek(p), "Put the inputs in brackets: fn %s(%.*s)", fn->name->data, peek(p)->len, peek(p)->start);
    }
    n->fn = fn;
    fn->body = block(p, "this function");
    return n;
}

static Node *class_body(Parser *p, Node *n) {
    /* `list` gets the methods, `list2` the fields. */
    bool colon = match(p, T_COLON);
    if (peek(p)->type == T_EOF) return n;
    if (peek(p)->type != T_NEWLINE) unexpected(p, colon ? "the class's functions on the lines below" : "the line to end here");
    advance(p);
    if (!match(p, T_INDENT)) return n;
    while (peek(p)->type != T_DEDENT && peek(p)->type != T_EOF) {
        Token *t = peek(p);
        if (t->type == T_FN) {
            Node *fn = function(p, true);
            for (int i = 0; i < n->list.count; i++)
                if (n->list.items[i]->name == fn->name)
                    syntax_error(p->u, fn->line, fn->col, fn->len, "This class already has a function called \"%s\".", fn->name->data);
            push(p, &n->list, fn);
        } else if (t->type == T_PASS) {
            advance(p);
            end_of_line(p);
        } else if (t->type == T_NAME && ahead(p, 1)->type == T_ASSIGN && n->type == N_CLASS) {
            advance(p);
            advance(p);
            Node *field = new_node(p, N_NAMED, t);
            field->name = token_text(t);
            field->a = expression(p);
            end_of_line(p);
            push(p, &n->list2, field);
        } else {
            check_foreign(p, t);
            FAIL_AT(t, n->type == N_CLASS ? "Inside a class you can only write functions (fn) and starting values (score = 0)."
                                          : "Inside `extend` you can only write functions (fn).");
        }
    }
    match(p, T_DEDENT);
    return n;
}

static Node *self_node(Parser *p, Token *t) {
    Node *n = new_node(p, N_NAME, t);
    n->name = vm.s_self;
    return n;
}

static Node *class_statement(Parser *p) {
    advance(p);
    Token *t = expect(p, T_NAME, "a name for the class");
    Node *n = new_node(p, N_CLASS, t);
    n->name = token_text(t);
    Func *init = NULL;
    if (match(p, T_LPAREN)) {
        /* class Point(x, y) writes `init` for you. */
        init = arena_alloc(p->u->arena, sizeof(Func));
        memset(init, 0, sizeof *init);
        init->name = vm.s_init;
        init->method = true;
        parameters(p, init);
        init->body = new_node(p, N_BLOCK, t);
        for (int i = 0; i < init->params.count; i++) {
            Node *param = init->params.items[i];
            Node *assign = new_node(p, N_ASSIGN, t), *target = new_node(p, N_ATTR, t);
            target->a = self_node(p, t);
            target->name = param->name;
            push(p, &assign->list, target);
            assign->a = new_node(p, N_NAME, t);
            assign->a->name = param->name;
            push(p, &init->body->list, assign);
        }
        n->op = 1; /* a record */
    }
    if (match(p, T_IS)) {
        Token *parent = expect(p, T_NAME, "the name of the parent class");
        n->a = new_node(p, N_NAME, parent);
        n->a->name = token_text(parent);
        while (match(p, T_DOT)) {
            Node *attr = new_node(p, N_ATTR, parent);
            attr->a = n->a;
            attr->name = member_name(p);
            n->a = attr;
        }
        if (peek(p)->type == T_LPAREN) {
            Token *paren = advance(p);
            if (!init) FAIL_AT(paren, "To pass values to the parent, call super.init(...) inside `fn init`.");
            Node *call = new_node(p, N_CALL, parent), *super = new_node(p, N_SUPER, parent), *step = new_node(p, N_EXPR, parent);
            super->name = vm.s_init;
            call->a = super;
            arguments(p, call);
            step->a = call;
            push(p, &init->body->list, step);
        }
    }
    class_body(p, n);
    if (init) {
        for (int i = 0; i < n->list.count; i++) {
            Node *fn = n->list.items[i];
            if (fn->name == vm.s_init)
                syntax_error(p->u, fn->line, fn->col, fn->len,
                             "class %s(...) already sets itself up. Remove this `init`, or the brackets after the class name.",
                             n->name->data);
        }
        Node *fn = new_node(p, N_FN, t);
        fn->name = vm.s_init;
        fn->fn = init;
        push(p, &n->list, fn);
    }
    return n;
}

static Node *if_statement(Parser *p) {
    Node *n = new_node(p, N_IF, advance(p));
    n->a = expression(p);
    n->b = block(p, "this `if`");
    if (peek(p)->type == T_NAME && !(ahead(p, 1)->type == T_ASSIGN) &&
        (is_word(peek(p), "elif") || is_word(peek(p), "elsif") || is_word(peek(p), "elseif")))
        check_foreign(p, peek(p));
    if (peek(p)->type == T_ELSE) {
        advance(p);
        if (peek(p)->type == T_IF) {
            enter(p);
            n->c = if_statement(p);
            p->nesting--;
        } else {
            n->c = block(p, "this `else`");
        }
    }
    return n;
}

static Node *for_statement(Parser *p) {
    Node *n = new_node(p, N_FOR, advance(p));
    n->name = token_text(expect(p, T_NAME, "a name for each item: for item in items"));
    if (match(p, T_COMMA)) n->name2 = token_text(expect(p, T_NAME, "a second name"));
    expect(p, T_IN, "`in`: for item in items");
    n->a = expression(p);
    n->b = block(p, "this `for`");
    return n;
}

static Node *try_statement(Parser *p) {
    Node *n = new_node(p, N_TRY, advance(p));
    n->a = block(p, "this `try`");
    while (peek(p)->type == T_CATCH) {
        Node *c = new_node(p, N_CATCH, advance(p));
        if (peek(p)->type == T_NAME) c->name = token_text(advance(p));
        if (match(p, T_IS)) c->a = postfix(p);
        c->b = block(p, "this `catch`");
        push(p, &n->list, c);
    }
    if (match(p, T_FINALLY)) n->b = block(p, "this `finally`");
    if (!n->list.count && !n->b)
        syntax_error(p->u, n->line, n->col, n->len, "This `try` needs a `catch` below it to say what to do if something fails.");
    return n;
}

static Node *use_statement(Parser *p) {
    Node *n = new_node(p, N_USE, advance(p));
    Token *t = peek(p);
    if (t->type == T_STRING) FAIL_AT(t, "Write the library's name without quotes: use math");
    /* use games.snake finds games/snake.boa */
    Buffer path = {0};
    for (;;) {
        if (peek(p)->type != T_NAME) buf_free(&path);
        t = expect(p, T_NAME, "the name of a library");
        buf_add(&path, t->start, t->len);
        if (!match(p, T_DOT)) break;
        buf_char(&path, '/');
    }
    n->name = text_intern(path.data, path.len);
    buf_free(&path);
    finish(p, n);
    n->name2 = token_text(t);
    if (match(p, T_AS)) {
        n->name2 = token_text(expect(p, T_NAME, "a name"));
    } else if (match(p, T_COLON)) {
        do {
            Token *part = expect(p, T_NAME, "a name to use from the library");
            Node *name = new_node(p, N_NAME, part);
            name->name = name->name2 = token_text(part);
            if (match(p, T_AS)) name->name2 = token_text(expect(p, T_NAME, "a name"));
            push(p, &n->list, name);
        } while (match(p, T_COMMA));
    }
    return n;
}

static bool assignable(Node *n) { return n->type == N_NAME || n->type == N_ATTR || n->type == N_INDEX; }

static int augmented(TokenType t) {
    switch (t) {
    case T_PLUS_EQ: return T_PLUS;
    case T_MINUS_EQ: return T_MINUS;
    case T_STAR_EQ: return T_STAR;
    case T_SLASH_EQ: return T_SLASH;
    case T_FLOOR_EQ: return T_FLOOR;
    case T_PERCENT_EQ: return T_PERCENT;
    case T_POWER_EQ: return T_POWER;
    default: return 0;
    }
}

static Node *assignment_or_expression(Parser *p) {
    Token *start = peek(p);
    Token *next = ahead(p, 1);
    /* "print x", "def f(x)", "import os": words from other languages. */
    if (start->type == T_NAME && next->type != T_ASSIGN && next->type != T_COMMA &&
        (next->type == T_NAME || next->type == T_STRING || next->type == T_NUMBER))
        check_foreign(p, start);

    Node *first = expression(p);
    Token *t = peek(p);
    if (t->type == T_COLON && first->type == N_NAME && ahead(p, 1)->type != T_NEWLINE)
        FAIL_AT(t, "Boa works out types by itself. Just write: %s = ...", first->name->data);
    int op = augmented(t->type);
    if (op) {
        if (!assignable(first)) syntax_error(p->u, first->line, first->col, first->len, "I can't change this. Only names, items and fields can be changed.");
        Node *n = new_node(p, N_AUGMENT, advance(p));
        n->op = op;
        n->a = first;
        n->b = expression(p);
        return n;
    }
    if (t->type != T_ASSIGN && t->type != T_COMMA) {
        Node *n = new_node(p, N_EXPR, start);
        n->a = first;
        if (first->type == N_COMPARE && first->ops[0] == T_EQ && first->list.count == 2 && first->list.items[0]->type == N_NAME &&
            t->type == T_NEWLINE)
            n->op = 1; /* `x == 5` alone on a line does nothing */
        return n;
    }
    Node *n = new_node(p, N_ASSIGN, start);
    push(p, &n->list, first);
    while (match(p, T_COMMA)) push(p, &n->list, expression(p));
    if (peek(p)->type != T_ASSIGN) unexpected(p, "= and the values to store");
    Token *equals = peek(p);
    for (int i = 0; i < n->list.count; i++) {
        Node *target = n->list.items[i];
        if (!assignable(target))
            syntax_error(p->u, target->line, target->col, target->len,
                         target->type == N_CONST ? "You can't store something in a fixed value. The name goes on the left: name = value"
                                                 : "I can't store a value here. The name goes on the left: name = value");
    }
    advance(p);
    n->a = expression(p);
    if (peek(p)->type == T_COMMA) {
        Node *list = new_node(p, N_LIST, equals);
        push(p, &list->list, n->a);
        while (match(p, T_COMMA)) push(p, &list->list, expression(p));
        n->a = list;
    }
    if (peek(p)->type == T_ASSIGN) FAIL_AT(peek(p), "Store one value at a time, each on its own line.");
    return n;
}

/* say ("a", b) should work for people used to print("a", b). */
static bool say_brackets(Parser *p) {
    if (peek(p)->type != T_LPAREN) return false;
    int depth = 0;
    bool comma = false;
    for (int i = p->at; i < p->count; i++) {
        TokenType t = p->tokens[i].type;
        if (t == T_LPAREN || t == T_LBRACKET || t == T_LBRACE) depth++;
        if (t == T_COMMA && depth == 1) comma = true;
        if ((t == T_RPAREN || t == T_RBRACKET || t == T_RBRACE) && --depth == 0)
            return (comma || i == p->at + 1) && (p->tokens[i + 1].type == T_NEWLINE || p->tokens[i + 1].type == T_EOF);
    }
    return false;
}

static Node *simple_statement(Parser *p) {
    Token *t = peek(p);
    Node *n;
    switch (t->type) {
    case T_SAY: {
        n = new_node(p, N_SAY, advance(p));
        bool brackets = say_brackets(p);
        if (brackets) advance(p);
        TokenType next = peek(p)->type;
        if (next != T_NEWLINE && next != T_EOF && next != T_RPAREN) {
            do push(p, &n->list, expression(p));
            while (match(p, T_COMMA));
        }
        if (brackets) expect(p, T_RPAREN, ")");
        break;
    }
    case T_RETURN: {
        n = new_node(p, N_RETURN, advance(p));
        TokenType next = peek(p)->type;
        if (next != T_NEWLINE && next != T_EOF) {
            n->a = expression(p);
            if (peek(p)->type == T_COMMA) {
                Node *list = new_node(p, N_LIST, t);
                push(p, &list->list, n->a);
                while (match(p, T_COMMA)) push(p, &list->list, expression(p));
                n->a = list;
            }
        }
        break;
    }
    case T_STOP: n = new_node(p, N_STOP, advance(p)); break;
    case T_SKIP: n = new_node(p, N_SKIP, advance(p)); break;
    case T_PASS: n = new_node(p, N_PASS, advance(p)); break;
    case T_FAIL:
        n = new_node(p, N_FAIL, advance(p));
        n->a = expression(p);
        break;
    case T_USE: n = use_statement(p); break;
    case T_OUTER:
        n = new_node(p, N_OUTER, advance(p));
        do {
            Token *name = expect(p, T_NAME, "the name of a variable");
            Node *item = new_node(p, N_NAME, name);
            item->name = token_text(name);
            push(p, &n->list, item);
        } while (match(p, T_COMMA));
        if (peek(p)->type == T_ASSIGN) FAIL_AT(peek(p), "Write `outer %s` on its own line first, then change it below.", n->list.items[0]->name->data);
        break;
    case T_IF: case T_FOR: case T_WHILE: case T_REPEAT: case T_FN: case T_CLASS: case T_TRY:
        FAIL_AT(t, "Start `%.*s` on its own line.", t->len, t->start);
    default: n = assignment_or_expression(p); break;
    }
    end_of_line(p);
    return n;
}

static Node *statement(Parser *p) {
    Token *t = peek(p);
    Node *n;
    switch (t->type) {
    case T_INDENT: FAIL_AT(t, "This line is indented further than the one above. Remove the extra spaces.");
    case T_IF: return if_statement(p);
    case T_FOR: return for_statement(p);
    case T_WHILE:
        n = new_node(p, N_WHILE, advance(p));
        n->a = expression(p);
        n->b = block(p, "this `while`");
        return n;
    case T_REPEAT:
        /* repeat 3 runs three times; repeat on its own runs until `stop`. */
        n = new_node(p, N_REPEAT, advance(p));
        if (peek(p)->type != T_NEWLINE && peek(p)->type != T_COLON) n->a = expression(p);
        if (is_word(peek(p), "times")) advance(p);
        n->b = block(p, "this `repeat`");
        return n;
    case T_FN: return function(p, false);
    case T_CLASS: return class_statement(p);
    case T_TRY: return try_statement(p);
    case T_ELSE: FAIL_AT(t, "This `else` doesn't belong to any `if`. Check that they line up.");
    case T_CATCH: case T_FINALLY: FAIL_AT(t, "This `%.*s` doesn't belong to any `try`. Check that they line up.", t->len, t->start);
    case T_NAME:
        if (is_word(t, "extend") && ahead(p, 1)->type == T_NAME) {
            advance(p);
            Token *name = advance(p);
            n = new_node(p, N_EXTEND, name);
            n->a = new_node(p, N_NAME, name);
            n->a->name = token_text(name);
            return class_body(p, n);
        }
        break;
    default: break;
    }
    return simple_statement(p);
}

Node *parse(Unit *u, const char *source) {
    Parser parser = {.u = u};
    Parser *p = &parser;
    p->tokens = tokenize(u, source, (int)strlen(source), 1, 1, false, &p->count);
    Node *program = new_node(p, N_BLOCK, peek(p));
    while (peek(p)->type != T_EOF) push(p, &program->list, statement(p));
    return program;
}
