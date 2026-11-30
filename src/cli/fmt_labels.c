/* Owns fmt_labels.h: `analysis` of one file. */
#include "cli/fmt_labels.h"

#include "base/message.h"
#include "compiler/check/drop_labels.h"
#include "tooling/checked_input.h"

/* The message for source that does not check: its first problem and how many there are. */
static MsSpan unchecked(MsArena *arena, MsSpan display, const MsCheckedInput *checked) {
  if (checked->findings.len == 0) {
    return ms_message_format(arena, "%S: --drop-labels needs source that checks", display);
  }
  const Finding *first = &checked->findings.ptr[0];
  return ms_message_format(arena,
                           "%S:%u:%u: %s: %S\n--drop-labels needs source that checks (%z error(s)); fix them, then "
                           "re-run ms fmt --drop-labels %S",
                           display, first->diag.pos.line, first->diag.pos.column, first->phase, first->diag.message,
                           checked->findings.len, display);
}

bool fmt_drop_labels(MsArena *arena, MsSpan path, MsSpan display, MsSpan source, MsSpan *edited, MsSpan *error) {
  MsCheckedInput checked = {.eager_std = true};
  const bool clean = ms_checked_input_load(arena, &checked, path, MS_INPUT_ANALYSIS);
  *edited = source;
  if (!clean) {
    *error = unchecked(arena, display, &checked);
  } else {
    for (uint32_t i = 0; i < checked.graph.count; i++) {
      if (ms_span_equal(checked.graph.modules[i].source, source)) {
        *edited = ms_drop_redundant_labels(arena, &checked.program, i, source);
        break;
      }
    }
  }
  ms_checked_input_free(&checked);
  return clean;
}
