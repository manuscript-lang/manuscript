/* compiler/project/toml.c: the TOML subset of ms.toml and surgical text edits for `ms add` / `ms remove`. */
#include "compiler/project/project_internal.h"

#include "base/chars.h"
#include "base/message.h"
#include "base/strbuild.h"

/* ---- TOML subset parser ---- */

typedef struct Scanner {
  MsArena *arena;
  MsSpan text;
  size_t bom;
  size_t at;     /* offset of the line being read */
  size_t resume; /* where the next line starts; a value that spans lines moves it */
  size_t pos_offset;
  uint32_t pos_line;
  size_t pos_line_start;
  TomlDocument *document;
  int64_t open; /* the entry a `[dependencies.name]` header started, or -1 */
  MsPos error_at;
  MsSpan error_text;
} Scanner;

static MsPos position_at(Scanner *s, size_t offset) {
  if (s->pos_line == 0 || offset < s->pos_offset) {
    s->pos_offset = 0;
    s->pos_line = 1;
    s->pos_line_start = 0;
  }
  const size_t limit = offset < s->text.len ? offset : s->text.len;
  for (size_t i = s->pos_offset; i < limit; i++) {
    if (s->text.ptr[i] == '\n') {
      s->pos_line++;
      s->pos_line_start = i + 1;
    }
  }
  s->pos_offset = limit;
  return (MsPos){.offset = (uint32_t)(offset + s->bom),
                 .line = s->pos_line,
                 .column = (uint32_t)(offset - s->pos_line_start + 1)};
}

static size_t line_end_of(const Scanner *s, size_t at) {
  while (at < s->text.len && s->text.ptr[at] != '\n') {
    at++;
  }
  return at;
}

static bool fail(Scanner *s, size_t offset, const char *message) {
  MsStrBuild text = ms_strbuild_new();
  ms_strbuild_append_text(&text, "invalid ms.toml: ");
  ms_strbuild_append_text(&text, message);
  s->error_at = position_at(s, offset);
  s->error_text = ms_message_take_builder(s->arena, &text);
  return false;
}

static bool is_bare(uint8_t c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
}

static size_t skip_blank(const Scanner *s, size_t at, size_t end) {
  while (at < end && ms_ascii_is_blank(s->text.ptr[at])) {
    at++;
  }
  return at;
}

static size_t append_escape(MsStrBuild *out, MsSpan text, size_t at) {
  static const char from[] = "btnfr\"\\";
  static const char to[] = "\b\t\n\f\r\"\\";
  for (size_t i = 0; from[i] != 0; i++) {
    if (at < text.len && text.ptr[at] == (uint8_t)from[i]) {
      ms_strbuild_append_byte(out, (uint8_t)to[i]);
      return at + 1;
    }
  }
  return 0;
}

static size_t read_string(Scanner *s, size_t at, size_t end, MsSpan *value) {
  const uint8_t quote = s->text.ptr[at];
  MsStrBuild out = ms_strbuild_new();
  size_t i = at + 1;
  while (i < end && s->text.ptr[i] != quote) {
    if (quote == '"' && s->text.ptr[i] == '\\') {
      i = append_escape(&out, s->text, i + 1);
      if (i == 0) {
        ms_strbuild_free(&out);
        (void)fail(s, at, "unsupported escape in a string");
        return 0;
      }
      continue;
    }
    ms_strbuild_append_byte(&out, s->text.ptr[i++]);
  }
  if (i >= end) {
    ms_strbuild_free(&out);
    (void)fail(s, at, "unterminated string");
    return 0;
  }
  *value = ms_message_take_builder(s->arena, &out);
  return i + 1;
}

static bool read_key(Scanner *s, size_t *at, size_t end, MsSpan *key) {
  const uint8_t first = s->text.ptr[*at];
  if (first == '"' || first == '\'') {
    *at = read_string(s, *at, end, key);
    return *at != 0;
  }
  const size_t start = *at;
  while (*at < end && is_bare(s->text.ptr[*at])) {
    (*at)++;
  }
  if (*at == start) {
    return fail(s, start, "expected a key");
  }
  *key = ms_arena_copy(s->arena, ms_span_of(s->text.ptr + start, *at - start));
  return true;
}

