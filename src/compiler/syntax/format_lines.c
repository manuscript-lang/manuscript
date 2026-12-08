/* syntax/format_lines.c: import grouping, comment reflow, token spacing and suite header alignment. */
#include "base/sort.h"
#include "compiler/syntax/format_internal.h"

/* ---- imports ---- */

/* Import section of a module path: public standard library, standard-library internals, then
 * everything else. `path` includes its opening quote. */
int fmt_import_section(MsSpan path) {
  if (fmt_starts(path, "\"@std/internal/")) {
    return 1;
  }
  return fmt_starts(path, "\"@std/") ? 0 : 2;
}

typedef struct ImportClause {
  MsSpan *names;
  size_t nnames;
  MsSpan path;
} ImportClause;
MS_LIST_DEFINE(ClauseList, clause_list, ImportClause)

typedef struct ImportStatement {
  size_t lo, hi;
  ImportClause *clauses;
  size_t nclauses;
  bool commented; /* a comment splits the runs around this import */
} ImportStatement;
MS_LIST_DEFINE(StatementList, statement_list, ImportStatement)

static int64_t str_order(uint8_t *env, const uint8_t *a, const uint8_t *b) {
  (void)env;
  const MsSpan *x = (const void *)a;
  const MsSpan *y = (const void *)b;
  return ms_span_compare(*x, *y);
}

typedef struct MergedImport {
  MsSpan path;
  SpanList names;
} MergedImport;
MS_LIST_DEFINE(MergedList, merged_list, MergedImport)

static int64_t merged_order(uint8_t *env, const uint8_t *a, const uint8_t *b) {
  (void)env;
  const MergedImport *x = (const void *)a;
  const MergedImport *y = (const void *)b;
  const int sections = fmt_import_section(x->path) - fmt_import_section(y->path);
  return sections != 0 ? sections : str_order(env, (const uint8_t *)&x->path, (const uint8_t *)&y->path);
}

/* The names joined by ", ". */
static void fmt_put_joined(MsStrBuild *out, const MsSpan *names, size_t count) {
  for (size_t i = 0; i < count; i++) {
    if (i > 0) {
      ms_strbuild_append_text(out, ", ");
    }
    fmt_put(out, names[i]);
  }
}

static MsSpan fmt_render_imports(Fmt *f, MergedImport *merged, size_t count) {
  MsStrBuild out = {0};
  if (count == 1) {
    const MsSpan *names = merged[0].names.ptr;
    const size_t n = merged[0].names.len;
    MsStrBuild flat = {0};
    ms_strbuild_append_text(&flat, "import ");
    fmt_put_joined(&flat, names, n);
    ms_strbuild_append_text(&flat, " from ");
    fmt_put(&flat, merged[0].path);
    if (fmt_chars(fmt_tail(&flat, 0)) <= FMT_WIDTH) {
      return fmt_take(f, &flat);
    }
    ms_strbuild_free(&flat);
    ms_strbuild_append_text(&out, "import (\n");
    for (size_t i = 0; i < n; i++) {
      ms_strbuild_append_text(&out, "    ");
      fmt_put(&out, names[i]);
      ms_strbuild_append_text(&out, ",\n");
    }
    ms_strbuild_append_text(&out, ") from ");
    fmt_put(&out, merged[0].path);
    return fmt_take(f, &out);
  }
  ms_strbuild_append_text(&out, "import (\n");
  for (size_t k = 0; k < count; k++) {
    const MsSpan *names = merged[k].names.ptr;
    const size_t n = merged[k].names.len;
    MsStrBuild flat = {0};
    ms_strbuild_append_text(&flat, "    ");
    fmt_put_joined(&flat, names, n);
    ms_strbuild_append_text(&flat, " from ");
    fmt_put(&flat, merged[k].path);
    ms_strbuild_append_byte(&flat, (uint8_t)(','));
    if (fmt_chars(fmt_tail(&flat, 0)) <= FMT_WIDTH) {
      fmt_put(&out, fmt_tail(&flat, 0));
      ms_strbuild_append_byte(&out, (uint8_t)('\n'));
      ms_strbuild_free(&flat);
      continue;
    }
    ms_strbuild_free(&flat);
    // A clause too wide for a line puts one name on each line.
    for (size_t i = 0; i < n; i++) {
      ms_strbuild_append_text(&out, "    ");
      fmt_put(&out, names[i]);
      if (i + 1 == n) {
        ms_strbuild_append_text(&out, " from ");
        fmt_put(&out, merged[k].path);
      }
      ms_strbuild_append_text(&out, ",\n");
    }
  }
  ms_strbuild_append_byte(&out, (uint8_t)(')'));
  return fmt_take(f, &out);
}

