/* tooling/diag_json.c: diagnostic codes and the JSON text of diagnostics. */
#include "tooling/diag_json.h"

#include "base/search.h"
#include "base/utf8.h"

/* ---- diagnostic codes ---- */

/* The code of a diagnostic its report site did not choose: the catch-all of its phase. */
static MsDiagCode phase_code(const char *phase) {
  const MsSpan name = ms_span_of_text(phase);
  return ms_span_is_text(name, "parse")        ? MS_CODE_PARSE
         : ms_span_is_text(name, "resolution") ? MS_CODE_NAME
         : ms_span_is_text(name, "type")       ? MS_CODE_TYPE
         : ms_span_is_text(name, "lowering")   ? MS_CODE_LOWERING
                                               : MS_CODE_NONE;
}

static MsDiagCode code_of(const char *phase, const MsDiag *diag) {
  return diag->code != MS_CODE_NONE ? diag->code : phase_code(phase);
}

const char *ms_code_for(const char *phase, const MsDiag *diag) {
  const MsDiagCode code = code_of(phase, diag);
  return code == MS_CODE_NONE ? "MS0000" : ms_diag_code_family(code);
}

/* ---- JSON diagnostic formatting ---- */

static void unicode_escape(MsStrBuild *out, uint32_t scalar) {
  ms_strbuild_append_text(out, "\\u");
  for (int shift = 12; shift >= 0; shift -= 4) {
    ms_strbuild_append_byte(out, (uint8_t)"0123456789abcdef"[(scalar >> shift) & 15U]);
  }
}

void ms_json_string(MsStrBuild *out, MsSpan text) {
  static const uint8_t ESC_CH[] = {'"', '\\', '\n', '\r', '\t', 0x08, 0x0c};
  static const char *const ESC_TEXT[] = {"\\\"", "\\\\", "\\n", "\\r", "\\t", "\\b", "\\f"};
  ms_strbuild_append_byte(out, '"');
  for (size_t at = 0; at < text.len;) {
    const MsRune rune = ms_utf8_decode(text.ptr + at, text.len - at);
    const uint32_t scalar = rune.rune;
    size_t ei = 0;
    if (scalar < 0x80 && ms_span_find_byte(ms_span_of(ESC_CH, sizeof(ESC_CH)), (uint8_t)scalar, &ei)) {
      ms_strbuild_append_text(out, ESC_TEXT[ei]);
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
  ms_strbuild_append_indent(out, depth);
  ms_strbuild_append_byte(out, '"');
  ms_strbuild_append_text(out, name);
  ms_strbuild_append_text(out, "\": ");
  ms_strbuild_append_u64(out, value);
  ms_strbuild_append_text(out, last ? "\n" : ",\n");
}

void ms_json_position(MsStrBuild *out, MsSpan file, MsPos pos, size_t depth) {
  ms_strbuild_append_text(out, "{\n");
  ms_strbuild_append_indent(out, depth + 1);
  ms_strbuild_append_text(out, "\"file\": ");
  ms_json_string(out, file);
  ms_strbuild_append_text(out, ",\n");
  member(out, depth + 1, "line", pos.line, false);
  member(out, depth + 1, "column", pos.column, false);
  member(out, depth + 1, "offset", pos.offset, true);
  ms_strbuild_append_indent(out, depth);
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
  const MsDiagCode code = code_of(phase, diag);
  const char *family = ms_code_for(phase, diag);
  const char *text = code == MS_CODE_NONE ? family : ms_diag_code_text(code);
  ms_strbuild_append_text(out, "    {\n      \"code\": ");
  ms_json_string(out, ms_span_of_text(family));
  if (text != family && !ms_span_is_text(ms_span_of_text(text), family)) {
    text_field(out, "subcode", ms_span_of_text(text));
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
