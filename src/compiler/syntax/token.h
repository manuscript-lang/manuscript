/* syntax/token.h: token kinds and tokens. The names match the Rust lexer's `Tok`. */
#ifndef MS_SYNTAX_TOKEN_H
#define MS_SYNTAX_TOKEN_H

#include "compiler/syntax/pos.h"

enum {
  MS_TF_CTX = 1 << 0,
  MS_TF_TYPE = 1 << 1,
  MS_TF_OPEN = 1 << 2,
  MS_TF_CLOSE = 1 << 3,
  MS_TF_CMP = 1 << 4,
  MS_TF_ARITH = 1 << 5,
  MS_TF_MAP_PREV = 1 << 6,
  MS_TF_END_OPERAND = 1 << 7,
  MS_TF_LAYOUT = 1 << 8,
};

#define MS_TOKENS(X)                                                                                         \
  X(Comment, "#comment", 0, 0)                                                                               \
  X(Newline, "NEWLINE", MS_TF_LAYOUT, 0)                                                                     \
  X(BlockOpen, "{", 0, 0)                                                                                    \
  X(BlockClose, "}", MS_TF_END_OPERAND, 0)                                                                   \
  X(Eof, "EOF", MS_TF_LAYOUT, 0)                                                                             \
  X(Name, "NAME", MS_TF_TYPE | MS_TF_END_OPERAND, 0)                                                         \
  X(Number, "NUMBER", MS_TF_TYPE | MS_TF_END_OPERAND, 0)                                                     \
  X(Byte, "BYTE", MS_TF_END_OPERAND, 0)                                                                      \
  X(String, "STRING", MS_TF_END_OPERAND, 0)                                                                  \
  X(And, "and", MS_TF_MAP_PREV, 2)                                                                           \
  X(Break, "break", MS_TF_CTX, 0)                                                                            \
  X(Continue, "continue", MS_TF_CTX, 0)                                                                      \
  X(Else, "else", 0, 0)                                                                                      \
  X(Enum, "enum", MS_TF_CTX, 0)                                                                              \
  X(Export, "export", MS_TF_CTX, 0)                                                                          \
  X(Extern, "extern", MS_TF_CTX, 0)                                                                          \
  X(False, "false", MS_TF_END_OPERAND, 0)                                                                    \
  X(Fixture, "fixture", MS_TF_CTX, 0)                                                                        \
  X(Fn, "fn", MS_TF_TYPE, 0)                                                                                 \
  X(For, "for", MS_TF_CTX | MS_TF_MAP_PREV, 0)                                                               \
  X(If, "if", MS_TF_CTX, 0)                                                                                  \
  X(Import, "import", MS_TF_CTX, 0)                                                                          \
  X(In, "in", MS_TF_CTX | MS_TF_MAP_PREV, 0)                                                                 \
  X(Interface, "interface", MS_TF_CTX, 0)                                                                    \
  X(Match, "match", MS_TF_CTX, 0)                                                                            \
  X(Not, "not", MS_TF_MAP_PREV, 0)                                                                           \
  X(Or, "or", MS_TF_MAP_PREV, 1)                                                                             \
  X(Return, "return", MS_TF_CTX | MS_TF_MAP_PREV, 0)                                                         \
  X(SelfKw, "self", MS_TF_END_OPERAND, 0)                                                                    \
  X(Test, "test", MS_TF_CTX, 0)                                                                              \
  X(True, "true", MS_TF_END_OPERAND, 0)                                                                      \
  X(Type, "type", MS_TF_CTX, 0)                                                                              \
  X(Void, "void", 0, 0)                                                                                      \
  X(Var, "var", MS_TF_TYPE, 0)                                                                               \
  X(While, "while", MS_TF_CTX, 0)                                                                            \
  X(Underscore, "_", 0, 0)                                                                                   \
  X(LParen, "(", MS_TF_TYPE | MS_TF_OPEN | MS_TF_MAP_PREV, 0)                                                \
  X(RParen, ")", MS_TF_TYPE | MS_TF_CLOSE | MS_TF_END_OPERAND, 0)                                            \
  X(LBracket, "[", MS_TF_TYPE | MS_TF_OPEN | MS_TF_MAP_PREV, 0)                                              \
  X(RBracket, "]", MS_TF_TYPE | MS_TF_CLOSE | MS_TF_END_OPERAND, 0)                                          \
  X(LBrace, "{", MS_TF_OPEN, 0)                                                                              \
  X(RBrace, "}", MS_TF_CLOSE | MS_TF_END_OPERAND, 0)                                                         \
  X(Colon, ":", MS_TF_MAP_PREV, 0)                                                                           \
  X(Comma, ",", MS_TF_TYPE | MS_TF_MAP_PREV, 0)                                                              \
  X(Dot, ".", MS_TF_TYPE, 0)                                                                                 \
  X(Plus, "+", MS_TF_ARITH | MS_TF_MAP_PREV, 10)                                                             \
  X(Minus, "-", MS_TF_ARITH | MS_TF_MAP_PREV, 10)                                                            \
  X(Star, "*", MS_TF_ARITH | MS_TF_MAP_PREV, 11)                                                             \
  X(Slash, "/", MS_TF_ARITH | MS_TF_MAP_PREV, 11)                                                            \
  X(Percent, "%", MS_TF_ARITH | MS_TF_MAP_PREV, 11)                                                          \
  X(Lt, "<", MS_TF_CMP | MS_TF_MAP_PREV, 4)                                                                  \
  X(Gt, ">", MS_TF_CMP | MS_TF_MAP_PREV, 4)                                                                  \
  X(Assign, "=", MS_TF_MAP_PREV, 0)                                                                          \
  X(Amp, "&", MS_TF_ARITH | MS_TF_TYPE | MS_TF_MAP_PREV, 8)                                                               \
  X(Pipe, "|", MS_TF_ARITH | MS_TF_MAP_PREV, 6)                                                              \
  X(Ellipsis, "...", 0, 0)                                                                                   \
  X(DotDotEq, "..=", 0, 0)                                                                                   \
  X(DotDot, "..", 0, 0)                                                                                      \
  X(Question, "?", MS_TF_TYPE | MS_TF_END_OPERAND, 0)                                                        \
  X(Bang, "!", MS_TF_TYPE, 0)                                                                                \
  X(ColonAssign, ":=", MS_TF_MAP_PREV, 0)                                                                    \
  X(Arrow, "->", 0, 0)                                                                                       \
  X(FatArrow, "=>", 0, 0)                                                                                    \
  X(EqEq, "==", MS_TF_CMP | MS_TF_MAP_PREV, 4)                                                               \
  X(NotEq, "!=", MS_TF_CMP | MS_TF_MAP_PREV, 4)                                                              \
  X(Le, "<=", MS_TF_CMP | MS_TF_MAP_PREV, 4)                                                                 \
  X(Ge, ">=", MS_TF_CMP | MS_TF_MAP_PREV, 4)                                                                 \
  X(Caret, "^", MS_TF_ARITH | MS_TF_MAP_PREV, 7)                                                             \
  X(Tilde, "~", MS_TF_MAP_PREV, 0)                                                                           \
  X(Shl, "<<", MS_TF_ARITH | MS_TF_MAP_PREV, 9)                                                              \
  X(Shr, ">>", MS_TF_ARITH | MS_TF_MAP_PREV, 9)                                                              \
  X(Ushr, ">>>", MS_TF_ARITH | MS_TF_MAP_PREV, 9)

