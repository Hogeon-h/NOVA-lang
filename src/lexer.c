#include "lexer.h"
#include <ctype.h>
#include <string.h>

static int is_at_end(const NovaLexer* lexer) {
    return lexer->source[lexer->current] == '\0';
}

static char peek(const NovaLexer* lexer) {
    return lexer->source[lexer->current];
}

static char peek_next(const NovaLexer* lexer) {
    if (is_at_end(lexer) || lexer->source[lexer->current + 1] == '\0') {
        return '\0';
    }
    return lexer->source[lexer->current + 1];
}

static char advance(NovaLexer* lexer) {
    char c = lexer->source[lexer->current];
    if (!is_at_end(lexer)) {
        lexer->current++;
    }
    return c;
}

static int match(NovaLexer* lexer, char expected) {
    if (is_at_end(lexer) || lexer->source[lexer->current] != expected) {
        return 0;
    }
    lexer->current++;
    return 1;
}

static NovaToken make_token_at(NovaTokenType type, const char* start, int length, int line) {
    NovaToken token;
    token.type = type;
    token.start = start;
    token.length = length;
    token.line = line;
    return token;
}

static NovaToken make_token(const NovaLexer* lexer, NovaTokenType type, const char* start, int line) {
    int length = (int)(lexer->source + lexer->current - start);
    return make_token_at(type, start, length, line);
}

static NovaToken error_token(const char* message, int line) {
    return make_token_at(TOK_ERROR, message, (int)strlen(message), line);
}

static int is_ident_start(char c) {
    return isalpha((unsigned char)c) || c == '_';
}

static int is_ident_part(char c) {
    return isalnum((unsigned char)c) || c == '_';
}

static int keyword_equals(const char* start, int length, const char* keyword) {
    return (int)strlen(keyword) == length && strncmp(start, keyword, (size_t)length) == 0;
}

static NovaTokenType identifier_type(const char* start, int length) {
    switch (start[0]) {
        case 'a':
            if (keyword_equals(start, length, "and")) return TOK_AND;
            break;
        case 'b':
            if (keyword_equals(start, length, "break")) return TOK_BREAK;
            break;
        case 'c':
            if (keyword_equals(start, length, "catch")) return TOK_CATCH;
            if (keyword_equals(start, length, "class")) return TOK_CLASS;
            if (keyword_equals(start, length, "continue")) return TOK_CONTINUE;
            break;
        case 'e':
            if (keyword_equals(start, length, "elif")) return TOK_ELIF;
            if (keyword_equals(start, length, "else")) return TOK_ELSE;
            break;
        case 'f':
            if (keyword_equals(start, length, "for")) return TOK_FOR;
            if (keyword_equals(start, length, "finally")) return TOK_FINALLY;
            break;
        case 'F':
            if (keyword_equals(start, length, "False")) return TOK_FALSE;
            break;
        case 'i':
            if (keyword_equals(start, length, "if")) return TOK_IF;
            if (keyword_equals(start, length, "in")) return TOK_IN;
            break;
        case 'l':
            if (keyword_equals(start, length, "lambda")) return TOK_LAMBDA;
            break;
        case 'm':
            if (keyword_equals(start, length, "make")) return TOK_MAKE;
            break;
        case 'n':
            if (keyword_equals(start, length, "not")) return TOK_NOT;
            break;
        case 'N':
            if (keyword_equals(start, length, "None")) return TOK_NONE;
            break;
        case 'o':
            if (keyword_equals(start, length, "or")) return TOK_OR;
            break;
        case 'p':
            if (keyword_equals(start, length, "pass")) return TOK_PASS;
            break;
        case 'r':
            if (keyword_equals(start, length, "return")) return TOK_RETURN;
            break;
        case 't':
            if (keyword_equals(start, length, "to")) return TOK_TO;
            if (keyword_equals(start, length, "try")) return TOK_TRY;
            break;
        case 'T':
            if (keyword_equals(start, length, "True")) return TOK_TRUE;
            break;
        case 'w':
            if (keyword_equals(start, length, "while")) return TOK_WHILE;
            break;
        default:
            break;
    }
    return TOK_IDENT;
}

static void skip_comment_to_eol(NovaLexer* lexer) {
    while (!is_at_end(lexer) && peek(lexer) != '\n') {
        advance(lexer);
    }
}

