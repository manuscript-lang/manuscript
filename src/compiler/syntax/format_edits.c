/* syntax/format_edits.c: source-edit formatting passes (compound compaction, name grouping, block layout). */
#include "base/alloc.h"
#include "compiler/syntax/format_internal.h"
#include "compiler/syntax/walk.h"

/* ---- statement compaction ---- */

typedef struct Compact {
  Fmt *fmt;
  MsSpan source;
  EditList edits;
} Compact;

/* The text between two offsets, or false when they are reversed, past the end or inside a scalar
 * (offsets of interpolated expressions are local to their text). */
static bool compact_get(MsSpan source, size_t from, size_t to, MsSpan *out) {
  if (from > to || to > source.len) {
    return false;
  }
  const bool from_ok = from == source.len || !ms_utf8_is_continuation(source.ptr[from]);
  const bool to_ok = to == source.len || !ms_utf8_is_continuation(source.ptr[to]);
  if (!from_ok || !to_ok) {
    return false;
  }
  *out = fmt_slice(source, from, to);
  return true;
}

/* `target = target op rest` as `target op= rest`. */
static void compact_compound(Compact *c, const MsStmt *s, const MsExpr *value) {
  if (value->kind != MS_E_BINARY || value->op < MS_B_ADD || value->op > MS_B_REM) {
    return;
  }
  const char symbol = ms_binary_str((MsBinaryOp)value->op)[0];
  const size_t from = s->pos.offset;
  const size_t to = ms_expr_start(value->u.bin.right).offset;
  MsSpan head;
  if (!compact_get(c->source, from, to, &head)) {
    return;
  }
  const size_t eq = fmt_find_byte(head, '=');
  if (eq == FMT_NONE) {
    return;
  }
  const MsSpan target = fmt_trim_end(fmt_slice(head, 0, eq));
  // The head with its whitespace squeezed out must be `target=targetOP`.
  MsStrBuild squeezed = {0};
  for (size_t at = 0; at < head.len;) {
    uint32_t scalar;
    const size_t width = fmt_scalar_at(head, at, &scalar);
    if (!ms_utf8_is_space(scalar)) {
      ms_strbuild_append(&squeezed, ms_span_of(head.ptr + at, width));
    }
    at += width;
  }
  const MsSpan expected = ms_message_format(c->fmt->arena, "%S=%S%c", target, target, symbol);
  const bool matches = fmt_eq(ms_strbuild_span(&squeezed), expected);
  ms_strbuild_free(&squeezed);
  if (target.len == 0 || fmt_contains(head, "//") || !matches) {
    return;
  }
  edit_list_push(&c->edits, ((FmtEdit){from, to, ms_message_format(c->fmt->arena, "%S %c= ", target, symbol)}));
}

/* `xs[i] = xs[i] op rest` as `xs[i] op= rest`. An index store is the call of `[]=`. */
static void compact_index_compound(Compact *c, const MsStmt *s, const MsExpr *call) {
  if (call->kind != MS_E_CALL || call->u.call.callee->kind != MS_E_MEMBER || call->u.call.args.len != 2) {
    return;
  }
  const MsExpr *callee = call->u.call.callee;
  const MsExpr *index = call->u.call.args.ptr[0].value;
  const MsExpr *value = call->u.call.args.ptr[1].value;
  if (!fmt_is(ms_names_span(c->fmt->names, callee->u.member.name), MS_INDEX_SET) ||
      !ms_plain_index_target(callee->u.member.left, index) || value->kind != MS_E_BINARY) {
    return;
  }
  compact_compound(c, s, value);
}

static void compact_stmt(void *ctx, const MsStmt *s) {
  Compact *c = ctx;
  if (s->kind == MS_S_ASSIGN && !s->u.assign.has_compound) {
    compact_compound(c, s, s->u.assign.value);
  } else if (s->kind == MS_S_CALL) {
    compact_index_compound(c, s, s->u.expr);
  }
}

bool fmt_compact(Fmt *f, const MsModule *module, MsSpan source, MsSpan *out) {
  Compact c = {.fmt = f, .source = source};
  const MsVisitor visitor = {.ctx = &c, .stmt = compact_stmt};
  for (uint32_t i = 0; i < module->ndecls; i++) {
    ms_walk_decl(&visitor, module->decls[i]);
  }
  return fmt_sort_and_apply_edits(f, source, &c.edits, out);
}

