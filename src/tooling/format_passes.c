/* tooling/format_passes.c: compound compaction, name grouping, block normalization, imports, comment reflow, and
 * suite header alignment. */
#include "base/alloc.h"
#include "base/sort.h"
#include "tooling/format_internal.h"
#include "compiler/syntax/parse_internal.h"
#include "compiler/syntax/walk.h"

/* ---- statement compaction ---- */

typedef struct Compact {
  Fmt *fmt;
  MsSpan source;
  EditList edits;
} Compact;

static bool compact_get(MsSpan source, size_t from, size_t to, MsSpan *out) {
  if (from > to || to > source.len || (from < source.len && ms_utf8_is_continuation(source.ptr[from])) ||
      (to < source.len && ms_utf8_is_continuation(source.ptr[to])))
    return false;
  *out = fmt_slice(source, from, to);
  return true;
}

/* `target = target op rest` as `target op= rest`. */
static void compact_compound(Compact *c, const MsStmt *s, const MsExpr *value) {
  if (value->kind != MS_E_BINARY || value->op < MS_B_ADD || value->op > MS_B_REM) return;
  const char symbol = ms_binary_str((MsBinaryOp)value->op)[0];
  const size_t from = s->pos.offset, to = ms_expr_start(value->u.bin.right).offset;
  MsSpan head;
  size_t eq = 0;
  if (!compact_get(c->source, from, to, &head) || !ms_span_find_byte(head, '=', &eq)) return;
  const MsSpan target = fmt_trim_end(fmt_slice(head, 0, eq));
  MsStrBuild squeezed = {0};
  for (size_t at = 0; at < head.len;) {
    uint32_t scalar;
    const size_t width = fmt_scalar_at(head, at, &scalar);
    if (!ms_utf8_is_space(scalar)) ms_strbuild_append(&squeezed, ms_span_of(head.ptr + at, width));
    at += width;
  }
  const MsSpan expected = ms_message_format(c->fmt->arena, "%S=%S%c", target, target, symbol);
  const bool matches = ms_span_equal(ms_strbuild_span(&squeezed), expected);
  ms_strbuild_free(&squeezed);
  if (target.len == 0 || fmt_has_text(head, "//") || !matches) return;
  edit_list_push(&c->edits,
                 ((FmtEdit){.from = from, .to = to, .text = ms_message_format(c->fmt->arena, "%S %c= ", target, symbol)}));
}

/* `xs[i] = xs[i] op rest` as `xs[i] op= rest`. */
static void compact_stmt(void *ctx, const MsStmt *s) {
  Compact *c = ctx;
  if (s->kind == MS_S_ASSIGN && !s->u.assign.has_compound &&
      (!s->u.assign.member_target || ms_plain_chain(s->u.assign.target))) {
    compact_compound(c, s, s->u.assign.value);
  } else if (s->kind == MS_S_CALL) {
    const MsExpr *call = s->u.expr;
    if (call->kind != MS_E_CALL || call->u.call.callee->kind != MS_E_MEMBER || call->u.call.args.len != 2) return;
    const MsExpr *callee = call->u.call.callee, *index = call->u.call.args.ptr[0].value,
                 *value = call->u.call.args.ptr[1].value;
    if (ms_span_is_text(ms_names_span(c->fmt->names, callee->u.member.name), MS_INDEX_SET) &&
        ms_plain_index_target(callee->u.member.left, index) &&
        index->kind != MS_E_NAME && index->kind != MS_E_MEMBER && value->kind == MS_E_BINARY)
      compact_compound(c, s, value);
  }
}

bool fmt_compact(Fmt *f, const MsModule *module, MsSpan source, MsSpan *out) {
  Compact c = {.fmt = f, .source = source};
  const MsVisitor visitor = {.ctx = &c, .stmt = compact_stmt};
  for (uint32_t i = 0; i < module->ndecls; i++) ms_walk_decl(&visitor, module->decls[i]);
  return fmt_apply_edit_list(f, source, &c.edits, false, out);
}

/* ---- name grouping ---- */

enum { GROUP_LIMIT = 32, INDENT_STEP = 4 };

typedef struct Item {
  size_t names[GROUP_LIMIT], nnames, lo, hi, mod_lo, mod_hi, rest_lo, rest_hi;
} Item;
MS_LIST_DEFINE(ItemList, item_list, Item)

typedef struct NameGrouper {
  Fmt *f;
  MsSpan text;
  const MsToken *tok;
  size_t ntok;
  EditList edits;
} NameGrouper;

static bool opens(MsTok k) { return FMT_HAS(k, MS_TF_OPEN) || k == MS_T_BlockOpen; }
static bool closes(MsTok k) { return FMT_HAS(k, MS_TF_CLOSE) || k == MS_T_BlockClose; }
static bool type_start(MsTok k) { return k == MS_T_Name || k == MS_T_Fn || k == MS_T_LParen || k == MS_T_Amp; }

static bool word_is(const NameGrouper *c, size_t i, const char *word) {
  return c->tok[i].kind == MS_T_Name && ms_span_is_text(fmt_token_text(c->text, &c->tok[i]), word);
}

