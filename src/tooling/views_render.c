/* Owns the generic ASCII and Mermaid renderings of a view tree in views.h. */
#include "tooling/views_private.h"

enum { USES_WIDTH = 100 };

static bool plain_external(const MsViewNode *node) {
  return node->kids.len == 0 && is(node->kind, "external");
}

/* A run of standard and built-in calls as one `uses:` line, wrapped near USES_WIDTH bytes. */
static void write_uses(const MsViewNode *const *nodes, size_t count, bool last, MsStrBuild *out, MsSpan prefix) {
  ms_strbuild_append(out, prefix);
  ms_strbuild_append_text(out, last ? "`- uses: " : "|- uses: ");
  size_t width = prefix.len + 9;
  for (size_t i = 0; i < count; i++) {
    const MsSpan label = nodes[i]->label;
    if (i > 0 && width + 2 + label.len > USES_WIDTH) {
      ms_strbuild_append_text(out, ",\n");
      ms_strbuild_append(out, prefix);
      ms_strbuild_append_text(out, last ? "         " : "|        ");
      width = prefix.len + 9;
    } else if (i > 0) {
      ms_strbuild_append_text(out, ", ");
      width += 2;
    }
    ms_strbuild_append(out, label);
    width += label.len;
  }
  ms_strbuild_append_text(out, "\n");
}

static void write_children(const MsViewNodes *kids, MsStrBuild *out, MsSpan prefix) {
  for (size_t i = 0; i < kids->len; i++) {
    size_t run = 0;
    while (i + run < kids->len && plain_external(kids->ptr[i + run])) {
      run++;
    }
    if (run > 1) {
      write_uses((const MsViewNode *const *)&kids->ptr[i], run, i + run == kids->len, out, prefix);
      i += run - 1;
      continue;
    }
    const bool last = i + 1 == kids->len;
    ms_strbuild_append(out, prefix);
    ms_strbuild_append_text(out, last ? "`- " : "|- ");
    ms_strbuild_append(out, kids->ptr[i]->label);
    ms_strbuild_append_text(out, "\n");
    MsStrBuild next = ms_strbuild_new();
    ms_strbuild_append(&next, prefix);
    ms_strbuild_append_text(&next, last ? "   " : "|  ");
    write_children(&kids->ptr[i]->kids, out, ms_strbuild_span(&next));
    ms_strbuild_free(&next);
  }
}

const char *ms_view_guide(MsSpan view) {
  static const char *const guides[][2] = {
      {"calls", "who each function calls; uses: lists standard and built-in calls"},
      {"effects", "where each function's effects come from"},
      {"errors", "functions that can fail, and where ? passes errors up"},
      {"modules", "what each module imports"},
      {"flow", "the steps of one function, in order"},
      {"scope", "where one function closes its resources, and its exits"},
      {"tasks", "the tasks one function starts, and the work each does"},
      {"world", "what the program does outside itself, and which functions do it"},
      {"overview", "modules, their effects, and how many calls cross between them"},
      {"types", "types, with the project types their fields and cases hold"},
      {"class", "types, with the project types their fields and cases hold"},
      {"ownership", "how each function takes its parameters (borrow, copy, move or var) and returns its result"},
      {"mutability", "how each function takes its parameters (borrow, copy, move or var) and returns its result"},
  };
  for (size_t i = 0; i < sizeof guides / sizeof guides[0]; i++) {
    if (is(view, guides[i][0])) {
      return guides[i][1];
    }
  }
  return NULL;
}

void ms_view_ascii(const MsViewNode *root, MsStrBuild *out) {
  ms_strbuild_append(out, root->label);
  ms_strbuild_append_text(out, "\n");
  write_children(&root->kids, out, (MsSpan){0});
}

static void escape_label(MsStrBuild *out, MsSpan label) {
  for (size_t i = 0; i < label.len; i++) {
    const uint8_t b = label.ptr[i];
    const char *t = b == '&' ? "&amp;" : b == '"' ? "&quot;" : b == '<' ? "&lt;" : b == '>' ? "&gt;" : NULL;
    if (t != NULL) {
      ms_strbuild_append_text(out, t);
    } else {
      ms_strbuild_append_byte(out, b);
    }
  }
}

static size_t mermaid_into(const MsViewNode *node, MsStrBuild *out, size_t *count) {
  const size_t id = (*count)++;
  ms_strbuild_printf(out, "    n%zu[\"", id);
  escape_label(out, node->label);
  ms_strbuild_append_text(out, "\"]\n");
  for (size_t i = 0; i < node->kids.len; i++) {
    size_t run = 0;
    while (i + run < node->kids.len && plain_external(node->kids.ptr[i + run])) {
      run++;
    }
    if (run > 1) { /* one node for a run of standard and built-in calls, as in the ASCII `uses:` line */
      const size_t uses = (*count)++;
      ms_strbuild_printf(out, "    n%zu[\"uses: ", uses);
      for (size_t k = 0; k < run; k++) {
        ms_strbuild_append_text(out, k == 0 ? "" : ", ");
        escape_label(out, node->kids.ptr[i + k]->label);
      }
      ms_strbuild_printf(out, "\"]\n    n%zu --> n%zu\n", id, uses);
      i += run - 1;
      continue;
    }
    const size_t child = mermaid_into(node->kids.ptr[i], out, count);
    ms_strbuild_printf(out, "    n%zu --> n%zu\n", id, child);
  }
  return id;
}

void ms_view_mermaid(const MsViewNode *root, MsStrBuild *out) {
  size_t count = 0;
  ms_strbuild_append_text(out, "flowchart TD\n");
  (void)mermaid_into(root, out, &count);
}
