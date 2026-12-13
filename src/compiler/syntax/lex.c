/* Owns the lexer: scanning, comments, numbers, text/interpolation, layout rules, and skim passes. */
#include "base/chars.h"
#include "base/fatal.h"
#include "base/list.h"
#include "base/message.h"
#include "base/search.h"
#include "base/sort.h"
#include "base/utf8.h"
#include "compiler/syntax/lex_internal.h"

enum { MAX_INTERPOLATION_DEPTH = 1000 };

static const char COMMENT_CR[] = "lone carriage returns are not allowed in comments; use line endings of LF or CRLF";
static const char COMMENT_BIDI[] =
    "bidirectional text controls (U+202A..U+202E, U+2066..U+2069) are not allowed in comments because they "
    "can make source display differently from how it is read; remove the character";
static const char TEXT_BIDI[] =
    "bidirectional text controls (U+202A..U+202E, U+2066..U+2069) are not allowed in text because they can "
    "make source display differently from how it is read; write the escape instead, e.g. \\u{202E}";
static const char TEXT_CTRL[] = "literal control characters are not allowed in text; write an escape such as \\t, \\r, or \\u{H}";
static const char BRACE_HINT[] = "'{' starts an interpolation in f\"...\" text; write \\{ and \\} for literal braces, or drop the f";
static const char TEXT_UNMATCHED_BRACE[] =
    "an unmatched closing brace must be escaped in f\"...\" text; write \\} for a literal brace (and \\{ for "
    "the opening brace), or drop the f so braces are plain";
static const char TEXT_PLAIN_BRACE[] =
    "braces are plain characters in \"...\" text, so write { and } without a backslash; only f\"...\" text "
    "interpolates and escapes them";

typedef struct Delim { uint8_t kind; MsPos pos; } Delim;
typedef struct LinePos { size_t at; MsPos pos; } LinePos;

MS_LIST_DEFINE(LexTokenList, lex_token_list, MsToken)
MS_LIST_DEFINE(LexDelimList, lex_delim_list, Delim)
MS_LIST_DEFINE(LexSizeList, lex_size_list, size_t)
MS_LIST_DEFINE(LexPosList, lex_pos_list, MsPos)
MS_LIST_DEFINE(LexRangeList, lex_range_list, MsByteRange)
MS_LIST_DEFINE(LexLineList, lex_line_list, LinePos)
MS_LIST_DEFINE(SkimList, skim_list, MsSkimSpan)

typedef struct Scanner {
  MsArena *arena;
  const uint8_t *src;
  size_t n, offset, boundary_origin;
  uint32_t line, column, base_offset, base_line;
  const uint32_t *line_offsets;
  const MsBounds *cached;
  LexTokenList tokens;
  LexDelimList delims;
  LexSizeList groups;
  LexPosList interpolations;
  LexRangeList strings, interps, blocks;
  bool virtual_paren, tolerant, open_at_end;
  MsDiag *diag;
} Scanner;

/* ---- cursor, diagnostics, and bounds ---- */

static inline int peek(const Scanner *s, size_t i) { return i < s->n ? s->src[i] : -1; }
static inline bool starts_with(const Scanner *s, size_t i, const char *lit) {
  return i <= s->n && ms_span_starts_with_text(ms_span_of(s->src + i, s->n - i), lit);
}
static inline bool at_line_comment(const Scanner *s) { return s->src[s->offset] == '/' && peek(s, s->offset + 1) == '/'; }
static inline bool at_block_comment(const Scanner *s) { return s->src[s->offset] == '/' && peek(s, s->offset + 1) == '*'; }
static inline uint8_t open_char(uint8_t d) { return d == 'B' ? '{' : d; }
static inline uint8_t closer_of(uint8_t open) { return open == '(' ? ')' : open == '[' ? ']' : '}'; }
static inline int last_kind(const Scanner *s) { return s->tokens.len == 0 ? -1 : s->tokens.ptr[s->tokens.len - 1].kind; }
static bool is_binary_digit(uint8_t b) { return b == '0' || b == '1'; }

static MsPos lex_pos(const Scanner *s) {
  uint32_t off = (uint32_t)s->offset + s->base_offset;
  if (s->line_offsets != NULL) off += s->line_offsets[s->line - s->base_line - 1];
  return (MsPos){.offset = off, .line = s->line, .column = s->column};
}

static uint8_t advance(Scanner *s) {
  uint8_t b = s->src[s->offset++];
  if (b == '\n') { s->line++; s->column = 1; } else { s->column++; }
  return b;
}

static void advance_n(Scanner *s, size_t count) { while (count-- > 0) advance(s); }

static MsDiag *new_diag(Scanner *s, MsPos pos, MsSpan msg) {
  *s->diag = (MsDiag){.pos = pos, .message = msg};
  return s->diag;
}
static bool fail_at(Scanner *s, MsPos pos, MsSpan msg) { (void)new_diag(s, pos, msg); return false; }
static bool fail_at_t(Scanner *s, MsPos pos, const char *msg) { return fail_at(s, pos, ms_span_of_text(msg)); }
static bool fail(Scanner *s, MsSpan msg) { return fail_at(s, lex_pos(s), msg); }
static bool fail_text(Scanner *s, const char *msg) { return fail_at_t(s, lex_pos(s), msg); }
static bool fail_c(Scanner *s, uint16_t code, MsPos pos, MsSpan msg) {
  new_diag(s, pos, msg)->code = MS_CODE(code, 0);
  return false;
}
static bool fail_ct(Scanner *s, uint16_t code, MsPos pos, const char *msg) { return fail_c(s, code, pos, ms_span_of_text(msg)); }
static bool fail_prev(Scanner *s, MsSpan msg) {
  MsPos p = lex_pos(s);
  return fail_at(s, (MsPos){p.offset - 1, p.line, p.column - 1}, msg);
}
static bool fail_hinted_at(Scanner *s, MsPos pos, const char *cause) {
  return fail_at(s, pos, ms_message_format(s->arena, "%s (%s)", cause, BRACE_HINT));
}

static bool fail_char(Scanner *s, MsSpan msg, const char *replacement) {
  MsPos pos = lex_pos(s), end = {pos.offset + 1, pos.line, pos.column + 1};
  MsDiag *d = new_diag(s, pos, msg);
  d->has_end = true;
  d->end = end;
  if (replacement != NULL) {
    d->has_fix = true;
    d->fix_pos = pos;
    d->fix_end = end;
    d->replacement = ms_span_of_text(replacement);
  }
  return false;
}

