/* Owns scanner primitives, comments, numbers, and single-token / symbol scanning. */
#include "compiler/syntax/lex_internal.h"

static const char COMMENT_CR[] =
    "lone carriage returns are not allowed in comments; use line endings of LF or CRLF";
static const char COMMENT_BIDI[] =
    "bidirectional text controls (U+202A..U+202E, U+2066..U+2069) are not allowed in comments because they "
    "can make source display differently from how it is read; remove the character";

static bool lex_is_binary_digit(uint8_t byte) {
  return byte == '0' || byte == '1';
}

/* ---- errors and cursor ---- */

MsPos lex_pos(const Scanner *s) {
  uint32_t offset = (uint32_t)s->offset + s->base_offset;
  if (s->line_offsets != NULL) {
    offset += s->line_offsets[s->line - s->base_line - 1];
  }
  return (MsPos){.offset = offset, .line = s->line, .column = s->column};
}

MsDiag *lex_new_diag(Scanner *s, MsPos pos, MsSpan message) {
  *s->diag = (MsDiag){.pos = pos, .message = message};
  return s->diag;
}

bool lex_fail_at(Scanner *s, MsPos pos, MsSpan message) {
  (void)lex_new_diag(s, pos, message);
  return false;
}

bool lex_fail(Scanner *s, MsSpan message) {
  return lex_fail_at(s, lex_pos(s), message);
}

bool lex_fail_text(Scanner *s, const char *message) {
  return lex_fail(s, ms_span_of_text(message));
}

bool lex_fail_at_text(Scanner *s, MsPos pos, const char *message) {
  return lex_fail_at(s, pos, ms_span_of_text(message));
}

bool lex_fail_format_(Scanner *s, const char *format, ...) {
  va_list arguments;
  va_start(arguments, format);
  MsSpan message = ms_message_vformat(s->arena, format, arguments);
  va_end(arguments);
  return lex_fail(s, message);
}

bool lex_fail_at_format_(Scanner *s, MsPos pos, const char *format, ...) {
  va_list arguments;
  va_start(arguments, format);
  MsSpan message = ms_message_vformat(s->arena, format, arguments);
  va_end(arguments);
  return lex_fail_at(s, pos, message);
}

bool lex_fail_previous_byte(Scanner *s, MsSpan message) {
  MsPos pos = lex_pos(s);
  pos.offset -= 1;
  pos.column -= 1;
  return lex_fail_at(s, pos, message);
}

static bool lex_fail_char(Scanner *s, MsSpan message, const char *replacement) {
  MsPos pos = lex_pos(s);
  MsPos end = {pos.offset + 1, pos.line, pos.column + 1};
  MsDiag *diag = lex_new_diag(s, pos, message);
  diag->has_end = true;
  diag->end = end;
  if (replacement != NULL) {
    diag->has_fix = true;
    diag->fix_pos = pos;
    diag->fix_end = end;
    diag->replacement = ms_span_of_text(replacement);
  }
  return false;
}

static bool lex_fail_range(Scanner *s, MsPos start, MsSpan message) {
  MsDiag *diag = lex_new_diag(s, start, message);
  diag->has_end = true;
  diag->end = lex_pos(s);
  return false;
}

static void append_escape(MsStrBuild *out, uint32_t scalar) {
  static const struct {
    uint32_t ch;
    const char *esc;
  } simple[] = {{0, "\\0"}, {'\t', "\\t"}, {'\r', "\\r"}, {'\n', "\\n"}, {'\\', "\\\\"}, {'\'', "\\'"}};
  for (size_t i = 0; i < MS_COUNT_OF(simple); i++) {
    if (scalar == simple[i].ch) {
      ms_strbuild_append_text(out, simple[i].esc);
      return;
    }
  }
  if (!lex_is_debug_escaped(scalar)) {
    ms_strbuild_append_utf8(out, scalar);
    return;
  }
  ms_strbuild_append_text(out, "\\u{");
  ms_strbuild_append_u64_radix(out, scalar, 16);
  ms_strbuild_append_byte(out, '}');
}

MsSpan lex_quote_rune(Scanner *s, uint32_t scalar) {
  MsStrBuild builder = ms_strbuild_new();
  ms_strbuild_append_byte(&builder, '\'');
  append_escape(&builder, scalar);
  ms_strbuild_append_byte(&builder, '\'');
  MsSpan quoted = ms_message_from_builder(s->arena, &builder);
  ms_strbuild_free(&builder);
  return quoted;
}