/* ---- name grouping ---- */

enum { GROUP_LIMIT = 32 };

typedef struct Item {
  size_t names[GROUP_LIMIT]; /* token indices of the names */
  size_t nnames;
  size_t lo, hi;         /* source range of the whole item */
  size_t mod_lo, mod_hi; /* the `move`/`var` before the names; empty when none */
  size_t rest_lo, rest_hi; /* the type and default */
} Item;

MS_LIST_DEFINE(ItemList, item_list, Item)

typedef struct NameGrouper {
  Fmt *f;
  MsSpan text;
  const MsToken *tok;
  size_t ntok;
  EditList edits;
} NameGrouper;

static bool opens(MsTok k) {
  return fmt_is_open(k) || k == MS_T_BlockOpen;
}

static bool closes(MsTok k) {
  return fmt_is_close(k) || k == MS_T_BlockClose;
}

static bool type_start(MsTok k) {
  return k == MS_T_Name || k == MS_T_Fn || k == MS_T_LParen;
}

static bool word_is(const NameGrouper *c, size_t i, const char *word) {
  return c->tok[i].kind == MS_T_Name && fmt_eq(fmt_slice(c->text, c->tok[i].lo, c->tok[i].hi), ms_span_of_text(word));
}

/* True when the token range [a, b] reads `[move|hold|var] name[, name]* Type [= default]`; fills `item`. */
static bool read_item(const NameGrouper *c, size_t a, size_t b, Item *item) {
  *item = (Item){.lo = c->tok[a].lo, .hi = c->tok[b].hi};
  size_t i = a;
  if (b >= a + 2 && (c->tok[a].kind == MS_T_Var ||
                     ((word_is(c, a, "move") || word_is(c, a, "hold")) && c->tok[a + 1].kind == MS_T_Name &&
                      type_start((MsTok)c->tok[a + 2].kind)))) {
    item->mod_lo = c->tok[a].lo;
    item->mod_hi = c->tok[a].hi;
    i++;
  }
  while (i <= b && c->tok[i].kind == MS_T_Name && item->nnames < GROUP_LIMIT) {
    item->names[item->nnames++] = i++;
    if (i < b && c->tok[i].kind == MS_T_Comma) {
      i++;
      continue;
    }
    break;
  }
  if (item->nnames == 0 || i > b || !type_start((MsTok)c->tok[i].kind) || c->tok[i - 1].kind == MS_T_Comma) {
    return false;
  }
  item->rest_lo = c->tok[i].lo;
  item->rest_hi = c->tok[b].hi;
  return true;
}

/* Only whitespace (and, for a list, one comma) lies between two items. */
static bool gap_clean(const NameGrouper *c, size_t from, size_t to, bool list) {
  size_t commas = 0, newlines = 0;
  for (size_t i = from; i < to; i++) {
    const char ch = (char)c->text.ptr[i];
    if (ch == ',') {
      commas++;
    } else if (ch == '\n') {
      newlines++;
    } else if (ch != ' ' && ch != '\t') {
      return false;
    }
  }
  return list ? commas == 1 : commas == 0 && newlines == 1;
}

static bool same_text(const NameGrouper *c, size_t alo, size_t ahi, size_t blo, size_t bhi) {
  return fmt_eq(fmt_slice(c->text, alo, ahi), fmt_slice(c->text, blo, bhi));
}

static bool mergeable(const NameGrouper *c, const Item *a, const Item *b, bool list) {
  return a->nnames + b->nnames <= GROUP_LIMIT && gap_clean(c, a->hi, b->lo, list) &&
         same_text(c, a->rest_lo, a->rest_hi, b->rest_lo, b->rest_hi) &&
         same_text(c, a->mod_lo, a->mod_hi, b->mod_lo, b->mod_hi);
}