/* The clauses of the import statement that starts at tokens[first] and ends before tokens[end]. */
static ImportStatement fmt_read_import(Fmt *f, MsSpan source, const MsToken *tokens, size_t ntokens,
                                       size_t first, size_t end) {
  ImportStatement stmt = {.lo = tokens[first].lo, .hi = tokens[end - 1].hi};
  SpanList names = {0};
  ClauseList clauses = {0};
  for (size_t at = first + 1; at < end; at++) {
    const MsToken *t = &tokens[at];
    const bool clause_end = t->kind == MS_T_Name && fmt_is(fmt_token_text(source, t), "from") &&
                            at + 1 < ntokens && tokens[at + 1].kind == MS_T_String;
    if (clause_end) {
      ImportClause clause = {.nnames = names.len, .path = fmt_token_text(source, &tokens[at + 1])};
      clause.names = MS_ARENA_NEW_ARRAY(f->arena, MsSpan, clause.nnames);
      if (clause.nnames != 0) {
        memcpy(clause.names, names.ptr, clause.nnames * sizeof(MsSpan));
      }
      clause_list_push(&clauses, clause);
      names.len = 0;
      at++;
    } else if (t->kind == MS_T_Name && at + 2 < end && tokens[at + 1].kind == MS_T_Name &&
               fmt_is(fmt_token_text(source, &tokens[at + 1]), "as")) {
      // `name as local` is one binding, spaced singly.
      MsStrBuild alias = {0};
      fmt_put(&alias, fmt_token_text(source, t));
      ms_strbuild_append_text(&alias, " as ");
      fmt_put(&alias, fmt_token_text(source, &tokens[at + 2]));
      span_list_push(&names, fmt_take(f, &alias));
      at += 2;
    } else if (t->kind == MS_T_Name) {
      span_list_push(&names, fmt_token_text(source, t));
    }
  }
  span_list_free(&names);
  stmt.nclauses = clauses.len;
  stmt.clauses = MS_ARENA_NEW_ARRAY(f->arena, ImportClause, stmt.nclauses);
  if (stmt.nclauses != 0) {
    memcpy(stmt.clauses, clauses.ptr, stmt.nclauses * sizeof(ImportClause));
  }
  clause_list_free(&clauses);
  stmt.commented = fmt_contains(fmt_slice(source, stmt.lo, stmt.hi), "//");
  return stmt;
}

/* Every top-level import statement, in source order. */
static void fmt_collect_imports(Fmt *f, MsSpan source, const MsToken *tokens, size_t ntokens,
                                StatementList *statements) {
  size_t i = 0;
  while (i < ntokens) {
    if (tokens[i].kind != MS_T_Import) {
      i++;
      continue;
    }
    size_t end = i + 1;
    while (end < ntokens && !fmt_layout_token((MsTok)tokens[end].kind)) {
      end++;
    }
    statement_list_push(statements, fmt_read_import(f, source, tokens, ntokens, i, end));
    i = end;
  }
}

/* The merged import clause for `path`, added when new. */
static MergedImport *fmt_merged_for(MergedList *merged_buf, MsSpan path) {
  MergedImport *merged = merged_buf->ptr;
  const size_t nmerged = merged_buf->len;
  for (size_t m = 0; m < nmerged; m++) {
    if (fmt_eq(merged[m].path, path)) {
      return &merged[m];
    }
  }
  merged_list_push(merged_buf, ((MergedImport){.path = path}));
  return merged_list_last(merged_buf);
}

/* Sorts the names of a clause and drops duplicates. */
static void fmt_sort_names(SpanList *names) {
  MsSpan *items = names->ptr;
  const size_t n = names->len;
  if (n <= 1) {
    return;
  }
  ms_sort((uint8_t *)items, n, sizeof *items, str_order, NULL);
  size_t kept = 1;
  for (size_t j = 1; j < n; j++) {
    if (!fmt_eq(items[j], items[kept - 1])) {
      items[kept++] = items[j];
    }
  }
  names->len = kept;
}