uint8_t lex_advance(Scanner *s) {
  uint8_t b = s->src[s->offset++];
  if (b == '\n') {
    s->line++;
    s->column = 1;
  } else {
    s->column++;
  }
  return b;
}

bool lex_bidi_control_at(const Scanner *s, size_t i) {
  if (i + 3 > s->n) {
    return false;
  }
  const uint8_t *p = s->src + i;
  return (p[0] == 0xE2 && p[1] == 0x80 && p[2] >= 0xAA && p[2] <= 0xAE) ||
         (p[0] == 0xE2 && p[1] == 0x81 && p[2] >= 0xA6 && p[2] <= 0xA9);
}

static void emit(Scanner *s, MsTok kind, size_t lo, size_t hi, MsPos pos) {
  token_list_push(&s->tokens, ((MsToken){pos, lex_pos(s), (uint32_t)lo, (uint32_t)hi, (uint8_t)kind}));
}

void lex_emit_layout(Scanner *s, MsTok kind) {
  MsPos p = lex_pos(s);
  token_list_push(&s->tokens, ((MsToken){p, p, (uint32_t)s->offset, (uint32_t)s->offset, (uint8_t)kind}));
}

static bool names_a_member(const Scanner *s, size_t hi) {
  int prev = lex_last_kind(s);
  if (prev == MS_T_Dot) {
    return true;
  }
  bool label_start = prev == MS_T_LParen || prev == MS_T_Comma || prev == MS_T_Newline ||
                     prev == MS_T_LBrace || prev == MS_T_RBrace || prev == -1;
  size_t j = hi;
  while (lex_peek(s, j) == ' ') {
    j++;
  }
  return label_start && lex_peek(s, j) == ':' && lex_peek(s, j + 1) != '=';
}

static bool trailing_semicolon(const Scanner *s) {
  size_t i = s->offset + 1;
  while (i < s->n && ms_ascii_is_blank(s->src[i])) {
    i++;
  }
  if (i >= s->n || s->src[i] == '\n' || (s->src[i] == '/' && lex_peek(s, i + 1) == '/')) {
    return true;
  }
  return s->src[i] == '\r' && (i + 1 >= s->n || s->src[i + 1] == '\n');
}

/* ---- comments ---- */

static void lex_comment_run(Scanner *s, bool block) {
  size_t at = s->offset;
  while (at < s->n) {
    const uint8_t b = s->src[at];
    if (b == '\n' || b == '\r' || b == 0xE2 || (block && (b == '*' || b == '/'))) {
      break;
    }
    at++;
  }
  s->column += (uint32_t)(at - s->offset);
  s->offset = at;
}

MS_NODISCARD bool lex_skip_comment(Scanner *s) {
  while (s->offset < s->n && s->src[s->offset] != '\n') {
    if (s->src[s->offset] == '\r') {
      return lex_fail_text(s, COMMENT_CR);
    }
    if (lex_bidi_control_at(s, s->offset)) {
      return lex_fail_text(s, COMMENT_BIDI);
    }
    lex_advance(s);
    lex_comment_run(s, false);
  }
  return true;
}

MS_NODISCARD bool lex_skip_block_comment(Scanner *s) {
  MsPos open = lex_pos(s);
  size_t start = s->offset;
  lex_advance(s);
  lex_advance(s);
  for (;;) {
    if (s->offset >= s->n) {
      return lex_fail_at_text(s, open, "unterminated block comment; close it with '*/'");
    }
    uint8_t b = s->src[s->offset];
    if (b == '*' && lex_peek(s, s->offset + 1) == '/') {
      lex_advance(s);
      lex_advance(s);
      range_list_push(&s->blocks, ((MsByteRange){start, s->offset}));
      break;
    }
    if (b == '/' && lex_peek(s, s->offset + 1) == '*') {
      return lex_fail_text(s, "block comments do not nest; remove the inner '/*'");
    }
    if (b == '\r') {
      return lex_fail_text(s, COMMENT_CR);
    }
    if (lex_bidi_control_at(s, s->offset)) {
      return lex_fail_text(s, COMMENT_BIDI);
    }
    lex_advance(s);
    lex_comment_run(s, true);
  }
  while (s->offset < s->n && s->src[s->offset] == ' ') {
    lex_advance(s);
  }
  if (s->offset < s->n && lex_at_line_comment(s)) {
    return lex_skip_comment(s);
  }
  if (s->offset < s->n && s->src[s->offset] != '\n') {
    return lex_fail_text(s, "code cannot follow a block comment on the same line; start a new line");
  }
  return true;
}