static bool read_item(const NameGrouper *c, size_t a, size_t b, Item *item) {
  *item = (Item){.lo = c->tok[a].lo, .hi = c->tok[b].hi};
  size_t i = a;
  if (c->tok[a].kind == MS_T_Var && a + 1 <= b && word_is(c, a + 1, "hold")) {
    if (a + 3 > b || c->tok[a + 2].kind != MS_T_Name || !type_start((MsTok)c->tok[a + 3].kind)) return false;
    item->mod_lo = c->tok[a].lo;
    item->mod_hi = c->tok[a + 1].hi;
    i = a + 2;
  } else if (c->tok[a].kind == MS_T_Var) {
    if (a + 2 > b || c->tok[a + 1].kind != MS_T_Name || !type_start((MsTok)c->tok[a + 2].kind)) return false;
    item->mod_lo = c->tok[a].lo;
    item->mod_hi = c->tok[a].hi;
    i = a + 1;
  } else if (word_is(c, a, "hold") || word_is(c, a, "move")) {
    if (a + 2 <= b && c->tok[a + 1].kind == MS_T_Name && type_start((MsTok)c->tok[a + 2].kind)) {
      item->mod_lo = c->tok[a].lo;
      item->mod_hi = c->tok[a].hi;
      i = a + 1;
    } else if (a + 1 <= b && (c->tok[a + 1].kind == MS_T_Amp || c->tok[a + 1].kind == MS_T_Fn ||
                              c->tok[a + 1].kind == MS_T_LParen)) {
      return false;
    }
  }
  while (i <= b && c->tok[i].kind == MS_T_Name && item->nnames < GROUP_LIMIT) {
    item->names[item->nnames++] = i++;
    if (i < b && c->tok[i].kind == MS_T_Comma) {
      i++;
      continue;
    }
    break;
  }
  if (item->nnames == 0 || i > b || !type_start((MsTok)c->tok[i].kind) || c->tok[i - 1].kind == MS_T_Comma) return false;
  item->rest_lo = c->tok[i].lo;
  item->rest_hi = c->tok[b].hi;
  return true;
}

static bool gap_clean(const NameGrouper *c, size_t from, size_t to, bool list) {
  size_t commas = 0, newlines = 0;
  for (size_t i = from; i < to; i++) {
    const char ch = (char)c->text.ptr[i];
    if (ch == ',') commas++;
    else if (ch == '\n') newlines++;
    else if (ch != ' ' && ch != '\t') return false;
  }
  return list ? commas == 1 : commas == 0 && newlines == 1;
}

static bool same_slice(const NameGrouper *c, size_t alo, size_t ahi, size_t blo, size_t bhi) {
  return ms_span_equal(fmt_slice(c->text, alo, ahi), fmt_slice(c->text, blo, bhi));
}

static bool mergeable(const NameGrouper *c, const Item *a, const Item *b, bool list) {
  return a->nnames + b->nnames <= GROUP_LIMIT && gap_clean(c, a->hi, b->lo, list) &&
         same_slice(c, a->rest_lo, a->rest_hi, b->rest_lo, b->rest_hi) &&
         same_slice(c, a->mod_lo, a->mod_hi, b->mod_lo, b->mod_hi);
}

static void join_items(NameGrouper *c, const ItemList *items, bool list) {
  if (items->len == 0) return;
  size_t first = 0, total = items->ptr[0].nnames;
  for (size_t k = 1; k <= items->len; k++) {
    if (k < items->len && total + items->ptr[k].nnames <= GROUP_LIMIT &&
        mergeable(c, &items->ptr[k - 1], &items->ptr[k], list)) {
      total += items->ptr[k].nnames;
      continue;
    }
    const size_t last = k - 1;
    if (last > first) {
      const Item *it = items->ptr;
      MsStrBuild text = {0};
      if (it[first].mod_hi > it[first].mod_lo) {
        ms_strbuild_append(&text, fmt_slice(c->text, it[first].mod_lo, it[first].mod_hi));
        ms_strbuild_append_byte(&text, ' ');
      }
      bool any = false;
      for (size_t m = first; m <= last; m++)
        for (size_t n = 0; n < it[m].nnames; n++) {
          ms_strbuild_append_text(&text, any ? ", " : "");
          ms_strbuild_append(&text, fmt_token_text(c->text, &c->tok[it[m].names[n]]));
          any = true;
        }
      ms_strbuild_append_byte(&text, ' ');
      ms_strbuild_append(&text, fmt_slice(c->text, it[first].rest_lo, it[first].rest_hi));
      edit_list_push(&c->edits, ((FmtEdit){.from = it[first].lo, .to = it[last].hi, .text = fmt_take(c->f, &text)}));
    }
    first = k;
    total = k < items->len ? items->ptr[k].nnames : 0;
  }
}

static bool leading_pending_name(const NameGrouper *c, size_t a, size_t b, Item *pending) {
  if (a == b && c->tok[a].kind == MS_T_Name) {
    *pending = (Item){.lo = c->tok[a].lo, .names = {a}, .nnames = 1};
    return true;
  }
  if (b == a + 2 && c->tok[a].kind == MS_T_Var && word_is(c, a + 1, "hold") && c->tok[b].kind == MS_T_Name) {
    *pending = (Item){.lo = c->tok[a].lo, .mod_lo = c->tok[a].lo, .mod_hi = c->tok[a + 1].hi, .names = {b}, .nnames = 1};
    return true;
  }
  if (b == a + 1 && (c->tok[a].kind == MS_T_Var || word_is(c, a, "hold") || word_is(c, a, "move")) &&
      c->tok[b].kind == MS_T_Name) {
    *pending = (Item){.lo = c->tok[a].lo, .mod_lo = c->tok[a].lo, .mod_hi = c->tok[a].hi, .names = {b}, .nnames = 1};
    return true;
  }
  return false;
}

static void add_segment(const NameGrouper *c, ItemList *items, Item *pending, bool *overflow, size_t a, size_t b) {
  Item item;
  if (pending->nnames == 0 && leading_pending_name(c, a, b, pending)) return;
  if (pending->nnames != 0 && a == b && c->tok[a].kind == MS_T_Name) {
    if (pending->nnames < GROUP_LIMIT) pending->names[pending->nnames++] = a;
    else *overflow = true;
    return;
  }
  const bool typed = read_item(c, a, b, &item);
  if (typed && pending->nnames != 0 && !*overflow && item.mod_hi == item.mod_lo &&
      pending->nnames + item.nnames <= GROUP_LIMIT) {
    for (size_t n = 0; n < item.nnames; n++) pending->names[pending->nnames++] = item.names[n];
    item.nnames = pending->nnames;
    __builtin_memcpy(item.names, pending->names, item.nnames * sizeof item.names[0]);
    item.lo = pending->lo;
    item.mod_lo = pending->mod_lo;
    item.mod_hi = pending->mod_hi;
  } else if (typed && pending->nnames != 0) {
    *pending = (Item){0};
    *overflow = false;
    return;
  }
  *pending = (Item){0};
  *overflow = false;
  if (typed) item_list_push(items, item);
}

