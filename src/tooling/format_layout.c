/* tooling/format_layout.c: statement grouping, expression group tree, wrapping, and rendering. */
#include "tooling/format_internal.h"
#include "compiler/syntax/walk.h"

/* ---- statement expression grouping ---- */

typedef struct Call {
  size_t open, close;
} Call;
MS_LIST_DEFINE(CallList, call_list, Call)

typedef struct Grouper {
  Fmt *fmt;
  MsSpan source;
  const MsToken *tokens;
  size_t ntokens;
  size_t *pairs;
  EditList edits;
  bool strip;
} Grouper;

static size_t group_start_of(const Grouper *g, uint32_t offset) {
  size_t low = 0, high = g->ntokens;
  while (low < high) {
    const size_t mid = low + (high - low) / 2;
    if (g->tokens[mid].pos.offset <= offset) low = mid + 1;
    else high = mid;
  }
  return low == 0 || g->tokens[low - 1].pos.offset != offset ? FMT_NONE : low - 1;
}

static MsSpan group_flat(const Grouper *g, size_t from, size_t to) {
  MsStrBuild flat = {0};
  fmt_tokens_flat(g->source, g->tokens, from, to, &flat);
  return fmt_take(g->fmt, &flat);
}

static void group_unwrap_chain(Grouper *g, size_t start) {
  const MsToken *tokens = g->tokens;
  const size_t close = g->pairs[start];
  if (close == FMT_NONE || tokens[start].kind != MS_T_LParen) return;
  if (start > 0) {
    switch ((MsTok)tokens[start - 1].kind) {
    case MS_T_Assign:
    case MS_T_ColonAssign:
    case MS_T_Return:
    case MS_T_Newline:
    case MS_T_BlockOpen:
    case MS_T_BlockClose: break;
    default: return;
    }
  }
  if (close + 1 < g->ntokens) {
    switch ((MsTok)tokens[close + 1].kind) {
    case MS_T_Newline:
    case MS_T_BlockClose:
    case MS_T_Colon:
    case MS_T_Eof: break;
    default: return;
    }
  }
  int depth = 0, dots = 0;
  for (size_t i = start + 1; i < close; i++) {
    const MsTok k = (MsTok)tokens[i].kind;
    if (FMT_HAS(k, MS_TF_OPEN)) depth++;
    else if (FMT_HAS(k, MS_TF_CLOSE)) depth--;
    else if (k == MS_T_Dot && depth == 0) dots++;
    else if (k == MS_T_Newline || k == MS_T_BlockOpen || k == MS_T_BlockClose || k == MS_T_Fn || k == MS_T_If ||
             k == MS_T_Else ||
             (depth == 0 && (k == MS_T_And || k == MS_T_Or || FMT_HAS(k, MS_TF_CMP | MS_TF_ARITH))))
      return;
  }
  const MsSpan inner = fmt_slice(g->source, tokens[start].hi, tokens[close].lo);
  if (dots >= 1 && !fmt_has_text(inner, "//") && !fmt_has_text(inner, "/*") && tokens[start + 1].kind != MS_T_Dot)
    edit_list_push(
        &g->edits, ((FmtEdit){.from = tokens[start].lo, .to = tokens[close].hi, .text = group_flat(g, start + 1, close)}));
}

static bool group_hugs(const Grouper *g, size_t start, size_t column, const CallList *calls) {
  MsStrBuild buf = {0};
  bool fits = false;
  for (size_t c = 0; c < calls->len && !fits; c++) {
    ms_strbuild_clear(&buf);
    fmt_tokens_flat(g->source, g->tokens, start, calls->ptr[c].open + 1, &buf);
    fits = column + ms_strbuild_length(&buf) <= FMT_WIDTH;
  }
  ms_strbuild_free(&buf);
  return fits;
}

static void group_wrap(Grouper *g, size_t start, uint32_t limit) {
  if (g->strip) return;
  const MsToken *tokens = g->tokens;
  CallList calls = {0};
  size_t end = start;
  int booleans = 0, dots = 0, operators = 0;
  bool wrappable = true;
  while (end < g->ntokens && tokens[end].pos.offset < limit) {
    const size_t close = g->pairs[end];
    if (close != FMT_NONE) {
      if (tokens[end].kind == MS_T_LParen && close > end + 3) call_list_push(&calls, ((Call){end, close}));
      end = close + 1;
      continue;
    }
    const MsTok kind = (MsTok)tokens[end].kind;
    if (FMT_HAS(kind, MS_TF_LAYOUT)) {
      wrappable = false;
      break;
    }
    if (kind == MS_T_And || kind == MS_T_Or) booleans++;
    else if (kind == MS_T_Dot) dots++;
    else if (FMT_HAS(kind, MS_TF_ARITH | MS_TF_CMP)) operators++;
    end++;
  }
  if (!wrappable || end == start) {
    call_list_free(&calls);
    return;
  }
  const int ops = booleans + operators;
  const size_t column = tokens[start].pos.column - 1;
  size_t width = column + fmt_chars(group_flat(g, start, end)) + (end < g->ntokens && tokens[end].kind == MS_T_Colon);
  const bool hugs = ops == 0 && group_hugs(g, start, column, &calls);
  call_list_free(&calls);
  if (width > FMT_WIDTH && !hugs && (ops > 0 || dots >= 2)) {
    edit_list_push(&g->edits, ((FmtEdit){.from = tokens[start].lo, .order = g->edits.len, .text = ms_span_of_text("(")}));
    edit_list_push(
        &g->edits,
        ((FmtEdit){.from = tokens[end - 1].hi, .order = g->edits.len, .close = true, .text = ms_span_of_text(")")}));
  }
}