static MsSpan quote_rune(Scanner *s, uint32_t c) {
  static const char *const Q_ESC[] = {"\\0", "\\t", "\\r", "\\n", "\\\\", "\\'"};
  MsStrBuild b = ms_strbuild_new();
  ms_strbuild_append_byte(&b, '\'');
  size_t qi = 0;
  if (c < 0x80 && ms_span_find_byte(ms_span_of((const uint8_t *)"\0\t\r\n\\'", 6), (uint8_t)c, &qi)) {
    ms_strbuild_append_text(&b, Q_ESC[qi]);
  } else if (c < 0x20 || (c >= 0x7F && c <= 0xA0) || (c > 0x7F && ms_utf8_is_space(c)) || c == 0xAD ||
             (c >= 0x200B && c <= 0x200F) || (c >= 0x2028 && c <= 0x202F) || (c >= 0x2060 && c <= 0x206F) ||
             (c >= 0xE000 && c <= 0xF8FF) || (c >= 0xFDD0 && c <= 0xFDEF) || (c >= 0xFE00 && c <= 0xFE0F) ||
             c == 0xFEFF || (c & 0xFFFE) == 0xFFFE) {
    ms_strbuild_append_text(&b, "\\u{");
    ms_strbuild_append_u64_radix(&b, c, 16);
    ms_strbuild_append_byte(&b, '}');
  } else {
    ms_strbuild_append_utf8(&b, c);
  }
  ms_strbuild_append_byte(&b, '\'');
  MsSpan quoted = ms_message_from_builder(s->arena, &b);
  ms_strbuild_free(&b);
  return quoted;
}

static bool bidi_control_at(const Scanner *s, size_t i) {
  if (i + 3 > s->n) return false;
  const uint8_t *p = s->src + i;
  return (p[0] == 0xE2 && p[1] == 0x80 && p[2] >= 0xAA && p[2] <= 0xAE) ||
         (p[0] == 0xE2 && p[1] == 0x81 && p[2] >= 0xA6 && p[2] <= 0xA9);
}

static void emit(Scanner *s, MsTok kind, size_t lo, size_t hi, MsPos pos) {
  lex_token_list_push(&s->tokens, ((MsToken){pos, lex_pos(s), (uint32_t)lo, (uint32_t)hi, (uint8_t)kind}));
}
static void emit_layout(Scanner *s, MsTok kind) {
  MsPos p = lex_pos(s);
  lex_token_list_push(&s->tokens, ((MsToken){p, p, (uint32_t)s->offset, (uint32_t)s->offset, (uint8_t)kind}));
}

static const MsByteRange *find_range(const MsByteRange *r, size_t n, size_t start) {
  size_t lo = 0, hi = n;
  while (lo < hi) {
    size_t mid = (lo + hi) / 2;
    if (r[mid].start < start) lo = mid + 1; else hi = mid;
  }
  return lo < n && r[lo].start == start ? &r[lo] : NULL;
}

size_t ms_bounds_interp_end(const MsBounds *b, size_t start) {
  const MsByteRange *r = find_range(b->interps, b->ninterps, start);
  return r != NULL ? r->end : 0;
}

MsPos ms_bounds_restore_offset(const MsBounds *b, MsPos from, MsPos to) {
  if (b->line_offsets != NULL) {
    to.offset += b->line_offsets[to.line - b->base_line - 1] - b->line_offsets[from.line - b->base_line - 1];
  }
  return to;
}

/* ---- comments ---- */

static void comment_run(Scanner *s, bool block) {
  size_t at = s->offset;
  while (at < s->n) {
    uint8_t b = s->src[at];
    if (b == '\n' || b == '\r' || b == 0xE2 || (block && (b == '*' || b == '/'))) break;
    at++;
  }
  s->column += (uint32_t)(at - s->offset);
  s->offset = at;
}

MS_NODISCARD static bool skip_comment(Scanner *s) {
  while (s->offset < s->n && s->src[s->offset] != '\n') {
    if (s->src[s->offset] == '\r') return fail_text(s, COMMENT_CR);
    if (bidi_control_at(s, s->offset)) return fail_text(s, COMMENT_BIDI);
    advance(s);
    comment_run(s, false);
  }
  return true;
}

MS_NODISCARD static bool skip_block_comment(Scanner *s) {
  MsPos open = lex_pos(s);
  size_t start = s->offset;
  advance_n(s, 2);
  for (;;) {
    if (s->offset >= s->n) return fail_at_t(s, open, "unterminated block comment; close it with '*/'");
    uint8_t b = s->src[s->offset];
    if (b == '*' && peek(s, s->offset + 1) == '/') {
      advance_n(s, 2);
      lex_range_list_push(&s->blocks, ((MsByteRange){start, s->offset}));
      break;
    }
    if (b == '/' && peek(s, s->offset + 1) == '*') return fail_text(s, "block comments do not nest; remove the inner '/*'");
    if (b == '\r') return fail_text(s, COMMENT_CR);
    if (bidi_control_at(s, s->offset)) return fail_text(s, COMMENT_BIDI);
    advance(s);
    comment_run(s, true);
  }
  while (s->offset < s->n && s->src[s->offset] == ' ') advance(s);
  if (s->offset < s->n && at_line_comment(s)) return skip_comment(s);
  if (s->offset < s->n && s->src[s->offset] != '\n') {
    return fail_text(s, "code cannot follow a block comment on the same line; start a new line");
  }
  return true;
}

/* ---- numbers ---- */

MS_NODISCARD static bool scan_digits(Scanner *s, bool (*ok)(uint8_t), bool after_digit) {
  while (s->offset < s->n) {
    uint8_t b = s->src[s->offset];
    if (ok(b)) { after_digit = true; }
    else if (b == '_') {
      if (!after_digit || !(s->offset + 1 < s->n && ok(s->src[s->offset + 1]))) {
        return fail_text(s, "a digit separator goes between two digits; write e.g. 1_000_000 or 0xFF_FF");
      }
      after_digit = false;
    } else break;
    advance(s);
  }
  return true;
}

MS_NODISCARD static bool scan_radix(Scanner *s, MsPos p, size_t start, bool (*ok)(uint8_t)) {
  advance(s);
  if (s->offset == s->n || !ok(s->src[s->offset])) {
    return fail_ct(s, 1001, lex_pos(s), "a hexadecimal or binary literal requires digits after the prefix; write e.g. 0xFF or 0b1010");
  }
  if (!scan_digits(s, ok, false)) return false;
  if (s->offset < s->n && ms_ascii_is_ident(s->src[s->offset])) {
    return fail_ct(s, 1001, lex_pos(s), "invalid digit in a hexadecimal or binary literal; 0x takes 0-9 and a-f, 0b takes 0 and 1");
  }
  emit(s, MS_T_Number, start, s->offset, p);
  return true;
}