static size_t join_list(NameGrouper *c, size_t open) {
  ItemList items = {0};
  Item pending = {0};
  bool overflow = false;
  size_t depth = 0, seg = open + 1, i = open + 1;
  for (; i < c->ntok; i++) {
    const MsTok k = (MsTok)c->tok[i].kind;
    if (opens(k)) depth++;
    else if (closes(k) && depth > 0) depth--;
    else if ((k == MS_T_Comma && depth == 0) || (closes(k) && depth == 0)) {
      if (i > seg) add_segment(c, &items, &pending, &overflow, seg, i - 1);
      seg = i + 1;
      if (k != MS_T_Comma) break;
    } else if (k == MS_T_Newline || k == MS_T_Eof) {
      break;
    }
  }
  join_items(c, &items, true);
  item_list_free(&items);
  return i;
}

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
    if (opens(k)) depth++;
    else if (closes(k) && depth > 0) depth--;
    else if (k == MS_T_BlockClose && depth == 0) break;
    else if (depth == 0 && i > seg && !payloads && i + 1 < c->ntok &&
             (c->tok[i + 1].kind == MS_T_Newline || c->tok[i + 1].kind == MS_T_BlockClose)) {
      Item item;
      if (read_item(c, seg, i, &item)) item_list_push(&items, item);
    }
  }
  if (!payloads) join_items(c, &items, false);
  item_list_free(&items);
  return i;
}

static bool at_statement_start(const NameGrouper *c, size_t i) {
  if (i == 0) return true;
  const MsTok p = (MsTok)c->tok[i - 1].kind;
  return p == MS_T_Newline || p == MS_T_BlockOpen || p == MS_T_BlockClose || p == MS_T_Export;
}

static size_t find_decl_open(const NameGrouper *c, size_t i, MsTok target) {
  size_t depth = 0;
  for (size_t j = i + 1; j < c->ntok; j++) {
    const MsTok k = (MsTok)c->tok[j].kind;
    if (depth == 0 && k == target) return j;
    if (k == MS_T_LBracket) depth++;
    else if (k == MS_T_RBracket && depth > 0) depth--;
    else if (target == MS_T_LParen ? (depth == 0 && k != MS_T_Name && k != MS_T_Dot && k != MS_T_Var)
                                     : (k == MS_T_Newline || k == MS_T_Eof || k == MS_T_Assign))
      return FMT_NONE;
  }
  return FMT_NONE;
}

static bool is_anon_fn_type(const NameGrouper *c, size_t fn_i, size_t open) {
  if (fn_i > 0 && (c->tok[fn_i - 1].kind == MS_T_RParen ||
                   (c->tok[fn_i - 1].kind == MS_T_Amp && fn_i > 1 && c->tok[fn_i - 2].kind == MS_T_RParen))) {
    return true;
  }
  size_t depth = 0, i = open;
  for (; i < c->ntok; i++) {
    const MsTok k = (MsTok)c->tok[i].kind;
    if (opens(k)) depth++;
    else if (closes(k) && --depth == 0) break;
  }
  for (i++; i < c->ntok; i++) {
    const MsTok k = (MsTok)c->tok[i].kind;
    if (k == MS_T_FatArrow || k == MS_T_BlockOpen) return depth != 0;
    if (opens(k)) depth++;
    else if (closes(k)) {
      if (depth == 0) return true;
      depth--;
    } else if (depth == 0 && (k == MS_T_Comma || k == MS_T_Newline || k == MS_T_Assign || k == MS_T_Eof)) {
      return true;
    }
  }
  return true;
}

bool fmt_group_names(Fmt *f, MsSpan text, const MsToken *tokens, size_t ntokens, MsSpan *out) {
  NameGrouper c = {.f = f, .text = text, .tok = tokens, .ntok = ntokens};
  for (size_t i = 0; i < ntokens; i++) {
    const MsTok k = (MsTok)tokens[i].kind;
    if (k == MS_T_Fn) {
      const size_t open = find_decl_open(&c, i, MS_T_LParen);
      if (open != FMT_NONE && (open > i + 1 || !is_anon_fn_type(&c, i, open))) join_list(&c, open);
    } else if ((k == MS_T_Type || k == MS_T_Enum) && at_statement_start(&c, i)) {
      const size_t open = find_decl_open(&c, i, MS_T_BlockOpen);
      if (open != FMT_NONE) join_block(&c, open, k == MS_T_Enum);
    }
  }
  return fmt_apply_edit_list(f, text, &c.edits, false, out);
}

/* ---- block layout normalization ---- */

/* A one-line suite opens onto its own lines, as one that spans lines does, when its statement laid flat is wider
 * than the page: `if a(b) { c }` with the header on one line and the body inside the braces. */
static bool suite_too_wide(MsSpan text, const MsToken *tokens, size_t open, size_t close) {
  size_t start = open;
  int depth = 0;
  while (start > 0) {
    const MsTok before = (MsTok)tokens[start - 1].kind;
    if (FMT_HAS(before, MS_TF_CLOSE)) depth++;
    else if (FMT_HAS(before, MS_TF_OPEN) && --depth < 0) return false;
    else if (depth == 0 && (before == MS_T_Newline || before == MS_T_BlockOpen)) break;
    start--;
    if (depth == 0 && before == MS_T_BlockClose) break;
  }
  size_t from = tokens[start].lo;
  while (from > 0 && text.ptr[from - 1] != '\n') from--;
  MsStrBuild flat = {0};
  fmt_tokens_flat(text, tokens, start, close + 1, &flat);
  const size_t indent = fmt_indent_of(fmt_slice(text, from, tokens[start].lo));
  const bool wide = indent + fmt_chars(ms_strbuild_span(&flat)) > FMT_WIDTH;
  ms_strbuild_free(&flat);
  return wide;
}