/* The canonical text of the imports in list[from, to). */
static MsSpan fmt_render_run(Fmt *f, const ImportStatement *list, size_t from, size_t to) {
  MergedList merged_buf = {0};
  for (size_t s = from; s < to; s++) {
    for (size_t c = 0; c < list[s].nclauses; c++) {
      const ImportClause *clause = &list[s].clauses[c];
      MergedImport *target = fmt_merged_for(&merged_buf, clause->path);
      for (size_t n = 0; n < clause->nnames; n++) {
        span_list_push(&target->names, clause->names[n]);
      }
    }
  }
  MergedImport *merged = merged_buf.ptr;
  const size_t nmerged = merged_buf.len;
  for (size_t m = 0; m < nmerged; m++) {
    fmt_sort_names(&merged[m].names);
  }
  if (nmerged > 1) {
    ms_sort((uint8_t *)merged, nmerged, sizeof *merged, merged_order, NULL);
  }
  const MsSpan rendered = fmt_render_imports(f, merged, nmerged);
  for (size_t m = 0; m < nmerged; m++) {
    span_list_free(&merged[m].names);
  }
  merged_list_free(&merged_buf);
  return rendered;
}

/* The end of the run of imports that starts at list[from]: nothing but whitespace between them. */
static size_t fmt_import_run_end(MsSpan source, const ImportStatement *list, size_t count, size_t from) {
  size_t run = from + 1;
  while (run < count && fmt_is_blank(fmt_slice(source, list[run - 1].hi, list[run].lo))) {
    run++;
  }
  return run;
}

/* Rewrites each run of adjacent top-level imports (nothing but whitespace between them) into one
 * canonical form: clauses merged per module, names sorted, clauses ordered by section (standard
 * library, internals, other) and path, with a blank line between sections. A single clause that
 * fits on a line is a bare `import names from "path"`; anything else is a grouped `import (...)`
 * with one `names from "path"` clause per line. An import with a comment, inside or after it,
 * stays as written. False when nothing changes. */
bool fmt_group_imports(Fmt *f, MsSpan source, const MsToken *tokens, size_t ntokens, MsSpan *out) {
  StatementList statements = {0};
  fmt_collect_imports(f, source, tokens, ntokens, &statements);
  const ImportStatement *list = statements.ptr;
  const size_t count = statements.len;
  MsStrBuild result = {0};
  size_t copied = 0;
  bool changed = false;
  for (size_t k = 0; k < count;) {
    const size_t first = k;
    const size_t run = fmt_import_run_end(source, list, count, first);
    k = run;
    bool commented = false;
    for (size_t s = first; s < run; s++) {
      commented = commented || list[s].commented;
    }
    if (commented) {
      continue;
    }
    const size_t start = list[first].lo;
    const size_t end = list[run - 1].hi;
    const MsSpan rendered = fmt_render_run(f, list, first, run);
    if (!fmt_eq(fmt_slice(source, start, end), rendered)) {
      fmt_put(&result, fmt_slice(source, copied, start));
      fmt_put(&result, rendered);
      copied = end;
      changed = true;
    }
  }
  statement_list_free(&statements);
  if (!changed) {
    ms_strbuild_free(&result);
    return false;
  }
  fmt_put(&result, fmt_slice(source, copied, source.len));
  *out = fmt_take(f, &result);
  return true;
}

/* A bare import list wider than the line wraps into the parenthesized form, one name per line with
 * a trailing comma. Parenthesized imports keep the author's layout, so a second pass leaves the
 * wrapped form unchanged. */