/* Records the edit that joins items[first..last] into one. */
static void join_run(NameGrouper *c, const Item *items, size_t first, size_t last) {
  if (last == first) {
    return;
  }
  MsStrBuild text = {0};
  if (items[first].mod_hi > items[first].mod_lo) {
    fmt_put(&text, fmt_slice(c->text, items[first].mod_lo, items[first].mod_hi));
    fmt_put(&text, ms_span_of_text(" "));
  }
  bool any = false;
  for (size_t k = first; k <= last; k++) {
    for (size_t n = 0; n < items[k].nnames; n++) {
      const MsToken *t = &c->tok[items[k].names[n]];
      fmt_put(&text, any ? ms_span_of_text(", ") : ms_span_of_text(""));
      fmt_put(&text, fmt_slice(c->text, t->lo, t->hi));
      any = true;
    }
  }
  fmt_put(&text, ms_span_of_text(" "));
  fmt_put(&text, fmt_slice(c->text, items[first].rest_lo, items[first].rest_hi));
  edit_list_push(&c->edits, ((FmtEdit){items[first].lo, items[last].hi, fmt_take(c->f, &text)}));
}

static void join_items(NameGrouper *c, const ItemList *items, bool list) {
  size_t first = 0;
  for (size_t k = 1; k <= items->len; k++) {
    if (k < items->len && mergeable(c, &items->ptr[k - 1], &items->ptr[k], list)) {
      continue;
    }
    join_run(c, items->ptr, first, k - 1);
    first = k;
  }
}

/* Adds one comma-separated segment [a, b] of a list: a lone name waits for the typed segment that follows
 * it, which then covers it. */
static void add_segment(const NameGrouper *c, ItemList *items, Item *pending, size_t a, size_t b) {
  Item item;
  if (a == b && c->tok[a].kind == MS_T_Name) {
    if (pending->nnames < GROUP_LIMIT) {
      if (pending->nnames == 0) {
        pending->lo = c->tok[a].lo;
      }
      pending->names[pending->nnames++] = a;
    }
    return;
  }
  const bool typed = read_item(c, a, b, &item);
  if (typed && pending->nnames != 0 && item.mod_hi == item.mod_lo &&
      pending->nnames + item.nnames <= GROUP_LIMIT) {
    for (size_t n = 0; n < item.nnames; n++) {
      pending->names[pending->nnames++] = item.names[n];
    }
    item.nnames = pending->nnames;
    memcpy(item.names, pending->names, item.nnames * sizeof item.names[0]);
    item.lo = pending->lo;
  } else if (typed && pending->nnames != 0) {
    pending->nnames = 0;
    return;
  }
  pending->nnames = 0;
  if (typed) {
    item_list_push(items, item);
  }
}

/* The parameter or payload list opened by the `(` at token `open`; returns the matching `)`. */
static size_t join_list(NameGrouper *c, size_t open) {
  ItemList items = {0};
  Item pending = {0};
  size_t depth = 0, seg = open + 1, i = open + 1;
  for (; i < c->ntok; i++) {
    const MsTok k = (MsTok)c->tok[i].kind;
    if (opens(k)) {
      depth++;
    } else if (closes(k) && depth > 0) {
      depth--;
    } else if ((k == MS_T_Comma && depth == 0) || (closes(k) && depth == 0)) {
      if (i > seg) {
        add_segment(c, &items, &pending, seg, i - 1);
      }
      seg = i + 1;
      if (k != MS_T_Comma) {
        break;
      }
    } else if (k == MS_T_Newline || k == MS_T_Eof) {
      break;
    }
  }
  join_items(c, &items, true);
  item_list_free(&items);
  return i;
}

/* A `{` block of statements, each a field or payload line, from token `open`; returns its `}`. */
static size_t join_block(NameGrouper *c, size_t open, bool payloads) {
  ItemList items = {0};
  size_t depth = 0, seg = open + 1, i = open + 1;
  for (; i < c->ntok; i++) {
    const MsTok k = (MsTok)c->tok[i].kind;
    if (k == MS_T_Newline && depth == 0) {
      seg = i + 1;
      continue;
    }
    if (payloads && depth == 0 && i > seg && k == MS_T_LParen && i == seg + 1 && c->tok[seg].kind == MS_T_Name &&
        c->tok[i].lo == c->tok[seg].hi) {
      i = join_list(c, i);
      continue;
    }
    if (opens(k)) {
      depth++;
      continue;
    }
    if (closes(k) && depth > 0) {
      depth--;
      continue;
    }
    if (k == MS_T_BlockClose && depth == 0) {
      break;
    }
    const bool at_line_end = i + 1 < c->ntok && (c->tok[i + 1].kind == MS_T_Newline || c->tok[i + 1].kind == MS_T_BlockClose);
    if (depth == 0 && i > seg && at_line_end && !payloads) {
      Item item;
      if (read_item(c, seg, i, &item)) {
        item_list_push(&items, item);
      }
    }
  }
  if (!payloads) {
    join_items(c, &items, false);
  }
  item_list_free(&items);
  return i;
}