static bool split_blocks(Fmt *f, MsSpan text, const MsToken *tokens, size_t ntokens, const size_t *pairs, MsSpan *out) {
  size_t *head = MS_ARENA_NEW_ARRAY(f->arena, size_t, ntokens + 1);
  bool *chain_multi = MS_ARENA_NEW_ARRAY(f->arena, bool, ntokens + 1);
  __builtin_memset(chain_multi, 0, (ntokens + 1) * sizeof *chain_multi);
  size_t depth = 0, pending_head = FMT_NONE, pending_depth = 0;
  for (size_t i = 0; i < ntokens; i++) {
    const MsTok k = (MsTok)tokens[i].kind;
    if (k == MS_T_BlockOpen) {
      const size_t h = pending_head != FMT_NONE && pending_depth == depth ? pending_head : i;
      if (h == pending_head) pending_head = FMT_NONE;
      head[i] = h;
      if (tokens[i].pos.line != tokens[pairs[i]].pos.line || suite_too_wide(text, tokens, i, pairs[i]))
        chain_multi[h] = true;
      depth++;
    } else if (FMT_HAS(k, MS_TF_OPEN)) {
      depth++;
    } else if (k == MS_T_BlockClose || FMT_HAS(k, MS_TF_CLOSE)) {
      depth--;
      if (k == MS_T_BlockClose && i + 1 < ntokens && tokens[i + 1].kind == MS_T_Else) {
        pending_head = head[pairs[i]];
        pending_depth = depth;
      }
    }
  }
  MsStrBuild result = {0};
  size_t copied = 0;
  bool changed = false;
  for (size_t i = 0; i < ntokens; i++) {
    if (tokens[i].kind != MS_T_BlockOpen || !chain_multi[head[i]]) continue;
    const size_t close_idx = pairs[i], after = i + 1, before = close_idx - 1;
    const MsToken *open = &tokens[i], *close = &tokens[close_idx];
    const bool nonempty = close_idx != after,
               is_ellipsis = nonempty && tokens[after].kind == MS_T_Ellipsis && close_idx == after + 1;
    if (nonempty && !is_ellipsis && tokens[after].kind != MS_T_Newline && tokens[after].pos.line == open->pos.line &&
        open->hi >= copied) {
      ms_strbuild_append(&result, fmt_slice(text, copied, open->hi));
      ms_strbuild_append_byte(&result, '\n');
      copied = open->hi;
      changed = true;
    }
    if (nonempty && !is_ellipsis && tokens[before].kind != MS_T_Newline &&
        tokens[before].end.line == close->pos.line) {
      size_t cut = close->lo;
      while (cut > copied && text.ptr[cut - 1] == ' ') cut--;
      if (cut >= copied) {
        ms_strbuild_append(&result, fmt_slice(text, copied, cut));
        ms_strbuild_append_byte(&result, '\n');
        copied = close->lo;
        changed = true;
      }
    }
  }
  if (!changed) {
    ms_strbuild_free(&result);
    return false;
  }
  ms_strbuild_append(&result, fmt_slice(text, copied, text.len));
  *out = fmt_take(f, &result);
  return true;
}

static MsSpan fmt_join_lines(Fmt *f, const MsSpan *lines, size_t count) {
  MsStrBuild out = {0};
  for (size_t i = 0; i < count; i++) {
    if (i > 0) ms_strbuild_append_byte(&out, '\n');
    ms_strbuild_append(&out, lines[i]);
  }
  return fmt_take(f, &out);
}

static bool reindent(Fmt *f, MsSpan text, const MsToken *tokens, size_t ntokens, MsSpan *out) {
  SpanList lines = {0}, shifted = {0};
  const size_t nlines = fmt_split_lines(text, &lines);
  int64_t *want = ms_alloc_zeroed((nlines + 2) * sizeof(int64_t));
  bool *known = ms_alloc_zeroed((nlines + 2) * sizeof(bool));
  IndexList stack = {0}, blocks = {0}, stmts = {0};
  size_t stmt_line = 0, last_line = 0;
  for (size_t i = 0; i < ntokens; i++) {
    const MsToken *t = &tokens[i];
    const MsTok k = (MsTok)t->kind;
    if (FMT_HAS(k, MS_TF_LAYOUT)) continue;
    const size_t line = t->pos.line;
    const bool first = line != last_line, at_block = stack.len == 0 || stack.ptr[stack.len - 1] == 1;
    last_line = line;
    if (first && line >= 1 && line <= nlines) {
      const int64_t orig = (int64_t)fmt_indent_of(lines.ptr[line - 1]);
      const bool continues = k == MS_T_Dot;
      if (at_block && !continues) {
        int64_t base = 0;
        if (blocks.len > 0) {
          const size_t opener = blocks.ptr[blocks.len - 1];
          base = (known[opener] ? want[opener] : (int64_t)fmt_indent_of(lines.ptr[opener - 1])) +
                 (k == MS_T_BlockClose ? 0 : INDENT_STEP);
        }
        want[line] = base;
        stmt_line = line;
      } else {
        const size_t s = stmt_line == 0 ? line : stmt_line;
        const int64_t s_orig = (int64_t)fmt_indent_of(lines.ptr[s - 1]), s_want = known[s] ? want[s] : s_orig;
        const int64_t base = continues && at_block ? s_want + INDENT_STEP : orig + (s_want - s_orig);
        want[line] = base < 0 ? 0 : base;
      }
      known[line] = true;
    }
    if (k == MS_T_BlockOpen) {
      index_list_push(&stack, 1);
      index_list_push(&blocks, line);
      index_list_push(&stmts, stmt_line);
      stmt_line = 0;
    } else if (FMT_HAS(k, MS_TF_OPEN)) {
      index_list_push(&stack, 0);
    } else if (k == MS_T_BlockClose) {
      stack.len -= stack.len > 0;
      blocks.len -= blocks.len > 0;
      if (stmts.len > 0) stmt_line = stmts.ptr[--stmts.len];
    } else if (FMT_HAS(k, MS_TF_CLOSE) && stack.len > 0) {
      stack.len--;
    }
  }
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
  const bool changed = fmt_apply_line_shifts(f, lines.ptr, nlines, shift, true, &shifted);
  if (changed) *out = fmt_join_lines(f, shifted.ptr, shifted.len);
  span_list_free(&shifted);
  ms_free(want);
  ms_free(known);
  ms_free(shift);
  index_list_free(&stack);
  index_list_free(&blocks);
  index_list_free(&stmts);
  span_list_free(&lines);
  return changed;
}