static void skip_horizontal_whitespace_and_comments(NovaLexer* lexer) {
    for (;;) {
        char c = peek(lexer);
        if (c == ' ' || c == '\t' || c == '\r') {
            advance(lexer);
        } else if (c == '#') {
            skip_comment_to_eol(lexer);
        } else {
            break;
        }
    }
}

/* 줄 시작의 들여쓰기를 검사해 INDENT/DEDENT를 처리한다.
 * 반환값:
 *   1 -> 토큰이 생성됨(out_token에 저장)
 *   0 -> 일반 토큰 스캔으로 진행
 */
static int handle_line_start(NovaLexer* lexer, NovaToken* out_token) {
    while (!is_at_end(lexer)) {
        int spaces = 0;
        int saw_space = 0;
        int saw_tab = 0;
        const char* line_start = lexer->source + lexer->current;
        int line_num = lexer->line;

        while (!is_at_end(lexer) && (peek(lexer) == ' ' || peek(lexer) == '\t')) {
            if (peek(lexer) == '\t') {
                saw_tab = 1;
                spaces += 4;
            } else {
                saw_space = 1;
                spaces += 1;
            }
            advance(lexer);
        }

        if (peek(lexer) == '\r') {
            advance(lexer);
        }

        /* 빈 줄이나 주석만 있는 줄은 들여쓰기 깊이를 바꾸지 않고 건너뛴다. */
        if (peek(lexer) == '#') {
            skip_comment_to_eol(lexer);
        }

        if (peek(lexer) == '\n') {
            advance(lexer);
            lexer->line++;
            continue;
        }

        if (is_at_end(lexer)) {
            lexer->at_line_start = 0;
            return 0;
        }

        lexer->at_line_start = 0;

        if (saw_space && saw_tab) {
            *out_token = error_token("Invalid mixed indentation", line_num);
            return 1;
        }

        int current_indent = lexer->indent_stack[lexer->indent_top];

        if (spaces > current_indent) {
            if (lexer->indent_top + 1 >= NOVA_MAX_INDENT_DEPTH) {
                *out_token = error_token("Maximum indentation depth exceeded", line_num);
                return 1;
            }
            lexer->indent_top++;
            lexer->indent_stack[lexer->indent_top] = spaces;
            *out_token = make_token_at(TOK_INDENT, line_start, 0, line_num);
            return 1;
        }

        if (spaces < current_indent) {
            int dedent_count = 0;
            while (lexer->indent_top > 0 && lexer->indent_stack[lexer->indent_top] > spaces) {
                lexer->indent_top--;
                dedent_count++;
            }
            if (lexer->indent_stack[lexer->indent_top] != spaces) {
                *out_token = error_token("Invalid indentation level", line_num);
                return 1;
            }
            if (dedent_count > 0) {
                lexer->pending_dedents = dedent_count - 1;
                *out_token = make_token_at(TOK_DEDENT, line_start, 0, line_num);
                return 1;
            }
        }

        return 0;
    }

    lexer->at_line_start = 0;
    return 0;
}

static NovaToken scan_number(NovaLexer* lexer, const char* start, int line) {
    /* 16 진수 0xff (파서의 strtod 가 0x 를 읽는다) */
    if (start[0] == '0' && !is_at_end(lexer) && (peek(lexer) == 'x' || peek(lexer) == 'X') &&
        isxdigit((unsigned char)peek_next(lexer))) {
        advance(lexer);
        while (!is_at_end(lexer) && isxdigit((unsigned char)peek(lexer))) {
            advance(lexer);
        }
        return make_token(lexer, TOK_NUMBER, start, line);
    }
    while (!is_at_end(lexer) && isdigit((unsigned char)peek(lexer))) {
        advance(lexer);
    }

    if (!is_at_end(lexer) && peek(lexer) == '.' && isdigit((unsigned char)peek_next(lexer))) {
        advance(lexer);
        while (!is_at_end(lexer) && isdigit((unsigned char)peek(lexer))) {
            advance(lexer);
        }
    }

    /* 지수 표기 1e20 · 2.5E-3 */
    if (!is_at_end(lexer) && (peek(lexer) == 'e' || peek(lexer) == 'E')) {
        int save = lexer->current;
        advance(lexer);
        if (!is_at_end(lexer) && (peek(lexer) == '+' || peek(lexer) == '-')) advance(lexer);
        if (!is_at_end(lexer) && isdigit((unsigned char)peek(lexer))) {
            while (!is_at_end(lexer) && isdigit((unsigned char)peek(lexer))) advance(lexer);
        } else {
            lexer->current = save; /* 1e 뒤에 숫자가 없으면 지수가 아님 */
        }
    }

    return make_token(lexer, TOK_NUMBER, start, line);
}

