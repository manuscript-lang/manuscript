/* cli/manifest_edit.c: the edits `ms add` and `ms remove` make to ms.toml, keeping every other line as written. */
#include "cli/manifest_edit.h"

#include "compiler/project/project_internal.h"

bool ms_edit_default_name(MsArena *arena, MsSpan url, MsSpan *name) {
  size_t end = url.len;
  while (end > 0 && url.ptr[end - 1] == '/') end--;
  size_t start = end;
  while (start > 0 && url.ptr[start - 1] != '/' && url.ptr[start - 1] != ':') start--;
  MsSpan base = ms_span_of(url.ptr + start, end - start);
  if (ms_span_ends_with_text(base, ".git")) base.len -= 4;
  if (ms_span_starts_with_text(base, "ms-")) base = ms_span_of(base.ptr + 3, base.len - 3);
  MsStrBuild alias = ms_strbuild_new();
  ms_strbuild_append_byte(&alias, '@');
  for (size_t i = 0; i < base.len; i++) ms_strbuild_append_byte(&alias, base.ptr[i] == '-' ? '_' : base.ptr[i]);
  const bool valid = ms_project_valid_alias(ms_strbuild_span(&alias));
  *name = ms_message_take_builder(arena, &alias);
  return valid;
}

typedef struct Lines { MsSpan text; size_t *starts; size_t count; bool crlf; } Lines;
typedef struct Items { size_t header, keys, *bound, *entry; } Items;

static size_t line_off(const Lines *lines, size_t line) { return line < lines->count ? lines->starts[line] : lines->text.len; }

static bool blank_or_comment(const Lines *lines, size_t line) {
  size_t at = lines->starts[line], end = line_off(lines, line + 1);
  while (at < end && (lines->text.ptr[at] == ' ' || lines->text.ptr[at] == '\t' || lines->text.ptr[at] == '\n')) at++;
  return at == end || lines->text.ptr[at] == '#';
}

static size_t prefix_start(const Lines *lines, size_t line, size_t floor) {
  while (line > floor && blank_or_comment(lines, line - 1)) line--;
  return line;
}

static bool edit_begin(MsArena *arena, MsSpan text, Lines *lines, TomlDocument *doc, MsSpan *error) {
  const MsSpan clean = ms_project_strip_bom(text, NULL);
  MsStrBuild out = ms_strbuild_new();
  for (size_t i = 0; i < clean.len; i++) {
    if (clean.ptr[i] == '\r' && i + 1 < clean.len && clean.ptr[i + 1] == '\n') lines->crlf = true;
    else ms_strbuild_append_byte(&out, clean.ptr[i]);
  }
  lines->text = ms_message_take_builder(arena, &out);
  size_t count = 1;
  for (size_t i = 0; i + 1 < lines->text.len; i++) count += lines->text.ptr[i] == '\n';
  lines->starts = MS_ARENA_NEW_ARRAY(arena, size_t, count);
  lines->count = lines->text.len == 0 ? 0 : count;
  for (size_t i = 0, line = 0; i < lines->text.len; i++) if (i == 0 || lines->text.ptr[i - 1] == '\n') lines->starts[line++] = i;
  MsPos at = {0};
  MsSpan message = {0};
  if (!ms_toml_parse(arena, lines->text, 0, doc, &at, &message)) {
    ms_toml_free(doc);
    return ms_project_fail_spanf(arena, error, "ms.toml is not valid TOML: %S", message);
  }
  return true;
}

static MsSpan edit_finish(MsArena *arena, const Lines *lines, TomlDocument *doc, MsStrBuild *edited) {
  MsSpan result = ms_strbuild_span(edited);
  if (lines->crlf) {
    MsStrBuild out = ms_strbuild_new();
    for (size_t i = 0; i < result.len; i++) {
      if (result.ptr[i] == '\n') ms_strbuild_append_byte(&out, '\r');
      ms_strbuild_append_byte(&out, result.ptr[i]);
    }
    result = ms_message_take_builder(arena, &out);
  } else {
    result = ms_arena_copy(arena, result);
  }
  ms_strbuild_free(edited);
  ms_toml_free(doc);
  return result;
}

