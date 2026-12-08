/* Owns stable diagnostic codes (diag.h) and JSON serialization of diagnostics (diag_json.h). */
#include "compiler/syntax/diag.h"
#include "compiler/syntax/diag_json.h"

#include "base/search.h"
#include "base/utf8.h"

/* ---- diagnostic code and subcode classification ---- */

static const MsSubcode SUBCODES[] = {
    {"MS2001", "unknown binding", "MS2001.1"},
    {"MS2001", "unknown type", "MS2001.2"},
    {"MS2001", "unknown or ambiguous member", "MS2001.3"},
    {"MS2001", "unknown case", "MS2001.4"},
    {"MS2001", "reuses a prelude name", "MS2001.5"},
    {"MS2001", "fixture is available only", "MS2001.6"},
    {"MS2002", "unknown standard module", "MS2002.1"},
    {"MS3000", "is never read", "MS3000.1"},
    {"MS3000", "is moved here but used again", "MS3000.2"},
    {"MS3000", "shadows an outer binding", "MS3000.4"},
    {"MS3000", "this statement discards", "MS3000.5"},
    {"MS3000", "reachable fallthrough", "MS3000.6"},
    {"MS3000", "division by zero", "MS3000.7"},
    {"MS3000", "does not satisfy", "MS3000.8"},
    {"MS3000", "cannot be constructed", "MS3000.9"},
    {"MS3000", "cannot move ", "MS3000.11"},
    {"MS3000", "requires a type field", "MS3000.12"},
    {"MS3001", "expected ", "MS3001.1"},
    {"MS3010", "overlapping implementation", "MS3010.1"},
    {"MS3012", "implementation receiver must be nominal", "MS3012.1"},
    {"MS3050", "exhaustive", "MS3050.1"},
    {"MS3000", "parameter", "MS3000.18"},
    {"MS3060", "is an immutable binding", "MS3060.2"},
    {"MS3000", "does not change its receiver", "MS3000.19"},
    {"MS3080", "cannot infer", "MS3080.1"},
    {"MS3000", "type arguments, found ", "MS3000.20"},
};

static const char *const TYPE_RULES[][2] = {
    {"duplicate argument", "MS3002"},
    {"missing argument", "MS3003"},
    {"unknown argument", "MS3004"},
    {"overlapping implementation", "MS3010"},
    {"nominal source data", "MS3012"},
    {"Hashable", "MS3021"},
    {"captured", "MS3030"},
    {"recursive", "MS3040"},
    {"exhaustive", "MS3050"},
    {"immutable", "MS3060"},
    {"literal", "MS3070"},
    {"infer", "MS3080"},
    {"generic arity", "MS3080"},
    {"expected ", "MS3001"},
    {"same independently known type", "MS3001"},
};

static bool contains(MsSpan text, const char *needle) {
  MsSpan pattern = ms_span_of_text(needle);
  return ms_find(text.ptr, text.len, pattern.ptr, pattern.len) != SIZE_MAX;
}

/* The text before the first occurrence of `separator`, or all of it. */
static MsSpan before(MsSpan text, const char *separator) {
  MsSpan pattern = ms_span_of_text(separator);
  size_t at = ms_find(text.ptr, text.len, pattern.ptr, pattern.len);
  return at == SIZE_MAX ? text : ms_span_of(text.ptr, at);
}

static const char *parse_code(MsSpan cause) {
  if (ms_span_starts_with_text(cause, "string-literal match patterns")) {
    return "MS1000";
  }
  if (contains(cause, "indent") || contains(cause, "suite") || contains(cause, "tabs")) {
    return "MS1002";
  }
  bool literal = contains(cause, "UTF-8") || contains(cause, "scalar") || contains(cause, "escape") ||
                 contains(cause, "literal");
  return literal ? "MS1001" : "MS1000";
}

static const char *resolution_code(MsSpan cause) {
  if (ms_span_starts_with_text(cause, "redundant prelude import ")) {
    return "MS2003";
  }
  bool module = contains(cause, "module") || contains(cause, "import") || contains(cause, "path") ||
                contains(cause, "alias");
  return module ? "MS2002" : "MS2001";
}

static const char *type_code(MsSpan cause) {
  for (size_t index = 0; index < MS_COUNT_OF(TYPE_RULES); index++) {
    if (contains(cause, TYPE_RULES[index][0])) {
      return TYPE_RULES[index][1];
    }
  }
  return "MS3000";
}

const char *ms_code_for(const char *phase, MsSpan message) {
  /* Messages read "<cause>; <fix>"; a trailing " (in <use site>)" is not part of the rule. */
  MsSpan cause = before(before(message, "; "), " (in ");
  MsSpan name = ms_span_of_text(phase);
  if (ms_span_is_text(name, "parse")) {
    return parse_code(cause);
  }
  if (ms_span_is_text(name, "resolution")) {
    return resolution_code(cause);
  }
  if (ms_span_is_text(name, "type")) {
    return type_code(cause);
  }
  return ms_span_is_text(name, "lowering") ? "MS4000" : "MS0000";
}