MS_NODISCARD static bool scan_number(Scanner *s, MsPos p) {
  size_t start = s->offset;
  advance(s);
  bool zero = s->src[start] == '0' && s->offset < s->n;
  if (zero && s->src[s->offset] == 'x') return scan_radix(s, p, start, ms_ascii_is_hex);
  if (zero && s->src[s->offset] == 'b') return scan_radix(s, p, start, is_binary_digit);
  if (zero && (ms_ascii_is_digit(s->src[s->offset]) || s->src[s->offset] == '_')) {
    return fail_ct(s, 1001, lex_pos(s), "leading zeros are not allowed in numeric literals; write the number without them, e.g. 42 instead of 042");
  }
  if (!scan_digits(s, ms_ascii_is_digit, true)) return false;
  if (s->offset + 1 < s->n && s->src[s->offset] == '.' && ms_ascii_is_digit(s->src[s->offset + 1])) {
    advance(s);
    if (!scan_digits(s, ms_ascii_is_digit, false)) return false;
  }
  if (s->offset < s->n && (s->src[s->offset] == 'e' || s->src[s->offset] == 'E')) {
    advance(s);
    if (s->offset < s->n && (s->src[s->offset] == '+' || s->src[s->offset] == '-')) advance(s);
    if (s->offset == s->n || !ms_ascii_is_digit(s->src[s->offset])) {
      return fail_text(s, "an exponent requires digits; write e.g. 1e3 or 2.5e-4");
    }
    while (s->offset < s->n && ms_ascii_is_digit(s->src[s->offset])) advance(s);
  }
  if (s->offset < s->n && s->src[s->offset] == 'd') advance(s);
  if (s->offset < s->n && ms_ascii_is_ident_start(s->src[s->offset])) {
    while (s->offset < s->n && ms_ascii_is_ident(s->src[s->offset])) advance(s);
    MsSpan w = ms_span_of(s->src + start, s->offset - start);
    MsSpan msg = w.len > 1 && (ms_span_starts_with_text(w, "0X") || ms_span_starts_with_text(w, "0B"))
                     ? ms_message_format(s->arena, "invalid number %S; the prefix is lowercase, so write 0%c%S", w,
                                         ms_ascii_to_lower(w.ptr[1]), ms_span_of(w.ptr + 2, w.len - 2))
                     : ms_message_format(s->arena, "invalid number %S; %s", w,
                                         w.len > 1 && (ms_span_starts_with_text(w, "0o") || ms_span_starts_with_text(w, "0O"))
                                             ? "octal literals do not exist, so write the value in decimal, hexadecimal (0x) or binary (0b)"
                                         : ms_span_has_byte(w, '_')
                                             ? "a digit separator goes between two digits of the integer or fraction part, e.g. 1_000_000"
                                             : "the only numeric suffix is d for Decimal (1.5d), so put a space or operator after the number");
    MsDiag *d = new_diag(s, p, msg);
    d->has_end = true;
    d->end = lex_pos(s);
    return false;
  }
  emit(s, MS_T_Number, start, s->offset, p);
  return true;
}

/* ---- text, bytes, escapes, and interpolation ---- */

MS_NODISCARD static bool scan_line_string(Scanner *s, bool raw, bool interpolating);
MS_NODISCARD static bool scan_string(Scanner *s, bool interpolating);

MS_NODISCARD static bool scan_escape(Scanner *s, bool interpolating) {
  MsPos bs = lex_pos(s);
  bs.column -= 1;
  bs.offset -= 1;
  if (s->offset == s->n) return fail_ct(s, 1001, lex_pos(s), "unterminated text escape; a backslash needs a following character, e.g. \\n");
  uint8_t c = advance(s);
  if (c == 'u') {
    if (s->offset == s->n || advance(s) != '{') {
      MsPos at = lex_pos(s);
      if (s->src[s->offset - 1] >= 0x80) { at.offset--; at.column--; }
      return fail_ct(s, 1001, at, "Unicode escapes use \\u{H}; write 1 to 6 hexadecimal digits in braces, e.g. \\u{1F600}");
    }
    size_t start = s->offset;
    uint64_t val = 0;
    while (s->offset < s->n && s->src[s->offset] != '}') {
      uint8_t ch = advance(s);
      uint32_t d = 0;
      if (!ms_hex_digit_value(ch, &d)) {
        MsPos at = lex_pos(s);
        if (ch >= 0x80) { at.offset--; at.column--; }
        return fail_ct(s, 1001, at, "invalid Unicode scalar escape; use only hexadecimal digits 0-9 and a-f inside \\u{...}");
      }
      val = val > (UINT64_MAX - d) / 16 ? UINT64_MAX : val * 16 + d;
    }
    size_t digits = s->offset - start;
    if (s->offset == s->n || digits < 1 || digits > 6 || val > 0x10ffff || (val >= 0xd800 && val <= 0xdfff)) {
      return fail_ct(s, 1001, lex_pos(s),
                     "invalid Unicode scalar escape; use 1 to 6 hexadecimal digits for a value up to 10FFFF that is not a surrogate (D800-DFFF)");
    }
    advance(s);
  } else if (!interpolating && (c == '{' || c == '}')) {
    return fail_at_t(s, bs, TEXT_PLAIN_BRACE);
  } else if (!ms_span_has_byte(ms_span_of_text("\"\\nrt{}"), c)) {
    MsSpan esc = c > 0x20 && c < 0x7f
                     ? ms_message_format(s->arena, " \\%c", c)
                     : ms_message_format(s->arena, ": a backslash followed by %S",
                                         quote_rune(s, ms_utf8_decode(s->src + s->offset - 1, s->n - (s->offset - 1)).rune));
    return fail_c(s, 1001, bs, ms_message_format(s->arena, "unknown text escape%S; valid escapes are \\n \\t \\r \\\\ \\\" %sand \\u{H}",
                                                 esc, interpolating ? "\\{ \\} (f text only) " : ""));
  }
  return true;
}

MS_NODISCARD static bool scan_byte_literal(Scanner *s) {
  MsPos p = lex_pos(s);
  advance_n(s, 2); /* b' */
  if (s->offset >= s->n || s->src[s->offset] == '\n' || s->src[s->offset] == '\r')
    return fail_ct(s, 1001, p, "unterminated byte literal; close it with '");
  uint8_t c = advance(s);
  if (c == '\'') return fail_ct(s, 1001, p, "empty byte literal; write one ASCII byte such as b'a' or b'\\0'");
  if (c == '\\') {
    if (s->offset >= s->n || s->src[s->offset] == '\n' || s->src[s->offset] == '\r')
      return fail_ct(s, 1001, p, "unterminated byte literal escape");
    uint8_t esc = advance(s);
    if (esc == 'x') {
      uint32_t d1 = 0, d2 = 0;
      if (s->offset + 2 > s->n || !ms_hex_digit_value(s->src[s->offset], &d1) || !ms_hex_digit_value(s->src[s->offset + 1], &d2))
        return fail_ct(s, 1001, p, "hex byte escape requires two hex digits, e.g. b'\\x1b'");
      advance_n(s, 2);
    } else if (!ms_span_has_byte(ms_span_of_text("'\\nrt0"), esc)) {
      return fail_ct(s, 1001, p, "unknown byte escape; valid escapes are \\' \\\\ \\n \\r \\t \\0 and \\xHH");
    }
  } else if (c >= 0x80) {
    return fail_ct(s, 1001, p, "byte literal must be a single ASCII byte (use \\xHH for 0x80-0xFF)");
  } else if (c < 0x20 || c == 0x7f) {
    return fail_ct(s, 1001, p, "control byte in byte literal; use an escape such as \\n, \\t, or \\xHH");
  }
  if (s->offset >= s->n || s->src[s->offset] != '\'')
    return fail_ct(s, 1001, p, "byte literal must contain a single byte and end with '");
  advance(s);
  return true;
}