bool fmt_normalize_blocks(Fmt *f, MsSpan text, const MsToken *tokens, size_t ntokens, MsSpan *out) {
  size_t *pairs = MS_ARENA_NEW_ARRAY(f->arena, size_t, ntokens + 1);
  const bool balanced = fmt_match_pairs(tokens, ntokens, true, pairs);
  return (balanced && split_blocks(f, text, tokens, ntokens, pairs, out)) || reindent(f, text, tokens, ntokens, out);
}

/* ---- imports ---- */

int fmt_import_section(MsSpan path) {
  if (path.len > 0 && path.ptr[0] == '"') path = fmt_slice(path, 1, path.len);
  return ms_span_starts_with_text(path, "@std/internal/") ? 1 : ms_span_starts_with_text(path, "@std/") ? 0 : 2;
}

typedef struct ImportClause {
  MsSpan *names, path;
  size_t nnames;
  bool is_namespace;
} ImportClause;
MS_LIST_DEFINE(ClauseList, clause_list, ImportClause)

typedef struct ImportStatement {
  size_t lo, hi, nclauses;
  ImportClause *clauses;
  bool commented;
} ImportStatement;
MS_LIST_DEFINE(StatementList, statement_list, ImportStatement)

typedef struct MergedImport {
  MsSpan path;
  SpanList names;
  bool is_namespace;
} MergedImport;
MS_LIST_DEFINE(MergedList, merged_list, MergedImport)

static int64_t merged_order(uint8_t *env, const uint8_t *a, const uint8_t *b) {
  const MergedImport *x = (const MergedImport *)(const void *)a, *y = (const MergedImport *)(const void *)b;
  const int sections = fmt_import_section(x->path) - fmt_import_section(y->path);
  if (sections != 0) return sections;
  const int64_t by_path = ms_sort_compare_spans(env, (const uint8_t *)&x->path, (const uint8_t *)&y->path);
  if (by_path != 0) return by_path;
  if (x->is_namespace != y->is_namespace) return x->is_namespace ? -1 : 1;
  if (x->names.len != 0 && y->names.len != 0)
    return ms_sort_compare_spans(env, (const uint8_t *)&x->names.ptr[0], (const uint8_t *)&y->names.ptr[0]);
  return 0;
}

static void fmt_put_joined(MsStrBuild *out, const MsSpan *names, size_t count) {
  for (size_t i = 0; i < count; i++) {
    if (i > 0) ms_strbuild_append_text(out, ", ");
    ms_strbuild_append(out, names[i]);
  }
}

static void fmt_put_wrapped_names(MsStrBuild *out, size_t indent, const MsSpan *names, size_t count, MsSpan tail) {
  const size_t tail_w = tail.len != 0 ? 6 + fmt_chars(tail) + 1 : 0; /* " from <path>," */
  size_t col = 0;
  for (size_t i = 0; i < count; i++) {
    const size_t w = fmt_chars(names[i]);
    const size_t end_w = (i + 1 == count && tail.len != 0) ? tail_w : 1; /* "," or " from <path>," */
    if (col == 0) {
      fmt_spaces(out, indent);
      ms_strbuild_append(out, names[i]);
      col = indent + w;
    } else if (col + 2 + w + end_w <= FMT_WIDTH) {
      ms_strbuild_append_text(out, ", ");
      ms_strbuild_append(out, names[i]);
      col += 2 + w;
    } else {
      ms_strbuild_append_text(out, ",\n");
      fmt_spaces(out, indent);
      ms_strbuild_append(out, names[i]);
      col = indent + w;
    }
  }
  if (count != 0) {
    if (tail.len != 0) {
      ms_strbuild_append_text(out, " from ");
      ms_strbuild_append(out, tail);
    }
    ms_strbuild_append_text(out, ",\n");
  }
}

static MsSpan render_wrapped_import(Fmt *f, size_t indent, const MsSpan *names, size_t count, MsSpan path) {
  MsStrBuild out = {0};
  fmt_spaces(&out, indent);
  ms_strbuild_append_text(&out, "import (\n");
  fmt_put_wrapped_names(&out, indent + INDENT_STEP, names, count, (MsSpan){0});
  fmt_spaces(&out, indent);
  ms_strbuild_append_text(&out, ") from ");
  ms_strbuild_append(&out, path);
  return fmt_take(f, &out);
}