static size_t content_end(const Scanner *s, size_t from, size_t end) {
  uint8_t quote = 0;
  size_t i = from;
  for (; i < end; i++) {
    const uint8_t c = s->text.ptr[i];
    if (quote != 0) {
      i += (quote == '"' && c == '\\') ? 1 : 0;
      quote = (c == quote) ? 0 : quote;
    } else if (c == '"' || c == '\'') {
      quote = c;
    } else if (c == '#') {
      break;
    }
  }
  while (i > from && ms_ascii_is_blank(s->text.ptr[i - 1])) {
    i--;
  }
  return i;
}

static bool only_comment(const Scanner *s, size_t at, size_t end) {
  at = skip_blank(s, at, end);
  return at == end || s->text.ptr[at] == '#';
}

static int64_t table_entry(Scanner *s, int32_t table, MsSpan key, MsPos key_at);

static bool read_dependency_header(Scanner *s, size_t at, size_t close) {
  size_t i = at + 1 + sizeof "dependencies." - 1;
  MsSpan key = {0};
  if (!read_key(s, &i, close, &key)) {
    return false;
  }
  if (i != close) {
    return fail(s, at, "unsupported table header");
  }
  int32_t table = -1;
  for (size_t t = 0; t < s->document->tables.len; t++) {
    table = ms_span_is_text(s->document->tables.ptr[t].name, "dependencies") ? (int32_t)t : table;
  }
  if (table < 0) {
    toml_table_list_push(&s->document->tables,
                         (TomlTable){.name = ms_span_of_text("dependencies"), .at = position_at(s, at)});
    table = (int32_t)s->document->tables.len - 1;
  }
  for (size_t e = 0; e < s->document->entries.len; e++) {
    if (s->document->entries.ptr[e].table == table && ms_span_equal(s->document->entries.ptr[e].key, key)) {
      return fail(s, at, "duplicate key");
    }
  }
  s->open = table_entry(s, table, key, position_at(s, at));
  return true;
}

static bool read_header(Scanner *s, size_t at, size_t end) {
  size_t close = at + 1;
  while (close < end && s->text.ptr[close] != ']') {
    close++;
  }
  if (close >= end || s->text.ptr[at + 1] == '[') {
    return fail(s, at, "unsupported table header");
  }
  if (!only_comment(s, close + 1, end)) {
    return fail(s, close + 1, "unexpected content after a table header");
  }
  const MsSpan name = ms_span_of(s->text.ptr + at + 1, close - at - 1);
  s->open = -1;
  if (ms_span_starts_with_text(name, "dependencies.")) {
    return read_dependency_header(s, at, close);
  }
  for (size_t i = 0; i < s->document->tables.len; i++) {
    if (ms_span_equal(s->document->tables.ptr[i].name, name)) {
      return fail(s, at, "duplicate key");
    }
  }
  toml_table_list_push(&s->document->tables,
                       (TomlTable){.name = ms_arena_copy(s->arena, name), .at = position_at(s, at)});
  return true;
}