static size_t group_value_start(const Grouper *g, const MsStmt *s, const MsExpr *value, size_t start) {
  const MsToken *tokens = g->tokens;
  switch ((MsStmtKind)s->kind) {
  case MS_S_IF:
    start += 1;
    if (s->u.branch.binding != NULL) {
      while (tokens[start].kind != MS_T_Assign && tokens[start].kind != MS_T_ColonAssign) start++;
      start++;
    }
    break;
  case MS_S_WHILE: start += 1; break;
  case MS_S_RETURN: start += tokens[start].kind == MS_T_Return; break;
  case MS_S_BIND:
    if (tokens[start].kind == MS_T_Void) {
      start += 1;
      break;
    }
    MS_FALLTHROUGH;
  case MS_S_ASSIGN:
  case MS_S_FOR: {
    const bool is_for = s->kind == MS_S_FOR;
    while (is_for ? tokens[start].kind != MS_T_In
                  : (tokens[start].kind != MS_T_Assign && tokens[start].kind != MS_T_ColonAssign)) {
      if (g->pairs[start] != FMT_NONE) start = g->pairs[start];
      start++;
    }
    start++;
    break;
  }
  case MS_S_CALL:
    for (size_t at = start; at < g->ntokens && tokens[at].pos.offset < value->end.offset;) {
      if (g->pairs[at] != FMT_NONE) {
        at = g->pairs[at] + 1;
        continue;
      }
      if (tokens[at].kind == MS_T_Assign) return at + 1;
      at++;
    }
    return start;
  default: break;
  }
  return start;
}

static void group_stmt(void *ctx, const MsStmt *s) {
  Grouper *g = ctx;
  const MsExpr *value = fmt_is_destructure_head(s) ? NULL : fmt_statement_value(s);
  if (value == NULL || fmt_suite_expression(value)) return;
  const size_t start = group_start_of(g, s->pos.offset);
  if (start == FMT_NONE || g->tokens[start].kind == MS_T_String || g->tokens[start].kind == MS_T_Fn) return;
  group_wrap(g, group_value_start(g, s, value, start), value->end.offset);
}

bool fmt_group_statement_expressions(Fmt *f, MsSpan source, bool strip, MsSpan *out) {
  MsLexed lexed;
  if (!fmt_lex(f, source, &lexed)) return false;
  size_t *pairs = MS_ARENA_NEW_ARRAY(f->arena, size_t, lexed.ntokens + 1);
  (void)fmt_match_pairs(lexed.tokens, lexed.ntokens, false, pairs);
  Grouper g = {.fmt = f, .source = source, .tokens = lexed.tokens, .ntokens = lexed.ntokens, .pairs = pairs, .strip = strip};
  if (strip) {
    for (size_t start = 0; start < lexed.ntokens; start++) group_unwrap_chain(&g, start);
    (void)fmt_apply_edit_list(f, source, &g.edits, false, out);
    return true;
  }
  MsModule module;
  if (!fmt_parse(f, source, &module)) return false;
  const MsVisitor visitor = {.ctx = &g, .stmt = group_stmt};
  for (uint32_t i = 0; i < module.ndecls; i++) {
    const MsDecl *d = module.decls[i];
    if (d->kind == MS_D_CONST && !fmt_suite_expression(d->u.konst.value)) {
      const size_t start = group_start_of(&g, d->u.konst.init_pos.offset);
      if (start != FMT_NONE) group_wrap(&g, start, d->u.konst.value->end.offset);
    }
    ms_walk_decl(&visitor, d);
  }
  (void)fmt_apply_edit_list(f, source, &g.edits, true, out);
  return true;
}

/* ---- group tree types ---- */

typedef struct Node {
  MsToken tok;
  int32_t group;
  bool space;
} Node;
MS_LIST_DEFINE(NodeList, node_list, Node)

typedef struct Nodes {
  const Node *ptr;
  size_t len;
} Nodes;
MS_LIST_DEFINE(NodesList, nodes_list, Nodes)

typedef struct Group {
  MsToken open, close;
  Nodes nodes;
  bool force, parameters, items, list;
} Group;
MS_LIST_DEFINE(GroupList, group_list, Group)

typedef struct Layout {
  Fmt *fmt;
  MsArena *arena;
  MsSpan src;
  const MsSpan *lines;
  size_t nlines;
  GroupList groups;
  uint32_t *by_open, *by_item;
} Layout;

