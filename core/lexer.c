/* lexer.c - turns source text into tokens, including indentation. */
#include "syntax.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    Unit *u;
    const char *start, *at, *end;
    const char *line_start;
    int line, first_col;
    int brackets;
    char open[256];
    Token *tokens;
    int count, cap;
} Lexer;

static int column(Lexer *x, const char *at) {
    int col = x->first_col;
    for (const char *p = x->line_start; p < at; p++)
        if (((unsigned char)*p & 0xC0) != 0x80) col++;
    return col;
}

static void add(Lexer *x, TokenType type, const char *start, const char *end) {
    if (x->count == x->cap) {
        int cap = x->cap ? x->cap * 2 : 64;
        Token *more = arena_alloc(x->u->arena, sizeof(Token) * (size_t)cap);
        if (x->count) memcpy(more, x->tokens, sizeof(Token) * (size_t)x->count);
        x->tokens = more;
        x->cap = cap;
    }
    x->tokens[x->count++] = (Token){type, start, (int)(end - start), x->line, column(x, start)};
}

#define FAIL(at, width, ...) syntax_error(x->u, x->line, column(x, at), width, __VA_ARGS__)

static TokenType keyword(const char *s, int len) {
    static const struct {
        const char *word;
        TokenType type;
    } words[] = {
        {"and", T_AND}, {"as", T_AS}, {"ask", T_ASK}, {"catch", T_CATCH}, {"class", T_CLASS},
        {"else", T_ELSE}, {"fail", T_FAIL}, {"finally", T_FINALLY}, {"fn", T_FN}, {"for", T_FOR},
        {"if", T_IF}, {"in", T_IN}, {"is", T_IS}, {"no", T_NO}, {"none", T_NONE}, {"not", T_NOT},
        {"or", T_OR}, {"outer", T_OUTER}, {"pass", T_PASS}, {"repeat", T_REPEAT}, {"return", T_RETURN},
        {"say", T_SAY}, {"skip", T_SKIP}, {"stop", T_STOP}, {"super", T_SUPER}, {"try", T_TRY},
        {"use", T_USE}, {"while", T_WHILE}, {"yes", T_YES},
    };
    for (size_t i = 0; i < sizeof words / sizeof *words; i++)
        if ((int)strlen(words[i].word) == len && memcmp(words[i].word, s, (size_t)len) == 0) return words[i].type;
    return T_NAME;
}

static bool name_start(unsigned char c) { return isalpha(c) || c == '_' || c >= 0x80; }
static bool name_part(unsigned char c) { return isalnum(c) || c == '_' || c >= 0x80; }

/* Skips a string that starts at `p` (on its opening quote), including any
 * strings nested inside its {...} parts. Returns the character after it. */
static const char *skip_string(Lexer *x, const char *p, int level) {
    const char *open = p;
    char quote = *p;
    bool triple = quote != '`' && x->end - p >= 3 && p[1] == quote && p[2] == quote;
    if (level > 20) FAIL(open, 1, "This text has too many texts nested inside it.");
    p += triple ? 3 : 1;
    while (p < x->end) {
        if (quote == '`') {
            if (*p == '`') return p + 1;
            p++;
        } else if (*p == '\\' && p + 1 < x->end) {
            /* \u{...} is a character, not a value to fill in. */
            p += p + 2 < x->end && p[1] == 'u' && p[2] == '{' ? 3 : 2;
        } else if (triple ? x->end - p >= 3 && p[0] == quote && p[1] == quote && p[2] == quote : *p == quote) {
            return p + (triple ? 3 : 1);
        } else if (*p == '\n' && !triple) {
            break;
        } else if (*p == '{') {
            int depth = 0;
            const char *brace = p;
            for (;;) {
                if (p >= x->end || (*p == '\n' && !triple))
                    FAIL(level ? open : brace, 1, "This { is never closed. To show a { in text, write \\{ instead.");
                if (*p == '"' || *p == '\'' || *p == '`') {
                    /* The text's own quote also ends an unclosed {. */
                    const char *after = NULL;
                    if (*p == quote && !triple) {
                        const char *q = p + 1;
                        while (q < x->end && *q != '\n' && *q != '}') q++;
                        if (q >= x->end || *q != '}')
                            FAIL(brace, 1, "This { is never closed. To show a { in text, write \\{ instead.");
                    }
                    after = skip_string(x, p, level + 1);
                    p = after;
                    continue;
                }
                if (*p == '{') depth++;
                if (*p == '}' && --depth == 0) break;
                p++;
            }
            p++;
        } else {
            p++;
        }
    }
    FAIL(open, 1, quote == '`' || triple ? "This text is never closed." : "This text needs a closing %c at the end.", quote);
}

