/* syntax/format_layout.c: expression group tree, wrapping, and rendering. */
#include "compiler/syntax/format_internal.h"
#include "compiler/syntax/walk.h"

/* ---- group tree types ---- */

typedef struct Node {
  MsToken tok;
  int32_t group; /* index into the layout's groups, or -1 */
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
  bool force;
  bool parameters;
  bool items;
  bool list;
} Group;
MS_LIST_DEFINE(GroupList, group_list, Group)

typedef struct Layout {
  Fmt *fmt;
  MsArena *arena; /* the tree */
  MsSpan src;
  const MsSpan *lines;
  size_t nlines;
  GroupList groups;
  uint32_t *by_open; /* by offset of an opening token: group index + 1 */
  uint32_t *by_item; /* by offset of a group's first item: group index + 1 */
} Layout;

static inline Group *lay_group_at(const Layout *l, size_t gid) {
  return &((Group *)l->groups.ptr)[gid];
}

static inline MsSpan lay_text(const Layout *l, const MsToken *t) {
  return fmt_slice(l->src, t->lo, t->hi);
}

static inline bool lay_is_comment(const Node *n) {
  return n->tok.kind == MS_T_Comment;
}

static inline bool lay_is_trivia(const Node *n) {
  return fmt_layout_token((MsTok)n->tok.kind) || lay_is_comment(n);
}

static inline size_t lay_line_indent(const Layout *l, uint32_t line) {
  return fmt_indent_of(l->lines[line - 1]);
}

static inline uint32_t *lay_slot(const Layout *l, uint32_t *table, uint32_t offset) {
  return offset <= l->src.len ? &table[offset] : NULL;
}

static inline int32_t lay_lookup(const Layout *l, const uint32_t *table, uint32_t offset) {
  return offset <= l->src.len ? (int32_t)table[offset] - 1 : -1;
}

/* ---- which groups hold parameters ---- */

static void lay_parameters(Layout *l, MsParams params);

static void lay_type(Layout *l, const MsTypeRef *t) {
  if (t == NULL) {
    return;
  }
  if (t->kind == MS_TYPE_NAMED) {
    for (uint32_t i = 0; i < t->args.len; i++) {
      lay_type(l, t->args.ptr[i]);
    }
  } else {
    lay_parameters(l, t->params);
    lay_type(l, t->result);
  }
}

/* Offset of the token that starts `p`: its `var` or `move` keyword when it has one, else its name. */
static uint32_t lay_param_start(const Layout *l, const MsParam *p) {
  const char *keyword;
  if (p->moving) {
    keyword = "move";
  } else if (p->is_mutable) {
    keyword = "var";
  } else {
    return p->pos.offset;
  }
  const MsSpan before = fmt_trim_end(fmt_slice(l->src, 0, p->pos.offset));
  if (!fmt_ends(before, keyword)) {
    return p->pos.offset;
  }
  return (uint32_t)(before.len - ms_span_of_text(keyword).len);
}

static void lay_parameters(Layout *l, MsParams params) {
  if (params.len > 0) {
    const int32_t g = lay_lookup(l, l->by_item, lay_param_start(l, params.ptr[0]));
    if (g >= 0) {
      lay_group_at(l, (size_t)g)->parameters = true;
      lay_group_at(l, (size_t)g)->items = true;
    }
  }
  for (uint32_t i = 0; i < params.len; i++) {
    lay_type(l, params.ptr[i]->ty);
  }
}

static void lay_func(Layout *l, const MsFunc *f) {
  lay_parameters(l, f->params);
  lay_type(l, f->result);
}

static void lay_declaration(Layout *l, const MsDecl *d) {
  switch ((MsDeclKind)d->kind) {
  case MS_D_FN:
    lay_func(l, &d->u.fn);
    break;
  case MS_D_TYPE:
    for (uint32_t i = 0; i < d->u.type.fields.len; i++) {
      lay_type(l, d->u.type.fields.ptr[i]->ty);
    }
    break;
  case MS_D_ENUM:
    for (uint32_t i = 0; i < d->u.enumeration.cases.len; i++) {
      lay_parameters(l, d->u.enumeration.cases.ptr[i]->fields);
    }
    break;
  case MS_D_ALIAS:
    for (uint32_t i = 0; i < d->u.alias.targets.len; i++) {
      lay_type(l, d->u.alias.targets.ptr[i]);
    }
    break;
  case MS_D_INTERFACE:
    for (uint32_t i = 0; i < d->u.iface.methods.len; i++) {
      lay_func(l, &d->u.iface.methods.ptr[i]->func);
    }
    break;
  case MS_D_IMPL:
    for (uint32_t i = 0; i < d->u.impl.methods.len; i++) {
      lay_func(l, &d->u.impl.methods.ptr[i]->func);
    }
    break;
  case MS_D_CONST:
  case MS_D_TEST:
    break;
  }
}