static bool read_element(Scanner *s, size_t *at, uint8_t closer, TomlValue *out) {
  const size_t start = *at;
  out->at = position_at(s, start);
  const uint8_t first = s->text.ptr[start];
  if (first == '"' || first == '\'') {
    const size_t after = read_string(s, start, line_end_of(s, start), &out->text);
    if (after == 0) {
      return false;
    }
    out->is_string = true;
    *at = after;
    return true;
  }
  size_t i = start;
  int depth = 0;
  while (i < s->text.len && s->text.ptr[i] != '\n') {
    const uint8_t c = s->text.ptr[i];
    if (depth == 0 && (c == ',' || c == closer || c == '#')) {
      break;
    }
    if (c == '"' || c == '\'') {
      const size_t after = read_string(s, i, line_end_of(s, i), &out->text);
      if (after == 0) {
        return false;
      }
      i = after;
      continue;
    }
    depth += (c == '[' || c == '{') - (c == ']' || c == '}');
    i++;
  }
  size_t stop = i;
  while (stop > start && (ms_ascii_is_blank(s->text.ptr[stop - 1]) || s->text.ptr[stop - 1] == '\r')) {
    stop--;
  }
  out->text = ms_arena_copy(s->arena, ms_span_of(s->text.ptr + start, stop - start));
  *at = i;
  return true;
}

static size_t skip_space(const Scanner *s, size_t at, bool lines) {
  while (at < s->text.len) {
    const uint8_t c = s->text.ptr[at];
    if (ms_ascii_is_blank(c) || (lines && (c == '\n' || c == '\r'))) {
      at++;
    } else if (lines && c == '#') {
      at = line_end_of(s, at);
    } else {
      break;
    }
  }
  return at;
}

static bool read_array(Scanner *s, size_t at, TomlEntry *entry, size_t *after) {
  entry->kind = TOML_ARRAY;
  entry->first = s->document->values.len;
  size_t i = skip_space(s, at + 1, true);
  while (i < s->text.len && s->text.ptr[i] != ']') {
    TomlValue element = {0};
    if (!read_element(s, &i, ']', &element)) {
      return false;
    }
    toml_value_list_push(&s->document->values, element);
    entry->count++;
    i = skip_space(s, i, true);
    if (i < s->text.len && s->text.ptr[i] == ',') {
      i = skip_space(s, i + 1, true);
    } else if (i >= s->text.len || s->text.ptr[i] != ']') {
      return fail(s, i, "expected `,` or `]` in an array");
    }
  }
  if (i >= s->text.len) {
    return fail(s, at, "unterminated array");
  }
  entry->text = ms_arena_copy(s->arena, ms_span_of(s->text.ptr + at, i + 1 - at));
  *after = i + 1;
  return true;
}

static bool read_inline_table(Scanner *s, size_t at, TomlEntry *entry, size_t *after) {
  entry->kind = TOML_TABLE;
  entry->first = s->document->values.len;
  const size_t end = line_end_of(s, at);
  size_t i = skip_space(s, at + 1, false);
  while (i < end && s->text.ptr[i] != '}') {
    TomlValue field = {0};
    const size_t key_at = i;
    if (!read_key(s, &i, end, &field.key)) {
      return false;
    }
    i = skip_space(s, i, false);
    if (i >= end || s->text.ptr[i] != '=') {
      return fail(s, i, "expected `=` after a key");
    }
    i = skip_space(s, i + 1, false);
    if (i >= end || !read_element(s, &i, '}', &field)) {
      return i >= end ? fail(s, i, "expected a value") : false;
    }
    field.at = position_at(s, key_at);
    toml_value_list_push(&s->document->values, field);
    entry->count++;
    i = skip_space(s, i, false);
    if (i < end && s->text.ptr[i] == ',') {
      i = skip_space(s, i + 1, false);
    } else if (i >= end || s->text.ptr[i] != '}') {
      return fail(s, i, "expected `,` or `}` in an inline table");
    }
  }
  if (i >= end) {
    return fail(s, at, "unterminated inline table");
  }
  entry->text = ms_arena_copy(s->arena, ms_span_of(s->text.ptr + at, i + 1 - at));
  *after = i + 1;
  return true;
}

