/* compiler/project/project.c: error text and the bundled standard-library table. */
#include "compiler/project/project_internal.h"

#include "base/message.h"
#include "base/ostext.h"

void ms_project_error_message(MsProjectError *error, MsSpan message) {
  *error = (MsProjectError){.kind = MS_PERR_MESSAGE, .message = message};
}

void ms_project_error_path(MsProjectError *error, const char *op, MsSpan path, int os_error) {
  *error = (MsProjectError){
      .kind = MS_PERR_PATH, .op = ms_span_of_text(op), .path = path, .os_error = os_error};
}

/* Go spells an error number in lower case with no trailing detail. */
static void append_errno_text(MsStrBuild *out, int os_error) {
  const size_t start = ms_strbuild_length(out);
  ms_os_error_text(os_error, out);
  if (ms_strbuild_length(out) > start && out->bytes.ptr[start] >= 'A' && out->bytes.ptr[start] <= 'Z') {
    out->bytes.ptr[start] = (uint8_t)(out->bytes.ptr[start] + ('a' - 'A'));
  }
}

MsSpan ms_project_error_text(MsArena *arena, const MsProjectError *error) {
  MsStrBuild text = ms_strbuild_new();
  switch (error->kind) {
  case MS_PERR_NONE:
    break;
  case MS_PERR_PATH:
    ms_strbuild_append(&text, error->op);
    ms_strbuild_append_byte(&text, ' ');
    ms_strbuild_append(&text, error->path);
    ms_strbuild_append_text(&text, ": ");
    append_errno_text(&text, error->os_error);
    break;
  case MS_PERR_MESSAGE:
    ms_strbuild_append(&text, error->message);
    break;
  case MS_PERR_MANIFEST:
    ms_strbuild_append(&text, error->file);
    ms_strbuild_printf(&text, ":%u:%u: ", error->position.line, error->position.column);
    ms_strbuild_append(&text, error->message);
    break;
  }
  return ms_message_take_builder(arena, &text);
}

/* Whether `name` is `<module>_<suffix>.ms` for a suffix an import tries on some target (`_posix`, `_linux`, `_windows_arm64`):
 * a variant of `<module>.ms` that one target loads in its place. */
static bool is_target_variant(MsSpan name) {
  static const char *const SUFFIXES[] = {"posix", "linux", "macos", "windows", "linux_amd64", "linux_arm64", "macos_amd64",
                                         "macos_arm64", "windows_amd64", "windows_arm64"};
  if (!ms_span_ends_with(name, ms_span_of_text(".ms"))) {
    return false;
  }
  const MsSpan stem = ms_span_of(name.ptr, name.len - 3);
  for (size_t at = 0; at < MS_COUNT_OF(SUFFIXES); at++) {
    const MsSpan suffix = ms_span_of_text(SUFFIXES[at]);
    if (stem.len > suffix.len + 1 && stem.ptr[stem.len - suffix.len - 1] == '_' &&
        ms_span_equal(ms_span_of(stem.ptr + stem.len - suffix.len, suffix.len), suffix)) {
      return true;
    }
  }
  return false;
}

bool ms_std_source_listed(MsSpan name) {
  return !ms_span_starts_with_text(name, "internal/") && !is_target_variant(name);
}

bool ms_std_source_find(MsSpan name, MsStdSource *out) {
  size_t count = 0;
  const MsStdSource *sources = ms_std_sources(&count);
  size_t lo = 0;
  size_t hi = count;
  while (lo < hi) {
    const size_t mid = lo + (hi - lo) / 2;
    const int cmp = ms_span_compare(sources[mid].name, name);
    if (cmp == 0) {
      *out = sources[mid];
      return true;
    }
    if (cmp < 0) {
      lo = mid + 1;
    } else {
      hi = mid;
    }
  }
  return false;
}

MsSpan ms_project_quote(MsArena *arena, MsSpan text) {
  MsStrBuild out = ms_strbuild_new();
  ms_strbuild_append_byte(&out, '"');
  for (size_t i = 0; i < text.len; i++) {
    const uint8_t b = text.ptr[i];
    if (b == '"' || b == '\\') {
      ms_strbuild_append_byte(&out, '\\');
      ms_strbuild_append_byte(&out, b);
    } else if (b == '\n' || b == '\r' || b == '\t' || b == 0) {
      ms_strbuild_append_byte(&out, '\\');
      ms_strbuild_append_byte(&out, b == '\n' ? 'n' : b == '\r' ? 'r' : b == '\t' ? 't' : '0');
    } else if (b < 0x20 || b == 0x7f) {
      ms_strbuild_append_text(&out, "\\u{");
      if (b >= 0x10) {
        ms_strbuild_append_byte(&out, (uint8_t)"0123456789abcdef"[b >> 4]);
      }
      ms_strbuild_append_byte(&out, (uint8_t)"0123456789abcdef"[b & 15]);
      ms_strbuild_append_byte(&out, '}');
    } else {
      ms_strbuild_append_byte(&out, b);
    }
  }
  ms_strbuild_append_byte(&out, '"');
  return ms_message_take_builder(arena, &out);
}