/* ---- tokens and trees ---- */

/* The tokens with each line's trailing `//` comment added as a Comment token. Comments are
 * recovered only outside lexer tokens, so `//` and interpolation inside strings never become
 * formatter instructions. */
static MsToken *lay_layout_tokens(Layout *l, const MsToken *tokens, size_t ntokens, size_t *count) {
  uint32_t *last = MS_ARENA_NEW_ARRAY(l->arena, uint32_t, l->nlines + 2);
  memset(last, 0, (l->nlines + 2) * sizeof *last);
  for (size_t i = 0; i < ntokens; i++) {
    if (!fmt_layout_token((MsTok)tokens[i].kind) && tokens[i].pos.line <= l->nlines) {
      last[tokens[i].pos.line] = tokens[i].pos.column - 1 + (tokens[i].hi - tokens[i].lo);
    }
  }
  TokenList comments = {0};
  size_t offset = 0;
  for (size_t index = 0; index < l->nlines; index++) {
    const MsSpan line = l->lines[index];
    const size_t tail = last[index + 1];
    if (tail <= line.len) {
      const size_t at = fmt_find(fmt_slice(line, tail, line.len), ms_span_of_text("//"));
      if (at != FMT_NONE) {
        const size_t column = tail + at;
        const MsSpan text = fmt_trim_end_set(fmt_slice(line, column, line.len), " \t");
        MsToken comment = {.kind = MS_T_Comment,
                           .lo = (uint32_t)(offset + column),
                           .hi = (uint32_t)(offset + column + text.len)};
        comment.pos = (MsPos){(uint32_t)(offset + column), (uint32_t)index + 1, (uint32_t)column + 1};
        comment.end = comment.pos;
        token_list_push(&comments, comment);
      }
    }
    offset += line.len + 1;
  }
  const MsToken *found = comments.ptr;
  const size_t nfound = comments.len;
  MsToken *result = MS_ARENA_NEW_ARRAY(l->arena, MsToken, ntokens + nfound + 1);
  size_t n = 0, next = 0;
  for (size_t i = 0; i < ntokens; i++) {
    while (next < nfound && found[next].pos.offset <= tokens[i].pos.offset) {
      result[n++] = found[next++];
    }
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
    const MsToken token = tokens[*at];
    (*at)++;
    Node node = {.tok = token, .group = -1, .space = false};
    if (!fmt_layout_token((MsTok)token.kind) && token.kind != MS_T_Comment) {
      token_list_push(code, token);
      const size_t n = code->len;
      node.space = n > 1 && fmt_token_space(code->ptr, n - 1);
    }
    const int end = token.kind == MS_T_LParen   ? MS_T_RParen
                  : token.kind == MS_T_LBracket ? MS_T_RBracket
                  : token.kind == MS_T_LBrace   ? MS_T_RBrace
                                                : -1;
    if (end >= 0) {
      bool items = token.kind != MS_T_LParen;
      const size_t ncode = code->len;
      if (ncode > 1) {
        const MsToken *before = &code->ptr[ncode - 2];
        items = items || before->kind == MS_T_Name || before->kind == MS_T_RParen ||
                before->kind == MS_T_RBracket || before->kind == MS_T_Fn;
      }
      const Nodes children = lay_sequence_tree(l, tokens, ntokens, at, code, end);
      const MsToken close_token = tokens[*at];
      token_list_push(code, close_token);
      (*at)++;
      // Only a nested suite keeps a group multi-line; authored line breaks otherwise
      // collapse when the group fits.
      bool force = false;
      for (size_t i = 0; i < children.len; i++) {
        force = force || children.ptr[i].tok.kind == MS_T_Newline;
      }
      const size_t gid = l->groups.len;
      *lay_slot(l, l->by_open, token.pos.offset) = (uint32_t)gid + 1;
      for (size_t i = 0; i < children.len; i++) {
        if (!lay_is_trivia(&children.ptr[i])) {
          uint32_t *slot = lay_slot(l, l->by_item, children.ptr[i].tok.pos.offset);
          if (slot != NULL) {
            *slot = (uint32_t)gid + 1;
          }
          break;
        }
      }
      group_list_push(&l->groups, ((Group){.open = token,
                                           .close = close_token,
                                           .nodes = children,
                                           .force = force,
                                           .items = items}));
      node.group = (int32_t)gid;
    }
    node_list_push(&nodes, node);
  }
  Nodes result = {.len = nodes.len};
  Node *copy = MS_ARENA_NEW_ARRAY(l->arena, Node, result.len + 1);
  if (result.len != 0) {
    memcpy(copy, nodes.ptr, result.len * sizeof(Node));
  }
  node_list_free(&nodes);
  result.ptr = copy;
  return result;
}

