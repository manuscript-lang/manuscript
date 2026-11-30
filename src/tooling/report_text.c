/* Owns ms_report_text of report.h: the review report as people read it. JSON keeps the fixed section layout; text
 * leads with what to do and says each change in a sentence. */
#include "tooling/report.h"

#include "base/message.h"

enum { SHOWN = 5 };

/* A column header as text prints it. */
static MsSpan header(const MsSection *s, size_t c) {
  return ms_span_is_text(s->headers.ptr[c], "ENTITY") ? ms_span_of_text("NAME") : s->headers.ptr[c];
}

/* The source column of text column `c`: the wide column moves to the end. */
static size_t text_column(const MsSection *s, size_t c) {
  if (s->wide == 0) {
    return c;
  }
  const size_t wide = s->wide - 1;
  return c + 1 == s->headers.len ? wide : c < wide ? c : c + 1;
}

static void write_table(MsStrBuild *out, const MsSection *s, bool markdown) {
  const size_t columns = s->headers.len;
  const size_t rows = s->cells.len / columns;
  if (markdown) {
    ms_strbuild_append_text(out, "| ");
    for (size_t c = 0; c < columns; c++) {
      ms_strbuild_append_text(out, c == 0 ? "" : " | ");
      ms_strbuild_append(out, header(s, text_column(s, c)));
    }
    ms_strbuild_append_text(out, " |\n|");
    for (size_t c = 0; c < columns; c++) {
      ms_strbuild_append_text(out, " --- |");
    }
    ms_strbuild_append_text(out, "\n");
    for (size_t r = 0; r < rows; r++) {
      ms_strbuild_append_text(out, "| ");
      for (size_t c = 0; c < columns; c++) {
        ms_strbuild_append_text(out, c == 0 ? "" : " | ");
        const MsSpan cell = s->cells.ptr[r * columns + text_column(s, c)];
        for (size_t k = 0; k < cell.len; k++) {
          if (cell.ptr[k] == '|') {
            ms_strbuild_append_byte(out, '\\');
          }
          ms_strbuild_append_byte(out, cell.ptr[k]);
        }
      }
      ms_strbuild_append_text(out, " |\n");
    }
    return;
  }
  /* Go pads by byte length, so widths count bytes. */
  size_t widths[16] = {0};
  for (size_t c = 0; c < columns && c < 16; c++) {
    widths[c] = header(s, c).len;
    for (size_t r = 0; r < rows; r++) {
      const size_t n = s->cells.ptr[r * columns + c].len;
      widths[c] = n > widths[c] ? n : widths[c];
    }
  }
  for (size_t r = 0; r <= rows; r++) {
    ms_strbuild_append_text(out, "   ");
    for (size_t c = 0; c < columns; c++) {
      const size_t from = text_column(s, c);
      const MsSpan cell = r == 0 ? header(s, from) : s->cells.ptr[(r - 1) * columns + from];
      ms_strbuild_append(out, cell);
      if (c + 1 < columns) {
        for (size_t k = cell.len; k < widths[from] + 2; k++) {
          ms_strbuild_append_byte(out, ' ');
        }
      }
    }
    ms_strbuild_append_text(out, "\n");
  }
}

static void write_section(MsArena *arena, MsStrBuild *out, const MsSection *s, bool markdown) {
  const char *indent = markdown ? "- " : "   ";
  if (s->cells.len > 0) {
    write_table(out, s, markdown);
  }
  for (size_t i = 0; i < s->lines.len; i++) {
    ms_strbuild_append_text(out, indent);
    ms_strbuild_append(out, s->lines.ptr[i]);
    ms_strbuild_append_text(out, "\n");
  }
  if (s->more > 0) {
    const MsSpan more = ms_message_format(arena, "+%z more (use --all)", s->more);
    ms_strbuild_append(out, ms_message_format(arena, markdown ? "\n_%S_\n" : "   %S\n", more));
  }
}

static bool is_empty(const MsSection *s) {
  return s->cells.len == 0 && s->lines.len == 0;
}

/* `PUBLIC SURFACE` as `Public surface`, or as `public surface` without `capital`. */
static MsSpan lowered(MsArena *arena, MsSpan title, bool capital) {
  uint8_t *copy = MS_ARENA_NEW_ARRAY(arena, uint8_t, title.len + 1);
  for (size_t i = 0; i < title.len; i++) {
    const uint8_t b = title.ptr[i];
    copy[i] = (i > 0 || !capital) && b >= 'A' && b <= 'Z' ? (uint8_t)(b - 'A' + 'a') : b;
  }
  return ms_span_of(copy, title.len);
}