static void number(Lexer *x) {
    const char *p = x->at;
    if (*p == '0' && p + 1 < x->end && strchr("xXbB", p[1])) {
        p += 2;
        while (p < x->end && (isalnum((unsigned char)*p) || *p == '_')) p++;
    } else {
        while (p < x->end && (isdigit((unsigned char)*p) || *p == '_')) p++;
        if (p + 1 < x->end && *p == '.' && isdigit((unsigned char)p[1])) {
            p++;
            while (p < x->end && (isdigit((unsigned char)*p) || *p == '_')) p++;
        }
        if (p < x->end && (*p == 'e' || *p == 'E')) {
            const char *q = p + 1;
            if (q < x->end && (*q == '+' || *q == '-')) q++;
            if (q < x->end && isdigit((unsigned char)*q)) {
                p = q;
                while (p < x->end && isdigit((unsigned char)*p)) p++;
            }
        }
    }
    if (p < x->end && name_start((unsigned char)*p))
        FAIL(x->at, (int)(p - x->at) + 1, "A name can't start with a number. If this is a sum, add an operator like *.");
    add(x, T_NUMBER, x->at, p);
    x->at = p;
}

static void newline(Lexer *x) {
    x->line++;
    x->line_start = x->at;
    x->first_col = 1;
}

/* Finds the next line with something on it. Returns false at the end. */
static bool next_line(Lexer *x, int *width) {
    for (;;) {
        *width = 0;
        const char *p = x->at;
        while (p < x->end && (*p == ' ' || *p == '\t' || *p == '\r')) {
            *width += *p == '\t' ? 4 : *p == ' ' ? 1 : 0;
            p++;
        }
        if (p < x->end && *p == '#')
            while (p < x->end && *p != '\n') p++;
        if (p >= x->end) {
            x->at = p;
            return false;
        }
        if (*p != '\n') {
            x->at = p;
            return true;
        }
        x->at = p + 1;
        newline(x);
    }
}