/* ---- rendering ---- */

/* The `.` of `?.`: a line cannot start with `?.`, so a chain never breaks there. */
static bool lay_optional_dot(Nodes nodes, size_t index) {
  return nodes.ptr[index].tok.kind == MS_T_Dot && index > 0 && nodes.ptr[index - 1].tok.kind == MS_T_Question;
}

static void lay_flat(const Layout *l, Nodes nodes, MsStrBuild *out) {
  const size_t start = ms_strbuild_length(out);
  for (size_t i = 0; i < nodes.len; i++) {
    const Node *node = &nodes.ptr[i];
    if (lay_is_trivia(node)) {
      continue;
    }
    if (ms_strbuild_length(out) != start && node->space) {
      ms_strbuild_append_byte(out, (uint8_t)(' '));
    }
    if (node->group >= 0) {
      const Group *g = lay_group_at(l, (size_t)node->group);
      fmt_put(out, lay_text(l, &g->open));
      lay_flat(l, g->nodes, out);
      fmt_put(out, lay_text(l, &g->close));
    } else {
      fmt_put(out, lay_text(l, &node->tok));
    }
  }
}

/* The flat text of `nodes` as a string in the arena. */
static MsSpan lay_flat_text(const Layout *l, Nodes nodes) {
  MsStrBuild out = {0};
  lay_flat(l, nodes, &out);
  return fmt_take(l->fmt, &out);
}

/* The width in scalars of the flat text of `nodes`. */
static size_t lay_flat_width(const Layout *l, Nodes nodes) {
  MsStrBuild out = {0};
  lay_flat(l, nodes, &out);
  const size_t width = fmt_chars(fmt_tail(&out, 0));
  ms_strbuild_free(&out);
  return width;
}

/* Splits at the first-level `separator` tokens: slices of `nodes`, pushed on `parts` as Nodes. */
static bool lay_separator_matches(MsTok kind, MsTok separator) {
  if (kind == separator) {
    return true;
  }
  MsBinaryOp a, b;
  return parse_binary_op(kind, &a) && parse_binary_op(separator, &b) &&
         ms_binary_precedence(a) == ms_binary_precedence(b) && ms_binary_precedence(a) >= 9;
}

static void lay_split(Nodes nodes, MsTok separator, NodesList *parts) {
  parts->len = 0;
  size_t start = 0;
  for (size_t i = 0; i < nodes.len; i++) {
    const Node *node = &nodes.ptr[i];
    if (node->group >= 0 || !lay_separator_matches((MsTok)node->tok.kind, separator) ||
        lay_optional_dot(nodes, i)) {
      continue;
    }
    size_t end = i;
    if (separator == MS_T_Comma) {
      end++;
      // A trailing comment explains the item before this comma.
      while (end < nodes.len && nodes.ptr[end].tok.kind == MS_T_Comment &&
             nodes.ptr[end].tok.pos.line == node->tok.pos.line) {
        end++;
      }
    }
    if (end > start) {
      nodes_list_push(parts, ((Nodes){nodes.ptr + start, end - start}));
    }
    start = end;
  }
  if (start < nodes.len) {
    nodes_list_push(parts, ((Nodes){nodes.ptr + start, nodes.len - start}));
  }
}