/* ---- numbers ---- */

MS_NODISCARD static bool scan_digits(Scanner *s, bool (*ok)(uint8_t), bool after_digit) {
  while (s->offset < s->n) {
    uint8_t b = s->src[s->offset];
    if (ok(b)) {
      after_digit = true;
    } else if (b == '_') {
      bool next_ok = s->offset + 1 < s->n && ok(s->src[s->offset + 1]);
      if (!after_digit || !next_ok) {
        return lex_fail_text(s, "a digit separator goes between two digits; write e.g. 1_000_000 or 0xFF_FF");
      }
      after_digit = false;
    } else {
      break;
    }
    lex_advance(s);
  }
  return true;
}

MS_NODISCARD static bool scan_radix_number(Scanner *s, MsPos p, size_t start, bool (*ok)(uint8_t)) {
  lex_advance(s);
  if (s->offset == s->n || !ok(s->src[s->offset])) {
    return lex_fail_text(
        s, "a hexadecimal or binary literal requires digits after the prefix; write e.g. 0xFF or 0b1010");
  }
  if (!scan_digits(s, ok, false)) {
    return false;
  }
  if (s->offset < s->n && ms_ascii_is_ident(s->src[s->offset])) {
    return lex_fail_text(
        s, "invalid digit in a hexadecimal or binary literal; 0x takes 0-9 and a-f, 0b takes 0 and 1");
  }
  emit(s, MS_T_Number, start, s->offset, p);
  return true;
}

MS_NODISCARD static bool scan_exponent(Scanner *s) {
  lex_advance(s);
  if (s->offset < s->n && (s->src[s->offset] == '+' || s->src[s->offset] == '-')) {
    lex_advance(s);
  }
  if (s->offset == s->n || !ms_ascii_is_digit(s->src[s->offset])) {
    return lex_fail_text(s, "an exponent requires digits; write e.g. 1e3 or 2.5e-4");
  }
  while (s->offset < s->n && ms_ascii_is_digit(s->src[s->offset])) {
    lex_advance(s);
  }
  return true;
}

static bool word_has_prefix(MsSpan word, const char *a, const char *b) {
  return word.len > 1 && (ms_span_starts_with_text(word, a) || ms_span_starts_with_text(word, b));
}

static const char *suffix_reason(MsSpan word) {
  if (word_has_prefix(word, "0o", "0O")) {
    return "octal literals do not exist, so write the value in decimal, hexadecimal (0x) or binary (0b)";
  }
  if (ms_span_has_byte(word, '_')) {
    return "a digit separator goes between two digits of the integer or fraction part, e.g. 1_000_000";
  }
  return "the only numeric suffix is d for Decimal (1.5d), so put a space or operator after the number";
}

static bool fail_number_suffix(Scanner *s, MsPos p, size_t start) {
  while (s->offset < s->n && ms_ascii_is_ident(s->src[s->offset])) {
    lex_advance(s);
  }
  MsSpan word = ms_span_of(s->src + start, s->offset - start);
  if (word_has_prefix(word, "0X", "0B")) {
    MsSpan message =
        ms_message_format(s->arena, "invalid number %S; the prefix is lowercase, so write 0%c%S", word,
                          ms_ascii_to_lower(word.ptr[1]), ms_span_of(word.ptr + 2, word.len - 2));
    return lex_fail_range(s, p, message);
  }
  return lex_fail_range(s, p, ms_message_format(s->arena, "invalid number %S; %s", word, suffix_reason(word)));
}