static bool read_value(Scanner *s, size_t at, size_t end, TomlEntry *entry) {
  entry->value_at = position_at(s, at);
  if (at >= end) {
    return fail(s, at, "expected a value");
  }
  const uint8_t first = s->text.ptr[at];
  size_t after = end;
  if (first == '"' || first == '\'') {
    if (at + 2 < end && s->text.ptr[at + 1] == first && s->text.ptr[at + 2] == first) {
      return fail(s, at, "multi-line strings are not supported");
    }
    after = read_string(s, at, end, &entry->text);
    if (after == 0) {
      return false;
    }
    entry->kind = TOML_STRING;
    entry->is_string = true;
  } else if (first == '[') {
    if (!read_array(s, at, entry, &after)) {
      return false;
    }
  } else if (first == '{') {
    if (!read_inline_table(s, at, entry, &after)) {
      return false;
    }
  } else {
    const size_t stop = content_end(s, at, end);
    entry->text = ms_arena_copy(s->arena, ms_span_of(s->text.ptr + at, stop - at));
    return true;
  }
  const size_t last = line_end_of(s, after);
  const size_t content = last > after && s->text.ptr[last - 1] == '\r' ? last - 1 : last;
  if (!only_comment(s, after, content)) {
    return fail(s, after, "unexpected content after a value");
  }
  s->resume = last + 1;
  return true;
}

static int64_t table_entry(Scanner *s, int32_t table, MsSpan key, MsPos key_at) {
  TomlEntryList *entries = &s->document->entries;
  for (size_t i = 0; i < entries->len; i++) {
    if (entries->ptr[i].table == table && ms_span_equal(entries->ptr[i].key, key)) {
      return entries->ptr[i].kind == TOML_TABLE ? (int64_t)i : -1;
    }
  }
  toml_entry_list_push(entries, (TomlEntry){.table = table, .key = key, .kind = TOML_TABLE, .key_at = key_at,
                                            .value_at = key_at, .first = s->document->values.len});
  return (int64_t)entries->len - 1;
}

static bool add_field(Scanner *s, int64_t index, TomlValue field) {
  TomlEntryList *entries = &s->document->entries;
  TomlValueList *values = &s->document->values;
  const size_t first = entries->ptr[index].first;
  const size_t count = entries->ptr[index].count;
  for (size_t i = 0; i < count; i++) {
    if (ms_span_equal(values->ptr[first + i].key, field.key)) {
      return fail(s, field.at.offset - s->bom, "duplicate key");
    }
  }
  if (count > 0 && first + count != values->len) {
    const size_t moved = values->len;
    for (size_t i = 0; i < count; i++) {
      toml_value_list_push(values, values->ptr[first + i]);
    }
    entries->ptr[index].first = moved;
  }
  toml_value_list_push(values, field);
  entries->ptr[index].count++;
  return true;
}

static bool read_field(Scanner *s, int64_t index, size_t at, size_t end) {
  TomlValue field = {.at = position_at(s, at)};
  if (!read_key(s, &at, end, &field.key)) {
    return false;
  }
  at = skip_blank(s, at, end);
  if (at >= end || s->text.ptr[at] != '=') {
    return fail(s, at, "expected `=` after a key");
  }
  at = skip_blank(s, at + 1, end);
  const MsPos key_at = field.at;
  if (at >= end || !read_element(s, &at, 0, &field)) {
    return at >= end ? fail(s, at, "expected a value") : false;
  }
  field.at = key_at;
  if (!only_comment(s, at, end)) {
    return fail(s, at, "unexpected content after a value");
  }
  return add_field(s, index, field);
}

static bool read_assignment(Scanner *s, size_t at, size_t end) {
  TomlEntry entry = {.table = (int32_t)s->document->tables.len - 1, .key_at = position_at(s, at)};
  if (s->open >= 0) {
    return read_field(s, s->open, at, end);
  }
  if (!read_key(s, &at, end, &entry.key)) {
    return false;
  }
  if (at < end && s->text.ptr[at] == '.') {
    const int64_t index = table_entry(s, entry.table, entry.key, entry.key_at);
    return index < 0 ? fail(s, at, "duplicate key") : read_field(s, index, at + 1, end);
  }
  at = skip_blank(s, at, end);
  if (at >= end || s->text.ptr[at] != '=') {
    return fail(s, at, "expected `=` after a key");
  }
  at = skip_blank(s, at + 1, end);
  if (!read_value(s, at, end, &entry)) {
    return false;
  }
  for (size_t i = 0; i < s->document->entries.len; i++) {
    const TomlEntry *seen = &s->document->entries.ptr[i];
    if (seen->table == entry.table && ms_span_equal(seen->key, entry.key)) {
      return fail(s, entry.key_at.offset - s->bom, "duplicate key");
    }
  }
  toml_entry_list_push(&s->document->entries, entry);
  return true;
}