bool fmt_wrap_import(Fmt *f, const MsToken *parts, size_t nparts, MsSpan flat, MsSpan source, MsSpan *out) {
  if (nparts < 2 || parts[0].kind != MS_T_Import || parts[1].kind == MS_T_LParen ||
      fmt_chars(flat) <= FMT_WIDTH) {
    return false;
  }
  // `from` is also a valid imported name, so the clause boundary is the token just before the
  // path, not the first token spelled `from`.
  size_t path = 0;
  while (path < nparts && parts[path].kind != MS_T_String) {
    path++;
  }
  if (path == nparts || path == 0) {
    return false;
  }
  const size_t from = path - 1;
  if (from == 0 || !fmt_is(fmt_token_text(source, &parts[from]), "from") || from + 1 >= nparts) {
    return false;
  }
  MsStrBuild text = {0};
  const size_t indent = parts[0].pos.column - 1;
  fmt_spaces(&text, indent);
  ms_strbuild_append_text(&text, "import (\n");
  for (size_t i = 1; i < from; i++) {
    if (parts[i].kind == MS_T_Name) {
      fmt_spaces(&text, indent + 4);
      fmt_put(&text, fmt_token_text(source, &parts[i]));
      ms_strbuild_append_text(&text, ",\n");
    }
  }
  fmt_spaces(&text, indent);
  ms_strbuild_append_text(&text, ") from ");
  fmt_put(&text, fmt_token_text(source, &parts[from + 1]));
  *out = fmt_take(f, &text);
  return true;
}

/* ---- comment reflow ---- */

static bool fmt_next_word(MsSpan s, size_t *at, MsSpan *word) {
  size_t start = *at;
  while (start < s.len) {
    uint32_t scalar;
    const size_t width = fmt_scalar_at(s, start, &scalar);
    if (!ms_utf8_is_space(scalar)) {
      break;
    }
    start += width;
  }
  size_t end = start;
  while (end < s.len) {
    uint32_t scalar;
    const size_t width = fmt_scalar_at(s, end, &scalar);
    if (ms_utf8_is_space(scalar)) {
      break;
    }
    end += width;
  }
  *at = end;
  if (end == start) {
    return false;
  }
  *word = fmt_slice(s, start, end);
  return true;
}

/* `key: value` lines such as `conform:`, `ms:`, `manuscript:`, `expect-debug:` are data read by
 * tools, so they are never reflowed. */
static bool fmt_directive_key(MsSpan body) {
  size_t at = 0;
  MsSpan word;
  if (!fmt_next_word(body, &at, &word)) {
    return false;
  }
  const size_t colon = fmt_find_byte(word, ':');
  if (colon == FMT_NONE || colon == 0) {
    return false;
  }
  for (size_t i = 0; i < colon; i++) {
    const char c = (char)word.ptr[i];
    if (!((c >= 'a' && c <= 'z') || c == '-' || c == '_' || c == '.')) {
      return false;
    }
  }
  return true;
}

/* The text of a plain prose comment line (`// text`), or false for anything a reflow must leave
 * alone: code, an empty comment, indented or list or table text, a code fence, tool metadata, or a
 * block-comment placeholder. */
static bool fmt_prose_comment(MsSpan line, MsSpan *body_out) {
  const MsSpan trimmed = fmt_trim_start_set(line, " ");
  if (!fmt_starts(trimmed, "// ")) {
    return false;
  }
  const MsSpan body = fmt_slice(trimmed, 3, trimmed.len);
  if (body.len == 0) {
    return false;
  }
  uint32_t first;
  (void)fmt_scalar_at(body, 0, &first);
  const bool listed = first == '-' || first == '*' || first == '|' || first == '`' || first == '#' ||
                      first == '<' || first == '>' || (first >= 0xE000 && first <= 0xF8FF);
  bool numbered = false;
  const size_t dot = fmt_find(body, ms_span_of_text(". "));
  if (dot != FMT_NONE) {
    numbered = true;
    for (size_t i = 0; i < dot; i++) {
      numbered = numbered && body.ptr[i] >= '0' && body.ptr[i] <= '9';
    }
  }
  if (ms_utf8_is_space(first) || listed || fmt_directive_key(body) || numbered) {
    return false;
  }
  *body_out = body;
  return true;
}

/* Splits comment text into words, keeping a short backtick span whole so code is not broken
 * across lines. The words are appended to `words`. */
static void fmt_comment_words(Fmt *f, MsSpan text, SpanList *words) {
  bool open = false;
  size_t at = 0;
  MsSpan word;
  while (fmt_next_word(text, &at, &word)) {
    size_t ticks = 0;
    for (size_t i = 0; i < word.len; i++) {
      ticks += word.ptr[i] == '`';
    }
    const size_t nwords = words->len;
    if (nwords > 0 && open && fmt_chars(words->ptr[nwords - 1]) < 60) {
      MsSpan *last = &words->ptr[nwords - 1];
      *last = ms_message_format(f->arena, "%S %S", *last, word);
    } else {
      span_list_push(words, word);
    }
    if (ticks % 2 == 1) {
      open = !open;
    }
  }
}