MS_NODISCARD static bool scan_interpolation(Scanner *s) {
  size_t start = s->boundary_origin + s->offset - 1;
  MsPos open = lex_pos(s);
  open.column -= 1;
  open.offset -= 1;
  if (s->interpolations.len >= MAX_INTERPOLATION_DEPTH) {
    return fail_at(s, open, ms_message_format(s->arena,
                       "nesting exceeds %u levels; split the expression, type, or block into named parts",
                       (unsigned)MAX_INTERPOLATION_DEPTH));
  }
  lex_pos_list_push(&s->interpolations, open);
  size_t body_start = s->offset;
  int depth = 1;
  while (s->offset < s->n) {
    uint8_t b = s->src[s->offset];
    if (b == '\n' || b == '\r' || at_line_comment(s) || at_block_comment(s)) {
      return fail_hinted_at(s, open,
                            "newlines and comments are not allowed inside interpolation; keep the expression "
                            "on one line, or bind it to a name first and interpolate the name");
    }
    if (b == '\\') return fail_hinted_at(s, open, "a backslash cannot appear in the interpolated expression");
    if (b == '"') { if (!scan_string(s, false)) return false; continue; }
    bool after_word = s->offset > 0 && ms_ascii_is_ident(s->src[s->offset - 1]);
    if (!after_word && b == 'b' && peek(s, s->offset + 1) == '\'') { if (!scan_byte_literal(s)) return false; continue; }
    if (!after_word && b == 'f' && peek(s, s->offset + 1) == '"') { advance(s); if (!scan_string(s, true)) return false; continue; }
    if (!after_word && b == 'r' && peek(s, s->offset + 1) == '"' && !starts_with(s, s->offset + 2, "\"\"")) {
      if (!scan_line_string(s, true, false)) return false;
      continue;
    }
    advance(s);
    if (b == '{') { depth++; }
    else if (b == '}' && --depth == 0) {
      bool blank = true;
      for (size_t i = body_start; i < s->offset - 1;) {
        MsRune r = ms_utf8_decode(s->src + i, (s->offset - 1) - i);
        if (!ms_utf8_is_space(r.rune)) { blank = false; break; }
        i += r.width;
      }
      if (blank) return fail_text(s, "empty interpolation; put an expression between the braces, or write \\{ for a literal brace");
      s->interpolations.len--;
      lex_range_list_push(&s->interps, ((MsByteRange){start, s->boundary_origin + s->offset}));
      return true;
    }
  }
  return fail_hinted_at(s, open, "unterminated interpolation; add the closing } before the closing quote");
}

static bool scan_text_body_byte(Scanner *s, uint8_t b, bool allow_tab, bool raw, bool interpolating) {
  if (b < 32 && (!allow_tab || b != '\t')) {
    return fail_ct(s, 1001, lex_pos(s), raw && !allow_tab
                       ? "literal control characters are not allowed in text; use r\"\"\" raw text for tabs, or write an escape such as \\t in non-raw text"
                       : TEXT_CTRL);
  }
  if (b == 0xE2 && bidi_control_at(s, s->offset - 1)) return fail_prev(s, ms_span_of_text(TEXT_BIDI));
  if (raw) return true;
  if (b == '\\') return scan_escape(s, interpolating);
  if (interpolating && b == '{') return scan_interpolation(s);
  if (interpolating && b == '}') return fail_ct(s, 1001, lex_pos(s), TEXT_UNMATCHED_BRACE);
  return true;
}

static bool blank_line(const uint8_t *line, size_t len) {
  for (size_t i = 0; i < len; i++) if (!ms_ascii_is_blank(line[i])) return false;
  return true;
}

MS_NODISCARD static bool scan_multiline(Scanner *s, bool raw, bool interpolating) {
  MsPos opened = lex_pos(s);
  if (s->interpolations.len != 0)
    return fail_text(s, "multi-line text cannot appear inside an interpolation; bind it to a name first and interpolate the name");
  advance_n(s, raw ? 4 : 3);
  if (s->offset == s->n || s->src[s->offset] != '\n')
    return fail_at_t(s, opened, "multi-line text must start on the line after its opening '\"\"\"'; add a line break after the opening quotes");
  LexLineList lines = {0};
  size_t line_start = s->offset + 1;
  bool ok = false;
  while (s->offset < s->n) {
    uint8_t b = advance(s);
    if (b == '\n') {
      line_start = s->offset;
      lex_line_list_push(&lines, ((LinePos){line_start, lex_pos(s)}));
    } else if (b == '"' && starts_with(s, s->offset, "\"\"")) {
      size_t quote = s->offset - 1, indent_len = quote - line_start;
      if (!blank_line(s->src + line_start, indent_len)) {
        fail_prev(s, ms_span_of_text("multi-line text closes with '\"\"\"' alone on its own line; move the closing quotes to a new line (a '\"\"\"' inside the text is not allowed, so write \\\" for a quote in non-raw text)"));
        break;
      }
      const uint8_t *indent = s->src + line_start;
      bool bad_indent = false;
      for (size_t k = 0; k < lines.len; k++) {
        LinePos ln = lines.ptr[k];
        const uint8_t *rest = s->src + ln.at;
        size_t rest_len = s->n - ln.at;
        size_t line_len = ms_find(rest, rest_len, (const uint8_t *)"\n", 1);
        if (line_len == SIZE_MAX) line_len = rest_len;
        bool has_prefix = line_len >= indent_len && ms_span_equal(ms_span_of(rest, indent_len), ms_span_of(indent, indent_len));
        if (ln.at < quote && !blank_line(rest, line_len) && !has_prefix) {
          fail_ct(s, 1002, ln.pos, "text line is indented less than the closing '\"\"\"'; indent it to the closing quotes' column, or move the closing quotes left");
          bad_indent = true;
          break;
        }
      }
      if (!bad_indent) { advance_n(s, 2); ok = true; }
      break;
    } else if (!scan_text_body_byte(s, b, true, raw, interpolating)) break;
  }
  if (!ok && s->offset >= s->n && s->diag->message.len == 0) {
    s->open_at_end = true;
    fail_at_t(s, opened, "unterminated multi-line text; close it with '\"\"\"' alone on its own line");
  }
  lex_line_list_free(&lines);
  return ok;
}