static size_t lay_split_breaker(Nodes nodes, int breaker, NodesList *parts) {
  if (parts->len == 1 && breaker >= 0) {
    lay_split(nodes, (MsTok)breaker, parts);
  }
  return parts->len;
}

/* Pack atomic list values into rows using their printed width. */
static bool lay_simple_items(const Nodes *parts, size_t count) {
  for (size_t p = 0; p < count; p++) {
    size_t values = 0;
    for (size_t i = 0; i < parts[p].len; i++) {
      const Node *node = &parts[p].ptr[i];
      if (fmt_layout_token((MsTok)node->tok.kind) || node->tok.kind == MS_T_Comma) {
        continue;
      }
      if (node->group >= 0 || node->tok.kind == MS_T_Comment) {
        return false;
      }
      values++;
    }
    if (values != 1) {
      return false;
    }
  }
  return count > 1;
}

/* The part of a source line after a parameter list that belongs to the same signature: the return
 * type, up to the suite colon, or up to the comma or closing delimiter that ends an enclosing
 * parameter. */
static MsSpan lay_signature_tail(MsSpan tail) {
  int depth = 0;
  for (size_t i = 0; i < tail.len; i++) {
    const char b = (char)tail.ptr[i];
    if (b == '(' || b == '[' || b == '{') {
      depth++;
    } else if (b == ')' || b == ']' || b == '}') {
      if (depth == 0) {
        return fmt_slice(tail, 0, i);
      }
      depth--;
    } else if ((b == ':' || b == ',') && depth == 0) {
      return fmt_slice(tail, 0, i);
    }
  }
  return tail;
}

static bool lay_has_comment(Nodes nodes) {
  for (size_t i = 0; i < nodes.len; i++) {
    if (nodes.ptr[i].tok.kind == MS_T_Comment) {
      return true;
    }
  }
  return false;
}

/* Drops an authored trailing comma when the group has no comments or suites, so a group that
 * collapses onto one line reads cleanly. */
static Nodes lay_trim_trailing_comma(Nodes nodes) {
  ptrdiff_t last = (ptrdiff_t)nodes.len - 1;
  while (last >= 0 && fmt_layout_token((MsTok)nodes.ptr[last].tok.kind)) {
    last--;
  }
  if (last < 0 || nodes.ptr[last].group >= 0 || nodes.ptr[last].tok.kind != MS_T_Comma ||
      lay_has_comment(nodes)) {
    return nodes;
  }
  return (Nodes){nodes.ptr, (size_t)last};
}

/* The binding level of the operator at nodes[index] (`or` 1, ... member dot 12), or -1 when the
 * node is not one the layout breaks at. */
static int lay_precedence(Nodes nodes, size_t index) {
  const MsTok kind = (MsTok)nodes.ptr[index].tok.kind;
  if (kind == MS_T_Dot) {
    return lay_optional_dot(nodes, index) ? -1 : 12;
  }
  MsBinaryOp op;
  return parse_binary_op(kind, &op) ? ms_binary_precedence(op) : -1;
}

/* The operator the layout breaks at: the lowest precedence one among the first-level nodes, and
 * how many of it there are. -1 for none. */
static int lay_layout_operators(Nodes nodes, size_t *count_out) {
  int selected = -1;
  int level = 13;
  size_t count = 0;
  for (size_t index = 0; index < nodes.len; index++) {
    const Node *node = &nodes.ptr[index];
    if (node->tok.kind == MS_T_Newline || node->tok.kind == MS_T_Fn) {
      *count_out = 0;
      return -1; // operators here belong to a callable body or type
    }
    if (node->group >= 0) {
      continue;
    }
    const int p = lay_precedence(nodes, index);
    if (p < 0) {
      continue;
    }
    if (p < level) {
      selected = node->tok.kind;
      level = p;
      count = 1;
    } else if (p == level) {
      count++;
    }
  }
  *count_out = count;
  return selected;
}

static void lay_item(const Layout *l, Nodes nodes, size_t indent, MsStrBuild *out);
static void lay_group(const Layout *l, size_t gid, size_t indent, size_t column, size_t following, MsStrBuild *out);
static void lay_sequence(const Layout *l, Nodes nodes, size_t indent, size_t column, bool prefix,
                         MsStrBuild *out);