typedef enum MsTok {
#define X(name, text, flags, prec) MS_T_##name,
  MS_TOKENS(X)
#undef X
      MS_T_COUNT
} MsTok;

typedef struct MsTokMeta {
  const char *str;
  uint16_t flags;
  uint8_t prec;
} MsTokMeta;

extern const MsTokMeta ms_tok_meta[MS_T_COUNT];

/* The display text of a kind (a static string). */
static inline const char *ms_tok_str(MsTok kind) { return ms_tok_meta[kind].str; }

/* Maps an identifier-shaped word to its keyword kind, or MS_T_Name. */
MsTok ms_tok_from_word(MsSpan word);

/* A keyword that is an ordinary name where a member or field name is expected. */
static inline bool ms_tok_is_contextual(MsTok kind) { return (ms_tok_meta[kind].flags & MS_TF_CTX) != 0; }

/* One token. The text is source[lo..hi] of the CRLF-normalised source; layout tokens have an empty range. */
typedef struct MsToken {
  MsPos pos; /* start, in original-source coordinates */
  MsPos end; /* exclusive end */
  uint32_t lo, hi;
  uint8_t kind; /* MsTok */
} MsToken;

/* Decodes a byte character literal (`b'a'`, `b'\n'`, `b'\x1b'`) into its byte value. */
static inline bool ms_decode_byte_literal(MsSpan text, uint8_t *out) {
  if (text.len < 4 || text.ptr[0] != 'b' || text.ptr[1] != '\'' || text.ptr[text.len - 1] != '\'') return false;
  if (text.len == 4 && text.ptr[2] != '\\') {
    *out = text.ptr[2];
    return true;
  }
  if (text.ptr[2] != '\\') return false;
  if (text.len == 5) {
    switch (text.ptr[3]) {
    case '\'': *out = '\''; return true;
    case '\\': *out = '\\'; return true;
    case 'n': *out = '\n'; return true;
    case 'r': *out = '\r'; return true;
    case 't': *out = '\t'; return true;
    case '0': *out = 0; return true;
    default: return false;
    }
  }
  if (text.len == 7 && text.ptr[3] == 'x') {
    const uint8_t h = text.ptr[4], l = text.ptr[5];
    const int hi = (h >= '0' && h <= '9') ? h - '0' : (h >= 'a' && h <= 'f') ? h - 'a' + 10 : (h >= 'A' && h <= 'F') ? h - 'A' + 10 : -1;
    const int lo = (l >= '0' && l <= '9') ? l - '0' : (l >= 'a' && l <= 'f') ? l - 'a' + 10 : (l >= 'A' && l <= 'F') ? l - 'A' + 10 : -1;
    if (hi < 0 || lo < 0) return false;
    *out = (uint8_t)((hi << 4) | lo);
    return true;
  }
  return false;
}

#endif