MS_NODISCARD static bool scan_line_string(Scanner *s, bool raw, bool interpolating) {
  size_t start = s->offset;
  if (!raw && s->cached != NULL) {
    const MsByteRange *r = find_range(s->cached->strings, s->cached->nstrings, s->boundary_origin + start);
    if (r != NULL) {
      s->column += (uint32_t)(r->end - s->boundary_origin - start);
      s->offset = r->end - s->boundary_origin;
      return true;
    }
  }
  MsPos opened = lex_pos(s);
  advance_n(s, raw ? 2 : 1);
  while (s->offset < s->n) {
    uint8_t b = advance(s);
    if (b == '"') {
      if (!raw && s->interpolations.len != 0)
        lex_range_list_push(&s->strings, ((MsByteRange){s->boundary_origin + start, s->boundary_origin + s->offset}));
      return true;
    }
    if (b == '\n') {
      if (raw)
        return fail_ct(s, 1001, opened, "unterminated raw text literal; r\"...\" must close on the same line and cannot hold a quote, so add the quote or use r\"\"\" multi-line raw text");
      if (s->interpolations.len != 0)
        return fail_hinted_at(s, s->interpolations.ptr[s->interpolations.len - 1],
                              "unterminated interpolation; the quote after this '{' opens a nested text that never closes");
      return fail_ct(s, 1001, opened, "unterminated text literal; text must close with '\"' on the same line, so add the quote or write \\n for a line break");
    }
    if (!scan_text_body_byte(s, b, false, raw, interpolating)) return false;
  }
  return fail_ct(s, 1001, opened, raw ? "unterminated raw text literal; add the closing '\"' on the same line"
                                      : "unterminated text literal; add the closing '\"' on the same line");
}

MS_NODISCARD static bool scan_string(Scanner *s, bool interpolating) {
  return starts_with(s, s->offset, "\"\"\"") ? scan_multiline(s, false, interpolating) : scan_line_string(s, false, interpolating);
}

/* ---- words, symbols, and line tokens ---- */

static void scan_word(Scanner *s, MsPos pos) {
  size_t start = s->offset, end = start;
  while (end < s->n && ms_ascii_is_ident(s->src[end])) end++;
  s->column += (uint32_t)(end - start);
  s->offset = end;
  MsTok kind = ms_tok_from_word(ms_span_of(s->src + start, end - start));
  if (ms_tok_is_contextual(kind)) {
    int prev = last_kind(s);
    bool label_start = prev == MS_T_LParen || prev == MS_T_Comma || prev == MS_T_Newline ||
                       prev == MS_T_LBrace || prev == MS_T_RBrace || prev == -1;
    size_t j = end;
    while (peek(s, j) == ' ') j++;
    if (prev == MS_T_Dot || (label_start && peek(s, j) == ':' && peek(s, j + 1) != '=')) kind = MS_T_Name;
  }
  emit(s, kind, start, end, pos);
}

static bool fail_unexpected_char(Scanner *s, uint8_t b) {
  if (b >= 0x80) {
    MsRune rune = ms_utf8_decode(s->src + s->offset, s->n - s->offset);
    return fail(s, ms_message_format(s->arena,
                    "unexpected source character %S; non-ASCII characters are only allowed inside "
                    "text and comments, and identifiers are ASCII", quote_rune(s, rune.rune)));
  }
  size_t i = s->offset + 1;
  while (i < s->n && ms_ascii_is_blank(s->src[i])) i++;
  bool trail = i >= s->n || s->src[i] == '\n' || (s->src[i] == '/' && peek(s, i + 1) == '/') ||
               (s->src[i] == '\r' && (i + 1 >= s->n || s->src[i + 1] == '\n'));
  const char *rep = (b == ';' && trail) ? "" : b == '!' ? "not " : b == '#' ? "//" : NULL;
  const char *hint = b == ';'    ? "; Manuscript ends a statement at the end of the line, so remove the semicolon"
                   : b == '\''   ? "; text uses double quotes, e.g. \"text\""
                   : b == '!'    ? "; write 'not x' for negation and '!=' for inequality"
                   : b == '`'    ? "; text uses double quotes with {expression} interpolation"
                   : b == '#'    ? "; comments start with '//' (or '/* */' for a block)"
                   : (b == '$' || b == '@' || b == '\\')
                                 ? "; this character is not part of Manuscript's syntax outside text"
                                 : "; this character is not part of Manuscript's syntax";
  return fail_char(s, ms_message_format(s->arena, "unexpected source character %S%s", quote_rune(s, b), hint), rep);
}

static bool brace_destructures(const Scanner *s) {
  size_t depth = 0, i = s->offset;
  for (; i < s->n && s->src[i] != '\n'; i++) {
    uint8_t c = s->src[i];
    if (c == '"' || c == '/') return false;
    if (c == '{') depth++; else if (c == '}' && --depth == 0) break;
  }
  if (i >= s->n || s->src[i] != '}') return false;
  for (i++; i < s->n && s->src[i] == ' '; i++) {}
  return (i + 1 < s->n && s->src[i] == ':' && s->src[i + 1] == '=') ||
         (i < s->n && s->src[i] == '=' && (i + 1 >= s->n || (s->src[i + 1] != '=' && s->src[i + 1] != '>')));
}