static void fmt_push_prefixed_line(Fmt *f, MsSpan prefix, const MsStrBuild *row, SpanList *out) {
  MsStrBuild line = {0};
  fmt_put(&line, prefix);
  fmt_put(&line, fmt_tail(row, 0));
  span_list_push(out, fmt_take(f, &line));
}

/* Refills the `count` lines of one wide prose comment paragraph at `indent`, whose first line's text is
 * `first`, appending the wrapped lines. */
static void fmt_refill_paragraph(Fmt *f, const MsSpan *lines, size_t count, size_t indent, MsSpan first,
                                 SpanList *out) {
  MsStrBuild prefix_buf = {0};
  fmt_spaces(&prefix_buf, indent);
  ms_strbuild_append_text(&prefix_buf, "// ");
  const MsSpan prefix = fmt_take(f, &prefix_buf);
  const size_t prefix_chars = fmt_chars(prefix);
  const size_t room = FMT_WIDTH > prefix_chars ? FMT_WIDTH - prefix_chars : 0;
  SpanList words = {0};
  fmt_comment_words(f, first, &words);
  for (size_t k = 1; k < count; k++) {
    MsSpan text;
    if (fmt_prose_comment(lines[k], &text)) {
      fmt_comment_words(f, text, &words);
    }
  }
  MsStrBuild row = {0};
  const MsSpan *list = words.ptr;
  for (size_t w = 0; w < words.len; w++) {
    const size_t width = fmt_chars(fmt_tail(&row, 0)) + (ms_strbuild_length(&row) != 0) + fmt_chars(list[w]);
    if (ms_strbuild_length(&row) != 0 && width > room) {
      fmt_push_prefixed_line(f, prefix, &row, out);
      ms_strbuild_clear(&row);
    }
    if (ms_strbuild_length(&row) != 0) {
      ms_strbuild_append_byte(&row, (uint8_t)(' '));
    }
    fmt_put(&row, list[w]);
  }
  fmt_push_prefixed_line(f, prefix, &row, out);
  ms_strbuild_free(&row);
  span_list_free(&words);
}

/* Rewraps each paragraph of consecutive prose `//` lines that has a line wider than the formatter
 * width, filling lines greedily up to the width. Paragraphs that already fit, and everything that
 * is not plain prose, are unchanged. */
void fmt_wrap_comments(Fmt *f, const MsSpan *lines, size_t count, SpanList *out) {
  bool fenced = false;
  size_t i = 0;
  while (i < count) {
    const MsSpan trimmed = fmt_trim_start_set(lines[i], " ");
    if (fmt_starts(trimmed, "// ```")) {
      fenced = !fenced;
    }
    MsSpan first;
    if (fenced || !fmt_prose_comment(lines[i], &first)) {
      span_list_push(out, lines[i]);
      i++;
      continue;
    }
    const size_t indent = lines[i].len - trimmed.len;
    size_t end = i + 1;
    MsSpan ignored;
    while (end < count && lines[end].len - fmt_trim_start_set(lines[end], " ").len == indent &&
           fmt_prose_comment(lines[end], &ignored)) {
      end++;
    }
    bool wide = false;
    for (size_t k = i; k < end; k++) {
      wide = wide || fmt_chars(lines[k]) > FMT_WIDTH;
    }
    if (!wide) {
      for (size_t k = i; k < end; k++) {
        span_list_push(out, lines[k]);
      }
      i = end;
      continue;
    }
    fmt_refill_paragraph(f, lines + i, end - i, indent, first, out);
    i = end;
  }
}

/* ---- spacing between tokens on a line ---- */

/* Whether the final `)` closes the parameter list of an `fn` declaration or function type, so a
 * `(` after it opens a parenthesized return type (`fn f() (fn() Int)?`) rather than calling a
 * result. Returns -1 when the matching `(` is not among `tokens` (a line that starts at the `)`). */