static bool table_items(MsArena *arena, const Lines *lines, const TomlDocument *doc, const char *name, MsSpan find,
                        Items *items, size_t *found_out) {
  if (found_out != NULL) *found_out = 0;
  const int32_t index = ms_toml_find_table(doc, ms_span_of_text(name));
  if (index < 0) return false;
  *items = (Items){.header = doc->tables.ptr[index].at.line - 1,
                   .entry = MS_ARENA_NEW_ARRAY(arena, size_t, doc->entries.len + 1),
                   .bound = MS_ARENA_NEW_ARRAY(arena, size_t, doc->entries.len + 2)};
  for (size_t i = 0; i < doc->entries.len; i++) {
    if (doc->entries.ptr[i].table != index) continue;
    items->entry[items->keys++] = i;
    if (found_out != NULL && ms_span_equal(doc->entries.ptr[i].key, find)) *found_out = items->keys;
  }
  size_t end = lines->count;
  if ((size_t)index + 1 < doc->tables.len) end = prefix_start(lines, doc->tables.ptr[index + 1].at.line - 1, items->header + 1);
  else while (end > items->header + 1 && blank_or_comment(lines, end - 1)) end--;
  items->bound[0] = prefix_start(lines, items->header, 0);
  for (size_t k = 0; k < items->keys; k++) {
    items->bound[k + 1] = prefix_start(lines, doc->entries.ptr[items->entry[k]].key_at.line - 1, items->bound[k] + 1);
  }
  items->bound[items->keys + 1] = end;
  return true;
}

static void append_lines(const Lines *lines, MsStrBuild *out, size_t from, size_t to) {
  ms_strbuild_append(out, ms_span_of(lines->text.ptr + line_off(lines, from), line_off(lines, to) - line_off(lines, from)));
}

static bool is_exact_table_header(const Lines *lines, size_t line_idx, const char *name) {
  if (line_idx >= lines->count) return false;
  const size_t lo = line_off(lines, line_idx), hi = line_off(lines, line_idx + 1);
  MsSpan s = ms_span_of(lines->text.ptr + lo, hi - lo);
  while (s.len > 0 && ms_ascii_is_blank(s.ptr[0])) s = ms_span_of(s.ptr + 1, s.len - 1);
  const size_t nlen = __builtin_strlen(name);
  return s.len >= nlen + 2 && s.ptr[0] == '[' && __builtin_memcmp(s.ptr + 1, name, nlen) == 0 && s.ptr[1 + nlen] == ']';
}

static void add_entry(MsArena *arena, const Lines *lines, const TomlDocument *doc, const char *name, MsSpan entry, MsStrBuild *out) {
  Items items;
  const bool exists = table_items(arena, lines, doc, name, (MsSpan){0}, &items, NULL);
  const bool has_header = exists && is_exact_table_header(lines, items.header, name);
  size_t at = lines->count;
  if (has_header) {
    at = items.bound[items.keys + 1];
    for (size_t k = 0; k < items.keys; k++) {
      if (doc->entries.ptr[items.entry[k]].kind == TOML_TABLE && items.bound[k + 1] < at) {
        at = items.bound[k + 1];
        break;
      }
    }
  } else if (exists) {
    at = items.bound[0];
  }
  append_lines(lines, out, 0, at);
  const MsSpan before = ms_strbuild_span(out);
  if (before.len > 0 && before.ptr[before.len - 1] != '\n') ms_strbuild_append_byte(out, '\n');
  if (!has_header) {
    if (before.len > 0) ms_strbuild_append_byte(out, '\n');
    ms_strbuild_printf(out, "[%s]\n", name);
  }
  ms_strbuild_append(out, entry);
  if (exists && !has_header) ms_strbuild_append_byte(out, '\n');
  if (exists) append_lines(lines, out, at, lines->count);
}

bool ms_edit_add_dependency(MsArena *arena, MsSpan text, const MsDependencyEdit *dependency, MsSpan *out, MsSpan *error) {
  Lines lines = {0};
  TomlDocument doc = {0};
  if (!edit_begin(arena, text, &lines, &doc, error)) return false;
  Items items;
  size_t found = 0;
  if (table_items(arena, &lines, &doc, "dependencies", dependency->name, &items, &found) && found != 0) {
    ms_toml_free(&doc);
    return ms_project_fail_spanf(arena, error, "%S is already in [dependencies]; run `ms remove %S` first, or edit its entry",
                                 dependency->name, dependency->name);
  }
  const char *kk = dependency->kind == MS_SOURCE_TAG ? "tag" : dependency->kind == MS_SOURCE_SHA ? "sha" : "version";
  const MsSpan entry = ms_message_format(arena, "%S = { url = %S, %s = %S }\n", ms_project_quote(arena, dependency->name),
                                         ms_project_quote(arena, dependency->url), kk, ms_project_quote(arena, dependency->pin));
  MsStrBuild edited = ms_strbuild_new();
  add_entry(arena, &lines, &doc, "dependencies", entry, &edited);
  *out = edit_finish(arena, &lines, &doc, &edited);
  return true;
}