static bool scan_symbol(Scanner *s, MsPos pos, uint8_t b) {
  static const struct { const char *text; uint8_t len, kind; } multi[] = {
      {"...", 3, MS_T_Ellipsis}, {">>>", 3, MS_T_Ushr},      {"..", 2, MS_T_DotDot},
      {"->", 2, MS_T_Arrow},     {":=", 2, MS_T_ColonAssign}, {"==", 2, MS_T_EqEq},
      {"=>", 2, MS_T_FatArrow},  {"!=", 2, MS_T_NotEq},      {"<=", 2, MS_T_Le},
      {"<<", 2, MS_T_Shl},       {">=", 2, MS_T_Ge},         {">>", 2, MS_T_Shr},
  };
  size_t len = 1;
  MsTok kind = MS_T_Eof;
  int second = peek(s, s->offset + 1);
  if (second == '.' || second == '=' || second == '>' || second == '<') {
    for (size_t i = 0; i < MS_COUNT_OF(multi); i++) {
      if (b == (uint8_t)multi[i].text[0] && s->offset + multi[i].len <= s->n &&
          __builtin_memcmp(s->src + s->offset, multi[i].text, multi[i].len) == 0) {
        len = multi[i].len;
        kind = (MsTok)multi[i].kind;
        break;
      }
    }
  }
  if (len == 1) {
    static const uint8_t table[128] = {
        ['('] = MS_T_LParen,  [')'] = MS_T_RParen,   ['['] = MS_T_LBracket, [']'] = MS_T_RBracket,
        ['{'] = MS_T_LBrace,  ['}'] = MS_T_RBrace,   [':'] = MS_T_Colon,    [','] = MS_T_Comma,
        ['.'] = MS_T_Dot,     ['?'] = MS_T_Question, ['+'] = MS_T_Plus,     ['-'] = MS_T_Minus,
        ['*'] = MS_T_Star,    ['/'] = MS_T_Slash,    ['%'] = MS_T_Percent,  ['<'] = MS_T_Lt,
        ['>'] = MS_T_Gt,      ['='] = MS_T_Assign,   ['&'] = MS_T_Amp,      ['|'] = MS_T_Pipe,
        ['^'] = MS_T_Caret,   ['~'] = MS_T_Tilde,
    };
    int last = last_kind(s);
    uint8_t prev_b = s->offset > 0 ? s->src[s->offset - 1] : 0;
    bool bang_ok = b == '!' && s->offset > 0 && s->tokens.len > 0 &&
                   (last == MS_T_Name || last == MS_T_RBracket || last == MS_T_RParen || last == MS_T_Question || last == MS_T_Bang) &&
                   (ms_ascii_is_ident(prev_b) || prev_b == ']' || prev_b == ')' || prev_b == '?' || prev_b == '!');
    kind = bang_ok ? MS_T_Bang : (b < MS_COUNT_OF(table) && table[b] != 0 ? (MsTok)table[b] : MS_T_Eof);
    if (kind == MS_T_Eof) return fail_unexpected_char(s, b);
    if (b == '(' || b == '[' || b == '{') {
      bool is_map = last >= 0 && last < MS_T_COUNT && (ms_tok_meta[last].flags & MS_TF_MAP_PREV) != 0;
      uint8_t d = (b == '{' && !is_map && !brace_destructures(s)) ? 'B' : b;
      lex_delim_list_push(&s->delims, ((Delim){d, pos}));
      if (b == '(' && last == MS_T_Var) lex_size_list_push(&s->groups, s->delims.len);
      if (d == 'B') kind = MS_T_BlockOpen;
    } else if (b == ')' || b == ']' || b == '}') {
      if (s->virtual_paren && s->delims.len == 1 && s->delims.ptr[0].kind == '(' && b == ')')
        return fail_text(s, "interpolation closes the virtual parenthesis");
      if (s->delims.len == 0)
        return fail_char(s, ms_message_format(s->arena, "unmatched closing delimiter '%c'; remove it or add the matching opener before it", b), NULL);
      Delim top = s->delims.ptr[s->delims.len - 1];
      uint8_t open = open_char(top.kind);
      if ((char)b != closer_of(open)) {
        new_diag(s, lex_pos(s),
                 ms_message_format(s->arena, "mismatched closing delimiter '%c'; the '%c' opened at line %u:%u needs '%c'",
                                   b, open, top.pos.line, top.pos.column, closer_of(open)))->opener_line = top.pos.line;
        return false;
      }
      if (s->groups.len != 0 && s->groups.ptr[s->groups.len - 1] == s->delims.len) s->groups.len--;
      s->delims.len--;
      if (b == '}' && top.kind == 'B') kind = MS_T_BlockClose;
    }
  }
  size_t start = s->offset;
  advance_n(s, len);
  emit(s, kind, start, start + len, pos);
  return true;
}

static bool scan_line_tokens(Scanner *s) {
  while (s->offset < s->n && s->src[s->offset] != '\n') {
    uint8_t b = s->src[s->offset];
    MsPos pos = lex_pos(s);
    if (b == ' ') { advance(s); }
    else if (at_line_comment(s)) return skip_comment(s);
    else if (at_block_comment(s)) return fail_text(s, "a block comment must start its own line; write a trailing comment with '//'");
    else if (b == '\t' || b == '\r')
      return fail_ct(s, 1002, lex_pos(s), "tabs are allowed only in indentation, and lone carriage returns not at all; use spaces between tokens, and line endings of LF or CRLF");
    else if (b == 'b' && peek(s, s->offset + 1) == '\'') {
      size_t start = s->offset;
      if (!scan_byte_literal(s)) return false;
      emit(s, MS_T_Byte, start, s->offset, pos);
    } else if (b == 'r' && peek(s, s->offset + 1) == '"') {
      size_t start = s->offset;
      if (!(starts_with(s, start + 1, "\"\"\"") ? scan_multiline(s, true, false) : scan_line_string(s, true, false))) return false;
      emit(s, MS_T_String, start, s->offset, pos);
    } else if (b == '"' || (b == 'f' && peek(s, s->offset + 1) == '"')) {
      size_t start = s->offset;
      bool fmt = b == 'f';
      if (fmt) advance(s);
      if (!scan_string(s, fmt)) return false;
      emit(s, MS_T_String, start, s->offset, pos);
    } else if (ms_ascii_is_ident_start(b)) scan_word(s, pos);
    else if (ms_ascii_is_digit(b)) { if (!scan_number(s, pos)) return false; }
    else if (!scan_symbol(s, pos, b)) return false;
  }
  return true;
}

/* ---- layout, run loop, and entry points ---- */

static bool continues_next(const Scanner *s) {
  for (size_t i = s->offset + 1; i < s->n;) {
    size_t j = i;
    while (j < s->n && ms_ascii_is_blank(s->src[j])) j++;
    if (j >= s->n) return false;
    uint8_t c = s->src[j];
    if (c == '\n') { i = j + 1; }
    else if (c == '/' && peek(s, j + 1) == '/') { while (j < s->n && s->src[j] != '\n') j++; i = j + 1; }
    else if (c == '/' && peek(s, j + 1) == '*') {
      size_t k = j + 2;
      while (k + 1 < s->n && !(s->src[k] == '*' && s->src[k + 1] == '/')) k++;
      if (k + 1 >= s->n) return false;
      for (j = k + 2; j < s->n && s->src[j] != '\n'; j++) {}
      i = j + 1;
    } else return c == '.' && j + 1 < s->n && !ms_ascii_is_digit(s->src[j + 1]) && s->src[j + 1] != '.';
  }
  return false;
}