MS_NODISCARD static bool scan_number(Scanner *s, MsPos p) {
  size_t start = s->offset;
  lex_advance(s);
  bool zero = s->src[start] == '0' && s->offset < s->n;
  if (zero && s->src[s->offset] == 'x') {
    return scan_radix_number(s, p, start, ms_ascii_is_hex);
  }
  if (zero && s->src[s->offset] == 'b') {
    return scan_radix_number(s, p, start, lex_is_binary_digit);
  }
  if (zero && (ms_ascii_is_digit(s->src[s->offset]) || s->src[s->offset] == '_')) {
    return lex_fail_text(s, "leading zeros are not allowed in numeric literals; write the number without "
                            "them, e.g. 42 instead of 042");
  }
  if (!scan_digits(s, ms_ascii_is_digit, true)) {
    return false;
  }
  if (s->offset + 1 < s->n && s->src[s->offset] == '.' && ms_ascii_is_digit(s->src[s->offset + 1])) {
    lex_advance(s);
    if (!scan_digits(s, ms_ascii_is_digit, false)) {
      return false;
    }
  }
  if (s->offset < s->n && (s->src[s->offset] == 'e' || s->src[s->offset] == 'E') && !scan_exponent(s)) {
    return false;
  }
  if (s->offset < s->n && s->src[s->offset] == 'd') {
    lex_advance(s);
  }
  if (s->offset < s->n && ms_ascii_is_ident_start(s->src[s->offset])) {
    return fail_number_suffix(s, p, start);
  }
  emit(s, MS_T_Number, start, s->offset, p);
  return true;
}

/* ---- tokens and symbols ---- */

static void scan_word(Scanner *s, MsPos pos) {
  size_t start = s->offset;
  size_t end = start;
  while (end < s->n && ms_ascii_is_ident(s->src[end])) {
    end++;
  }
  s->column += (uint32_t)(end - start);
  s->offset = end;
  MsTok kind = ms_tok_from_word(ms_span_of(s->src + start, end - start));
  if (ms_tok_is_contextual(kind) && names_a_member(s, end)) {
    kind = MS_T_Name;
  }
  emit(s, kind, start, end, pos);
}

static bool scan_raw_text_token(Scanner *s, MsPos pos) {
  size_t start = s->offset;
  bool ok =
      lex_starts_with(s, s->offset + 1, "\"\"\"") ? lex_scan_multiline(s, true, false) : lex_scan_raw_line(s);
  if (ok) {
    emit(s, MS_T_String, start, s->offset, pos);
  }
  return ok;
}

static bool scan_text_token(Scanner *s, MsPos pos) {
  size_t start = s->offset;
  bool formatted = s->src[start] == 'f';
  if (formatted) {
    lex_advance(s);
  }
  if (!lex_scan_string(s, formatted)) {
    return false;
  }
  emit(s, MS_T_String, start, s->offset, pos);
  return true;
}

static int two_char_kind(uint8_t first, int second) {
  static const struct {
    uint8_t a, b, kind;
  } ops[] = {{'.', '.', MS_T_DotDot},  {'-', '>', MS_T_Arrow},   {':', '=', MS_T_ColonAssign},
             {'=', '=', MS_T_EqEq},    {'=', '>', MS_T_FatArrow}, {'!', '=', MS_T_NotEq},
             {'<', '=', MS_T_Le},      {'<', '<', MS_T_Shl},     {'>', '=', MS_T_Ge},
             {'>', '>', MS_T_Shr}};
  for (size_t i = 0; i < MS_COUNT_OF(ops); i++) {
    if (first == ops[i].a && second == ops[i].b) {
      return ops[i].kind;
    }
  }
  return -1;
}

static bool scan_operator_token(Scanner *s, MsPos pos, size_t length, MsTok kind) {
  size_t start = s->offset;
  for (size_t i = 0; i < length; i++) {
    lex_advance(s);
  }
  emit(s, kind, start, start + length, pos);
  return true;
}

/* `!` directly after a type-ending character is the Result suffix of `T!` or `T!E`; anywhere else
 * it stays the removed negation. */
static bool bang_is_result_suffix(const Scanner *s) {
  if (s->offset == 0 || s->tokens.len == 0) {
    return false;
  }
  int last = lex_last_kind(s);
  uint8_t before = s->src[s->offset - 1];
  bool after_type = last == MS_T_Name || last == MS_T_RBracket || last == MS_T_RParen ||
                    last == MS_T_Question || last == MS_T_Bang;
  return after_type &&
         (ms_ascii_is_ident(before) || before == ']' || before == ')' || before == '?' || before == '!');
}

static MsTok single_char_kind(uint8_t b) {
  static const uint8_t table[128] = {
      ['('] = MS_T_LParen,  [')'] = MS_T_RParen,   ['['] = MS_T_LBracket, [']'] = MS_T_RBracket,
      ['{'] = MS_T_LBrace,  ['}'] = MS_T_RBrace,   [':'] = MS_T_Colon,    [','] = MS_T_Comma,
      ['.'] = MS_T_Dot,     ['?'] = MS_T_Question, ['+'] = MS_T_Plus,     ['-'] = MS_T_Minus,
      ['*'] = MS_T_Star,    ['/'] = MS_T_Slash,    ['%'] = MS_T_Percent,  ['<'] = MS_T_Lt,
      ['>'] = MS_T_Gt,      ['='] = MS_T_Assign,   ['&'] = MS_T_Amp,      ['|'] = MS_T_Pipe,
      ['^'] = MS_T_Caret,   ['~'] = MS_T_Tilde,
  };
  return b < MS_COUNT_OF(table) && table[b] != 0 ? (MsTok)table[b] : MS_T_Eof;
}