static inline Group *lay_group_at(const Layout *l, size_t gid) { return &((Group *)l->groups.ptr)[gid]; }
static inline MsSpan lay_text(const Layout *l, const MsToken *t) { return fmt_token_text(l->src, t); }
static inline bool lay_is_trivia(const Node *n) { return FMT_HAS(n->tok.kind, MS_TF_LAYOUT) || n->tok.kind == MS_T_Comment; }
static inline int32_t lay_lookup(const Layout *l, const uint32_t *t, uint32_t off) {
  return off <= l->src.len ? (int32_t)t[off] - 1 : -1;
}

/* ---- tokens and parameter markers ---- */

static void flags_params(void *ctx, MsParams params) {
  Layout *l = ctx;
  if (params.len == 0) return;
  const MsParam *p = params.ptr[0];
  uint32_t off = p->pos.offset;
  if (p->moving || p->is_mutable) {
    const char *kw = p->moving ? "move" : "var";
    const MsSpan before = fmt_trim_end(fmt_slice(l->src, 0, off));
    if (ms_span_ends_with_text(before, kw)) off = (uint32_t)(before.len - ms_span_of_text(kw).len);
  }
  const int32_t g = lay_lookup(l, l->by_item, off);
  if (g < 0) return;
  Group *group = lay_group_at(l, (size_t)g);
  /* A bare lambda's parameter starts a call's argument group; that group is not a parameter list. */
  for (size_t i = 0; i < group->nodes.len; i++)
    if (group->nodes.ptr[i].tok.kind == MS_T_FatArrow) return;
  group->parameters = true;
  group->items = true;
}

static MsToken *lay_layout_tokens(Layout *l, const MsToken *tokens, size_t ntokens, size_t *count) {
  uint32_t *last = MS_ARENA_NEW_ARRAY(l->arena, uint32_t, l->nlines + 2);
  __builtin_memset(last, 0, (l->nlines + 2) * sizeof *last);
  for (size_t i = 0; i < ntokens; i++)
    if (!FMT_HAS(tokens[i].kind, MS_TF_LAYOUT) && tokens[i].pos.line <= l->nlines)
      last[tokens[i].pos.line] = tokens[i].hi;
  TokenList comments = {0};
  size_t offset = 0;
  for (size_t index = 0; index < l->nlines; index++) {
    const MsSpan line = l->lines[index];
    const size_t tail = last[index + 1] > offset ? last[index + 1] - offset : 0;
    if (tail <= line.len) {
      const size_t at = fmt_find_text(fmt_slice(line, tail, line.len), "//");
      if (at != FMT_NONE) {
        const size_t column = tail + at;
        const MsSpan text = fmt_trim_end_set(fmt_slice(line, column, line.len), " \t");
        MsPos pos = {(uint32_t)(offset + column), (uint32_t)index + 1, (uint32_t)column + 1};
        token_list_push(&comments, ((MsToken){.kind = MS_T_Comment, .lo = (uint32_t)(offset + column),
                                              .hi = (uint32_t)(offset + column + text.len), .pos = pos, .end = pos}));
      }
    }
    offset += line.len + 1;
  }
  MsToken *result = MS_ARENA_NEW_ARRAY(l->arena, MsToken, ntokens + comments.len + 1);
  size_t n = 0, next = 0;
  for (size_t i = 0; i < ntokens; i++) {
    while (next < comments.len && comments.ptr[next].pos.offset <= tokens[i].pos.offset) result[n++] = comments.ptr[next++];
    result[n++] = tokens[i];
  }
  token_list_free(&comments);
  *count = n;
  return result;
}

static Nodes lay_sequence_tree(Layout *l, const MsToken *tokens, size_t ntokens, size_t *at, TokenList *code,
                               int close_kind) {
  NodeList nodes = {0};
  while (*at < ntokens && (int)tokens[*at].kind != close_kind) {
    const MsToken token = tokens[(*at)++];
    Node node = {.tok = token, .group = -1};
    if (!FMT_HAS(token.kind, MS_TF_LAYOUT) && token.kind != MS_T_Comment) {
      token_list_push(code, token);
      node.space = code->len > 1 && fmt_token_space(code->ptr, code->len - 1);
    }
    const int end = token.kind == MS_T_LParen ? MS_T_RParen
                  : token.kind == MS_T_LBracket ? MS_T_RBracket
                  : token.kind == MS_T_LBrace ? MS_T_RBrace
                  : -1;
    if (end >= 0) {
      bool items = token.kind != MS_T_LParen;
      if (code->len > 1) {
        const MsTok bk = (MsTok)code->ptr[code->len - 2].kind;
        items = items || bk == MS_T_Name || bk == MS_T_RParen || bk == MS_T_RBracket || bk == MS_T_Fn;
      }
      const Nodes children = lay_sequence_tree(l, tokens, ntokens, at, code, end);
      const MsToken close_token = tokens[(*at)++];
      token_list_push(code, close_token);
      bool force = false;
      for (size_t i = 0; i < children.len; i++) force = force || children.ptr[i].tok.kind == MS_T_Newline;
      const size_t gid = l->groups.len;
      if (token.pos.offset <= l->src.len) l->by_open[token.pos.offset] = (uint32_t)gid + 1;
      for (size_t i = 0; i < children.len; i++) {
        if (!lay_is_trivia(&children.ptr[i])) {
          if (children.ptr[i].tok.pos.offset <= l->src.len) l->by_item[children.ptr[i].tok.pos.offset] = (uint32_t)gid + 1;
          break;
        }
      }
      group_list_push(&l->groups, ((Group){.open = token, .close = close_token, .nodes = children, .force = force, .items = items}));
      node.group = (int32_t)gid;
    }
    node_list_push(&nodes, node);
  }
  Nodes result = {.len = nodes.len};
  Node *copy = MS_ARENA_NEW_ARRAY(l->arena, Node, result.len + 1);
  if (result.len != 0) __builtin_memcpy(copy, nodes.ptr, result.len * sizeof(Node));
  node_list_free(&nodes);
  result.ptr = copy;
  return result;
}

