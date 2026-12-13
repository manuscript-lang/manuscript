/* Owns scanner primitives, comments, numbers, symbols, and text/escape/interpolation scanning. */
#include "base/search.h"
#include "compiler/syntax/lex_internal.h"

enum { MAX_INTERPOLATION_DEPTH = 1000 };

static const char COMMENT_CR[] =
    "lone carriage returns are not allowed in comments; use line endings of LF or CRLF";
static const char COMMENT_BIDI[] =
    "bidirectional text controls (U+202A..U+202E, U+2066..U+2069) are not allowed in comments because they "
    "can make source display differently from how it is read; remove the character";
static const char TEXT_BIDI[] =
    "bidirectional text controls (U+202A..U+202E, U+2066..U+2069) are not allowed in text because they can "
    "make source display differently from how it is read; write the escape instead, e.g. \\u{202E}";
static const char TEXT_CTRL[] =
    "literal control characters are not allowed in text; write an escape such as \\t, \\r, or \\u{H}";
static const char BRACE_HINT[] =
    "'{' starts an interpolation in f\"...\" text; write \\{ and \\} for literal braces, or drop the f";
static const char TEXT_UNMATCHED_BRACE[] =
    "an unmatched closing brace must be escaped in f\"...\" text; write \\} for a literal brace (and \\{ for "
    "the opening brace), or drop the f so braces are plain";
static const char TEXT_PLAIN_BRACE[] =
    "braces are plain characters in \"...\" text, so write { and } without a backslash; only f\"...\" text "
    "interpolates and escapes them";

static bool is_binary_digit(uint8_t byte) { return byte == '0' || byte == '1'; }
static int last_kind(const Scanner *s) { return s->tokens.len == 0 ? -1 : s->tokens.ptr[s->tokens.len - 1].kind; }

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

static bool fail_at(Scanner *s, MsPos pos, MsSpan message) {
  (void)lex_new_diag(s, pos, message);
  return false;
}

/* Gives the failure just reported a code of its own; the scanner's other errors keep the parse default. */
static bool coded(Scanner *s, MsCode code, bool failed) {
  s->diag->code = code;
  return failed;
}

bool lex_fail(Scanner *s, MsSpan message) { return fail_at(s, lex_pos(s), message); }
static bool fail_text(Scanner *s, const char *msg) { return lex_fail(s, ms_span_of_text(msg)); }

static bool fail_prev(Scanner *s, MsSpan message) {
  MsPos pos = lex_pos(s);
  pos.offset -= 1;
  pos.column -= 1;
  return fail_at(s, pos, message);
}

static bool fail_char(Scanner *s, MsSpan message, const char *replacement) {
  MsPos pos = lex_pos(s), end = {pos.offset + 1, pos.line, pos.column + 1};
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

static bool bidi_control_at(const Scanner *s, size_t i) {
  if (i + 3 > s->n) {
    return false;
  }
  const uint8_t *p = s->src + i;
  return (p[0] == 0xE2 && p[1] == 0x80 && p[2] >= 0xAA && p[2] <= 0xAE) ||
         (p[0] == 0xE2 && p[1] == 0x81 && p[2] >= 0xA6 && p[2] <= 0xA9);
}

static void emit(Scanner *s, MsTok kind, size_t lo, size_t hi, MsPos pos) {
  lex_token_list_push(&s->tokens, ((MsToken){pos, lex_pos(s), (uint32_t)lo, (uint32_t)hi, (uint8_t)kind}));
}

void lex_emit_layout(Scanner *s, MsTok kind) {
  MsPos p = lex_pos(s);
  lex_token_list_push(&s->tokens, ((MsToken){p, p, (uint32_t)s->offset, (uint32_t)s->offset, (uint8_t)kind}));
}

/* ---- bounds lookup ---- */

static const MsByteRange *find_range(const MsByteRange *r, size_t n, size_t start) {
  size_t lo = 0, hi = n;
  while (lo < hi) {
    size_t mid = (lo + hi) / 2;
    if (r[mid].start < start) {
      lo = mid + 1;
    } else {
      hi = mid;
    }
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
      return fail_text(s, COMMENT_CR);
    }
    if (bidi_control_at(s, s->offset)) {
      return fail_text(s, COMMENT_BIDI);
    }
    lex_advance(s);
    lex_comment_run(s, false);
  }
  return true;
}