/* The items of a broken group, one per line, with a trailing comma when `trailing`. */
static void lay_group_items(const Layout *l, const Group *g, Nodes nodes, const Nodes *parts, size_t nparts,
                            bool trailing, size_t indent, MsStrBuild *out) {
  // A comma after a callback body would belong to the body.
  for (size_t i = 0; i < nodes.len; i++) {
    trailing = trailing && nodes.ptr[i].tok.kind != MS_T_Comment && nodes.ptr[i].tok.kind != MS_T_Fn;
  }
  for (size_t i = 0; i < nparts; i++) {
    const size_t start = ms_strbuild_length(out);
    ms_strbuild_append_byte(out, (uint8_t)('\n'));
    lay_item(l, parts[i], indent + 4, out);
    if (ms_strbuild_length(out) == start + 1) {
      out->bytes.len = start;
    } else if (trailing && i + 1 == nparts) {
      bool has_layout = false;
      for (size_t k = 0; k < parts[i].len; k++) {
        has_layout = has_layout || fmt_layout_token((MsTok)parts[i].ptr[k].tok.kind);
      }
      if (!has_layout) {
        ms_strbuild_append_byte(out, (uint8_t)(','));
      }
    }
  }
  ms_strbuild_append_byte(out, (uint8_t)('\n'));
  fmt_spaces(out, indent);
  fmt_put(out, lay_text(l, &g->close));
}

/* The width after a group's closing delimiter that shares its last line. */
static size_t lay_suffix_width(const Layout *l, const Group *g, size_t following) {
  if (!g->parameters) {
    return following;
  }
  const MsSpan line = l->lines[g->close.pos.line - 1];
  const size_t from = g->close.pos.column - 1 + (g->close.hi - g->close.lo);
  // A callback body and enclosing arguments do not belong to its signature, and neither do
  // sibling parameters after a function-typed parameter.
  return from <= line.len ? fmt_chars(lay_signature_tail(fmt_slice(line, from, line.len))) : 0;
}

/* Writes the group on one line when its contents lay out without a break: a child's complexity
 * or width can expand the containing argument. */
static bool lay_try_one_line(const Layout *l, const Group *g, Nodes nodes, size_t indent, size_t column,
                             MsStrBuild *out) {
  MsStrBuild trial = {0};
  lay_sequence(l, nodes, indent, column + (g->open.hi - g->open.lo), false, &trial);
  const bool one_line = fmt_find_byte(fmt_tail(&trial, 0), '\n') == FMT_NONE;
  if (one_line) {
    fmt_put(out, lay_text(l, &g->open));
    fmt_put(out, fmt_tail(&trial, 0));
    fmt_put(out, lay_text(l, &g->close));
  }
  ms_strbuild_free(&trial);
  return one_line;
}

/* Width of the text after a group on its line, up to the next group that has its own continuation
 * boundary: its contents must not force this group (such as a list before a map callback) to
 * expand as well. */
static size_t lay_following_width(const Layout *l, Nodes rest, bool clause) {
  NodeList tail = {0};
  for (size_t i = 0; i < rest.len; i++) {
    Node next = rest.ptr[i];
    if (next.tok.kind == MS_T_Newline || next.tok.kind == MS_T_Comment ||
        (clause && next.tok.kind == MS_T_Colon)) {
      break;
    }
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
  size_t following = lay_flat_width(l, nodes);
  if (nodes.len > 0 && nodes.ptr[0].space) {
    following++;
  }
  node_list_free(&tail);
  return following;
}

/* An item's enclosing delimiters already allow continuation lines. Break its operators directly
 * rather than inserting another pair of parentheses. */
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
  for (size_t i = 0; i <= rendered.len; i++) {
    if (i == rendered.len || rendered.ptr[i] == '\n') {
      long_line = long_line || fmt_chars(fmt_slice(rendered, start, i)) > FMT_WIDTH;
      start = i + 1;
    }
  }
  if (!long_line || (breaker == MS_T_Dot && count < 2) || fmt_is_comparison((MsTok)breaker)) {
    fmt_put(out, fmt_tail(&text, 0)); // keep comparison operands together
    ms_strbuild_free(&text);
    return;
  }
  ms_strbuild_free(&text);
  NodesList parts = {0};
  lay_split(nodes, (MsTok)breaker, &parts);
  const Nodes *list = parts.ptr;
  for (size_t index = 0; index < parts.len; index++) {
    if (index > 0) {
      ms_strbuild_append_byte(out, (uint8_t)('\n'));
    }
    lay_sequence(l, list[index], indent, indent, true, out);
  }
  nodes_list_free(&parts);
}