/* 문자열: "..." · '...' · 세 따옴표 """...""" (여러 줄). 따옴표는 start 에서 읽는다 (f"..." 는 start 가 f) */
static NovaToken scan_string_kind(NovaLexer* lexer, const char* start, int line, NovaTokenType kind) {
    char q = lexer->source[lexer->current - 1];
    int triple = 0;
    if (peek(lexer) == q && peek_next(lexer) == q) {
        advance(lexer);
        advance(lexer);
        triple = 1;
    }
    int brace = 0;   /* f-string 의 {식} 안: 거기 따옴표는 문자열을 끝내지 않는다 */
    char inner = 0;
    for (;;) {
        if (is_at_end(lexer)) {
            return error_token("Unterminated string literal", line);
        }
        char c = peek(lexer);
        if (kind == TOK_FSTRING && (brace > 0 || c == '{')) {
            if (inner) {
                if (c == '\\' && peek_next(lexer) != '\0') advance(lexer);
                else if (c == inner) inner = 0;
            } else if (c == '{') {
                if (brace == 0 && peek_next(lexer) == '{') advance(lexer); /* {{ */
                else brace++;
            } else if (c == '}') {
                brace--;
            } else if ((c == '"' || c == '\'') && brace > 0) {
                inner = c;
            }
            if (c == '\n') lexer->line++;
            advance(lexer);
            continue;
        }
        if (c == '\\' && peek_next(lexer) != '\0') {
            advance(lexer);
            if (peek(lexer) == '\n') lexer->line++;
            advance(lexer);
            continue;
        }
        if (c == q) {
            if (!triple) {
                advance(lexer);
                break;
            }
            if (peek_next(lexer) == q && lexer->source[lexer->current + 2] == q) {
                advance(lexer);
                advance(lexer);
                advance(lexer);
                break;
            }
        }
        if (c == '\n') lexer->line++;
        advance(lexer);
    }
    return make_token(lexer, kind, start, line);
}

static NovaToken scan_string(NovaLexer* lexer, const char* start, int line) {
    return scan_string_kind(lexer, start, line, TOK_STRING);
}

static NovaToken scan_identifier(NovaLexer* lexer, const char* start, int line) {
    /* f"..." · f'...' : 포맷 문자열 */
    if ((start[0] == 'f' || start[0] == 'F') && (peek(lexer) == '"' || peek(lexer) == '\'')) {
        advance(lexer);
        return scan_string_kind(lexer, start, line, TOK_FSTRING);
    }
    while (!is_at_end(lexer) && is_ident_part(peek(lexer))) {
        advance(lexer);
    }
    int length = (int)(lexer->source + lexer->current - start);
    return make_token(lexer, identifier_type(start, length), start, line);
}

void nova_lexer_init(NovaLexer* lexer, const char* source) {
    lexer->source = source != NULL ? source : "";
    lexer->current = 0;
    lexer->line = 1;
    lexer->at_line_start = 1;
    lexer->indent_stack[0] = 0;
    lexer->indent_top = 0;
    lexer->nest = 0;
    lexer->pending_dedents = 0;
}