Token *tokenize(Unit *u, const char *source, int len, int line, int col, bool inside_text, int *count) {
    Lexer lexer = {.u = u, .start = source, .at = source, .end = source + len, .line_start = source,
                   .line = line, .first_col = col};
    Lexer *x = &lexer;
    int indents[100] = {0};
    int level = 0;
    int width;
    int open_line[256], open_col[256];

    if (!inside_text) {
        if (len >= 3 && memcmp(source, "\xEF\xBB\xBF", 3) == 0) x->at = x->line_start = source + 3;
        if (next_line(x, &width) && width > 0)
            FAIL(x->at, 1, "This line is indented, but it isn't inside anything. Remove the spaces before it.");
    }

    while (x->at < x->end) {
        char c = *x->at;
        const char *start = x->at;
        if (c == ' ' || c == '\t' || c == '\r') {
            x->at++;
            continue;
        }
        if (c == '#') {
            if (inside_text) FAIL(start, 1, "Comments can't go inside {...} in text.");
            while (x->at < x->end && *x->at != '\n') x->at++;
            continue;
        }
        if (c == '\n') {
            if (x->brackets || inside_text) {
                x->at++;
                newline(x);
                continue;
            }
            /* A line that starts with ".name" carries on the line before. */
            int old_line = x->line;
            const char *old_start = x->line_start;
            x->at++;
            newline(x);
            bool more = next_line(x, &width);
            if (more && x->end - x->at > 1 && x->at[0] == '.' && name_start((unsigned char)x->at[1])) continue;
            int new_line = x->line;
            const char *new_start = x->line_start;
            x->line = old_line;
            x->line_start = old_start;
            add(x, T_NEWLINE, start, start + 1);
            x->line = new_line;
            x->line_start = new_start;
            if (!more) break;
            if (width > indents[level]) {
                if (level == 99) FAIL(x->at, 1, "There are too many levels of indentation here.");
                indents[++level] = width;
                add(x, T_INDENT, x->at, x->at);
            }
            while (width < indents[level]) {
                level--;
                add(x, T_DEDENT, x->at, x->at);
            }
            if (width != indents[level])
                FAIL(x->at, 1, "This line's indentation doesn't match any line above it. Check the spaces at the start.");
            continue;
        }
        if (isdigit((unsigned char)c)) {
            number(x);
            continue;
        }
        if (c == '"' || c == '\'' || c == '`') {
            const char *end = skip_string(x, start, 0);
            add(x, c == '`' ? T_RAW : T_STRING, start, end);
            for (const char *p = start; p < end; p++) {
                if (*p == '\n') {
                    x->at = p + 1;
                    newline(x);
                }
            }
            x->at = end;
            continue;
        }
        if (name_start((unsigned char)c)) {
            if (x->end - start >= 3 && (unsigned char)start[0] == 0xE2 && (unsigned char)start[1] == 0x80 &&
                (unsigned char)start[2] >= 0x98 && (unsigned char)start[2] <= 0x9F)
                FAIL(start, 1, "This is a curly quote. Boa needs plain quotes: \" or '");
            while (x->at < x->end && name_part((unsigned char)*x->at)) x->at++;
            add(x, keyword(start, (int)(x->at - start)), start, x->at);
            continue;
        }

        TokenType type;
        int n = 1;
        char d = x->end - start > 1 ? start[1] : 0;
        char e = x->end - start > 2 ? start[2] : 0;
        switch (c) {
        case '(': type = T_LPAREN; break;
        case ')': type = T_RPAREN; break;
        case '[': type = T_LBRACKET; break;
        case ']': type = T_RBRACKET; break;
        case '{': type = T_LBRACE; break;
        case '}': type = T_RBRACE; break;
        case ',': type = T_COMMA; break;
        case ':': type = T_COLON; break;
        case '.':
            if (d == '.' && e == '.') type = T_DOTS, n = 3;
            else type = T_DOT;
            break;
        case '=':
            if (d == '=') type = T_EQ, n = 2;
            else if (d == '>') type = T_ARROW, n = 2;
            else type = T_ASSIGN;
            break;
        case '+':
            if (d == '+') FAIL(start, 2, "To add one in Boa, write: += 1");
            if (d == '=') type = T_PLUS_EQ, n = 2;
            else type = T_PLUS;
            break;
        case '-':
            if (d == '=') type = T_MINUS_EQ, n = 2;
            else type = T_MINUS;
            break;
        case '*':
            if (d == '*' && e == '=') type = T_POWER_EQ, n = 3;
            else if (d == '*') type = T_POWER, n = 2;
            else if (d == '=') type = T_STAR_EQ, n = 2;
            else type = T_STAR;
            break;
        case '/':
            if (d == '/' && e == '=') type = T_FLOOR_EQ, n = 3;
            else if (d == '/') type = T_FLOOR, n = 2;
            else if (d == '=') type = T_SLASH_EQ, n = 2;
            else type = T_SLASH;
            break;
        case '%':
            if (d == '=') type = T_PERCENT_EQ, n = 2;
            else type = T_PERCENT;
            break;
        case '<':
            if (d == '=') type = T_LE, n = 2;
            else if (d == '>') FAIL(start, 2, "In Boa, \"not equal\" is written !=");
            else type = T_LT;
            break;
        case '>':
            if (d == '=') type = T_GE, n = 2;
            else type = T_GT;
            break;
        case '!':
            if (d != '=') FAIL(start, 1, "In Boa, use the word `not` instead of !");
            type = T_NE, n = 2;
            break;
        case '&': FAIL(start, d == '&' ? 2 : 1, "In Boa, use the word `and` instead of %s", d == '&' ? "&&" : "&");
        case '|': FAIL(start, d == '|' ? 2 : 1, "In Boa, use the word `or` instead of %s", d == '|' ? "||" : "|");
        case ';': FAIL(start, 1, "Boa doesn't use semicolons. Put each step on its own line.");
        case '~': FAIL(start, 1, "In Boa, use the word `in` instead of ~");
        default: FAIL(start, 1, "I don't understand the character \"%c\" here.", c);
        }
        if (type == T_LPAREN || type == T_LBRACKET || type == T_LBRACE) {
            if (x->brackets == 200) FAIL(start, 1, "There are too many brackets inside brackets here.");
            open_line[x->brackets] = x->line;
            open_col[x->brackets] = column(x, start);
            x->open[x->brackets++] = c;
        } else if (type == T_RPAREN || type == T_RBRACKET || type == T_RBRACE) {
            if (x->brackets == 0) FAIL(start, 1, "This %c doesn't have an opening bracket to match it.", c);
            char open = x->open[--x->brackets];
            char want = open == '(' ? ')' : open == '[' ? ']' : '}';
            if (c != want) FAIL(start, 1, "This %c doesn't match the %c before it. Should it be %c?", c, open, want);
        }
        x->at += n;
        add(x, type, start, x->at);
    }
    if (x->brackets) {
        int k = x->brackets - 1;
        syntax_error(u, open_line[k], open_col[k], 1, "This %c is never closed.", x->open[k]);
    }
    if (!inside_text) {
        if (x->count && x->tokens[x->count - 1].type != T_NEWLINE && x->tokens[x->count - 1].type != T_DEDENT)
            add(x, T_NEWLINE, x->at, x->at);
        while (level--) add(x, T_DEDENT, x->at, x->at);
    }
    add(x, T_EOF, x->at, x->at);
    *count = x->count;
    return x->tokens;
}