static MsSpan sentence_case(MsArena *arena, MsSpan title) {
  return lowered(arena, title, true);
}

static void heading(MsArena *arena, MsStrBuild *out, bool markdown, MsSpan title) {
  ms_strbuild_append(out, ms_message_format(arena, markdown ? "\n## %S\n" : "\n%S\n", title));
}

static bool is_reading_note(const MsSection *s) {
  return ms_span_is_text(s->title, "READING THIS REPORT");
}

static void project_text(MsArena *arena, const MsReport *report, bool markdown, MsStrBuild *out) {
  ms_strbuild_append(out, ms_message_format(arena, markdown ? "# Project map\n\n%S.\n" : "PROJECT MAP\n%S.\n", report->result));
  MsSpans empty = {0};
  for (size_t i = 0; i < report->sections.len; i++) {
    const MsSection *s = &report->sections.ptr[i];
    if (s->json_only || is_reading_note(s)) {
      continue;
    }
    if (is_empty(s)) {
      ms_spans_push(arena, &empty, lowered(arena, s->title, false));
      continue;
    }
    heading(arena, out, markdown, sentence_case(arena, s->title));
    ms_strbuild_append_text(out, markdown ? "\n" : "");
    write_section(arena, out, s, markdown);
  }
  if (empty.len > 0) {
    ms_strbuild_append(out, ms_message_format(arena, "\nNone found: %S.\n", ms_spans_joined(arena, &empty, ", ")));
  }
  ms_strbuild_append_text(out, "\nStatic analysis of checked source; tests were not run. To review a change, pipe a diff in:\n");
  ms_strbuild_append_text(out, markdown ? "`git diff --no-renames | ms map <project> --view review --diff -`\n"
                                        : "  git diff --no-renames | ms map <project> --view review --diff -\n");
}

/* ---- a change ---- */

static const char *tier_words(MsSpan tier) {
  if (ms_span_is_text(tier, "CONTRACT")) {
    return "contract change";
  }
  if (ms_span_is_text(tier, "EFFECT+")) {
    return "new effect";
  }
  if (ms_span_is_text(tier, "CHECK")) {
    return "weaker check";
  }
  if (ms_span_is_text(tier, "ERROR")) {
    return "error handling";
  }
  return ms_span_is_text(tier, "RESOURCE") ? "resources" : "internal";
}

static bool is_internal(const MsFinding *f) {
  return ms_span_is_text(f->tier, "INTERNAL");
}

static MsSpan counted(MsArena *arena, size_t n, const char *one, const char *many) {
  return ms_message_format(arena, "%z %s", n, n == 1 ? one : many);
}

static bool any_change(const MsFinding *f, const char *prefix) {
  for (size_t i = 0; i < f->changes.len; i++) {
    if (ms_span_starts_with_text(f->changes.ptr[i], prefix)) {
      return true;
    }
  }
  return false;
}

MsSpan ms_review_gist(MsArena *arena, const MsFindings *findings) {
  size_t contract = 0;
  size_t weaker = 0;
  size_t fail = 0;
  MsSpans effects = {0};
  size_t counts[64] = {0};
  for (size_t i = 0; i < findings->len; i++) {
    const MsFinding *f = &findings->ptr[i];
    contract += ms_span_is_text(f->tier, "CONTRACT") ? 1 : 0;
    weaker += ms_span_is_text(f->tier, "CHECK") ? 1 : 0;
    fail += any_change(f, "error type: none") ? 1 : 0;
    for (size_t c = 0; c < f->changes.len; c++) {
      MsSpan rest = f->changes.ptr[c];
      if (!ms_span_starts_with_text(rest, "reaches: + ")) {
        continue;
      }
      rest = ms_span_of(rest.ptr + 11, rest.len - 11);
      while (rest.len > 0) { /* "std.console.write, std.fs.read" */
        size_t comma = rest.len;
        (void)ms_span_find(rest, ms_span_of_text(", "), &comma);
        const MsSpan effect = ms_span_of(rest.ptr, comma);
        size_t e = 0;
        while (e < effects.len && !ms_span_equal(effects.ptr[e], effect)) {
          e++;
        }
        if (e == effects.len && e < 64) {
          ms_spans_push(arena, &effects, effect);
        }
        counts[e < 64 ? e : 63]++;
        rest = comma + 2 <= rest.len ? ms_span_of(rest.ptr + comma + 2, rest.len - comma - 2) : (MsSpan){0};
      }
    }
  }
  MsSpans parts = {0};
  if (contract > 0) {
    ms_spans_push(arena, &parts, counted(arena, contract, "change to what other modules see", "changes to what other modules see"));
  }
  if (weaker > 0) {
    ms_spans_push(arena, &parts, counted(arena, weaker, "test checks less", "tests check less"));
  }
  if (fail > 0) {
    ms_spans_push(arena, &parts, ms_message_format(arena, "%S now fail", counted(arena, fail, "function can", "functions can")));
  }
  for (size_t e = 0; e < effects.len; e++) {
    const char *words = ms_effect_words(effects.ptr[e]);
    ms_spans_push(arena, &parts, ms_message_format(arena, "%S now %S", counted(arena, counts[e], "function can", "functions can"),
                                                   words != NULL ? ms_span_of_text(words) : effects.ptr[e]));
  }
  return parts.len == 0 ? (MsSpan){0} : ms_message_format(arena, "In short: %S.", ms_spans_joined(arena, &parts, "; "));
}

