#ifndef NOVA_LEXER_H
#define NOVA_LEXER_H

#define NOVA_MAX_INDENT_DEPTH 64

typedef enum {
    TOK_EOF = 0,
    TOK_NEWLINE,
    TOK_INDENT,
    TOK_DEDENT,
    TOK_IDENT,
    TOK_NUMBER,
    TOK_STRING,

    /* Keywords */
    TOK_MAKE,
    TOK_IF,
    TOK_ELIF,
    TOK_ELSE,
    TOK_WHILE,
    TOK_FOR,
    TOK_IN,
    TOK_TO,
    TOK_TRY,
    TOK_CATCH,
    TOK_FINALLY,
    TOK_CLASS,
    TOK_LAMBDA,
    TOK_RETURN,
    TOK_PASS,
    TOK_BREAK,
    TOK_CONTINUE,
    TOK_AND,
    TOK_OR,
    TOK_NOT,
    TOK_TRUE,
    TOK_FALSE,
    TOK_NONE,

    /* Operators & Punctuation */
    TOK_ASSIGN,      /* = */
    TOK_PLUS,        /* + */
    TOK_MINUS,       /* - */
    TOK_STAR,        /* * */
    TOK_DSTAR,       /* ** */
    TOK_SLASH,       /* / */
    TOK_DSLASH,      /* // */
    TOK_PERCENT,     /* % */
    TOK_CARET,       /* ^ (exponentiation) */
    TOK_PLUS_EQ,     /* += */
    TOK_MINUS_EQ,    /* -= */
    TOK_STAR_EQ,     /* *= */
    TOK_SLASH_EQ,    /* /= */
    TOK_DSLASH_EQ,   /* //= */
    TOK_PERCENT_EQ,  /* %= */
    TOK_CARET_EQ,    /* ^= · **= */
    TOK_IS,          /* is (렉서는 이름으로 주고 파서가 식 안에서만 만든다) */
    TOK_EQ,          /* == */
    TOK_NEQ,         /* != */
    TOK_LT,          /* < */
    TOK_LTE,         /* <= */
    TOK_GT,          /* > */
    TOK_GTE,         /* >= */
    TOK_DOT,         /* . */
    TOK_COLON,       /* : */
    TOK_COMMA,       /* , */
    TOK_LPAREN,      /* ( */
    TOK_RPAREN,      /* ) */
    TOK_LBRACKET,    /* [ */
    TOK_RBRACKET,    /* ] */
    TOK_LBRACE,      /* { */
    TOK_RBRACE,      /* } */

    TOK_FSTRING,     /* f"..." */
    TOK_AMP,         /* & */
    TOK_PIPE,        /* | */
    TOK_TILDE,       /* ~ */
    TOK_SHL,         /* << */
    TOK_SHR,         /* >> */
    TOK_ERROR
} NovaTokenType;

typedef struct {
    NovaTokenType type;
    const char* start;
    int length;
    int line;
} NovaToken;

typedef struct {
    const char* source;
    int current;
    int line;
    int at_line_start;
    int indent_stack[NOVA_MAX_INDENT_DEPTH];
    int indent_top;
    int pending_dedents;
    int nest; /* ( [ 안의 깊이: 안에서는 줄바꿈 · 들여쓰기를 무시 (Python 처럼 여러 줄 호출 · 리스트) */
} NovaLexer;

void nova_lexer_init(NovaLexer* lexer, const char* source);
NovaToken nova_lexer_next(NovaLexer* lexer);

#endif