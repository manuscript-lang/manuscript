/* Owns stable diagnostic codes (diag.h) and JSON serialization of diagnostics (diag_json.h). */
#include "compiler/syntax/diag.h"
#include "compiler/syntax/diag_json.h"

#include "base/search.h"
#include "base/utf8.h"

/* ---- diagnostic code and subcode classification ---- */

typedef struct Subcode {
  const char *family, *needle, *code;
} Subcode;

static const Subcode SUBCODES[] = {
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

typedef const char *const CodeRule[2];

static CodeRule PARSE_RULES[] = {
    {"indent", "MS1002"}, {"suite", "MS1002"},   {"tabs", "MS1002"},
    {"UTF-8", "MS1001"},  {"scalar", "MS1001"},  {"escape", "MS1001"}, {"literal", "MS1001"},
};

static CodeRule RESOLUTION_RULES[] = {
    {"module", "MS2002"}, {"import", "MS2002"}, {"path", "MS2002"}, {"alias", "MS2002"},
};

static CodeRule TYPE_RULES[] = {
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

static MsSpan before(MsSpan text, const char *separator) {
  MsSpan pattern = ms_span_of_text(separator);
  size_t at = ms_find(text.ptr, text.len, pattern.ptr, pattern.len);
  return at == SIZE_MAX ? text : ms_span_of(text.ptr, at);
}

static const char *match_code(MsSpan cause, CodeRule *rules, size_t n, const char *fallback) {
  for (size_t i = 0; i < n; i++) {
    if (contains(cause, rules[i][0])) {
      return rules[i][1];
    }
  }
  return fallback;
}

const char *ms_code_for(const char *phase, MsSpan message) {
  MsSpan cause = before(before(message, "; "), " (in ");
  MsSpan name = ms_span_of_text(phase);
  if (ms_span_is_text(name, "parse")) {
    return ms_span_starts_with_text(cause, "string-literal match patterns")
               ? "MS1000"
               : match_code(cause, PARSE_RULES, MS_COUNT_OF(PARSE_RULES), "MS1000");
  }
  if (ms_span_is_text(name, "resolution")) {
    return ms_span_starts_with_text(cause, "redundant prelude import ")
               ? "MS2003"
               : match_code(cause, RESOLUTION_RULES, MS_COUNT_OF(RESOLUTION_RULES), "MS2001");
  }
  if (ms_span_is_text(name, "type")) {
    return match_code(cause, TYPE_RULES, MS_COUNT_OF(TYPE_RULES), "MS3000");
  }
  return ms_span_is_text(name, "lowering") ? "MS4000" : "MS0000";
}

static const char *subcode_for(const char *family, MsSpan message) {
  MsSpan cause = before(message, "; ");
  for (size_t i = 0; i < MS_COUNT_OF(SUBCODES); i++) {
    if (ms_span_is_text(ms_span_of_text(family), SUBCODES[i].family) && contains(cause, SUBCODES[i].needle)) {
      return SUBCODES[i].code;
    }
  }
  return NULL;
}

/* ---- JSON diagnostic formatting ---- */

static void spaces_out(MsStrBuild *out, size_t n) {
  for (size_t i = 0; i < n; i++) {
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
    } escapes[] = {{'"', "\\\""}, {'\\', "\\\\"}, {'\n', "\\n"}, {'\r', "\\r"},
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
  spaces_out(out, depth * 2);
  ms_strbuild_append_byte(out, '"');
  ms_strbuild_append_text(out, name);
  ms_strbuild_append_text(out, "\": ");
  ms_strbuild_append_u64(out, value);
  ms_strbuild_append_text(out, last ? "\n" : ",\n");
}

void ms_json_position(MsStrBuild *out, MsSpan file, MsPos pos, size_t depth) {
  ms_strbuild_append_text(out, "{\n");
  spaces_out(out, (depth + 1) * 2);
  ms_strbuild_append_text(out, "\"file\": ");
  ms_json_string(out, file);
  ms_strbuild_append_text(out, ",\n");
  member(out, depth + 1, "line", pos.line, false);
  member(out, depth + 1, "column", pos.column, false);
  member(out, depth + 1, "offset", pos.offset, true);
  spaces_out(out, depth * 2);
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
  const char *subcode = subcode_for(family, diag->message);
  ms_strbuild_append_text(out, "    {\n      \"code\": ");
  ms_json_string(out, ms_span_of_text(family));
  if (subcode != NULL) {
    text_field(out, "subcode", ms_span_of_text(subcode));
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