static bool read_line(Scanner *s, size_t end) {
  size_t stop = end;
  if (stop > s->at && s->text.ptr[stop - 1] == '\r') {
    stop--;
  }
  const size_t at = skip_blank(s, s->at, stop);
  if (at == stop || s->text.ptr[at] == '#') {
    return true;
  }
  return s->text.ptr[at] == '[' ? read_header(s, at, stop) : read_assignment(s, at, stop);
}

bool toml_parse(MsArena *arena, MsSpan text, size_t bom, TomlDocument *out, MsPos *error_at,
                MsSpan *error_text) {
  Scanner s = {.arena = arena, .text = text, .bom = bom, .document = out, .open = -1};
  while (s.at <= text.len) {
    const size_t end = line_end_of(&s, s.at);
    s.resume = end + 1;
    if (!read_line(&s, end)) {
      *error_at = s.error_at;
      *error_text = s.error_text;
      return false;
    }
    s.at = s.resume;
  }
  return true;
}

void toml_free(TomlDocument *document) {
  toml_table_list_free(&document->tables);
  toml_entry_list_free(&document->entries);
  toml_value_list_free(&document->values);
}

/* ---- surgical manifest edits (`ms add` and `ms remove`) ---- */

typedef struct Lines {
  MsSpan text;
  size_t *starts;
  size_t count;
  bool crlf;
} Lines;

typedef struct Items {
  size_t header;
  size_t keys;
  size_t *bound;
  size_t *entry;
} Items;

static bool blank_or_comment(const Lines *lines, size_t line) {
  size_t at = lines->starts[line];
  const size_t end = line + 1 < lines->count ? lines->starts[line + 1] : lines->text.len;
  while (at < end && (lines->text.ptr[at] == ' ' || lines->text.ptr[at] == '\t' || lines->text.ptr[at] == '\n')) {
    at++;
  }
  return at == end || lines->text.ptr[at] == '#';
}

static size_t prefix_start(const Lines *lines, size_t line, size_t floor) {
  while (line > floor && blank_or_comment(lines, line - 1)) {
    line--;
  }
  return line;
}

static MsSpan normalized(MsArena *arena, MsSpan text, bool *crlf) {
  *crlf = false;
  MsStrBuild out = ms_strbuild_new();
  for (size_t i = 0; i < text.len; i++) {
    if (text.ptr[i] == '\r' && i + 1 < text.len && text.ptr[i + 1] == '\n') {
      *crlf = true;
      continue;
    }
    ms_strbuild_append_byte(&out, text.ptr[i]);
  }
  return ms_message_take_builder(arena, &out);
}

static void lines_split(MsArena *arena, Lines *lines) {
  size_t count = 1;
  for (size_t i = 0; i < lines->text.len; i++) {
    count += lines->text.ptr[i] == '\n' && i + 1 < lines->text.len ? 1 : 0;
  }
  lines->starts = MS_ARENA_NEW_ARRAY(arena, size_t, count);
  lines->count = lines->text.len == 0 ? 0 : count;
  size_t line = 0;
  for (size_t i = 0; i < lines->text.len; i++) {
    if (i == 0 || lines->text.ptr[i - 1] == '\n') {
      lines->starts[line++] = i;
    }
  }
}