/* ---- rendering ---- */

static bool lay_optional_dot(Nodes nodes, size_t index) {
  return nodes.ptr[index].tok.kind == MS_T_Dot && index > 0 && nodes.ptr[index - 1].tok.kind == MS_T_Question;
}

static bool lay_has_comment(Nodes nodes) {
  for (size_t i = 0; i < nodes.len; i++)
    if (nodes.ptr[i].tok.kind == MS_T_Comment) return true;
  return false;
}

static Nodes lay_trim_trailing_comma(Nodes nodes) {
  ptrdiff_t last = (ptrdiff_t)nodes.len - 1;
  while (last >= 0 && FMT_HAS(nodes.ptr[last].tok.kind, MS_TF_LAYOUT)) last--;
  if (last < 0 || nodes.ptr[last].group >= 0 || nodes.ptr[last].tok.kind != MS_T_Comma || lay_has_comment(nodes))
    return nodes;
  return (Nodes){nodes.ptr, (size_t)last};
}

static void lay_flat(const Layout *l, Nodes nodes, MsStrBuild *out) {
  const size_t start = ms_strbuild_length(out);
  for (size_t i = 0; i < nodes.len; i++) {
    const Node *node = &nodes.ptr[i];
    if (lay_is_trivia(node)) continue;
    if (ms_strbuild_length(out) != start && node->space) ms_strbuild_append_byte(out, ' ');
    if (node->group >= 0) {
      const Group *g = lay_group_at(l, (size_t)node->group);
      ms_strbuild_append(out, lay_text(l, &g->open));
      lay_flat(l, lay_trim_trailing_comma(g->nodes), out);
      ms_strbuild_append(out, lay_text(l, &g->close));
    } else {
      ms_strbuild_append(out, lay_text(l, &node->tok));
    }
  }
}

static size_t lay_flat_width(const Layout *l, Nodes nodes) {
  MsStrBuild out = {0};
  lay_flat(l, nodes, &out);
  const size_t width = fmt_chars(fmt_tail(&out, 0));
  ms_strbuild_free(&out);
  return width;
}

static bool lay_separator_matches(MsTok kind, MsTok separator) {
  return kind == separator || (ms_tok_meta[kind].prec >= 9 && ms_tok_meta[kind].prec == ms_tok_meta[separator].prec);
}

static void lay_split(Nodes nodes, MsTok separator, NodesList *parts) {
  parts->len = 0;
  size_t start = 0;
  for (size_t i = 0; i < nodes.len; i++) {
    const Node *node = &nodes.ptr[i];
    if (node->group >= 0 || !lay_separator_matches((MsTok)node->tok.kind, separator) || lay_optional_dot(nodes, i))
      continue;
    size_t end = i;
    if (separator == MS_T_Comma) {
      end++;
      while (end < nodes.len && nodes.ptr[end].tok.kind == MS_T_Comment &&
             nodes.ptr[end].tok.pos.line == node->tok.pos.line)
        end++;
    }
    if (end > start) nodes_list_push(parts, ((Nodes){nodes.ptr + start, end - start}));
    start = end;
  }
  if (start < nodes.len) nodes_list_push(parts, ((Nodes){nodes.ptr + start, nodes.len - start}));
}

static size_t lay_split_breaker(Nodes nodes, int breaker, NodesList *parts) {
  if (parts->len == 1 && breaker >= 0) lay_split(nodes, (MsTok)breaker, parts);
  return parts->len;
}

/* Items pack several to a line when each fits on a continuation line by itself and none carries a comment or a
 * block. */
/* Whether nodes print flat with nothing lost: no comment, callback or line break at any depth. */
static bool lay_flattens(const Layout *l, Nodes nodes) {
  for (size_t i = 0; i < nodes.len; i++) {
    const Node *node = &nodes.ptr[i];
    if (node->tok.kind == MS_T_Comment || node->tok.kind == MS_T_Fn || node->tok.kind == MS_T_Newline) return false;
    if (node->group < 0) continue;
    const Group *g = lay_group_at(l, (size_t)node->group);
    if (g->force || !lay_flattens(l, g->nodes)) return false;
  }
  return true;
}

static bool lay_packable(const Layout *l, const Nodes *parts, size_t count, size_t indent) {
  for (size_t p = 0; p < count; p++)
    if (!lay_flattens(l, parts[p]) || indent + 4 + lay_flat_width(l, parts[p]) + 1 > FMT_WIDTH) return false;
  return count > 1;
}