const MsSubcode *ms_subcode_for(const char *family, MsSpan message) {
  MsSpan cause = before(message, "; ");
  for (size_t index = 0; index < MS_COUNT_OF(SUBCODES); index++) {
    if (ms_span_is_text(ms_span_of_text(family), SUBCODES[index].family) &&
        contains(cause, SUBCODES[index].needle)) {
      return &SUBCODES[index];
    }
  }
  return NULL;
}

/* ---- JSON diagnostic formatting ---- */

static void indent(MsStrBuild *out, size_t spaces) {
  for (size_t index = 0; index < spaces; index++) {
    ms_strbuild_append_byte(out, ' ');
  }
}

static void unicode_escape(MsStrBuild *out, uint32_t scalar) {
  ms_strbuild_append_text(out, "\\u");
  for (int shift = 12; shift >= 0; shift -= 4) {
    ms_strbuild_append_byte(out, (uint8_t)"0123456789abcdef"[(scalar >> shift) & 15U]);
  }
}

void ms_json_string(MsStrBuild *out, MsSpan text) {
  ms_strbuild_append_byte(out, '"');
  for (size_t at = 0; at < text.len;) {
    const MsRune rune = ms_utf8_decode(text.ptr + at, text.len - at);
    const uint32_t scalar = rune.rune;
    static const struct {
      uint32_t ch;
      const char *esc;
    } escapes[] = {{'"', "\\\""},  {'\\', "\\\\"}, {'\n', "\\n"}, {'\r', "\\r"},
                   {'\t', "\\t"}, {0x08, "\\b"},  {0x0c, "\\f"}};
    const char *esc = NULL;
    for (size_t i = 0; i < MS_COUNT_OF(escapes); i++) {
      if (scalar == escapes[i].ch) {
        esc = escapes[i].esc;
        break;
      }
    }
    if (esc != NULL) {
      ms_strbuild_append_text(out, esc);
    } else if (scalar < 0x20 || scalar == '<' || scalar == '>' || scalar == '&' || scalar == 0x2028 ||
               scalar == 0x2029) {
      unicode_escape(out, scalar);
    } else {
      ms_strbuild_append(out, ms_span_of(text.ptr + at, rune.width));
    }
    at += rune.width;
  }
  ms_strbuild_append_byte(out, '"');
}

static void member(MsStrBuild *out, size_t depth, const char *name, uint64_t value, bool last) {
  indent(out, depth * 2);
  ms_strbuild_append_byte(out, '"');
  ms_strbuild_append_text(out, name);
  ms_strbuild_append_text(out, "\": ");
  ms_strbuild_append_u64(out, value);
  ms_strbuild_append_text(out, last ? "\n" : ",\n");
}

void ms_json_position(MsStrBuild *out, MsSpan file, MsPos pos, size_t depth) {
  ms_strbuild_append_text(out, "{\n");
  indent(out, (depth + 1) * 2);
  ms_strbuild_append_text(out, "\"file\": ");
  ms_json_string(out, file);
  ms_strbuild_append_text(out, ",\n");
  member(out, depth + 1, "line", pos.line, false);
  member(out, depth + 1, "column", pos.column, false);
  member(out, depth + 1, "offset", pos.offset, true);
  indent(out, depth * 2);
  ms_strbuild_append_byte(out, '}');
}

static void text_field(MsStrBuild *out, const char *name, MsSpan value) {
  ms_strbuild_append_text(out, ",\n      \"");
  ms_strbuild_append_text(out, name);
  ms_strbuild_append_text(out, "\": ");
  ms_json_string(out, value);
}

static void diag_finish(MsStrBuild *out, MsSpan file, const MsDiag *diag) {
  text_field(out, "message", diag->message);
  ms_strbuild_append_text(out, ",\n      \"position\": ");
  ms_json_position(out, file, diag->pos, 3);
  if (diag->has_end) {
    ms_strbuild_append_text(out, ",\n      \"end\": ");
    ms_json_position(out, file, diag->end, 3);
  }
  if (diag->has_fix) {
    ms_strbuild_append_text(out, ",\n      \"fix\": {\n        \"position\": ");
    ms_json_position(out, file, diag->fix_pos, 4);
    ms_strbuild_append_text(out, ",\n        \"end\": ");
    ms_json_position(out, file, diag->fix_end, 4);
    ms_strbuild_append_text(out, ",\n        \"replacement\": ");
    ms_json_string(out, diag->replacement);
    ms_strbuild_append_text(out, "\n      }");
  }
  ms_strbuild_append_text(out, "\n    }");
}

void ms_json_diag(MsStrBuild *out, MsSpan file, const char *phase, const MsDiag *diag) {
  const char *family = ms_code_for(phase, diag->message);
  const MsSubcode *kind = ms_subcode_for(family, diag->message);
  ms_strbuild_append_text(out, "    {\n      \"code\": ");
  ms_json_string(out, ms_span_of_text(family));
  if (kind != NULL) {
    text_field(out, "subcode", ms_span_of_text(kind->code));
  }
  text_field(out, "phase", ms_span_of_text(phase));
  diag_finish(out, file, diag);
}

void ms_json_lint(MsStrBuild *out, MsSpan file, const char *code, const char *severity, const MsDiag *diag) {
  ms_strbuild_append_text(out, "    {\n      \"code\": ");
  ms_json_string(out, ms_span_of_text(code));
  text_field(out, "severity", ms_span_of_text(severity));
  diag_finish(out, file, diag);
}