static MsSpan restored(MsArena *arena, const MsStrBuild *edited, bool crlf) {
  if (!crlf) {
    return ms_arena_copy(arena, ms_strbuild_span(edited));
  }
  MsStrBuild out = ms_strbuild_new();
  const MsSpan text = ms_strbuild_span(edited);
  for (size_t i = 0; i < text.len; i++) {
    if (text.ptr[i] == '\n') {
      ms_strbuild_append_byte(&out, '\r');
    }
    ms_strbuild_append_byte(&out, text.ptr[i]);
  }
  return ms_message_take_builder(arena, &out);
}

static bool parse(MsArena *arena, MsSpan text, Lines *lines, TomlDocument *document, MsSpan *error) {
  lines->text = normalized(arena, ms_project_strip_bom(text, NULL), &lines->crlf);
  lines_split(arena, lines);
  MsPos at = {0};
  MsSpan message = {0};
  if (!toml_parse(arena, lines->text, 0, document, &at, &message)) {
    *error = ms_message_format(arena, "ms.toml is not valid TOML: %S", message);
    return false;
  }
  return true;
}

static int32_t find_table(const TomlDocument *document, const char *name) {
  for (size_t i = 0; i < document->tables.len; i++) {
    if (ms_span_is_text(document->tables.ptr[i].name, name)) {
      return (int32_t)i;
    }
  }
  return -1;
}

static bool table_items(MsArena *arena, const Lines *lines, const TomlDocument *document, int32_t index, Items *items) {
  *items = (Items){.header = document->tables.ptr[index].at.line - 1};
  size_t count = 0;
  for (size_t i = 0; i < document->entries.len; i++) {
    count += document->entries.ptr[i].table == index ? 1 : 0;
  }
  items->entry = MS_ARENA_NEW_ARRAY(arena, size_t, count + 1);
  items->bound = MS_ARENA_NEW_ARRAY(arena, size_t, count + 2);
  for (size_t i = 0; i < document->entries.len; i++) {
    if (document->entries.ptr[i].table == index) {
      items->entry[items->keys++] = i;
    }
  }
  size_t end = lines->count;
  if ((size_t)index + 1 < document->tables.len) {
    end = prefix_start(lines, document->tables.ptr[index + 1].at.line - 1, items->header + 1);
  } else {
    while (end > items->header + 1 && blank_or_comment(lines, end - 1)) {
      end--;
    }
  }
  items->bound[0] = prefix_start(lines, items->header, 0);
  for (size_t k = 0; k < items->keys; k++) {
    const size_t line = document->entries.ptr[items->entry[k]].key_at.line - 1;
    items->bound[k + 1] = prefix_start(lines, line, items->bound[k] + 1);
  }
  items->bound[items->keys + 1] = end;
  return true;
}

static size_t find_key(const TomlDocument *document, const Items *items, MsSpan key) {
  for (size_t k = 0; k < items->keys; k++) {
    if (ms_span_equal(document->entries.ptr[items->entry[k]].key, key)) {
      return k + 1;
    }
  }
  return 0;
}

static size_t line_offset(const Lines *lines, size_t line) {
  return line < lines->count ? lines->starts[line] : lines->text.len;
}

static void append_lines(const Lines *lines, MsStrBuild *out, size_t from, size_t to) {
  ms_strbuild_append(out, ms_span_of(lines->text.ptr + line_offset(lines, from),
                                     line_offset(lines, to) - line_offset(lines, from)));
}

static void append_quoted(MsStrBuild *out, MsSpan text) {
  ms_strbuild_append_byte(out, '"');
  for (size_t i = 0; i < text.len; i++) {
    if (text.ptr[i] == '"' || text.ptr[i] == '\\') {
      ms_strbuild_append_byte(out, '\\');
    }
    ms_strbuild_append_byte(out, text.ptr[i]);
  }
  ms_strbuild_append_byte(out, '"');
}

static void replace_lines(const Lines *lines, MsStrBuild *out, size_t from, size_t to, MsSpan with) {
  append_lines(lines, out, 0, from);
  ms_strbuild_append(out, with);
  append_lines(lines, out, to, lines->count);
}