static MsSpan lay_signature_tail(MsSpan tail) {
  int depth = 0;
  for (size_t i = 0; i < tail.len; i++) {
    const char b = (char)tail.ptr[i];
    if (b == '(' || b == '[' || b == '{') depth++;
    else if (b == ')' || b == ']' || b == '}') {
      if (depth == 0) return fmt_slice(tail, 0, i);
      depth--;
    } else if ((b == ':' || b == ',') && depth == 0) {
      return fmt_slice(tail, 0, i);
    }
  }
  return tail;
}

static int lay_layout_operators(Nodes nodes, size_t *count_out) {
  int selected = -1, level = 13;
  size_t count = 0;
  for (size_t index = 0; index < nodes.len; index++) {
    const Node *node = &nodes.ptr[index];
    if (node->tok.kind == MS_T_Newline || node->tok.kind == MS_T_Fn) {
      *count_out = 0;
      return -1;
    }
    if (node->group >= 0) continue;
    const MsTok kind = (MsTok)node->tok.kind;
    const int p = kind == MS_T_Dot ? (lay_optional_dot(nodes, index) ? -1 : 12)
                                   : (ms_tok_meta[kind].prec > 0 ? ms_tok_meta[kind].prec : -1);
    if (p < 0) continue;
    if (p < level) {
      selected = (int)kind;
      level = p;
      count = 1;
    } else if (p == level) {
      count++;
    }
  }
  *count_out = count;
  return selected;
}

static void lay_group(const Layout *l, size_t gid, size_t indent, size_t column, size_t following, MsStrBuild *out);
static void lay_sequence(const Layout *l, Nodes nodes, size_t indent, size_t column, bool prefix, MsStrBuild *out);

static size_t lay_following_width(const Layout *l, Nodes rest, bool clause) {
  NodeList tail = {0};
  for (size_t i = 0; i < rest.len; i++) {
    Node next = rest.ptr[i];
    /* A one-line suite's `}` ends its statement; what starts on a later line is the next statement. */
    const bool after_suite = i > 0 && rest.ptr[i - 1].tok.kind == MS_T_BlockClose &&
                             rest.ptr[i - 1].tok.pos.line != next.tok.pos.line;
    if (next.tok.kind == MS_T_Newline || next.tok.kind == MS_T_Comment || (clause && next.tok.kind == MS_T_Colon) ||
        after_suite)
      break;
    if (next.group >= 0) {
      const Group *ng = lay_group_at(l, (size_t)next.group);
      if (ng->nodes.len != 0 && !(clause && ng->nodes.len <= 2)) {
        next.group = -1;
        node_list_push(&tail, next);
        break;
      }
    }
    node_list_push(&tail, next);
  }
  const Nodes nodes = {tail.ptr, tail.len};
  const size_t following = lay_flat_width(l, nodes) + (nodes.len > 0 && nodes.ptr[0].space);
  node_list_free(&tail);
  return following;
}

static void lay_item(const Layout *l, Nodes nodes, size_t indent, MsStrBuild *out) {
  size_t count;
  const int breaker = lay_layout_operators(nodes, &count);
  if (breaker < 0) {
    lay_sequence(l, nodes, indent, indent, true, out);
    return;
  }
  MsStrBuild text = {0};
  lay_sequence(l, nodes, indent, indent, true, &text);
  bool long_line = false;
  size_t start = 0;
  const MsSpan rendered = ms_strbuild_span(&text);
  for (size_t i = 0; i <= rendered.len; i++)
    if (i == rendered.len || rendered.ptr[i] == '\n') {
      long_line = long_line || fmt_chars(fmt_slice(rendered, start, i)) > FMT_WIDTH;
      start = i + 1;
    }
  if (!long_line || (breaker == MS_T_Dot && count < 2) || FMT_HAS(breaker, MS_TF_CMP)) {
    ms_strbuild_append(out, fmt_tail(&text, 0));
    ms_strbuild_free(&text);
    return;
  }
  ms_strbuild_free(&text);
  NodesList parts = {0};
  lay_split(nodes, (MsTok)breaker, &parts);
  for (size_t index = 0; index < parts.len; index++) {
    if (index > 0) ms_strbuild_append_byte(out, '\n');
    lay_sequence(l, parts.ptr[index], indent, indent, true, out);
  }
  nodes_list_free(&parts);
}

static void lay_packed(const Layout *l, const Group *g, const Nodes *parts, size_t nparts, size_t indent,
                       MsStrBuild *out) {
  ms_strbuild_append(out, lay_text(l, &g->open));
  size_t column = 0;
  for (size_t i = 0; i < nparts; i++) {
    MsStrBuild flat = {0};
    lay_flat(l, parts[i], &flat);
    const MsSpan text = fmt_take(l->fmt, &flat);
    const size_t width = fmt_chars(text);
    if (column == 0 || column + 1 + width > FMT_WIDTH) {
      ms_strbuild_append_byte(out, '\n');
      fmt_spaces(out, indent + 4);
      column = indent + 4;
    } else {
      ms_strbuild_append_byte(out, ' ');
      column += 1;
    }
    ms_strbuild_append(out, text);
    column += width;
  }
  ms_strbuild_append_byte(out, '\n');
  fmt_spaces(out, indent);
  ms_strbuild_append(out, lay_text(l, &g->close));
}