static void lay_packed(const Layout *l, const Group *g, const Nodes *parts, size_t nparts, size_t indent,
                       MsStrBuild *out) {
  fmt_put(out, lay_text(l, &g->open));
  size_t column = 0;
  for (size_t i = 0; i < nparts; i++) {
    const MsSpan text = lay_flat_text(l, parts[i]);
    const size_t width = fmt_chars(text);
    if (column == 0 || column + 1 + width > FMT_WIDTH) {
      ms_strbuild_append_byte(out, (uint8_t)('\n'));
      fmt_spaces(out, indent + 4);
      column = indent + 4;
    } else {
      ms_strbuild_append_byte(out, (uint8_t)(' '));
      column += 1;
    }
    fmt_put(out, text);
    column += width;
  }
  ms_strbuild_append_byte(out, (uint8_t)('\n'));
  fmt_spaces(out, indent);
  fmt_put(out, lay_text(l, &g->close));
}

/* The operator a group breaks at, or -1. */
static int lay_group_breaker(const Group *g, Nodes nodes) {
  size_t count;
  int breaker = lay_layout_operators(nodes, &count);
  if (g->items || (breaker == MS_T_Dot && count < 2) || (breaker >= 0 && fmt_is_comparison((MsTok)breaker))) {
    breaker = -1; // keep each comparison or item group intact
  }
  return breaker;
}

static void lay_group(const Layout *l, size_t gid, size_t indent, size_t column, size_t following, MsStrBuild *out) {
  const Group *g = lay_group_at(l, gid);
  const Nodes nodes = lay_trim_trailing_comma(g->nodes);
  MsStrBuild flat_buf = {0};
  fmt_put(&flat_buf, lay_text(l, &g->open));
  lay_flat(l, nodes, &flat_buf);
  fmt_put(&flat_buf, lay_text(l, &g->close));
  const MsSpan flat = fmt_take(l->fmt, &flat_buf);
  const size_t suffix = lay_suffix_width(l, g, following);
  bool force = g->force || column + fmt_chars(flat) + suffix > FMT_WIDTH || lay_has_comment(nodes);
  const int breaker = lay_group_breaker(g, nodes);
  NodesList parts_buf = {0};
  lay_split(nodes, MS_T_Comma, &parts_buf);
  size_t nparts = parts_buf.len;
  if (nparts == 0) {
    fmt_put(out, flat);
    nodes_list_free(&parts_buf);
    return;
  }
  const bool comma_separated = nparts > 1;
  if (!force) {
    if (lay_try_one_line(l, g, nodes, indent, column, out)) {
      nodes_list_free(&parts_buf);
      return;
    }
  }
  nparts = lay_split_breaker(nodes, breaker, &parts_buf);
  const Nodes *parts = parts_buf.ptr;
  if (g->list && !g->force && lay_simple_items(parts, nparts)) {
    lay_packed(l, g, parts, nparts, indent, out);
    nodes_list_free(&parts_buf);
    return;
  }
  // Keep an opener's trailing comment on its original line.
  fmt_put(out, lay_text(l, &g->open));
  if (nodes.len > 0 && nodes.ptr[0].tok.kind == MS_T_Comment &&
      nodes.ptr[0].tok.pos.line == g->open.pos.line) {
    ms_strbuild_append_text(out, "  ");
    fmt_put(out, lay_text(l, &nodes.ptr[0].tok));
    const Nodes remaining = {nodes.ptr + 1, nodes.len - 1};
    lay_split(remaining, MS_T_Comma, &parts_buf);
    nparts = lay_split_breaker(remaining, breaker, &parts_buf);
    parts = parts_buf.ptr;
  }
  const bool trailing = comma_separated && (g->items || g->parameters || g->list) &&
                        (g->open.kind == MS_T_LParen || g->open.kind == MS_T_LBracket);
  lay_group_items(l, g, nodes, parts, nparts, trailing, indent, out);
  nodes_list_free(&parts_buf);
}