NovaToken nova_lexer_next(NovaLexer* lexer) {
    if (lexer->pending_dedents > 0) {
        lexer->pending_dedents--;
        return make_token_at(TOK_DEDENT, lexer->source + lexer->current, 0, lexer->line);
    }

    if (lexer->at_line_start) {
        NovaToken indent_tok;
        if (handle_line_start(lexer, &indent_tok)) {
            return indent_tok;
        }
    }

    skip_horizontal_whitespace_and_comments(lexer);

    int token_line = lexer->line;
    const char* start = lexer->source + lexer->current;

    if (is_at_end(lexer)) {
        if (lexer->indent_top > 0) {
            lexer->indent_top--;
            return make_token_at(TOK_DEDENT, start, 0, token_line);
        }
        return make_token(lexer, TOK_EOF, start, token_line);
    }

    char c = advance(lexer);

    if (c == '\r') {
        if (peek(lexer) == '\n') {
            c = advance(lexer);
        } else {
            return error_token("Unexpected character", token_line);
        }
    }

    if (c == '\n') {
        lexer->line++;
        if (lexer->nest > 0) {
            /* 괄호 안의 줄바꿈은 이어지는 줄 (다음 줄 들여쓰기도 상관없음) */
            return nova_lexer_next(lexer);
        }
        lexer->at_line_start = 1;
        return make_token(lexer, TOK_NEWLINE, start, token_line);
    }

    if (is_ident_start(c)) {
        return scan_identifier(lexer, start, token_line);
    }

    if (isdigit((unsigned char)c)) {
        return scan_number(lexer, start, token_line);
    }

    if (c == '"' || c == '\'') {
        return scan_string(lexer, start, token_line);
    }

    switch (c) {
        case '.':
            return make_token(lexer, TOK_DOT, start, token_line);
        case '+':
            return make_token(lexer, match(lexer, '=') ? TOK_PLUS_EQ : TOK_PLUS, start, token_line);
        case '-':
            return make_token(lexer, match(lexer, '=') ? TOK_MINUS_EQ : TOK_MINUS, start, token_line);
        case '*':
            if (match(lexer, '=')) return make_token(lexer, TOK_STAR_EQ, start, token_line);
            if (match(lexer, '*')) return make_token(lexer, match(lexer, '=') ? TOK_CARET_EQ : TOK_DSTAR, start, token_line);
            return make_token(lexer, TOK_STAR, start, token_line);
        case '/':
            if (match(lexer, '/')) {
                return make_token(lexer, match(lexer, '=') ? TOK_DSLASH_EQ : TOK_DSLASH, start, token_line);
            }
            return make_token(lexer, match(lexer, '=') ? TOK_SLASH_EQ : TOK_SLASH, start, token_line);
        case '%':
            return make_token(lexer, match(lexer, '=') ? TOK_PERCENT_EQ : TOK_PERCENT, start, token_line);
        case '^':
            return make_token(lexer, match(lexer, '=') ? TOK_CARET_EQ : TOK_CARET, start, token_line);
        case '=':
            return make_token(lexer, match(lexer, '=') ? TOK_EQ : TOK_ASSIGN, start, token_line);
        case '!':
            if (match(lexer, '=')) {
                return make_token(lexer, TOK_NEQ, start, token_line);
            }
            return error_token("Unexpected character '!'", token_line);
        case '<':
            if (match(lexer, '<')) return make_token(lexer, TOK_SHL, start, token_line);
            return make_token(lexer, match(lexer, '=') ? TOK_LTE : TOK_LT, start, token_line);
        case '>':
            if (match(lexer, '>')) return make_token(lexer, TOK_SHR, start, token_line);
            return make_token(lexer, match(lexer, '=') ? TOK_GTE : TOK_GT, start, token_line);
        case '&':
            return make_token(lexer, TOK_AMP, start, token_line);
        case '|':
            return make_token(lexer, TOK_PIPE, start, token_line);
        case '~':
            return make_token(lexer, TOK_TILDE, start, token_line);
        case ':':
            return make_token(lexer, TOK_COLON, start, token_line);
        case ',':
            return make_token(lexer, TOK_COMMA, start, token_line);
        case '(':
            lexer->nest++; return make_token(lexer, TOK_LPAREN, start, token_line);
        case ')':
            if (lexer->nest > 0) {
                lexer->nest--;
            }
            return make_token(lexer, TOK_RPAREN, start, token_line);
        case '[':
            lexer->nest++; return make_token(lexer, TOK_LBRACKET, start, token_line);
        case ']':
            if (lexer->nest > 0) {
                lexer->nest--;
            }
            return make_token(lexer, TOK_RBRACKET, start, token_line);
        case '{':
            lexer->nest++; return make_token(lexer, TOK_LBRACE, start, token_line);
        case '}':
            if (lexer->nest > 0) {
                lexer->nest--;
            }
            return make_token(lexer, TOK_RBRACE, start, token_line);
        default:
            return error_token("Unexpected character", token_line);
    }
}