MS_NODISCARD static bool run(Scanner *s) {
  while (s->offset < s->n) {
    size_t at = s->offset;
    while (at < s->n && ms_ascii_is_blank(s->src[at])) { if (s->src[at] == '\t') s->column += 3; at++; }
    s->column += (uint32_t)(at - s->offset);
    s->offset = at;
    if (s->offset == s->n) break;
    if (at_line_comment(s) || at_block_comment(s) || s->src[s->offset] == '\n') {
      if (at_line_comment(s)) { if (!skip_comment(s)) return false; }
      else if (at_block_comment(s)) { if (!skip_block_comment(s)) return false; }
      if (s->offset < s->n) advance(s);
      continue;
    }
    size_t line_start = s->tokens.len, saved_nd = s->delims.len, saved_ng = s->groups.len;
    Delim *saved_d = s->tolerant ? LEX_COPY(s->arena, s->delims.ptr, saved_nd, Delim) : NULL;
    size_t *saved_g = s->tolerant ? LEX_COPY(s->arena, s->groups.ptr, saved_ng, size_t) : NULL;
    bool ok = scan_line_tokens(s);
    if (ok && s->virtual_paren && s->offset == s->n) {
      if (!(s->delims.len == 1 && s->delims.ptr[0].kind == '(')) ok = fail_text(s, "interpolation leaves a delimiter open");
      else { s->delims.len = s->groups.len = 0; emit_layout(s, MS_T_RParen); }
    }
    if (!ok) {
      if (!s->tolerant || s->open_at_end) return false;
      s->delims.len = s->groups.len = 0;
      for (size_t i = 0; i < saved_nd; i++) lex_delim_list_push(&s->delims, saved_d[i]);
      for (size_t i = 0; i < saved_ng; i++) lex_size_list_push(&s->groups, saved_g[i]);
      while (s->offset < s->n && s->src[s->offset] != '\n') advance(s);
    }
    if (s->tokens.len > line_start) {
      if (s->delims.len == 0 || s->delims.ptr[s->delims.len - 1].kind == 'B') {
        if (last_kind(s) != MS_T_BlockClose && !continues_next(s)) emit_layout(s, MS_T_Newline);
      } else if (s->groups.len != 0 && s->groups.ptr[s->groups.len - 1] == s->delims.len) {
        emit_layout(s, MS_T_Newline);
      }
    }
    if (s->offset < s->n) advance(s);
  }
  if (s->delims.len != 0) {
    s->open_at_end = true;
    Delim top = s->delims.ptr[s->delims.len - 1];
    uint8_t open = open_char(top.kind);
    new_diag(s, lex_pos(s),
             ms_message_format(s->arena, "unterminated delimiter '%c' opened at line %u:%u; add the matching '%c' before the end of the file",
                               open, top.pos.line, top.pos.column, closer_of(open)))->opener_line = top.pos.line;
    return false;
  }
  emit_layout(s, MS_T_Eof);
  return true;
}

static void scanner_init(Scanner *s, MsArena *arena, MsSpan text, const uint32_t *line_offsets, MsDiag *diag) {
  *s = (Scanner){.arena = arena, .src = text.ptr, .n = text.len, .line = 1, .column = 1, .line_offsets = line_offsets, .diag = diag};
}

static void scanner_free(Scanner *s) {
  lex_token_list_free(&s->tokens);
  lex_delim_list_free(&s->delims);
  lex_size_list_free(&s->groups);
  lex_pos_list_free(&s->interpolations);
  lex_range_list_free(&s->strings);
  lex_range_list_free(&s->interps);
  lex_range_list_free(&s->blocks);
}

static int64_t compare_ranges(uint8_t *env, const uint8_t *left, const uint8_t *right) {
  (void)env;
  const MsByteRange *a = (const void *)left, *b = (const void *)right;
  return a->start < b->start ? -1 : a->start > b->start;
}

size_t ms_lex_count_newlines(MsSpan source) {
  size_t count = 0;
  for (size_t i = 0; i < source.len; i++) count += source.ptr[i] == '\n';
  return count;
}

static MsSpan normalize_source(MsArena *arena, MsSpan source, const uint32_t **offsets) {
  *offsets = NULL;
  bool crlf = false;
  for (const uint8_t *at = __builtin_memchr(source.ptr, '\r', source.len); at != NULL;
       at = __builtin_memchr(at + 1, '\r', (size_t)(source.ptr + source.len - (at + 1)))) {
    if (at + 1 < source.ptr + source.len && at[1] == '\n') { crlf = true; break; }
  }
  if (!crlf) return source;
  uint8_t *dst = ms_arena_alloc(arena, source.len + 1, 1);
  uint32_t *line_offsets = MS_ARENA_NEW_ARRAY(arena, uint32_t, ms_lex_count_newlines(source) + 1);
  size_t written = 0, lines = 1;
  uint32_t removed = 0;
  for (size_t i = 0; i < source.len; i++) {
    uint8_t b = source.ptr[i];
    if (b == '\r' && i + 1 < source.len && source.ptr[i + 1] == '\n') continue;
    dst[written++] = b;
    if (b == '\n') { removed += i > 0 && source.ptr[i - 1] == '\r'; line_offsets[lines++] = removed; }
  }
  dst[written] = 0;
  *offsets = line_offsets;
  return ms_span_of(dst, written);
}

void *ms_lex_copy_out(MsArena *arena, const void *items, size_t count, size_t size, size_t alignment) {
  size_t bytes = 0;
  if (!ms_size_mul(count, size, &bytes)) ms_fatal(MS_FATAL_OVERFLOW, "lexer output size overflows");
  void *copy = ms_arena_alloc(arena, bytes == 0 ? 1 : bytes, alignment);
  if (bytes != 0) __builtin_memcpy(copy, items, bytes);
  return copy;
}

bool ms_lex_source_ok(MsSpan source, uint32_t base_offset, uint32_t base_line, MsDiag *diag) {
  if (ms_span_starts_with_text(source, "\xEF\xBB\xBF")) {
    *diag = (MsDiag){.pos = {base_offset, base_line + 1, 1},
                     .message = ms_span_of_text("a byte-order mark is not allowed; save the file as UTF-8 without BOM")};
    return false;
  }
  size_t bad = ms_utf8_invalid_at(source.ptr, source.len);
  if (bad == source.len) return true;
  MsPos at = {base_offset + (uint32_t)bad, base_line + 1, 1};
  bool leading = true;
  for (size_t i = 0; i < bad; i++) {
    uint8_t b = source.ptr[i];
    leading = b == '\n' || (leading && ms_ascii_is_blank(b));
    at.line += b == '\n';
    at.column = b == '\n' ? 1u : at.column + (leading && b == '\t' ? 4u : 1u);
  }
  *diag = (MsDiag){.pos = at, .message = ms_span_of_text("source must be valid UTF-8; re-save the file with UTF-8 encoding"), .code = MS_CODE(1001, 0)};
  return false;
}

bool ms_lex(MsArena *arena, MsSpan source, MsLexed *out, MsDiag *diag) { return ms_lex_at(arena, source, 0, 0, out, diag); }

bool ms_lex_at(MsArena *arena, MsSpan source, uint32_t base_offset, uint32_t base_line, MsLexed *out, MsDiag *diag) {
  *out = (MsLexed){0};
  if (!ms_lex_source_ok(source, base_offset, base_line, diag)) return false;
  const uint32_t *offsets = NULL;
  MsSpan text = normalize_source(arena, source, &offsets);
  Scanner s;
  scanner_init(&s, arena, text, offsets, diag);
  lex_token_list_reserve(&s.tokens, text.len / 4 + 8);
  s.base_offset = base_offset;
  s.base_line = base_line;
  s.line = base_line + 1;
  bool ok = run(&s);
  if (ok) {
    if (s.strings.len != 0) ms_sort((uint8_t *)s.strings.ptr, s.strings.len, sizeof(MsByteRange), compare_ranges, NULL);
    if (s.interps.len != 0) ms_sort((uint8_t *)s.interps.ptr, s.interps.len, sizeof(MsByteRange), compare_ranges, NULL);
    *out = (MsLexed){
        .source = ms_span_of(s.src, s.n),
        .tokens = LEX_COPY(arena, s.tokens.ptr, s.tokens.len, MsToken), .ntokens = s.tokens.len,
        .blocks = LEX_COPY(arena, s.blocks.ptr, s.blocks.len, MsByteRange), .nblocks = s.blocks.len,
        .bounds = {LEX_COPY(arena, s.strings.ptr, s.strings.len, MsByteRange),
                   LEX_COPY(arena, s.interps.ptr, s.interps.len, MsByteRange),
                   s.strings.len, s.interps.len, offsets, base_line},
    };
  }
  scanner_free(&s);
  return ok;
}