static void lay_group(const Layout *l, size_t gid, size_t indent, size_t column, size_t following, MsStrBuild *out);

/* A lone call argument too wide for a line of its own hugs its parentheses: `ok(Point(` ... `))` breaks only the
 * inner call. The argument is a callee path (`Point`, `self.make`) and its call. */
static bool lay_hugged(const Layout *l, const Group *g, Nodes part, size_t indent, size_t column, size_t following,
                       MsStrBuild *out) {
  if (lay_has_comment(part) || indent + 4 + lay_flat_width(l, part) <= FMT_WIDTH) return false;
  ptrdiff_t last = (ptrdiff_t)part.len - 1;
  while (last >= 0 && lay_is_trivia(&part.ptr[last])) last--;
  if (last <= 0 || part.ptr[last].group < 0) return false;
  for (ptrdiff_t i = 0; i < last; i++)
    if (part.ptr[i].group >= 0 ||
        (part.ptr[i].tok.kind != MS_T_Name && part.ptr[i].tok.kind != MS_T_SelfKw && part.ptr[i].tok.kind != MS_T_Dot))
      return false;
  MsStrBuild head = {0};
  ms_strbuild_append(&head, lay_text(l, &g->open));
  lay_flat(l, (Nodes){part.ptr, (size_t)last}, &head);
  const MsSpan prefix = fmt_take(l->fmt, &head);
  const size_t at = column + fmt_chars(prefix);
  if (at > FMT_WIDTH) return false;
  ms_strbuild_append(out, prefix);
  lay_group(l, (size_t)part.ptr[last].group, indent, at, following + (g->close.hi - g->close.lo), out);
  ms_strbuild_append(out, lay_text(l, &g->close));
  return true;
}

static void lay_group(const Layout *l, size_t gid, size_t indent, size_t column, size_t following, MsStrBuild *out) {
  const Group *g = lay_group_at(l, gid);
  const Nodes nodes = lay_trim_trailing_comma(g->nodes);
  MsStrBuild flat_buf = {0};
  ms_strbuild_append(&flat_buf, lay_text(l, &g->open));
  lay_flat(l, nodes, &flat_buf);
  ms_strbuild_append(&flat_buf, lay_text(l, &g->close));
  const MsSpan flat = fmt_take(l->fmt, &flat_buf);
  size_t suffix = following;
  if (g->parameters) {
    const MsSpan line = l->lines[g->close.pos.line - 1];
    const size_t from = g->close.pos.column - 1 + (g->close.hi - g->close.lo);
    suffix = from <= line.len ? fmt_chars(lay_signature_tail(fmt_slice(line, from, line.len))) : 0;
  }
  const bool force = g->force || column + fmt_chars(flat) + suffix > FMT_WIDTH || lay_has_comment(nodes);
  size_t count;
  int breaker = lay_layout_operators(nodes, &count);
  if (g->items || (breaker == MS_T_Dot && count < 2) || (breaker >= 0 && FMT_HAS(breaker, MS_TF_CMP))) breaker = -1;
  NodesList parts_buf = {0};
  lay_split(nodes, MS_T_Comma, &parts_buf);
  size_t nparts = parts_buf.len;
  if (nparts == 0) {
    ms_strbuild_append(out, flat);
    nodes_list_free(&parts_buf);
    return;
  }
  const bool comma_separated = nparts > 1;
  if (!force) {
    MsStrBuild trial = {0};
    lay_sequence(l, nodes, indent, column + (g->open.hi - g->open.lo), false, &trial);
    size_t nl = 0;
    const bool one_line = !ms_span_find_byte(fmt_tail(&trial, 0), '\n', &nl);
    if (one_line) {
      ms_strbuild_append(out, lay_text(l, &g->open));
      ms_strbuild_append(out, fmt_tail(&trial, 0));
      ms_strbuild_append(out, lay_text(l, &g->close));
      ms_strbuild_free(&trial);
      nodes_list_free(&parts_buf);
      return;
    }
    ms_strbuild_free(&trial);
  }
  nparts = lay_split_breaker(nodes, breaker, &parts_buf);
  const Nodes *parts = parts_buf.ptr;
  const bool rows = comma_separated || (breaker >= 0 && breaker != MS_T_Dot);
  if (rows && !g->force && lay_packable(l, parts, nparts, indent)) {
    lay_packed(l, g, parts, nparts, indent, out);
    nodes_list_free(&parts_buf);
    return;
  }
  if (nparts == 1 && breaker < 0 && lay_hugged(l, g, parts[0], indent, column, following, out)) {
    nodes_list_free(&parts_buf);
    return;
  }
  ms_strbuild_append(out, lay_text(l, &g->open));
  if (nodes.len > 0 && nodes.ptr[0].tok.kind == MS_T_Comment && nodes.ptr[0].tok.pos.line == g->open.pos.line) {
    ms_strbuild_append_text(out, "  ");
    ms_strbuild_append(out, lay_text(l, &nodes.ptr[0].tok));
    const Nodes remaining = {nodes.ptr + 1, nodes.len - 1};
    lay_split(remaining, MS_T_Comma, &parts_buf);
    nparts = lay_split_breaker(remaining, breaker, &parts_buf);
    parts = parts_buf.ptr;
  }
  bool trailing = comma_separated && (g->items || g->parameters || g->list) &&
                  (g->open.kind == MS_T_LParen || g->open.kind == MS_T_LBracket);
  for (size_t i = 0; i < nodes.len; i++)
    trailing = trailing && nodes.ptr[i].tok.kind != MS_T_Comment && nodes.ptr[i].tok.kind != MS_T_Fn;
  for (size_t i = 0; i < nparts; i++) {
    const size_t start = ms_strbuild_length(out);
    ms_strbuild_append_byte(out, '\n');
    lay_item(l, parts[i], indent + 4, out);
    if (ms_strbuild_length(out) == start + 1) {
      out->bytes.len = start;
    } else if (trailing && i + 1 == nparts) {
      bool has_layout = false;
      for (size_t k = 0; k < parts[i].len; k++)
        has_layout = has_layout || FMT_HAS(parts[i].ptr[k].tok.kind, MS_TF_LAYOUT);
      if (!has_layout) ms_strbuild_append_byte(out, ',');
    }
  }
  ms_strbuild_append_byte(out, '\n');
  fmt_spaces(out, indent);
  ms_strbuild_append(out, lay_text(l, &g->close));
  nodes_list_free(&parts_buf);
}