static const char *character_hint(uint8_t b) {
  switch (b) {
  case ';':
    return "; Manuscript ends a statement at the end of the line, so remove the semicolon";
  case '\'':
    return "; text uses double quotes, e.g. \"text\"";
  case '!':
    return "; write 'not x' for negation and '!=' for inequality";
  case '`':
    return "; text uses double quotes with {expression} interpolation";
  case '#':
    return "; comments start with '//' (or '/* */' for a block)";
  case '$':
  case '@':
  case '\\':
    return "; this character is not part of Manuscript's syntax outside text";
  default:
    return "; this character is not part of Manuscript's syntax";
  }
}

static bool fail_unexpected_char(Scanner *s, uint8_t b) {
  if (b >= 0x80) {
    MsRune rune = ms_utf8_decode(s->src + s->offset, s->n - s->offset);
    return lex_fail_format(s,
                           "unexpected source character %S; non-ASCII characters are only allowed inside "
                           "text and comments, and identifiers are ASCII",
                           lex_quote_rune(s, rune.rune));
  }
  MsSpan quoted = lex_quote_rune(s, b);
  const char *replacement = (b == ';' && trailing_semicolon(s)) ? "" : b == '!' ? "not " : b == '#' ? "//" : NULL;
  MsSpan message = ms_message_format(s->arena, "unexpected source character %S%s", quoted, character_hint(b));
  return lex_fail_char(s, message, replacement);
}

static bool brace_destructures(const Scanner *s) {
  size_t depth = 0, i = s->offset;
  for (; i < s->n && s->src[i] != '\n'; i++) {
    uint8_t c = s->src[i];
    if (c == '"' || c == '/') {
      return false;
    }
    if (c == '{') {
      depth++;
    } else if (c == '}' && --depth == 0) {
      break;
    }
  }
  if (i >= s->n || s->src[i] != '}') {
    return false;
  }
  i++;
  while (i < s->n && s->src[i] == ' ') {
    i++;
  }
  if (i + 1 < s->n && s->src[i] == ':' && s->src[i + 1] == '=') {
    return true;
  }
  return i < s->n && s->src[i] == '=' && (i + 1 >= s->n || (s->src[i + 1] != '=' && s->src[i + 1] != '>'));
}

/* Whether a `{` here opens a map literal: it follows a token that expects an operand. Anywhere
 * else it opens a block (or a destructuring pattern). */
static bool brace_is_map(const Scanner *s) {
  static const bool map_prev[MS_T_COUNT] = {
      [MS_T_LParen] = true,      [MS_T_LBracket] = true, [MS_T_Comma] = true,  [MS_T_Assign] = true,
      [MS_T_ColonAssign] = true, [MS_T_Colon] = true,    [MS_T_Return] = true, [MS_T_For] = true,
      [MS_T_Plus] = true,        [MS_T_Minus] = true,    [MS_T_Star] = true,   [MS_T_Slash] = true,
      [MS_T_Percent] = true,     [MS_T_EqEq] = true,     [MS_T_NotEq] = true,  [MS_T_Lt] = true,
      [MS_T_Gt] = true,          [MS_T_Le] = true,       [MS_T_Ge] = true,     [MS_T_And] = true,
      [MS_T_Or] = true,          [MS_T_Not] = true,      [MS_T_In] = true,     [MS_T_Pipe] = true,
      [MS_T_Amp] = true,         [MS_T_Caret] = true,    [MS_T_Tilde] = true,  [MS_T_Shl] = true,
      [MS_T_Shr] = true,         [MS_T_Ushr] = true,
  };
  int last = lex_last_kind(s);
  return last >= 0 && last < MS_T_COUNT && map_prev[last];
}

static void open_delimiter(Scanner *s, MsPos pos, uint8_t b) {
  uint8_t kind = (b == '{' && !brace_is_map(s) && !brace_destructures(s)) ? 'B' : b;
  byte_list_push(&s->delimiters, kind);
  pos_list_push(&s->opened, pos);
  if (b == '(' && lex_last_kind(s) == MS_T_Var) {
    size_list_push(&s->groups, s->delimiters.len);
  }
}