/* One sentence of a finding; a was/now sentence continues on indented lines. */
static void said_line(MsArena *arena, MsStrBuild *out, bool markdown, MsSpan said) {
  size_t start = 0;
  bool first = true;
  for (size_t i = 0; i <= said.len; i++) {
    if (i < said.len && said.ptr[i] != '\n') {
      continue;
    }
    const MsSpan line = ms_span_of(said.ptr + start, i - start);
    if (first) {
      ms_strbuild_append(out, ms_message_format(arena, markdown ? "- %S\n" : "     %S\n", line));
    } else if (markdown && line.len > 5) { /* `was  T` */
      ms_strbuild_append(out, ms_message_format(arena, "  - %S `%S`\n", ms_span_of(line.ptr, 3), ms_span_of(line.ptr + 5, line.len - 5)));
    } else {
      ms_strbuild_append(out, ms_message_format(arena, "       %S\n", line));
    }
    first = false;
    start = i + 1;
  }
}

static void finding_block(MsArena *arena, MsStrBuild *out, bool markdown, const MsFinding *f, size_t number, MsSpan followers) {
  if (markdown) {
    ms_strbuild_append(out, number > 0 ? ms_message_format(arena, "\n### %z. `%S` (%s)\n\n%S\n\n", number, f->entity, tier_words(f->tier), f->location)
                                       : ms_message_format(arena, "\n### `%S`\n\n%S\n\n", f->entity, f->location));
  } else {
    ms_strbuild_append(out, number > 0 ? ms_message_format(arena, "\n  %z. %S  (%s)  %S\n", number, f->entity, tier_words(f->tier), f->location)
                                       : ms_message_format(arena, "\n  - %S  %S\n", f->entity, f->location));
  }
  for (size_t i = 0; i < f->said.len; i++) {
    said_line(arena, out, markdown, f->said.ptr[i]);
  }
  if (f->reach > 0) {
    said_line(arena, out, markdown,
              ms_message_format(arena, "%S it, directly or through other calls.", counted(arena, f->reach, "function calls", "functions call")));
  }  if (followers.len > 0) {
    said_line(arena, out, markdown, ms_message_format(arena, "Its callers gain it too: %S.", followers));
  }
}

void ms_report_finding_text(MsArena *arena, MsStrBuild *out, const MsFinding *f, size_t number) {
  finding_block(arena, out, false, f, number, (MsSpan){0});
}

static void more_line(MsArena *arena, MsStrBuild *out, bool markdown, size_t more) {
  if (more > 0) {
    ms_strbuild_append(out, ms_message_format(arena, markdown ? "\n_%z more; add --all to see every change._\n" : "\n  %z more; add --all to see every change.\n", more));
  }
}

static const MsSection *section_named(const MsReport *report, const char *title) {
  for (size_t i = 0; i < report->sections.len; i++) {
    if (ms_span_is_text(report->sections.ptr[i].title, title)) {
      return &report->sections.ptr[i];
    }
  }
  return NULL;
}