static bool at_statement_start(const NameGrouper *c, size_t i) {
  if (i == 0) {
    return true;
  }
  const MsTok p = (MsTok)c->tok[i - 1].kind;
  return p == MS_T_Newline || p == MS_T_BlockOpen || p == MS_T_BlockClose || p == MS_T_Export;
}

/* The `(` of the parameters of the `fn` at token `i`, or FMT_NONE. */
static size_t params_open(const NameGrouper *c, size_t i) {
  size_t depth = 0;
  for (size_t j = i + 1; j < c->ntok; j++) {
    const MsTok k = (MsTok)c->tok[j].kind;
    if (k == MS_T_LBracket) {
      depth++;
    } else if (k == MS_T_RBracket && depth > 0) {
      depth--;
    } else if (depth == 0 && k == MS_T_LParen) {
      return j;
    } else if (depth == 0 && k != MS_T_Name && k != MS_T_Dot && k != MS_T_Var) {
      return FMT_NONE;
    }
  }
  return FMT_NONE;
}

/* The `{` that opens the body of the `type` or `enum` at token `i`, or FMT_NONE. */
static size_t body_open(const NameGrouper *c, size_t i) {
  size_t depth = 0;
  for (size_t j = i + 1; j < c->ntok; j++) {
    const MsTok k = (MsTok)c->tok[j].kind;
    if (k == MS_T_BlockOpen && depth == 0) {
      return j;
    }
    if (k == MS_T_LBracket) {
      depth++;
    } else if (k == MS_T_RBracket && depth > 0) {
      depth--;
    } else if (k == MS_T_Newline || k == MS_T_Eof || k == MS_T_Assign) {
      return FMT_NONE;
    }
  }
  return FMT_NONE;
}

bool fmt_group_names(Fmt *f, MsSpan text, const MsToken *tokens, size_t ntokens, MsSpan *out) {
  NameGrouper c = {.f = f, .text = text, .tok = tokens, .ntok = ntokens};
  for (size_t i = 0; i < ntokens; i++) {
    const MsTok k = (MsTok)tokens[i].kind;
    if (k == MS_T_Fn) {
      const size_t open = params_open(&c, i);
      if (open != FMT_NONE) {
        join_list(&c, open);
      }
    } else if ((k == MS_T_Type || k == MS_T_Enum) && at_statement_start(&c, i)) {
      const size_t open = body_open(&c, i);
      if (open != FMT_NONE) {
        join_block(&c, open, k == MS_T_Enum);
      }
    }
  }
  return fmt_sort_and_apply_edits(f, text, &c.edits, out);
}

/* ---- block layout ---- */

enum { INDENT_STEP = 4 };

typedef struct Edge {
  size_t open;  /* token index of the `{` */
  size_t close; /* token index of the matching `}` */
  size_t chain; /* the first block of this block's `else` chain */
} Edge;

MS_LIST_DEFINE(EdgeList, edge_list, Edge)