static MsSpan fmt_render_imports(Fmt *f, MergedImport *merged, size_t count) {
  if (count == 1) {
    const MsSpan *names = merged[0].names.ptr;
    const size_t n = merged[0].names.len;
    MsStrBuild flat = {0};
    ms_strbuild_append_text(&flat, "import ");
    fmt_put_joined(&flat, names, n);
    ms_strbuild_append_text(&flat, " from ");
    ms_strbuild_append(&flat, merged[0].path);
    if (merged[0].is_namespace || fmt_chars(fmt_tail(&flat, 0)) <= FMT_WIDTH) return fmt_take(f, &flat);
    ms_strbuild_free(&flat);
    return render_wrapped_import(f, 0, names, n, merged[0].path);
  }
  MsStrBuild out = {0};
  ms_strbuild_append_text(&out, "import (\n");
  for (size_t k = 0; k < count; k++) {
    const MsSpan *names = merged[k].names.ptr;
    const size_t n = merged[k].names.len;
    MsStrBuild flat = {0};
    ms_strbuild_append_text(&flat, "    ");
    fmt_put_joined(&flat, names, n);
    ms_strbuild_append_text(&flat, " from ");
    ms_strbuild_append(&flat, merged[k].path);
    ms_strbuild_append_byte(&flat, ',');
    if (fmt_chars(fmt_tail(&flat, 0)) <= FMT_WIDTH) {
      ms_strbuild_append(&out, fmt_tail(&flat, 0));
      ms_strbuild_append_byte(&out, '\n');
      ms_strbuild_free(&flat);
      continue;
    }
    ms_strbuild_free(&flat);
    fmt_put_wrapped_names(&out, INDENT_STEP, names, n, merged[k].path);
  }
  ms_strbuild_append_byte(&out, ')');
  return fmt_take(f, &out);
}

static ImportStatement fmt_read_import(Fmt *f, MsSpan source, const MsToken *tokens, size_t ntokens, size_t first,
                                       size_t end) {
  ImportStatement stmt = {.lo = tokens[first].lo, .hi = tokens[end - 1].hi};
  SpanList names = {0};
  ClauseList clauses = {0};
  bool is_ns = false;
  for (size_t at = first + 1; at < end; at++) {
    const MsToken *t = &tokens[at];
    if (t->kind == MS_T_Name && ms_span_is_text(fmt_token_text(source, t), "from") && at + 1 < ntokens &&
        tokens[at + 1].kind == MS_T_String) {
      ImportClause clause = {.nnames = names.len, .path = fmt_token_text(source, &tokens[at + 1]), .is_namespace = is_ns};
      clause.names = MS_ARENA_NEW_ARRAY(f->arena, MsSpan, clause.nnames);
      if (clause.nnames != 0) __builtin_memcpy(clause.names, names.ptr, clause.nnames * sizeof(MsSpan));
      clause_list_push(&clauses, clause);
      names.len = 0;
      is_ns = false;
      at++;
    } else if (t->kind == MS_T_Star && at + 2 < end && tokens[at + 1].kind == MS_T_Name &&
               ms_span_is_text(fmt_token_text(source, &tokens[at + 1]), "as") && tokens[at + 2].kind == MS_T_Name) {
      span_list_push(&names, ms_message_format(f->arena, "* as %S", fmt_token_text(source, &tokens[at + 2])));
      is_ns = true;
      at += 2;
    } else if (t->kind == MS_T_Name && at + 2 < end && tokens[at + 1].kind == MS_T_Name &&
               ms_span_is_text(fmt_token_text(source, &tokens[at + 1]), "as")) {
      span_list_push(&names, ms_message_format(f->arena, "%S as %S", fmt_token_text(source, t),
                                               fmt_token_text(source, &tokens[at + 2])));
      at += 2;
    } else if (t->kind == MS_T_Name) {
      span_list_push(&names, fmt_token_text(source, t));
    }
  }
  span_list_free(&names);
  stmt.nclauses = clauses.len;
  stmt.clauses = MS_ARENA_NEW_ARRAY(f->arena, ImportClause, stmt.nclauses);
  if (stmt.nclauses != 0) __builtin_memcpy(stmt.clauses, clauses.ptr, stmt.nclauses * sizeof(ImportClause));
  clause_list_free(&clauses);
  const MsSpan raw_stmt = fmt_slice(source, stmt.lo, stmt.hi);
  stmt.commented = fmt_has_text(raw_stmt, "//") || fmt_has_text(raw_stmt, "/*");
  return stmt;
}

static MergedImport *fmt_merged_for(MergedList *merged_buf, MsSpan path, bool is_namespace, MsSpan ns_name) {
  for (size_t m = 0; m < merged_buf->len; m++) {
    MergedImport *cur = &merged_buf->ptr[m];
    if (cur->is_namespace != is_namespace || !ms_span_equal(cur->path, path)) continue;
    if (!is_namespace || (cur->names.len != 0 && ms_span_equal(cur->names.ptr[0], ns_name))) return cur;
  }
  merged_list_push(merged_buf, ((MergedImport){.path = path, .is_namespace = is_namespace}));
  return merged_list_last(merged_buf);
}

static MsSpan fmt_render_run(Fmt *f, const ImportStatement *list, size_t from, size_t to) {
  MergedList merged_buf = {0};
  for (size_t s = from; s < to; s++)
    for (size_t c = 0; c < list[s].nclauses; c++) {
      const ImportClause *clause = &list[s].clauses[c];
      const MsSpan ns_name = clause->is_namespace && clause->nnames != 0 ? clause->names[0] : (MsSpan){0};
      MergedImport *target = fmt_merged_for(&merged_buf, clause->path, clause->is_namespace, ns_name);
      for (size_t n = 0; n < clause->nnames; n++) span_list_push(&target->names, clause->names[n]);
    }
  MergedImport *merged = merged_buf.ptr;
  const size_t nmerged = merged_buf.len;
  for (size_t m = 0; m < nmerged; m++) {
    SpanList *names = &merged[m].names;
    if (names->len > 1) {
      ms_sort((uint8_t *)names->ptr, names->len, sizeof *names->ptr, ms_sort_compare_spans, NULL);
      size_t kept = 1;
      for (size_t j = 1; j < names->len; j++)
        if (!ms_span_equal(names->ptr[j], names->ptr[kept - 1])) names->ptr[kept++] = names->ptr[j];
      names->len = kept;
    }
  }
  if (nmerged > 1) ms_sort((uint8_t *)merged, nmerged, sizeof *merged, merged_order, NULL);
  const MsSpan rendered = fmt_render_imports(f, merged, nmerged);
  for (size_t m = 0; m < nmerged; m++) span_list_free(&merged[m].names);
  merged_list_free(&merged_buf);
  return rendered;
}