MS_NODISCARD bool lex_skip_block_comment(Scanner *s) {
  MsPos open = lex_pos(s);
  size_t start = s->offset;
  lex_advance_n(s, 2);
  for (;;) {
    if (s->offset >= s->n) {
      return fail_at(s, open, ms_span_of_text("unterminated block comment; close it with '*/'"));
    }
    uint8_t b = s->src[s->offset];
    if (b == '*' && lex_peek(s, s->offset + 1) == '/') {
      lex_advance_n(s, 2);
      lex_range_list_push(&s->blocks, ((MsByteRange){start, s->offset}));
      break;
    }
    if (b == '/' && lex_peek(s, s->offset + 1) == '*') {
      return fail_text(s, "block comments do not nest; remove the inner '/*'");
    }
    if (b == '\r') {
      return fail_text(s, COMMENT_CR);
    }
    if (bidi_control_at(s, s->offset)) {
      return fail_text(s, COMMENT_BIDI);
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
    return fail_text(s, "code cannot follow a block comment on the same line; start a new line");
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
      if (!after_digit || !(s->offset + 1 < s->n && ok(s->src[s->offset + 1]))) {
        return fail_text(s, "a digit separator goes between two digits; write e.g. 1_000_000 or 0xFF_FF");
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
    return coded(s, MS_CODE(1001, 0), fail_text(s,
                     "a hexadecimal or binary literal requires digits after the prefix; write e.g. 0xFF or 0b1010"));
  }
  if (!scan_digits(s, ok, false)) {
    return false;
  }
  if (s->offset < s->n && ms_ascii_is_ident(s->src[s->offset])) {
    return coded(s, MS_CODE(1001, 0), fail_text(s,
                     "invalid digit in a hexadecimal or binary literal; 0x takes 0-9 and a-f, 0b takes 0 and 1"));
  }
  emit(s, MS_T_Number, start, s->offset, p);
  return true;
}

MS_NODISCARD static bool scan_number(Scanner *s, MsPos p) {
  size_t start = s->offset;
  lex_advance(s);
  bool zero = s->src[start] == '0' && s->offset < s->n;
  if (zero && s->src[s->offset] == 'x') {
    return scan_radix_number(s, p, start, ms_ascii_is_hex);
  }
  if (zero && s->src[s->offset] == 'b') {
    return scan_radix_number(s, p, start, is_binary_digit);
  }
  if (zero && (ms_ascii_is_digit(s->src[s->offset]) || s->src[s->offset] == '_')) {
    return coded(s, MS_CODE(1001, 0), fail_text(s, "leading zeros are not allowed in numeric literals; write the number without "
                        "them, e.g. 42 instead of 042"));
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
  if (s->offset < s->n && (s->src[s->offset] == 'e' || s->src[s->offset] == 'E')) {
    lex_advance(s);
    if (s->offset < s->n && (s->src[s->offset] == '+' || s->src[s->offset] == '-')) {
      lex_advance(s);
    }
    if (s->offset == s->n || !ms_ascii_is_digit(s->src[s->offset])) {
      return fail_text(s, "an exponent requires digits; write e.g. 1e3 or 2.5e-4");
    }
    while (s->offset < s->n && ms_ascii_is_digit(s->src[s->offset])) {
      lex_advance(s);
    }
  }
  if (s->offset < s->n && s->src[s->offset] == 'd') {
    lex_advance(s);
  }
  if (s->offset < s->n && ms_ascii_is_ident_start(s->src[s->offset])) {
    while (s->offset < s->n && ms_ascii_is_ident(s->src[s->offset])) {
      lex_advance(s);
    }
    MsSpan w = ms_span_of(s->src + start, s->offset - start);
    MsSpan msg =
        w.len > 1 && (ms_span_starts_with_text(w, "0X") || ms_span_starts_with_text(w, "0B"))
            ? ms_message_format(s->arena, "invalid number %S; the prefix is lowercase, so write 0%c%S", w,
                                ms_ascii_to_lower(w.ptr[1]), ms_span_of(w.ptr + 2, w.len - 2))
            : ms_message_format(
                  s->arena, "invalid number %S; %s", w,
                  w.len > 1 && (ms_span_starts_with_text(w, "0o") || ms_span_starts_with_text(w, "0O"))
                      ? "octal literals do not exist, so write the value in decimal, hexadecimal (0x) or binary (0b)"
                  : ms_span_has_byte(w, '_')
                      ? "a digit separator goes between two digits of the integer or fraction part, e.g. 1_000_000"
                      : "the only numeric suffix is d for Decimal (1.5d), so put a space or operator after the number");
    MsDiag *diag = lex_new_diag(s, p, msg);
    diag->has_end = true;
    diag->end = lex_pos(s);
    return false;
  }
  emit(s, MS_T_Number, start, s->offset, p);
  return true;
}

/* ---- text & interpolation ---- */

static bool fail_hinted_at(Scanner *s, MsPos pos, const char *cause) {
  return fail_at(s, pos, ms_message_format(s->arena, "%s (%s)", cause, BRACE_HINT));
}

MS_NODISCARD static bool scan_escape(Scanner *s, bool interpolating) {
  size_t n = s->n;
  MsPos backslash = lex_pos(s);
  backslash.column -= 1;
  backslash.offset -= 1;
  if (s->offset == n) {
    return coded(s, MS_CODE(1001, 0), fail_text(s, "unterminated text escape; a backslash needs a following character, e.g. \\n"));
  }
  uint8_t c = lex_advance(s);
  if (c == 'u') {
    if (s->offset == n || lex_advance(s) != '{') {
      MsSpan msg = ms_span_of_text(
          "Unicode escapes use \\u{H}; write 1 to 6 hexadecimal digits in braces, e.g. \\u{1F600}");
      return s->src[s->offset - 1] < 0x80 ? coded(s, MS_CODE(1001, 0), lex_fail(s, msg)) : coded(s, MS_CODE(1001, 0), fail_prev(s, msg));
    }
    size_t start = s->offset;
    uint64_t value = 0;
    while (s->offset < n && s->src[s->offset] != '}') {
      uint8_t ch = lex_advance(s);
      uint32_t d = 0;
      if (!ms_hex_digit_value(ch, &d)) {
        MsSpan msg = ms_span_of_text(
            "invalid Unicode scalar escape; use only hexadecimal digits 0-9 and a-f inside \\u{...}");
        return ch < 0x80 ? coded(s, MS_CODE(1001, 0), lex_fail(s, msg)) : coded(s, MS_CODE(1001, 0), fail_prev(s, msg));
      }
      value = value > (UINT64_MAX - d) / 16 ? UINT64_MAX : value * 16 + d;
    }
    size_t digits = s->offset - start;
    if (s->offset == n || digits < 1 || digits > 6 || value > 0x10ffff || (value >= 0xd800 && value <= 0xdfff)) {
      return coded(s, MS_CODE(1001, 0), fail_text(s, "invalid Unicode scalar escape; use 1 to 6 hexadecimal digits for a value up "
                          "to 10FFFF that is not a surrogate (D800-DFFF)"));
    }
    lex_advance(s);
  } else if (!interpolating && (c == '{' || c == '}')) {
    return fail_at(s, backslash, ms_span_of_text(TEXT_PLAIN_BRACE));
  } else if (!ms_span_has_byte(ms_span_of_text("\"\\nrt{}"), c)) {
    MsSpan escape = c > 0x20 && c < 0x7f
                        ? ms_message_format(s->arena, " \\%c", c)
                        : ms_message_format(s->arena, ": a backslash followed by %S",
                                            quote_rune(s, ms_utf8_decode(s->src + s->offset - 1, s->n - (s->offset - 1)).rune));
    return coded(s, MS_CODE(1001, 0), fail_at(s, backslash,
                   ms_message_format(s->arena, "unknown text escape%S; valid escapes are \\n \\t \\r \\\\ \\\" %sand \\u{H}",
                                     escape, interpolating ? "\\{ \\} (f text only) " : "")));
  }
  return true;
}

MS_NODISCARD static bool scan_line_string(Scanner *s, bool raw, bool interpolating);

MS_NODISCARD static bool scan_byte_literal(Scanner *s) {
  MsPos start_pos = lex_pos(s);
  lex_advance(s); /* 'b' */
  lex_advance(s); /* '\'' */
  if (s->offset >= s->n || s->src[s->offset] == '\n' || s->src[s->offset] == '\r') {
    return coded(s, MS_CODE(1001, 0), fail_at(s, start_pos, ms_span_of_text("unterminated byte literal; close it with '")));
  }
  uint8_t c = lex_advance(s);
  if (c == '\'') {
    return coded(s, MS_CODE(1001, 0),
                 fail_at(s, start_pos, ms_span_of_text("empty byte literal; write one ASCII byte such as b'a' or b'\\0'")));
  }
  if (c == '\\') {
    if (s->offset >= s->n || s->src[s->offset] == '\n' || s->src[s->offset] == '\r') {
      return coded(s, MS_CODE(1001, 0), fail_at(s, start_pos, ms_span_of_text("unterminated byte literal escape")));
    }
    uint8_t esc = lex_advance(s);
    if (esc == 'x') {
      uint32_t d1 = 0, d2 = 0;
      if (s->offset + 2 > s->n || !ms_hex_digit_value(s->src[s->offset], &d1) ||
          !ms_hex_digit_value(s->src[s->offset + 1], &d2)) {
        return coded(s, MS_CODE(1001, 0),
                     fail_at(s, start_pos, ms_span_of_text("hex byte escape requires two hex digits, e.g. b'\\x1b'")));
      }
      lex_advance_n(s, 2);
    } else if (esc != '\'' && esc != '\\' && esc != 'n' && esc != 'r' && esc != 't' && esc != '0') {
      return coded(s, MS_CODE(1001, 0),
                   fail_at(s, start_pos,
                           ms_span_of_text("unknown byte escape; valid escapes are \\' \\\\ \\n \\r \\t \\0 and \\xHH")));
    }
  } else if (c >= 0x80) {
    return coded(s, MS_CODE(1001, 0),
                 fail_at(s, start_pos, ms_span_of_text("byte literal must be a single ASCII byte (use \\xHH for 0x80-0xFF)")));
  } else if (c < 0x20 || c == 0x7f) {
    return coded(s, MS_CODE(1001, 0),
                 fail_at(s, start_pos, ms_span_of_text("control byte in byte literal; use an escape such as \\n, \\t, or \\xHH")));
  }
  if (s->offset >= s->n || s->src[s->offset] != '\'') {
    return coded(s, MS_CODE(1001, 0),
                 fail_at(s, start_pos, ms_span_of_text("byte literal must contain a single byte and end with '")));
  }
  lex_advance(s);
  return true;
}

MS_NODISCARD static bool scan_interpolation(Scanner *s) {
  size_t start = s->boundary_origin + s->offset - 1;
  MsPos open = lex_pos(s);
  open.column -= 1;
  open.offset -= 1;
  if (s->interpolations.len >= MAX_INTERPOLATION_DEPTH) {
    return fail_at(s, open,
                   ms_message_format(s->arena,
                                     "nesting exceeds %u levels; split the expression, type, or block into named parts",
                                     (unsigned)MAX_INTERPOLATION_DEPTH));
  }
  lex_pos_list_push(&s->interpolations, open);
  size_t body_start = s->offset;
  int depth = 1;
  while (s->offset < s->n) {
    uint8_t b = s->src[s->offset];
    if (b == '\n' || b == '\r' || lex_at_line_comment(s) || lex_at_block_comment(s)) {
      return fail_hinted_at(s, open,
                            "newlines and comments are not allowed inside interpolation; keep the expression "
                            "on one line, or bind it to a name first and interpolate the name");
    }
    if (b == '\\') {
      return fail_hinted_at(s, open, "a backslash cannot appear in the interpolated expression");
    }
    if (b == '"') {
      if (!lex_scan_string(s, false)) {
        return false;
      }
      continue;
    }
    bool after_word = s->offset > 0 && ms_ascii_is_ident(s->src[s->offset - 1]);
    if (b == 'b' && lex_peek(s, s->offset + 1) == '\'' && !after_word) {
      if (!scan_byte_literal(s)) {
        return false;
      }
      continue;
    }
    if (b == 'f' && lex_peek(s, s->offset + 1) == '"' && !after_word) {
      lex_advance(s);
      if (!lex_scan_string(s, true)) {
        return false;
      }
      continue;
    }
    if (b == 'r' && lex_peek(s, s->offset + 1) == '"' && !lex_starts_with(s, s->offset + 2, "\"\"") && !after_word) {
      if (!scan_line_string(s, true, false)) {
        return false;
      }
      continue;
    }
    lex_advance(s);
    if (b == '{') {
      depth++;
    } else if (b == '}' && --depth == 0) {
      bool blank = true;
      for (size_t i = body_start; i < s->offset - 1;) {
        MsRune r = ms_utf8_decode(s->src + i, (s->offset - 1) - i);
        if (!ms_utf8_is_space(r.rune)) {
          blank = false;
          break;
        }
        i += r.width;
      }
      if (blank) {
        return fail_text(s, "empty interpolation; put an expression between the braces, or write \\{ for a literal brace");
      }
      s->interpolations.len--;
      lex_range_list_push(&s->interps, ((MsByteRange){start, s->boundary_origin + s->offset}));
      return true;
    }
  }
  return fail_hinted_at(s, open, "unterminated interpolation; add the closing } before the closing quote");
}

static bool scan_text_body_byte(Scanner *s, uint8_t b, bool allow_tab, bool raw, bool interpolating) {
  if (b < 32 && (!allow_tab || b != '\t')) {
    return coded(s, MS_CODE(1001, 0), fail_text(s, raw && !allow_tab
                            ? "literal control characters are not allowed in text; use r\"\"\" raw text for "
                              "tabs, or write an escape such as \\t in non-raw text"
                            : TEXT_CTRL));
  }
  if (b == 0xE2 && bidi_control_at(s, s->offset - 1)) {
    return fail_prev(s, ms_span_of_text(TEXT_BIDI));
  }
  if (raw) {
    return true;
  }
  if (b == '\\') {
    return scan_escape(s, interpolating);
  }
  if (interpolating && b == '{') {
    return scan_interpolation(s);
  }
  if (interpolating && b == '}') {
    return coded(s, MS_CODE(1001, 0), fail_text(s, TEXT_UNMATCHED_BRACE));
  }
  return true;
}

static bool blank_line(const uint8_t *line, size_t length) {
  for (size_t i = 0; i < length; i++) {
    if (!ms_ascii_is_blank(line[i])) {
      return false;
    }
  }
  return true;
}

MS_NODISCARD static bool scan_multiline(Scanner *s, bool raw, bool interpolating) {
  MsPos opened = lex_pos(s);
  if (s->interpolations.len != 0) {
    return fail_text(s, "multi-line text cannot appear inside an interpolation; bind it to a name first "
                        "and interpolate the name");
  }
  lex_advance_n(s, raw ? 4 : 3);
  if (s->offset == s->n || s->src[s->offset] != '\n') {
    return fail_at(s, opened,
                   ms_span_of_text("multi-line text must start on the line after its opening '\"\"\"'; add a line "
                                   "break after the opening quotes"));
  }
  LexLineList lines = {0};
  size_t line_start = s->offset + 1;
  bool ok = false;
  while (s->offset < s->n) {
    uint8_t b = lex_advance(s);
    if (b == '\n') {
      line_start = s->offset;
      lex_line_list_push(&lines, ((LinePos){line_start, lex_pos(s)}));
    } else if (b == '"' && lex_starts_with(s, s->offset, "\"\"")) {
      size_t quote = s->offset - 1, indent_len = quote - line_start;
      if (!blank_line(s->src + line_start, indent_len)) {
        fail_prev(s, ms_span_of_text(
                         "multi-line text closes with '\"\"\"' alone on its own line; move the closing quotes to a new "
                         "line (a '\"\"\"' inside the text is not allowed, so write \\\" for a quote in non-raw text)"));
        break;
      }
      const uint8_t *indent = s->src + line_start;
      bool bad_indent = false;
      for (size_t k = 0; k < lines.len; k++) {
        LinePos ln = lines.ptr[k];
        const uint8_t *rest = s->src + ln.at;
        size_t rest_len = s->n - ln.at;
        size_t line_len = ms_find(rest, rest_len, (const uint8_t *)"\n", 1);
        if (line_len == SIZE_MAX) {
          line_len = rest_len;
        }
        bool has_prefix = line_len >= indent_len && ms_span_equal(ms_span_of(rest, indent_len), ms_span_of(indent, indent_len));
        if (ln.at < quote && !blank_line(rest, line_len) && !has_prefix) {
          coded(s, MS_CODE(1002, 0), fail_at(s, ln.pos,
                  ms_span_of_text("text line is indented less than the closing '\"\"\"'; indent it to "
                                  "the closing quotes' column, or move the closing quotes left")));
          bad_indent = true;
          break;
        }
      }
      if (!bad_indent) {
        lex_advance_n(s, 2);
        ok = true;
      }
      break;
    } else if (!scan_text_body_byte(s, b, true, raw, interpolating)) {
      break;
    }
  }
  if (!ok && s->offset >= s->n && s->diag->message.len == 0) {
    s->open_at_end = true;
    fail_at(s, opened, ms_span_of_text("unterminated multi-line text; close it with '\"\"\"' alone on its own line"));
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
  lex_advance_n(s, raw ? 2 : 1);
  while (s->offset < s->n) {
    uint8_t b = lex_advance(s);
    if (b == '"') {
      if (!raw && s->interpolations.len != 0) {
        lex_range_list_push(&s->strings, ((MsByteRange){s->boundary_origin + start, s->boundary_origin + s->offset}));
      }
      return true;
    }
    if (b == '\n') {
      if (raw) {
        return coded(s, MS_CODE(1001, 0), fail_at(s, opened,
                       ms_span_of_text("unterminated raw text literal; r\"...\" must close on the same line and "
                                       "cannot hold a quote, so add the quote or use r\"\"\" multi-line raw text")));
      }
      if (s->interpolations.len != 0) {
        return fail_hinted_at(
            s, s->interpolations.ptr[s->interpolations.len - 1],
            "unterminated interpolation; the quote after this '{' opens a nested text that never closes");
      }
      return coded(s, MS_CODE(1001, 0), fail_at(s, opened,
                     ms_span_of_text("unterminated text literal; text must close with '\"' on the same line, so add "
                                     "the quote or write \\n for a line break")));
    }
    if (!scan_text_body_byte(s, b, false, raw, interpolating)) {
      return false;
    }
  }
  return coded(s, MS_CODE(1001, 0), fail_at(s, opened,
                 ms_span_of_text(raw ? "unterminated raw text literal; add the closing '\"' on the same line"
                                     : "unterminated text literal; add the closing '\"' on the same line")));
}

MS_NODISCARD bool lex_scan_string(Scanner *s, bool interpolating) {
  return lex_starts_with(s, s->offset, "\"\"\"") ? scan_multiline(s, false, interpolating)
                                                 : scan_line_string(s, false, interpolating);
}

/* ---- tokens and symbols ---- */

static void scan_word(Scanner *s, MsPos pos) {
  size_t start = s->offset, end = start;
  while (end < s->n && ms_ascii_is_ident(s->src[end])) {
    end++;
  }
  s->column += (uint32_t)(end - start);
  s->offset = end;
  MsTok kind = ms_tok_from_word(ms_span_of(s->src + start, end - start));
  if (ms_tok_is_contextual(kind)) {
    int prev = last_kind(s);
    bool label_start = prev == MS_T_LParen || prev == MS_T_Comma || prev == MS_T_Newline ||
                       prev == MS_T_LBrace || prev == MS_T_RBrace || prev == -1;
    size_t j = end;
    while (lex_peek(s, j) == ' ') {
      j++;
    }
    if (prev == MS_T_Dot || (label_start && lex_peek(s, j) == ':' && lex_peek(s, j + 1) != '=')) {
      kind = MS_T_Name;
    }
  }
  emit(s, kind, start, end, pos);
}

static bool fail_unexpected_char(Scanner *s, uint8_t b) {
  if (b >= 0x80) {
    MsRune rune = ms_utf8_decode(s->src + s->offset, s->n - s->offset);
    return lex_fail(s, ms_message_format(s->arena,
                                         "unexpected source character %S; non-ASCII characters are only allowed inside "
                                         "text and comments, and identifiers are ASCII",
                                         quote_rune(s, rune.rune)));
  }
  size_t i = s->offset + 1;
  while (i < s->n && ms_ascii_is_blank(s->src[i])) {
    i++;
  }
  bool trail = i >= s->n || s->src[i] == '\n' || (s->src[i] == '/' && lex_peek(s, i + 1) == '/') ||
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
  for (i++; i < s->n && s->src[i] == ' '; i++) {
  }
  return (i + 1 < s->n && s->src[i] == ':' && s->src[i + 1] == '=') ||
         (i < s->n && s->src[i] == '=' && (i + 1 >= s->n || (s->src[i + 1] != '=' && s->src[i + 1] != '>')));
}

static bool scan_symbol(Scanner *s, MsPos pos, uint8_t b) {
  static const struct {
    const char *text;
    uint8_t len, kind;
  } multi[] = {
      {"...", 3, MS_T_Ellipsis}, {">>>", 3, MS_T_Ushr},       {"..", 2, MS_T_DotDot},
      {"->", 2, MS_T_Arrow},     {":=", 2, MS_T_ColonAssign},  {"==", 2, MS_T_EqEq},
      {"=>", 2, MS_T_FatArrow},  {"!=", 2, MS_T_NotEq},       {"<=", 2, MS_T_Le},
      {"<<", 2, MS_T_Shl},       {">=", 2, MS_T_Ge},          {">>", 2, MS_T_Shr},
  };
  size_t len = 1;
  MsTok kind = MS_T_Eof;
  /* every entry of `multi` continues with one of these bytes, so most symbols skip the scan */
  const int second = lex_peek(s, s->offset + 1);
  const bool may_continue = second == '.' || second == '=' || second == '>' || second == '<';
  for (size_t i = 0; may_continue && i < MS_COUNT_OF(multi); i++) {
    if (b == (uint8_t)multi[i].text[0] && s->offset + multi[i].len <= s->n &&
        __builtin_memcmp(s->src + s->offset, multi[i].text, multi[i].len) == 0) {
      len = multi[i].len;
      kind = (MsTok)multi[i].kind;
      break;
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
                   (last == MS_T_Name || last == MS_T_RBracket || last == MS_T_RParen || last == MS_T_Question ||
                    last == MS_T_Bang) &&
                   (ms_ascii_is_ident(prev_b) || prev_b == ']' || prev_b == ')' || prev_b == '?' || prev_b == '!');
    kind = bang_ok ? MS_T_Bang : (b < MS_COUNT_OF(table) && table[b] != 0 ? (MsTok)table[b] : MS_T_Eof);
    if (kind == MS_T_Eof) {
      return fail_unexpected_char(s, b);
    }
    if (b == '(' || b == '[' || b == '{') {
      bool is_map = last >= 0 && last < MS_T_COUNT && (ms_tok_meta[last].flags & MS_TF_MAP_PREV) != 0;
      uint8_t d = (b == '{' && !is_map && !brace_destructures(s)) ? 'B' : b;
      lex_byte_list_push(&s->delimiters, d);
      lex_pos_list_push(&s->opened, pos);
      if (b == '(' && last == MS_T_Var) {
        lex_size_list_push(&s->groups, s->delimiters.len);
      }
      if (d == 'B') {
        kind = MS_T_BlockOpen;
      }
    } else if (b == ')' || b == ']' || b == '}') {
      bool block = b == '}' && s->delimiters.len != 0 && s->delimiters.ptr[s->delimiters.len - 1] == 'B';
      if (s->virtual_paren && s->delimiters.len == 1 && s->delimiters.ptr[0] == '(' && b == ')') {
        return fail_text(s, "interpolation closes the virtual parenthesis");
      }
      if (s->delimiters.len == 0) {
        return fail_char(s, ms_message_format(s->arena,
                                              "unmatched closing delimiter '%c'; remove it or add the matching opener before it",
                                              b),
                         NULL);
      }
      uint8_t open = lex_open_char(s->delimiters.ptr[s->delimiters.len - 1]);
      if ((char)b != lex_closer_of(open)) {
        MsPos opener = s->opened.ptr[s->opened.len - 1];
        fail_at(s, lex_pos(s),
                ms_message_format(s->arena, "mismatched closing delimiter '%c'; the '%c' opened at line %u:%u needs '%c'",
                                  b, open, opener.line, opener.column, lex_closer_of(open)));
        s->diag->opener_line = opener.line;
        return false;
      }
      if (s->groups.len != 0 && s->groups.ptr[s->groups.len - 1] == s->delimiters.len) {
        s->groups.len--;
      }
      s->delimiters.len--;
      s->opened.len--;
      if (block) {
        kind = MS_T_BlockClose;
      }
    }
  }
  size_t start = s->offset;
  lex_advance_n(s, len);
  emit(s, kind, start, start + len, pos);
  return true;
}

bool lex_scan_line_tokens(Scanner *s) {
  bool line_done = false;
  while (!line_done && s->offset < s->n && s->src[s->offset] != '\n') {
    uint8_t b = s->src[s->offset];
    MsPos pos = lex_pos(s);
    if (b == ' ') {
      lex_advance(s);
    } else if (lex_at_line_comment(s)) {
      line_done = true;
      if (!lex_skip_comment(s)) {
        return false;
      }
    } else if (lex_at_block_comment(s)) {
      return fail_text(s, "a block comment must start its own line; write a trailing comment with '//'");
    } else if (b == '\t' || b == '\r') {
      return coded(s, MS_CODE(1002, 0), fail_text(s, "tabs are allowed only in indentation, and lone carriage returns not at all; use "
                          "spaces between tokens, and line endings of LF or CRLF"));
    } else if (b == 'b' && lex_peek(s, s->offset + 1) == '\'') {
      size_t start = s->offset;
      if (!scan_byte_literal(s)) {
        return false;
      }
      emit(s, MS_T_Byte, start, s->offset, pos);
    } else if (b == 'r' && lex_peek(s, s->offset + 1) == '"') {
      size_t start = s->offset;
      bool ok = lex_starts_with(s, start + 1, "\"\"\"") ? scan_multiline(s, true, false) : scan_line_string(s, true, false);
      if (!ok) {
        return false;
      }
      emit(s, MS_T_String, start, s->offset, pos);
    } else if (b == '"' || (b == 'f' && lex_peek(s, s->offset + 1) == '"')) {
      size_t start = s->offset;
      bool fmt = b == 'f';
      if (fmt) {
        lex_advance(s);
      }
      if (!lex_scan_string(s, fmt)) {
        return false;
      }
      emit(s, MS_T_String, start, s->offset, pos);
    } else if (ms_ascii_is_ident_start(b)) {
      scan_word(s, pos);
    } else if (ms_ascii_is_digit(b)) {
      if (!scan_number(s, pos)) {
        return false;
      }
    } else if (!scan_symbol(s, pos, b)) {
      return false;
    }
  }
  return true;
}