/* Pairs every block brace, and links the blocks of one `if`/`else` chain. False when braces do not balance. */
static bool pair_blocks(const MsToken *tokens, size_t ntokens, EdgeList *edges) {
  IndexList stack = {0}; /* open tokens: block opens carry their edge index in the high bit */
  size_t pending = FMT_NONE;
  size_t pending_depth = 0;
  bool ok = true;
  for (size_t i = 0; i < ntokens && ok; i++) {
    const MsTok k = (MsTok)tokens[i].kind;
    if (k == MS_T_BlockOpen) {
      Edge e = {i, 0, edges->len};
      if (pending != FMT_NONE && pending_depth == stack.len) {
        e.chain = edges->ptr[pending].chain;
        pending = FMT_NONE;
      }
      index_list_push(&stack, edges->len | ((size_t)1 << 62));
      edge_list_push(edges, e);
    } else if (fmt_is_open(k)) {
      index_list_push(&stack, i);
    } else if (k == MS_T_BlockClose) {
      if (stack.len == 0 || (stack.ptr[stack.len - 1] >> 62) == 0) {
        ok = false;
        break;
      }
      const size_t edge = stack.ptr[--stack.len] & ~((size_t)1 << 62);
      edges->ptr[edge].close = i;
      if (i + 1 < ntokens && tokens[i + 1].kind == MS_T_Else) {
        pending = edge;
        pending_depth = stack.len;
      }
    } else if (fmt_is_close(k)) {
      if (stack.len == 0 || (stack.ptr[stack.len - 1] >> 62) != 0) {
        ok = false;
        break;
      }
      stack.len--;
    }
  }
  index_list_free(&stack);
  return ok && stack.len == 0;
}

/* Moves the first statement of a multi-line block to its own line and the closing brace to the start of
 * its line. True when the text changed. */
static bool split_blocks(Fmt *f, MsSpan text, const MsToken *tokens, const EdgeList *edges, MsSpan *out) {
  const size_t n = edges->len;
  bool *chain_multi = ms_alloc_zeroed((n + 1) * sizeof(bool));
  for (size_t e = 0; e < n; e++) {
    const Edge *edge = &edges->ptr[e];
    if (tokens[edge->open].pos.line != tokens[edge->close].pos.line) {
      chain_multi[edge->chain] = true;
    }
  }
  MsStrBuild result = {0};
  size_t copied = 0;
  bool changed = false;
  for (size_t e = 0; e < n; e++) {
    const Edge *edge = &edges->ptr[e];
    if (!chain_multi[edge->chain]) {
      continue;
    }
    const MsToken *open = &tokens[edge->open];
    const MsToken *close = &tokens[edge->close];
    const size_t after = edge->open + 1;
    const bool nonempty = edge->close != after;
    const bool is_ellipsis = nonempty && tokens[after].kind == MS_T_Ellipsis && edge->close == after + 1;
    /* A `...` body or an empty block stays as written. */
    if (nonempty && !is_ellipsis && tokens[after].kind != MS_T_Newline && tokens[after].pos.line == open->pos.line &&
        open->hi >= copied) {
      fmt_put(&result, fmt_slice(text, copied, open->hi));
      ms_strbuild_append_byte(&result, '\n');
      copied = open->hi;
      changed = true;
    }
    const size_t before = edge->close - 1;
    if (nonempty && !is_ellipsis && tokens[before].kind != MS_T_Newline &&
        tokens[before].end.line == close->pos.line) {
      size_t cut = close->lo;
      while (cut > copied && text.ptr[cut - 1] == ' ') {
        cut--;
      }
      if (cut >= copied) {
        fmt_put(&result, fmt_slice(text, copied, cut));
        ms_strbuild_append_byte(&result, '\n');
        copied = close->lo;
        changed = true;
      }
    }
  }
  ms_free(chain_multi);
  if (!changed) {
    ms_strbuild_free(&result);
    return false;
  }
  fmt_put(&result, fmt_slice(text, copied, text.len));
  *out = fmt_take(f, &result);
  return true;
}

/* The indentation of every line, from block nesting: a line that starts a statement or a block closer sits at
 * its block's depth, and a continuation line keeps its distance from the statement it continues. */