bool fmt_group_imports(Fmt *f, MsSpan source, const MsToken *tokens, size_t ntokens, MsSpan *out) {
  StatementList statements = {0};
  size_t depth = 0;
  for (size_t i = 0; i < ntokens;) {
    const MsTok k = (MsTok)tokens[i].kind;
    if (k == MS_T_LParen || k == MS_T_LBracket || k == MS_T_LBrace || k == MS_T_BlockOpen) { depth++; i++; continue; }
    if (k == MS_T_RParen || k == MS_T_RBracket || k == MS_T_RBrace || k == MS_T_BlockClose) { if (depth > 0) depth--; i++; continue; }
    const bool line_start = i == 0 || FMT_HAS(tokens[i - 1].kind, MS_TF_LAYOUT);
    if (depth != 0 || !line_start || k != MS_T_Import) {
      i++;
      continue;
    }
    size_t end = i + 1;
    while (end < ntokens && !FMT_HAS(tokens[end].kind, MS_TF_LAYOUT)) end++;
    const ImportStatement st = fmt_read_import(f, source, tokens, ntokens, i, end);
    if (st.nclauses > 0) statement_list_push(&statements, st);
    i = end;
  }
  const ImportStatement *list = statements.ptr;
  const size_t count = statements.len;
  MsStrBuild result = {0};
  size_t copied = 0;
  bool changed = false;
  for (size_t k = 0; k < count;) {
    const size_t first = k;
    size_t run = first + 1;
    while (run < count && fmt_is_blank(fmt_slice(source, list[run - 1].hi, list[run].lo))) run++;
    k = run;
    bool commented = false;
    for (size_t s = first; s < run; s++) commented = commented || list[s].commented;
    if (commented) continue;
    const size_t start = list[first].lo, end = list[run - 1].hi;
    const MsSpan rendered = fmt_render_run(f, list, first, run);
    if (!ms_span_equal(fmt_slice(source, start, end), rendered)) {
      ms_strbuild_append(&result, fmt_slice(source, copied, start));
      ms_strbuild_append(&result, rendered);
      copied = end;
      changed = true;
    }
  }
  statement_list_free(&statements);
  if (!changed) {
    ms_strbuild_free(&result);
    return false;
  }
  ms_strbuild_append(&result, fmt_slice(source, copied, source.len));
  *out = fmt_take(f, &result);
  return true;
}

bool fmt_wrap_import(Fmt *f, const MsToken *parts, size_t nparts, MsSpan flat, MsSpan source, MsSpan *out) {
  if (nparts < 2 || parts[0].kind != MS_T_Import || parts[1].kind == MS_T_LParen || parts[1].kind == MS_T_Star ||
      fmt_chars(flat) <= FMT_WIDTH)
    return false;
  size_t path = 0;
  while (path < nparts && parts[path].kind != MS_T_String) path++;
  if (path == nparts || path == 0) return false;
  const size_t from = path - 1;
  if (from == 0 || !ms_span_is_text(fmt_token_text(source, &parts[from]), "from") || from + 1 >= nparts) return false;
  SpanList names = {0};
  for (size_t i = 1; i < from; i++) {
    if (parts[i].kind != MS_T_Name) continue;
    if (i + 2 < from && parts[i + 1].kind == MS_T_Name &&
        ms_span_is_text(fmt_token_text(source, &parts[i + 1]), "as") && parts[i + 2].kind == MS_T_Name) {
      span_list_push(&names, ms_message_format(f->arena, "%S as %S", fmt_token_text(source, &parts[i]),
                                               fmt_token_text(source, &parts[i + 2])));
      i += 2;
    } else {
      span_list_push(&names, fmt_token_text(source, &parts[i]));
    }
  }
  *out = render_wrapped_import(f, parts[0].pos.column - 1, names.ptr, names.len, fmt_token_text(source, &parts[from + 1]));
  span_list_free(&names);
  return true;
}

/* ---- comment reflow ---- */

static bool fmt_next_word(MsSpan s, size_t *at, MsSpan *word) {
  size_t start = *at;
  while (start < s.len) {
    uint32_t scalar;
    const size_t width = fmt_scalar_at(s, start, &scalar);
    if (!ms_utf8_is_space(scalar)) break;
    start += width;
  }
  size_t end = start;
  while (end < s.len) {
    uint32_t scalar;
    const size_t width = fmt_scalar_at(s, end, &scalar);
    if (ms_utf8_is_space(scalar)) break;
    end += width;
  }
  *at = end;
  if (end == start) return false;
  *word = fmt_slice(s, start, end);
  return true;
}

static bool fmt_directive_key(MsSpan body) {
  size_t at = 0, colon = 0;
  MsSpan word;
  if (!fmt_next_word(body, &at, &word) || !ms_span_find_byte(word, ':', &colon) || colon == 0) return false;
  for (size_t i = 0; i < colon; i++) {
    const char c = (char)word.ptr[i];
    if (!((c >= 'a' && c <= 'z') || c == '-' || c == '_' || c == '.')) return false;
  }
  return true;
}

static bool fmt_prose_comment(MsSpan line, MsSpan *body_out) {
  const MsSpan trimmed = fmt_trim_start_set(line, " ");
  if (!ms_span_starts_with_text(trimmed, "// ")) return false;
  const MsSpan body = fmt_slice(trimmed, 3, trimmed.len);
  if (body.len == 0) return false;
  uint32_t first;
  (void)fmt_scalar_at(body, 0, &first);
  const bool listed = first == '-' || first == '*' || first == '|' || first == '`' || first == '#' || first == '<' ||
                      first == '>' || (first >= 0xE000 && first <= 0xF8FF);
  bool numbered = false;
  const size_t dot = fmt_find_text(body, ". ");
  if (dot != FMT_NONE) {
    numbered = true;
    for (size_t i = 0; i < dot; i++) numbered = numbered && body.ptr[i] >= '0' && body.ptr[i] <= '9';
  }
  if (ms_utf8_is_space(first) || listed || fmt_directive_key(body) || numbered) return false;
  *body_out = body;
  return true;
}