bool ms_edit_allow_effects(MsArena *arena, MsSpan text, MsSpan name, const MsSpan *effects, size_t count, MsSpan *out, MsSpan *error) {
  Lines lines = {0};
  TomlDocument doc = {0};
  if (!edit_begin(arena, text, &lines, &doc, error)) return false;
  const MsSpan entry = ms_message_format(arena, "%S = [%S]\n", ms_project_quote(arena, name),
                                         ms_project_join_spans(arena, effects, count, ", ", true));
  MsStrBuild edited = ms_strbuild_new();
  Items items;
  size_t existing = 0;
  (void)table_items(arena, &lines, &doc, "effects", name, &items, &existing);
  if (existing != 0) {
    append_lines(&lines, &edited, 0, doc.entries.ptr[items.entry[existing - 1]].key_at.line - 1);
    ms_strbuild_append(&edited, entry);
    append_lines(&lines, &edited, items.bound[existing + 1], lines.count);
  } else {
    add_entry(arena, &lines, &doc, "effects", entry, &edited);
  }
  *out = edit_finish(arena, &lines, &doc, &edited);
  return true;
}

static bool is_table_header_line(const Lines *lines, size_t line_idx) {
  if (line_idx >= lines->count) return false;
  const size_t lo = line_off(lines, line_idx), hi = line_off(lines, line_idx + 1);
  MsSpan s = ms_span_of(lines->text.ptr + lo, hi - lo);
  while (s.len > 0 && ms_ascii_is_blank(s.ptr[0])) s = ms_span_of(s.ptr + 1, s.len - 1);
  return s.len > 0 && s.ptr[0] == '[';
}

static size_t subtable_end_line(const Lines *lines, size_t header_line) {
  size_t next = header_line + 1;
  while (next < lines->count && !is_table_header_line(lines, next)) next++;
  if (next < lines->count) return prefix_start(lines, next, header_line + 1);
  while (next > header_line + 1 && blank_or_comment(lines, next - 1)) next--;
  return next;
}

static bool mark_removal(MsArena *arena, const Lines *lines, const TomlDocument *doc, const char *table_name, MsSpan name, bool *drop) {
  Items items;
  size_t key = 0;
  if (!table_items(arena, lines, doc, table_name, name, &items, &key) || key == 0) return false;
  const TomlEntry *entry = &doc->entries.ptr[items.entry[key - 1]];
  size_t from = items.keys == 1 ? items.bound[0] : items.bound[key];
  size_t to = items.keys == 1 ? items.bound[2] : items.bound[key + 1];
  if (entry->kind == TOML_TABLE && is_table_header_line(lines, entry->key_at.line - 1)) {
    const size_t hdr = entry->key_at.line - 1;
    from = prefix_start(lines, hdr, 0);
    to = subtable_end_line(lines, hdr);
  } else if (to > items.bound[items.keys + 1]) {
    to = items.bound[items.keys + 1];
  }
  for (size_t line = from; line < to; line++) drop[line] = true;
  return true;
}

bool ms_edit_remove_dependency(MsArena *arena, MsSpan text, MsSpan name, MsSpan *out, MsSpan *error) {
  Lines lines = {0};
  TomlDocument doc = {0};
  if (!edit_begin(arena, text, &lines, &doc, error)) return false;
  bool *drop = MS_ARENA_NEW_ARRAY(arena, bool, lines.count + 1);
  if (!mark_removal(arena, &lines, &doc, "dependencies", name, drop)) {
    ms_toml_free(&doc);
    return ms_project_fail_spanf(arena, error, "%S is not in [dependencies]", name);
  }
  (void)mark_removal(arena, &lines, &doc, "effects", name, drop);
  MsStrBuild edited = ms_strbuild_new();
  for (size_t line = 0; line < lines.count; line++) if (!drop[line]) append_lines(&lines, &edited, line, line + 1);
  *out = edit_finish(arena, &lines, &doc, &edited);
  return true;
}