/* The writer of `sequence`: output text plus the column and indentation of its last line. */
typedef struct SeqWriter {
  MsStrBuild *out;
  size_t start;
  size_t column;
  size_t line_indent;
} SeqWriter;

static void seq_measure_from(SeqWriter *w, size_t start) {
  const MsSpan text = fmt_tail(w->out, start);
  const size_t newline = fmt_rfind_byte(text, '\n');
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
  fmt_put(w->out, text);
  seq_measure_from(w, start);
}

static bool seq_is_empty(const SeqWriter *w) {
  return ms_strbuild_length(w->out) == w->start;
}

static void lay_sequence(const Layout *l, Nodes nodes, size_t indent, size_t column, bool prefix,
                         MsStrBuild *out) {
  SeqWriter w = {.out = out, .start = ms_strbuild_length(out), .column = column, .line_indent = indent};
  int64_t first_indent = 0;
  for (size_t i = 0; i < nodes.len; i++) {
    // A leading comment may sit off the code's indentation.
    if (!lay_is_trivia(&nodes.ptr[i])) {
      first_indent = (int64_t)lay_line_indent(l, nodes.ptr[i].tok.pos.line);
      break;
    }
  }
  bool pending = false, suite = false;
  uint32_t last_line = 0;
  for (size_t index = 0; index < nodes.len; index++) {
    const Node *node = &nodes.ptr[index];
    if (fmt_layout_token((MsTok)node->tok.kind)) {
      pending = pending || node->tok.kind == MS_T_Newline;
      suite = suite || node->tok.kind == MS_T_Newline;
      continue;
    }
    const bool comment = node->tok.kind == MS_T_Comment;
    if (comment && last_line != node->tok.pos.line && !seq_is_empty(&w)) {
      pending = true;
    }
    if (!seq_is_empty(&w) && !pending && !suite && last_line != 0 && last_line != node->tok.pos.line) {
      // An original line break joins this line to the output line. A suite opened here is
      // indented relative to the line that holds its header.
      first_indent = (int64_t)lay_line_indent(l, node->tok.pos.line);
    }
    if (seq_is_empty(&w) || pending) {
      if (!seq_is_empty(&w)) {
        seq_write(&w, ms_span_of_text("\n"));
        for (uint32_t line = last_line + 1; line < node->tok.pos.line; line++) {
          if (fmt_is_blank(l->lines[line - 1])) {
            seq_write(&w, ms_span_of_text("\n"));
            break;
          }
        }
      }
      w.line_indent = indent;
      if (suite) {
        const int64_t shifted =
            (int64_t)indent + (int64_t)lay_line_indent(l, node->tok.pos.line) - first_indent;
        w.line_indent = shifted > 0 ? (size_t)shifted : 0;
      }
      if (prefix || !seq_is_empty(&w)) {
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
      const Nodes rest = {nodes.ptr + index + 1, nodes.len - index - 1};
      const size_t following = lay_following_width(l, rest, false);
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
  switch ((MsExprKind)e->kind) {
  case MS_E_CALL: {
    if (e->u.call.args.len == 0) {
      return;
    }
    // Interpolation is part of one atomic string token.
    const int32_t g = lay_lookup(l, l->by_item, e->u.call.args.ptr[0].pos.offset);
    if (g < 0) {
      return;
    }
    lay_group_at(l, (size_t)g)->items = true;
    for (uint32_t i = 0; i < e->u.call.args.len; i++) {
      if (fmt_block_lambda(e->u.call.args.ptr[i].value)) {
        lay_group_at(l, (size_t)g)->force = true;
      }
    }
    break;
  }
  case MS_E_LIST: {
    const int32_t g = lay_lookup(l, l->by_open, e->pos.offset);
    if (g >= 0) {
      lay_group_at(l, (size_t)g)->list = true;
    }
    break;
  }
  case MS_E_LAMBDA:
    lay_parameters(l, e->u.lambda.params);
    break;
  default:
    break;
  }
}

static bool lay_import_clauses(MsSpan text, Nodes nodes, size_t index, const Group *g) {
  if (g->open.kind != MS_T_LParen || index < 1 || nodes.ptr[index - 1].tok.kind != MS_T_Import) {
    return false;
  }
  for (size_t k = 0; k < g->nodes.len; k++) {
    if (g->nodes.ptr[k].tok.kind == MS_T_Name && fmt_is(fmt_token_text(text, &g->nodes.ptr[k].tok), "from")) {
      return true;
    }
  }
  return false;
}

/* The width that follows group `index` on its closing line. Only a method call in a chain counts
 * what follows it; other groups (type arguments, clause patterns) keep their own line. */
static size_t lay_group_following(const Layout *l, MsSpan text, Nodes nodes, size_t index, const Group *g) {
  if (g->open.kind != MS_T_LParen) {
    return 0;
  }
  if (index >= 2 && nodes.ptr[index - 1].tok.kind == MS_T_Name && nodes.ptr[index - 2].tok.kind == MS_T_Dot) {
    return lay_following_width(l, (Nodes){nodes.ptr + index + 1, nodes.len - index - 1}, true);
  }
  if (index >= 1 && nodes.ptr[index - 1].tok.kind == MS_T_Import) {
    // The `from "path"` clause shares the closing line.
    const MsSpan rest = fmt_slice(text, g->close.hi, text.len);
    const size_t end = fmt_find_byte(rest, '\n');
    return fmt_chars(end == FMT_NONE ? rest : fmt_slice(rest, 0, end));
  }
  return 0;
}

/* Renders every group of `nodes` flat or broken into `output`, copying the text between them. */
static void layout_render(const Layout *l, MsSpan text, Nodes nodes, MsStrBuild *output) {
  size_t offset = 0;
  for (size_t index = 0; index < nodes.len; index++) {
    if (nodes.ptr[index].group < 0) {
      continue;
    }
    const size_t gid = (size_t)nodes.ptr[index].group;
    const Group *g = lay_group_at(l, gid);
    if (lay_import_clauses(text, nodes, index, g)) {
      continue;
    }
    fmt_put(output, fmt_slice(text, offset, g->open.lo));
    const MsSpan so_far = fmt_tail(output, 0);
    const size_t newline = fmt_rfind_byte(so_far, '\n');
    const MsSpan line = newline == FMT_NONE ? so_far : fmt_slice(so_far, newline + 1, so_far.len);
    lay_group(l, gid, fmt_indent_of(line), fmt_chars(line), lay_group_following(l, text, nodes, index, g),
              output);
    offset = g->close.hi;
  }
  fmt_put(output, fmt_slice(text, offset, text.len));
}

bool fmt_expression_layout(Fmt *f, MsSpan source, MsSpan *out) {
  MsSpan text;
  if (!fmt_group_statement_expressions(f, source, true, &text) ||
      !fmt_group_statement_expressions(f, text, false, &text)) {
    return false;
  }
  MsModule module;
  MsLexed lexed;
  if (!fmt_parse(f, text, &module) || !fmt_lex(f, text, &lexed)) {
    return false;
  }
  MsArena tree = {0};
  SpanList line_buf = {0};
  fmt_split_lines(text, &line_buf);
  Layout l = {.fmt = f, .arena = &tree, .src = text, .lines = line_buf.ptr, .nlines = line_buf.len};
  l.by_open = MS_ARENA_NEW_ARRAY(&tree, uint32_t, text.len + 2);
  l.by_item = MS_ARENA_NEW_ARRAY(&tree, uint32_t, text.len + 2);
  memset(l.by_open, 0, (text.len + 2) * sizeof *l.by_open);
  memset(l.by_item, 0, (text.len + 2) * sizeof *l.by_item);
  size_t ntokens;
  const MsToken *with_comments = lay_layout_tokens(&l, lexed.tokens, lexed.ntokens, &ntokens);
  TokenList code = {0};
  size_t at = 0;
  const Nodes nodes = lay_sequence_tree(&l, with_comments, ntokens, &at, &code, -1);
  token_list_free(&code);
  const MsVisitor visitor = {.ctx = &l, .expr = flags_expr};
  for (uint32_t i = 0; i < module.ndecls; i++) {
    lay_declaration(&l, module.decls[i]);
    ms_walk_decl(&visitor, module.decls[i]);
  }
  MsStrBuild output = {0};
  layout_render(&l, text, nodes, &output);
  *out = fmt_take(f, &output);
  span_list_free(&line_buf);
  group_list_free(&l.groups);
  ms_arena_free(&tree);
  return true;
}