static void fmt_comment_words(Fmt *f, MsSpan text, SpanList *words) {
  bool open = false;
  size_t at = 0;
  MsSpan word;
  while (fmt_next_word(text, &at, &word)) {
    size_t ticks = 0;
    for (size_t i = 0; i < word.len; i++) ticks += word.ptr[i] == '`';
    const size_t nwords = words->len;
    if (nwords > 0 && open && fmt_chars(words->ptr[nwords - 1]) < 60)
      words->ptr[nwords - 1] = ms_message_format(f->arena, "%S %S", words->ptr[nwords - 1], word);
    else
      span_list_push(words, word);
    if (ticks % 2 == 1) open = !open;
  }
}

static void fmt_refill_paragraph(Fmt *f, const MsSpan *lines, size_t count, size_t indent, MsSpan first, SpanList *out) {
  MsStrBuild prefix_buf = {0}, row = {0};
  fmt_spaces(&prefix_buf, indent);
  ms_strbuild_append_text(&prefix_buf, "// ");
  const MsSpan prefix = fmt_take(f, &prefix_buf);
  const size_t prefix_chars = fmt_chars(prefix), room = FMT_WIDTH > prefix_chars ? FMT_WIDTH - prefix_chars : 0;
  SpanList words = {0};
  fmt_comment_words(f, first, &words);
  for (size_t k = 1; k < count; k++) {
    MsSpan text;
    if (fmt_prose_comment(lines[k], &text)) fmt_comment_words(f, text, &words);
  }
  for (size_t w = 0; w < words.len; w++) {
    const size_t width = fmt_chars(fmt_tail(&row, 0)) + (ms_strbuild_length(&row) != 0) + fmt_chars(words.ptr[w]);
    if (ms_strbuild_length(&row) != 0 && width > room) {
      span_list_push(out, ms_message_format(f->arena, "%S%S", prefix, fmt_tail(&row, 0)));
      ms_strbuild_clear(&row);
    }
    if (ms_strbuild_length(&row) != 0) ms_strbuild_append_byte(&row, ' ');
    ms_strbuild_append(&row, words.ptr[w]);
  }
  span_list_push(out, ms_message_format(f->arena, "%S%S", prefix, fmt_tail(&row, 0)));
  ms_strbuild_free(&row);
  span_list_free(&words);
}

void fmt_wrap_comments(Fmt *f, const MsSpan *lines, size_t count, SpanList *out) {
  bool fenced = false;
  for (size_t i = 0; i < count;) {
    const MsSpan trimmed = fmt_trim_start_set(lines[i], " ");
    if (ms_span_starts_with_text(trimmed, "// ```")) fenced = !fenced;
    MsSpan first, ignored;
    if (fenced || !fmt_prose_comment(lines[i], &first)) {
      span_list_push(out, lines[i]);
      i++;
      continue;
    }
    const size_t indent = lines[i].len - trimmed.len;
    size_t end = i + 1;
    while (end < count && lines[end].len - fmt_trim_start_set(lines[end], " ").len == indent &&
           fmt_prose_comment(lines[end], &ignored))
      end++;
    bool wide = false;
    for (size_t k = i; k < end; k++) wide = wide || fmt_chars(lines[k]) > FMT_WIDTH;
    if (!wide) {
      for (size_t k = i; k < end; k++) span_list_push(out, lines[k]);
    } else {
      fmt_refill_paragraph(f, lines + i, end - i, indent, first, out);
    }
    i = end;
  }
}

/* ---- suite header alignment ---- */

bool fmt_align_suite_headers(Fmt *f, const MsSpan *lines, size_t nlines, const MsToken *tokens, size_t ntokens,
                             SpanList *out) {
  size_t *pairs = MS_ARENA_NEW_ARRAY(f->arena, size_t, ntokens + 1);
  (void)fmt_match_pairs(tokens, ntokens, true, pairs);
  int64_t *shift = MS_ARENA_NEW_ARRAY(f->arena, int64_t, nlines + 2);
  __builtin_memset(shift, 0, (nlines + 2) * sizeof *shift);
  int64_t depth = 0;
  for (size_t i = 0; i < ntokens; i++) {
    const MsTok kind = (MsTok)tokens[i].kind;
    if (FMT_HAS(kind, MS_TF_OPEN)) depth++;
    else if (FMT_HAS(kind, MS_TF_CLOSE)) depth--;
    if (kind != MS_T_BlockOpen || depth != 0 || i < 2 || i + 1 >= ntokens) continue;
    size_t start = i;
    int groups = 0;
    while (start > 0) {
      const MsTok before = (MsTok)tokens[start - 1].kind;
      if (FMT_HAS(before, MS_TF_CLOSE)) groups++;
      else if (FMT_HAS(before, MS_TF_OPEN)) groups--;
      else if ((before == MS_T_Newline || before == MS_T_BlockOpen || before == MS_T_BlockClose) && groups == 0) break;
      start--;
    }
    const uint32_t header = tokens[i].pos.line, first = tokens[start].pos.line;
    if (header == first || header > nlines || fmt_indent_of(lines[header - 1]) == fmt_indent_of(lines[first - 1]))
      continue;
    size_t end = nlines;
    if (pairs[i] != FMT_NONE && tokens[pairs[i]].pos.line < end) end = tokens[pairs[i]].pos.line;
    const int64_t delta = (int64_t)fmt_indent_of(lines[first - 1]) - (int64_t)fmt_indent_of(lines[header - 1]);
    for (size_t slot = header; slot <= end && slot < nlines + 2; slot++) shift[slot] += delta;
  }
  return fmt_apply_line_shifts(f, lines, nlines, shift, false, out);
}