typedef struct SeqWriter {
  MsStrBuild *out;
  size_t start, column, line_indent;
} SeqWriter;

static void seq_measure_from(SeqWriter *w, size_t start) {
  const MsSpan text = fmt_tail(w->out, start);
  const size_t newline = ms_rfind(text.ptr, text.len, (const uint8_t *)"\n", 1);
  if (newline != FMT_NONE) {
    const MsSpan tail = fmt_slice(text, newline + 1, text.len);
    w->column = fmt_chars(tail);
    w->line_indent = fmt_indent_of(tail);
  } else {
    w->column += fmt_chars(text);
  }
}

static void seq_write(SeqWriter *w, MsSpan text) {
  const size_t start = ms_strbuild_length(w->out);
  ms_strbuild_append(w->out, text);
  seq_measure_from(w, start);
}

static void lay_sequence(const Layout *l, Nodes nodes, size_t indent, size_t column, bool prefix, MsStrBuild *out) {
  SeqWriter w = {.out = out, .start = ms_strbuild_length(out), .column = column, .line_indent = indent};
  int64_t first_indent = 0;
  for (size_t i = 0; i < nodes.len; i++)
    if (!lay_is_trivia(&nodes.ptr[i])) {
      first_indent = (int64_t)fmt_indent_of(l->lines[nodes.ptr[i].tok.pos.line - 1]);
      break;
    }
  bool pending = false, suite = false;
  uint32_t last_line = 0;
  for (size_t index = 0; index < nodes.len; index++) {
    const Node *node = &nodes.ptr[index];
    if (FMT_HAS(node->tok.kind, MS_TF_LAYOUT)) {
      pending = pending || node->tok.kind == MS_T_Newline;
      suite = suite || node->tok.kind == MS_T_Newline;
      continue;
    }
    const bool empty = ms_strbuild_length(w.out) == w.start, comment = node->tok.kind == MS_T_Comment;
    if (comment && last_line != node->tok.pos.line && !empty) pending = true;
    if (!empty && !pending && !suite && last_line != 0 && last_line != node->tok.pos.line)
      first_indent = (int64_t)fmt_indent_of(l->lines[node->tok.pos.line - 1]);
    if (empty || pending) {
      if (!empty) {
        seq_write(&w, ms_span_of_text("\n"));
        for (uint32_t line = last_line + 1; line < node->tok.pos.line; line++)
          if (fmt_is_blank(l->lines[line - 1])) {
            seq_write(&w, ms_span_of_text("\n"));
            break;
          }
      }
      w.line_indent = indent;
      if (suite) {
        const int64_t shifted = (int64_t)indent + (int64_t)fmt_indent_of(l->lines[node->tok.pos.line - 1]) - first_indent;
        w.line_indent = shifted > 0 ? (size_t)shifted : 0;
      }
      if (prefix || !empty) {
        const size_t start = ms_strbuild_length(out);
        fmt_spaces(out, w.line_indent);
        seq_measure_from(&w, start);
      }
    } else if (comment) {
      seq_write(&w, ms_span_of_text("  "));
    } else if (node->space) {
      seq_write(&w, ms_span_of_text(" "));
    }
    if (node->group >= 0) {
      const size_t following = lay_following_width(l, (Nodes){nodes.ptr + index + 1, nodes.len - index - 1}, false);
      const size_t start = ms_strbuild_length(out);
      lay_group(l, (size_t)node->group, w.line_indent, w.column, following, out);
      seq_measure_from(&w, start);
      last_line = lay_group_at(l, (size_t)node->group)->close.pos.line;
    } else {
      seq_write(&w, lay_text(l, &node->tok));
      last_line = node->tok.pos.line;
    }
    pending = comment;
  }
}

/* ---- the layout pass ---- */