static int fmt_closes_parameter_list(const MsToken *tokens, size_t count) {
  int depth = 0;
  bool found = false;
  size_t at = 0;
  for (size_t index = count; index > 0; index--) {
    const MsTok kind = (MsTok)tokens[index - 1].kind;
    if (kind == MS_T_RParen) {
      depth++;
    } else if (kind == MS_T_LParen) {
      depth--;
      if (depth == 0) {
        at = index - 1;
        found = true;
        break;
      }
    }
  }
  if (!found) {
    return -1;
  }
  if (at > 0 && tokens[at - 1].kind == MS_T_RBracket) {
    depth = 0;
    while (at > 0) {
      at--;
      if (tokens[at].kind == MS_T_RBracket) {
        depth++;
      } else if (tokens[at].kind == MS_T_LBracket) {
        depth--;
        if (depth == 0) {
          break;
        }
      }
    }
  }
  const bool one_fn = at >= 1 && tokens[at - 1].kind == MS_T_Fn;
  const bool named_fn = at >= 2 && tokens[at - 1].kind == MS_T_Name && tokens[at - 2].kind == MS_T_Fn;
  return one_fn || named_fn;
}

/* Whether the `-` before tokens[at] is a sign: the first token, or after anything that does not end an operand (an
 * operator, opener, keyword such as `and`, `if` or `in`, or the `=>` of an arm or closure). */
static bool minus_is_unary(const MsToken *tokens, size_t at) {
  if (at == 1) {
    return true;
  }
  switch ((MsTok)tokens[at - 2].kind) {
  case MS_T_Name:
  case MS_T_Number:
  case MS_T_String:
  case MS_T_True:
  case MS_T_False:
  case MS_T_SelfKw:
  case MS_T_RParen:
  case MS_T_RBracket:
  case MS_T_RBrace:
  case MS_T_BlockClose:
  case MS_T_Question:
    return false;
  default:
    return true;
  }
}

bool fmt_token_space(const MsToken *tokens, size_t at) {
  const MsTok current = (MsTok)tokens[at].kind;
  const MsTok previous = (MsTok)tokens[at - 1].kind;
  if (previous == MS_T_Bang && current == MS_T_Name && tokens[at].lo == tokens[at - 1].hi) {
    return false;
  }
  if (current == MS_T_Assign && fmt_is_arith(previous) &&
      tokens[at - 1].end.offset == tokens[at].pos.offset) {
    return false; // the two tokens of a compound assignment such as +=
  }
  if (previous == MS_T_Amp && at == 1) {
    return tokens[at].lo > tokens[at - 1].hi; /* a line that starts with `&` continues an expression: `& (x - 1)` is a mask, `&x` a reference */
  }
  if (previous == MS_T_Amp && at >= 2) {
    /* `Hashable & Clonable` joins two bounds and keeps its spaces; `&T` after a name (`items &List[T]`) is a
     * reference mark and touches its type. The source spacing tells them apart. */
    return !minus_is_unary(tokens, at) &&
           (tokens[at].lo > tokens[at - 1].hi || tokens[at - 1].lo == tokens[at - 2].hi);
  }

  if (current == MS_T_DotDot || previous == MS_T_DotDot || previous == MS_T_Amp) {
    return false; // `&T`: the reference mark touches its type
  }
  switch (current) {
  case MS_T_RParen:
  case MS_T_RBracket:
  case MS_T_RBrace:
  case MS_T_Comma:
  case MS_T_Dot:
  case MS_T_Colon:
  case MS_T_Question:
  case MS_T_Bang:
    return false;
  default:
    break;
  }
  if (previous == MS_T_LParen || previous == MS_T_LBracket || previous == MS_T_LBrace ||
      previous == MS_T_Dot) {
    return false;
  }
  if (current == MS_T_LParen && (previous == MS_T_Name || previous == MS_T_RParen ||
                                 previous == MS_T_RBracket || previous == MS_T_Fn)) {
    if (previous == MS_T_Name) {
      // `limit (fn() Int)?` is a name and its parenthesized type, `limit(1)` a call: per-line spacing
      // cannot tell them apart, so the authored gap decides.
      return tokens[at].lo != tokens[at - 1].hi;
    }
    if (previous != MS_T_RParen) {
      return false;
    }
    // Per-line spacing cannot see a `(` on an earlier line; keep the authored gap.
    const int closes = fmt_closes_parameter_list(tokens, at);
    return closes < 0 ? tokens[at].lo != tokens[at - 1].hi : closes == 1;
  }
  if (previous == MS_T_RBracket && current == MS_T_Name && at >= 3 &&
      tokens[at - 3].kind == MS_T_LBracket && tokens[at - 2].kind == MS_T_Number) {
    return false; // `[N]T`: the element type touches `]`
  }
  if (current == MS_T_LBracket && (previous == MS_T_Name || previous == MS_T_SelfKw ||
                                   previous == MS_T_RBracket || previous == MS_T_RParen)) {
    if (previous == MS_T_Name) {
      // `sun_path [108]CChar` is a name and its fixed-size array type, `xs[0]` an index or
      // generic application: per-line spacing cannot tell them apart, so the authored gap decides.
      return tokens[at].lo != tokens[at - 1].hi;
    }
    return false;
  }
  if ((previous == MS_T_Minus || previous == MS_T_Tilde) && minus_is_unary(tokens, at)) {
    return false;
  }
  return true;
}