static void insert_lines(const Lines *lines, MsStrBuild *out, size_t at, MsSpan with) {
  append_lines(lines, out, 0, at);
  const MsSpan before = ms_strbuild_span(out);
  if (before.len > 0 && before.ptr[before.len - 1] != '\n') {
    ms_strbuild_append_byte(out, '\n');
  }
  ms_strbuild_append(out, with);
  append_lines(lines, out, at, lines->count);
}

static void append_table(const Lines *lines, MsStrBuild *out, const char *name, MsSpan entry) {
  append_lines(lines, out, 0, lines->count);
  const MsSpan before = ms_strbuild_span(out);
  if (before.len > 0) {
    if (before.ptr[before.len - 1] != '\n') {
      ms_strbuild_append_byte(out, '\n');
    }
    ms_strbuild_append_byte(out, '\n');
  }
  ms_strbuild_printf(out, "[%s]\n", name);
  ms_strbuild_append(out, entry);
}

static void add_entry(MsArena *arena, const Lines *lines, const TomlDocument *document, const char *name, MsSpan entry,
                      MsStrBuild *out) {
  const int32_t index = find_table(document, name);
  Items items;
  if (index < 0 || !table_items(arena, lines, document, index, &items)) {
    append_table(lines, out, name, entry);
    return;
  }
  insert_lines(lines, out, items.bound[items.keys + 1], entry);
}

static MsSpan entry_text(MsArena *arena, MsSpan name, MsSpan value) {
  MsStrBuild line = ms_strbuild_new();
  append_quoted(&line, name);
  ms_strbuild_append_text(&line, " = ");
  ms_strbuild_append(&line, value);
  ms_strbuild_append_byte(&line, '\n');
  return ms_message_take_builder(arena, &line);
}

bool ms_edit_default_name(MsArena *arena, MsSpan url, MsSpan *name) {
  size_t end = url.len;
  while (end > 0 && url.ptr[end - 1] == '/') {
    end--;
  }
  size_t start = end;
  while (start > 0 && url.ptr[start - 1] != '/' && url.ptr[start - 1] != ':') {
    start--;
  }
  MsSpan base = ms_span_of(url.ptr + start, end - start);
  if (ms_span_ends_with_text(base, ".git")) {
    base = ms_span_of(base.ptr, base.len - 4);
  }
  if (ms_span_starts_with_text(base, "ms-")) {
    base = ms_span_of(base.ptr + 3, base.len - 3);
  }
  MsStrBuild alias = ms_strbuild_new();
  ms_strbuild_append_byte(&alias, '@');
  for (size_t i = 0; i < base.len; i++) {
    ms_strbuild_append_byte(&alias, base.ptr[i] == '-' ? '_' : base.ptr[i]);
  }
  const bool valid = manifest_valid_alias(ms_strbuild_span(&alias));
  *name = ms_arena_copy(arena, ms_strbuild_span(&alias));
  ms_strbuild_free(&alias);
  return valid;
}

static const char *kind_key(MsSourceKind kind) {
  return kind == MS_SOURCE_TAG ? "tag" : kind == MS_SOURCE_SHA ? "sha" : "version";
}

static MsSpan dependency_value(MsArena *arena, const MsDependencyEdit *dependency) {
  MsStrBuild value = ms_strbuild_new();
  ms_strbuild_append_text(&value, "{ url = ");
  append_quoted(&value, dependency->url);
  ms_strbuild_printf(&value, ", %s = ", kind_key(dependency->kind));
  append_quoted(&value, dependency->pin);
  ms_strbuild_append_text(&value, " }");
  return ms_message_take_builder(arena, &value);
}