static void flags_expr(void *ctx, const MsExpr *e) {
  Layout *l = ctx;
  if (e->kind == MS_E_CALL && e->u.call.args.len > 0) {
    const int32_t g = lay_lookup(l, l->by_item, e->u.call.args.ptr[0].pos.offset);
    if (g < 0) return;
    lay_group_at(l, (size_t)g)->items = true;
    for (uint32_t i = 0; i < e->u.call.args.len; i++)
      if (fmt_block_lambda(e->u.call.args.ptr[i].value)) lay_group_at(l, (size_t)g)->force = true;
  } else if (e->kind == MS_E_LIST) {
    const int32_t g = lay_lookup(l, l->by_open, e->pos.offset);
    if (g >= 0) lay_group_at(l, (size_t)g)->list = true;
  }
}

static bool lay_import_clauses(MsSpan text, Nodes nodes, size_t index, const Group *g) {
  if (g->open.kind != MS_T_LParen || index < 1 || nodes.ptr[index - 1].tok.kind != MS_T_Import) return false;
  for (size_t k = 0; k < g->nodes.len; k++)
    if (g->nodes.ptr[k].tok.kind == MS_T_Name && ms_span_is_text(fmt_token_text(text, &g->nodes.ptr[k].tok), "from"))
      return true;
  return false;
}

static size_t lay_group_following(const Layout *l, MsSpan text, Nodes nodes, size_t index, const Group *g) {
  if (g->open.kind != MS_T_LParen) return 0;
  if (index >= 2 && nodes.ptr[index - 1].tok.kind == MS_T_Name && nodes.ptr[index - 2].tok.kind == MS_T_Dot)
    return lay_following_width(l, (Nodes){nodes.ptr + index + 1, nodes.len - index - 1}, true);
  if (index >= 1 && nodes.ptr[index - 1].tok.kind == MS_T_Import) {
    const MsSpan rest = fmt_slice(text, g->close.hi, text.len);
    size_t end = 0;
    return fmt_chars(ms_span_find_byte(rest, '\n', &end) ? fmt_slice(rest, 0, end) : rest);
  }
  return 0;
}

bool fmt_expression_layout(Fmt *f, MsSpan source, MsSpan *out) {
  MsSpan text;
  if (!fmt_group_statement_expressions(f, source, true, &text) ||
      !fmt_group_statement_expressions(f, text, false, &text))
    return false;
  MsModule module;
  MsLexed lexed;
  if (!fmt_parse(f, text, &module) || !fmt_lex(f, text, &lexed)) return false;
  MsArena tree = {0};
  SpanList line_buf = {0};
  fmt_split_lines(text, &line_buf);
  Layout l = {.fmt = f, .arena = &tree, .src = text, .lines = line_buf.ptr, .nlines = line_buf.len};
  l.by_open = MS_ARENA_NEW_ARRAY(&tree, uint32_t, text.len + 2);
  l.by_item = MS_ARENA_NEW_ARRAY(&tree, uint32_t, text.len + 2);
  __builtin_memset(l.by_open, 0, (text.len + 2) * sizeof *l.by_open);
  __builtin_memset(l.by_item, 0, (text.len + 2) * sizeof *l.by_item);
  size_t ntokens, at = 0;
  const MsToken *with_comments = lay_layout_tokens(&l, lexed.tokens, lexed.ntokens, &ntokens);
  TokenList code = {0};
  const Nodes nodes = lay_sequence_tree(&l, with_comments, ntokens, &at, &code, -1);
  token_list_free(&code);
  const MsVisitor visitor = {.ctx = &l, .expr = flags_expr, .params = flags_params};
  for (uint32_t i = 0; i < module.ndecls; i++) ms_walk_decl(&visitor, module.decls[i]);
  MsStrBuild output = {0};
  size_t offset = 0;
  for (size_t index = 0; index < nodes.len; index++) {
    if (nodes.ptr[index].group < 0) continue;
    const size_t gid = (size_t)nodes.ptr[index].group;
    const Group *g = lay_group_at(&l, gid);
    if (lay_import_clauses(text, nodes, index, g)) continue;
    bool has_block = false;
    for (size_t b = 0; b < lexed.nblocks; b++) {
      if (lexed.blocks[b].end > g->open.lo && lexed.blocks[b].start < g->close.hi) {
        has_block = true;
        break;
      }
    }
    if (has_block) continue;
    ms_strbuild_append(&output, fmt_slice(text, offset, g->open.lo));
    const MsSpan so_far = fmt_tail(&output, 0);
    const size_t newline = ms_rfind(so_far.ptr, so_far.len, (const uint8_t *)"\n", 1);
    const MsSpan line = newline == FMT_NONE ? so_far : fmt_slice(so_far, newline + 1, so_far.len);
    lay_group(&l, gid, fmt_indent_of(line), fmt_chars(line), lay_group_following(&l, text, nodes, index, g), &output);
    offset = g->close.hi;
  }
  ms_strbuild_append(&output, fmt_slice(text, offset, text.len));
  *out = fmt_take(f, &output);
  span_list_free(&line_buf);
  group_list_free(&l.groups);
  ms_arena_free(&tree);
  return true;
}