static bool close_delimiter(Scanner *s, uint8_t b) {
  if (s->virtual_paren && s->delimiters.len == 1 && s->delimiters.ptr[0] == '(' && b == ')') {
    return lex_fail_text(s, "interpolation closes the virtual parenthesis");
  }
  if (s->delimiters.len == 0) {
    MsSpan message = ms_message_format(
        s->arena, "unmatched closing delimiter '%c'; remove it or add the matching opener before it", b);
    return lex_fail_char(s, message, NULL);
  }
  uint8_t open = lex_open_char(s->delimiters.ptr[s->delimiters.len - 1]);
  if ((char)b != lex_closer_of(open)) {
    MsPos opener = s->opened.ptr[s->opened.len - 1];
    const bool failed = lex_fail_format(s, "mismatched closing delimiter '%c'; the '%c' opened at line %u:%u needs '%c'",
                                        b, open, opener.line, opener.column, lex_closer_of(open));
    s->diag->opener_line = opener.line;
    return failed;
  }
  if (s->groups.len != 0 && s->groups.ptr[s->groups.len - 1] == s->delimiters.len) {
    s->groups.len--;
  }
  s->delimiters.len--;
  s->opened.len--;
  return true;
}

static bool scan_symbol(Scanner *s, MsPos pos, uint8_t b) {
  if (b == '.' && lex_peek(s, s->offset + 1) == '.' && lex_peek(s, s->offset + 2) == '.') {
    return scan_operator_token(s, pos, 3, MS_T_Ellipsis);
  }
  if (b == '>' && lex_peek(s, s->offset + 1) == '>' && lex_peek(s, s->offset + 2) == '>') {
    return scan_operator_token(s, pos, 3, MS_T_Ushr);
  }
  int two = two_char_kind(b, lex_peek(s, s->offset + 1));
  if (two >= 0) {
    return scan_operator_token(s, pos, 2, (MsTok)two);
  }
  MsTok kind = b == '!' && bang_is_result_suffix(s) ? MS_T_Bang : single_char_kind(b);
  if (kind == MS_T_Eof) {
    return fail_unexpected_char(s, b);
  }
  if (b == '(' || b == '[' || b == '{') {
    open_delimiter(s, pos, b);
    if (b == '{' && s->delimiters.ptr[s->delimiters.len - 1] == 'B') {
      kind = MS_T_BlockOpen;
    }
  } else if (b == ')' || b == ']' || b == '}') {
    bool block = b == '}' && s->delimiters.len != 0 && s->delimiters.ptr[s->delimiters.len - 1] == 'B';
    if (!close_delimiter(s, b)) {
      return false;
    }
    if (block) {
      kind = MS_T_BlockClose;
    }
  }
  return scan_operator_token(s, pos, 1, kind);
}

static bool scan_token(Scanner *s, bool *line_done) {
  uint8_t b = s->src[s->offset];
  MsPos pos = lex_pos(s);
  if (b == ' ') {
    lex_advance(s);
    return true;
  }
  if (lex_at_line_comment(s)) {
    *line_done = true;
    return lex_skip_comment(s);
  }
  if (lex_at_block_comment(s)) {
    return lex_fail_text(s, "a block comment must start its own line; write a trailing comment with '//'");
  }
  if (b == '\t' || b == '\r') {
    return lex_fail_text(s, "tabs are allowed only in indentation, and lone carriage returns not at all; use "
                            "spaces between tokens, and line endings of LF or CRLF");
  }
  if (b == 'r' && lex_peek(s, s->offset + 1) == '"') {
    return scan_raw_text_token(s, pos);
  }
  if (b == '"' || (b == 'f' && lex_peek(s, s->offset + 1) == '"')) {
    return scan_text_token(s, pos);
  }
  if (ms_ascii_is_ident_start(b)) {
    scan_word(s, pos);
    return true;
  }
  if (ms_ascii_is_digit(b)) {
    return scan_number(s, pos);
  }
  return scan_symbol(s, pos, b);
}

bool lex_scan_line_tokens(Scanner *s) {
  bool line_done = false;
  while (!line_done && s->offset < s->n && s->src[s->offset] != '\n') {
    if (!scan_token(s, &line_done)) {
      return false;
    }
  }
  return true;
}