static void diff_text(MsArena *arena, const MsReport *report, bool markdown, MsStrBuild *out) {
  const MsDiffInput *d = &report->diff;
  size_t attention = 0;
  size_t internal = 0;
  for (size_t i = 0; i < report->findings.len; i++) {
    attention += is_internal(&report->findings.ptr[i]) ? 0 : 1;
    internal += is_internal(&report->findings.ptr[i]) ? 1 : 0;
  }
  ms_strbuild_append_text(out, markdown ? "# Review of a change\n\n" : "REVIEW OF A CHANGE\n");
  ms_strbuild_append(out, ms_message_format(arena, "%S changed (+%z -%z lines). ", counted(arena, d->files, "file", "files"),
                                            d->insertions, d->deletions));
  if (!report->base_checked) {
    ms_strbuild_append_text(out, "The code before the change does not check, so only the changed declarations are listed.\n");
  } else if (report->findings.len == 0) {
    ms_strbuild_append_text(out, "No change to any contract, effect, error flow or resource.\n");
  } else {
    ms_strbuild_append(out, internal == 0 ? ms_message_format(arena, "%S a look.\n", counted(arena, attention, "change needs", "changes need"))
                                          : ms_message_format(arena, "%S a look; %S lower risk.\n",
                                                              counted(arena, attention, "change needs", "changes need"),
                                                              counted(arena, internal, "is", "are")));
  }
  const MsSpan gist = ms_review_gist(arena, &report->findings);
  if (gist.len > 0) {
    ms_strbuild_append(out, ms_message_format(arena, "%S\n", gist));
  }
  if (report->options.effect.len > 0) {
    ms_strbuild_append(out, ms_message_format(arena, "Showing only changes that reach or permit %S.\n", report->options.effect));
  }
  if (attention > 0) {
    heading(arena, out, markdown, ms_span_of_text("Look here first"));
    /* numbers count every change, so --explain <n> still finds a change listed under its cause */
    size_t *numbers = MS_ARENA_NEW_ARRAY(arena, size_t, report->findings.len + 1);
    size_t number = 0;
    for (size_t i = 0; i < report->findings.len; i++) {
      numbers[i] = is_internal(&report->findings.ptr[i]) ? 0 : ++number;
    }
    size_t blocks = 0;
    size_t hidden = 0;
    for (size_t i = 0; i < report->findings.len; i++) {
      const MsFinding *f = &report->findings.ptr[i];
      if (is_internal(f) || ms_review_cause(&report->findings, i) != SIZE_MAX) {
        continue;
      }
      MsSpans followers = {0};
      for (size_t j = 0; j < report->findings.len; j++) {
        if (ms_review_cause(&report->findings, j) == i) {
          ms_spans_push(arena, &followers, ms_message_format(arena, "%S (%z)", report->findings.ptr[j].entity, numbers[j]));
        }
      }
      if (++blocks <= SHOWN || report->options.all) {
        finding_block(arena, out, markdown, f, numbers[i], ms_spans_joined(arena, &followers, ", "));
      } else {
        hidden += 1 + followers.len;
      }
    }
    more_line(arena, out, markdown, hidden);
  }
  if (internal > 0) {
    heading(arena, out, markdown, ms_span_of_text("Lower risk: nothing new for callers or the outside world"));
    size_t shown = 0;
    for (size_t i = 0; i < report->findings.len; i++) {
      const MsFinding *f = &report->findings.ptr[i];
      if (is_internal(f) && (++shown <= SHOWN || report->options.all)) {
        finding_block(arena, out, markdown, f, 0, (MsSpan){0});
      }
    }
    more_line(arena, out, markdown, report->options.all || internal <= SHOWN ? 0 : internal - SHOWN);
  }
  const MsSection *imports = section_named(report, "DEPENDENCIES");
  if (imports != NULL && imports->lines.len > 0) {
    heading(arena, out, markdown, ms_span_of_text("Imports"));
    ms_strbuild_append_text(out, markdown ? "\n" : "");
    write_section(arena, out, imports, markdown);
  }
  ms_strbuild_append_text(out, "\nStatic analysis of checked source; tests were not run.");
  if (attention > 0) {
    ms_strbuild_append_text(out, markdown ? " Add `--explain <n>` for the evidence and callers behind change n."
                                          : " Add --explain <n> for the evidence and callers behind change n.");
  }
  ms_strbuild_append_text(out, "\n");
}

void ms_report_text(MsArena *arena, const MsReport *report, bool markdown, MsStrBuild *out) {
  MsStrBuild b = ms_strbuild_new();
  if (ms_span_is_text(report->mode, "diff")) {
    diff_text(arena, report, markdown, &b);
  } else {
    project_text(arena, report, markdown, &b);
  }
  MsSpan done = ms_strbuild_span(&b);
  while (done.len > 0 && done.ptr[done.len - 1] == '\n') {
    done.len--;
  }
  ms_strbuild_append(out, done);
  ms_strbuild_append_text(out, "\n");
  ms_strbuild_free(&b);
}