bool ms_edit_add_dependency(MsArena *arena, MsSpan text, const MsDependencyEdit *dependency, MsSpan *out,
                            MsSpan *error) {
  Lines lines = {0};
  TomlDocument document = {0};
  if (!parse(arena, text, &lines, &document, error)) {
    return false;
  }
  const int32_t index = find_table(&document, "dependencies");
  Items items;
  if (index >= 0 && table_items(arena, &lines, &document, index, &items) &&
      find_key(&document, &items, dependency->name) != 0) {
    *error = ms_message_format(arena, "%S is already in [dependencies]; run `ms remove %S` first, or edit its entry",
                               dependency->name, dependency->name);
    toml_free(&document);
    return false;
  }
  MsStrBuild edited = ms_strbuild_new();
  add_entry(arena, &lines, &document, "dependencies",
            entry_text(arena, dependency->name, dependency_value(arena, dependency)), &edited);
  *out = restored(arena, &edited, lines.crlf);
  ms_strbuild_free(&edited);
  toml_free(&document);
  return true;
}

bool ms_edit_allow_effects(MsArena *arena, MsSpan text, MsSpan name, const MsSpan *effects, size_t count,
                           MsSpan *out, MsSpan *error) {
  Lines lines = {0};
  TomlDocument document = {0};
  if (!parse(arena, text, &lines, &document, error)) {
    return false;
  }
  MsStrBuild value = ms_strbuild_new();
  ms_strbuild_append_byte(&value, '[');
  for (size_t i = 0; i < count; i++) {
    ms_strbuild_append_text(&value, i == 0 ? "" : ", ");
    append_quoted(&value, effects[i]);
  }
  ms_strbuild_append_byte(&value, ']');
  const MsSpan entry = entry_text(arena, name, ms_strbuild_span(&value));
  ms_strbuild_free(&value);
  MsStrBuild edited = ms_strbuild_new();
  const int32_t index = find_table(&document, "effects");
  Items items;
  const size_t existing = index >= 0 && table_items(arena, &lines, &document, index, &items) ? find_key(&document, &items, name) : 0;
  if (existing != 0) {
    const size_t line = document.entries.ptr[items.entry[existing - 1]].key_at.line - 1;
    replace_lines(&lines, &edited, line, items.bound[existing + 1], entry);
  } else {
    add_entry(arena, &lines, &document, "effects", entry, &edited);
  }
  *out = restored(arena, &edited, lines.crlf);
  ms_strbuild_free(&edited);
  toml_free(&document);
  return true;
}

static bool mark_removal(MsArena *arena, const Lines *lines, const TomlDocument *document, const char *table_name,
                         MsSpan name, bool *drop) {
  const int32_t index = find_table(document, table_name);
  Items items;
  if (index < 0 || !table_items(arena, lines, document, index, &items)) {
    return false;
  }
  const size_t key = find_key(document, &items, name);
  if (key == 0) {
    return false;
  }
  const size_t from = items.keys == 1 ? items.bound[0] : items.bound[key];
  const size_t to = items.keys == 1 ? items.bound[2] : items.bound[key + 1];
  for (size_t line = from; line < to; line++) {
    drop[line] = true;
  }
  return true;
}

bool ms_edit_remove_dependency(MsArena *arena, MsSpan text, MsSpan name, MsSpan *out, MsSpan *error) {
  Lines lines = {0};
  TomlDocument document = {0};
  if (!parse(arena, text, &lines, &document, error)) {
    return false;
  }
  bool *drop = MS_ARENA_NEW_ARRAY(arena, bool, lines.count + 1);
  if (!mark_removal(arena, &lines, &document, "dependencies", name, drop)) {
    *error = ms_message_format(arena, "%S is not in [dependencies]", name);
    toml_free(&document);
    return false;
  }
  (void)mark_removal(arena, &lines, &document, "effects", name, drop);
  MsStrBuild edited = ms_strbuild_new();
  for (size_t line = 0; line < lines.count; line++) {
    if (!drop[line]) {
      append_lines(&lines, &edited, line, line + 1);
    }
  }
  *out = restored(arena, &edited, lines.crlf);
  ms_strbuild_free(&edited);
  toml_free(&document);
  return true;
}