bool ms_lex_ends_open(MsArena *arena, MsSpan source) {
  MsDiag ignored = {0};
  Scanner s;
  scanner_init(&s, arena, source, NULL, &ignored);
  s.tolerant = true;
  (void)run(&s);
  bool open = s.open_at_end;
  scanner_free(&s);
  return open;
}

bool ms_lex_interpolation(MsArena *arena, MsSpan source, size_t origin, const MsBounds *bounds,
                          MsToken **tokens, size_t *count, MsDiag *diag) {
  Scanner s;
  scanner_init(&s, arena, source, NULL, diag);
  lex_token_list_reserve(&s.tokens, source.len / 4 + 8);
  s.cached = bounds;
  s.boundary_origin = origin;
  s.virtual_paren = true;
  lex_delim_list_push(&s.delims, ((Delim){'(', {0, 1, 1}}));
  if (!run(&s)) { scanner_free(&s); return false; }
  size_t closing = s.tokens.len - 3;
  __builtin_memmove(&s.tokens.ptr[closing], &s.tokens.ptr[closing + 1], (s.tokens.len - closing - 1) * sizeof(MsToken));
  s.tokens.len--;
  *tokens = LEX_COPY(arena, s.tokens.ptr, s.tokens.len, MsToken);
  *count = s.tokens.len;
  scanner_free(&s);
  return true;
}

/* ---- recovery continuations and string/comment skimming ---- */

typedef struct Continuations {
  size_t depth, first_token;
  bool invalid_text_header;
  uint32_t leading_line;
} Continuations;

static bool prefixes_text(const Scanner *s, const char *prefix) {
  return starts_with(s, s->offset, prefix) && !(s->offset > 0 && ms_ascii_is_ident(s->src[s->offset - 1]));
}

static void skip_one(Scanner *s, Continuations *c) {
  if (at_line_comment(s)) { while (s->offset < s->n && s->src[s->offset] != '\n') advance(s); }
  else if (at_block_comment(s)) {
    advance_n(s, 2);
    while (s->offset < s->n) { if (starts_with(s, s->offset, "*/")) { advance_n(s, 2); return; } advance(s); }
  } else if (prefixes_text(s, "f\"")) { advance(s); }
  else if (prefixes_text(s, "r\"") && !starts_with(s, s->offset + 2, "\"\"")) {
    advance_n(s, 2);
    while (s->offset < s->n) { uint8_t b = advance(s); if (b == '"' || b == '\n') return; }
  } else if (starts_with(s, s->offset, "r\"\"\"") || starts_with(s, s->offset, "\"\"\"")) {
    bool raw = s->src[s->offset] == 'r';
    if (c->leading_line != s->line) {
      c->leading_line = s->line;
      size_t at = s->offset - (s->column - 1);
      while (at < s->n && ms_ascii_is_blank(s->src[at])) at++;
      c->first_token = at;
    }
    bool standalone = s->offset == c->first_token;
    advance_n(s, raw ? 4 : 3);
    bool body = peek(s, s->offset) == '\n';
    bool closing_invalid = c->invalid_text_header && standalone && !raw && c->depth == 0;
    c->invalid_text_header = !body;
    if (!body || closing_invalid) return;
    while (s->offset < s->n) {
      if (starts_with(s, s->offset, "\"\"\"")) { advance_n(s, 3); return; }
      if (advance(s) == '\\' && !raw && s->offset < s->n) advance(s);
    }
  } else if (s->src[s->offset] == '"') {
    bool fmt = s->offset > 0 && s->src[s->offset - 1] == 'f' && !(s->offset > 1 && ms_ascii_is_ident(s->src[s->offset - 2]));
    (void)scan_string(s, fmt);
  } else {
    uint8_t b = advance(s);
    if (b == '(' || b == '[' || b == '{') c->depth++;
    else if ((b == ')' || b == ']' || b == '}') && c->depth > 0) c->depth--;
  }
}

bool *ms_lex_continuations(MsArena *arena, MsSpan source, const bool *roots, size_t nroots, size_t *nlines) {
  const uint32_t *offsets = NULL;
  MsSpan text = normalize_source(arena, source, &offsets);
  MsDiag scratch = {0};
  Scanner s;
  scanner_init(&s, arena, text, offsets, &scratch);
  size_t count = ms_lex_count_newlines(source) + 1;
  bool *lines = MS_ARENA_NEW_ARRAY(arena, bool, count);
  Continuations c = {0};
  while (s.offset < s.n) {
    size_t first = s.line - 1;
    if (s.column == 1 && first < nroots && roots[first]) c.depth = 0;
    skip_one(&s, &c);
    size_t last = s.line - 1 - (s.column == 1 ? 1 : 0);
    for (size_t line = first + 1; line <= last && line < count; line++) lines[line] = true;
  }
  scanner_free(&s);
  *nlines = count;
  return lines;
}

size_t ms_lex_skim(MsArena *arena, MsSpan source, MsSkimSpan **out) {
  const uint32_t *offsets = NULL;
  MsSpan text = normalize_source(arena, source, &offsets);
  MsDiag scratch = {0};
  Scanner s;
  scanner_init(&s, arena, text, offsets, &scratch);
  Continuations c = {0};
  SkimList spans = {0};
  while (s.offset < s.n) {
    size_t start = s.offset;
    uint32_t line = s.line;
    bool prefix = prefixes_text(&s, "f\"");
    bool comment = at_line_comment(&s) || at_block_comment(&s);
    bool text_start = prefix || s.src[s.offset] == '"' || starts_with(&s, s.offset, "r\"");
    skip_one(&s, &c);
    if (prefix) skip_one(&s, &c);
    if (!comment && !text_start) continue;
    size_t lo = s.line_offsets == NULL ? start : start + s.line_offsets[line - 1];
    size_t hi = s.line_offsets == NULL ? s.offset : s.offset + s.line_offsets[s.line - 1];
    skim_list_push(&spans, ((MsSkimSpan){comment ? MS_SKIM_COMMENT : MS_SKIM_TEXT, lo, hi}));
  }
  *out = LEX_COPY(arena, spans.ptr, spans.len, MsSkimSpan);
  size_t count = spans.len;
  skim_list_free(&spans);
  scanner_free(&s);
  return count;
}