static bool reindent(Fmt *f, MsSpan text, const MsToken *tokens, size_t ntokens, MsSpan *out) {
  SpanList lines = {0};
  const size_t nlines = fmt_split_lines(text, &lines);
  int64_t *want = ms_alloc_zeroed((nlines + 2) * sizeof(int64_t));
  bool *known = ms_alloc_zeroed((nlines + 2) * sizeof(bool));
  IndexList stack = {0};  /* 1 for a block, 0 for another delimiter */
  IndexList blocks = {0}; /* per open block: the line of its `{` */
  IndexList stmts = {0};  /* per block level: the line of the current statement's first line */
  size_t stmt_line = 0;
  size_t last_line = 0;
  for (size_t i = 0; i < ntokens; i++) {
    const MsToken *t = &tokens[i];
    const MsTok k = (MsTok)t->kind;
    if (fmt_layout_token(k)) {
      continue;
    }
    const size_t line = t->pos.line;
    const bool first = line != last_line;
    last_line = line;
    const bool at_block = stack.len == 0 || stack.ptr[stack.len - 1] == 1;
    if (first && line >= 1 && line <= nlines) {
      const int64_t orig = (int64_t)fmt_indent_of(lines.ptr[line - 1]);
      const bool continues = k == MS_T_Dot;
      if (at_block && !continues) {
        int64_t base = 0;
        if (blocks.len > 0) {
          const size_t opener = blocks.ptr[blocks.len - 1];
          base = known[opener] ? want[opener] : (int64_t)fmt_indent_of(lines.ptr[opener - 1]);
          base += k == MS_T_BlockClose ? 0 : INDENT_STEP;
        }
        want[line] = base;
        known[line] = true;
        stmt_line = line;
      } else {
        const size_t s = stmt_line == 0 ? line : stmt_line;
        const int64_t s_orig = (int64_t)fmt_indent_of(lines.ptr[s - 1]);
        const int64_t s_want = known[s] ? want[s] : s_orig;
        int64_t base = orig + (s_want - s_orig);
        if (continues && at_block) {
          base = s_want + INDENT_STEP;
        }
        want[line] = base < 0 ? 0 : base;
        known[line] = true;
      }
    }
    if (k == MS_T_BlockOpen) {
      index_list_push(&stack, 1);
      index_list_push(&blocks, line);
      index_list_push(&stmts, stmt_line);
      stmt_line = 0;
    } else if (fmt_is_open(k)) {
      index_list_push(&stack, 0);
    } else if (k == MS_T_BlockClose) {
      if (stack.len > 0) {
        stack.len--;
      }
      if (blocks.len > 0) {
        blocks.len--;
      }
      if (stmts.len > 0) {
        stmt_line = stmts.ptr[--stmts.len];
      }
    } else if (fmt_is_close(k) && stack.len > 0) {
      stack.len--;
    }
  }
  /* Blank lines and comment lines take the shift of the next line with tokens. */
  int64_t next_shift = 0;
  bool have_shift = false;
  int64_t *shift = ms_alloc_zeroed((nlines + 2) * sizeof(int64_t));
  for (size_t line = nlines; line >= 1; line--) {
    if (known[line]) {
      next_shift = want[line] - (int64_t)fmt_indent_of(lines.ptr[line - 1]);
      have_shift = true;
      shift[line] = next_shift;
    } else if (!fmt_is_blank(lines.ptr[line - 1]) && have_shift) {
      shift[line] = next_shift;
    }
  }
  bool changed = false;
  MsStrBuild result = {0};
  for (size_t line = 1; line <= nlines; line++) {
    const MsSpan content = lines.ptr[line - 1];
    if (fmt_is_blank(content) || shift[line] == 0) {
      fmt_put(&result, content);
    } else {
      const int64_t indent = (int64_t)fmt_indent_of(content) + shift[line];
      fmt_spaces(&result, indent < 0 ? 0 : (size_t)indent);
      fmt_put(&result, fmt_trim_start_set(content, " "));
      changed = true;
    }
    if (line < nlines) {
      ms_strbuild_append_byte(&result, '\n');
    }
  }
  ms_free(want);
  ms_free(known);
  ms_free(shift);
  index_list_free(&stack);
  index_list_free(&blocks);
  index_list_free(&stmts);
  span_list_free(&lines);
  if (!changed) {
    ms_strbuild_free(&result);
    return false;
  }
  *out = fmt_take(f, &result);
  return true;
}

bool fmt_normalize_blocks(Fmt *f, MsSpan text, const MsToken *tokens, size_t ntokens, MsSpan *out) {
  EdgeList edges = {0};
  const bool balanced = pair_blocks(tokens, ntokens, &edges);
  bool changed = false;
  if (balanced && split_blocks(f, text, tokens, &edges, out)) {
    changed = true;
  } else if (reindent(f, text, tokens, ntokens, out)) {
    changed = true;
  }
  edge_list_free(&edges);
  return changed;
}