/* ---- suite headers ---- */

/* Re-indents a suite whose header spans several lines and ends on a line indented differently from
 * the statement's first line. Fills `out` with the new lines; false when nothing moves. */
bool fmt_align_suite_headers(Fmt *f, const MsSpan *lines, size_t nlines, const MsToken *tokens,
                             size_t ntokens, SpanList *out) {
  int64_t *shift = MS_ARENA_NEW_ARRAY(f->arena, int64_t, nlines + 2);
  memset(shift, 0, (nlines + 2) * sizeof *shift);
  bool changed = false;
  int64_t depth = 0;
  for (size_t i = 0; i < ntokens; i++) {
    const MsTok kind = (MsTok)tokens[i].kind;
    if (fmt_is_open(kind)) {
      depth++;
    } else if (fmt_is_close(kind)) {
      depth--;
    }
    if (kind != MS_T_BlockOpen || depth != 0 || i < 2 || i + 1 >= ntokens) {
      continue;
    }
    size_t start = i;
    // A parameter default can contain its own suite. Its layout tokens belong to the enclosing
    // group, not the start of this header.
    int groups = 0;
    while (start > 0) {
      const MsTok before = (MsTok)tokens[start - 1].kind;
      if (fmt_is_close(before)) {
        groups++;
      } else if (fmt_is_open(before)) {
        groups--;
      } else if ((before == MS_T_Newline || before == MS_T_BlockOpen || before == MS_T_BlockClose) && groups == 0) {
        break;
      }
      start--;
    }
    const uint32_t header = tokens[i].pos.line;
    const uint32_t first = tokens[start].pos.line;
    if (header == first || header > nlines ||
        fmt_indent_of(lines[header - 1]) == fmt_indent_of(lines[first - 1])) {
      continue;
    }
    size_t end = nlines;
    int nesting = 0;
    for (size_t later = i; later < ntokens; later++) {
      if (tokens[later].kind == MS_T_BlockOpen) {
        nesting++;
      } else if (tokens[later].kind == MS_T_BlockClose) {
        nesting--;
        if (nesting == 0) {
          const size_t line = tokens[later].pos.line;
          end = end < line ? end : line;
          break;
        }
      }
    }
    const int64_t delta =
        (int64_t)fmt_indent_of(lines[first - 1]) - (int64_t)fmt_indent_of(lines[header - 1]);
    for (size_t slot = header; slot <= end && slot < nlines + 2; slot++) {
      shift[slot] += delta;
    }
    changed = true;
  }
  if (!changed) {
    return false;
  }
  for (size_t index = 0; index < nlines; index++) {
    const int64_t delta = shift[index + 1];
    if (delta > 0 && !fmt_is_blank(lines[index])) {
      MsStrBuild line = {0};
      fmt_spaces(&line, (size_t)delta);
      fmt_put(&line, lines[index]);
      span_list_push(out, fmt_take(f, &line));
    } else if (delta < 0) {
      const size_t indent = fmt_indent_of(lines[index]);
      const size_t cut = (size_t)-delta < indent ? (size_t)-delta : indent;
      span_list_push(out, fmt_slice(lines[index], cut, lines[index].len));
    } else {
      span_list_push(out, lines[index]);
    }
  }
  return true;
}
