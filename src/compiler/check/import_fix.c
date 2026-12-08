/* compiler/check/import_fix.c: source edits for import removal, redundant label removal, and `var` rewrites. */
#include "compiler/check/check_internal.h"
#include "compiler/check/drop_labels.h"
#include "compiler/check/mutate_fix.h"

#include "base/chars.h"
#include "base/list.h"
#include "base/message.h"
#include "base/sort.h"
#include "base/strbuild.h"
#include "compiler/syntax/lex.h"
#include "compiler/syntax/walk.h"

/* ---- import removal edit ---- */

typedef struct FixInput {
  MsSpan source;
  const MsToken *tokens;
  size_t count;
  const MsModule *tree;
  const MsImport *item;
  size_t at;   /* index of the binding's name token */
  size_t last; /* index of its last token: the name, or the name after `as` */
} FixInput;

static bool all_space(MsSpan text) {
  for (size_t index = 0; index < text.len; index++) {
    const uint8_t byte = text.ptr[index];
    if (!ms_ascii_is_blank(byte) && byte != '\n' && byte != '\r') {
      return false;
    }
  }
  return true;
}

static MsSpan text_between(MsSpan source, uint32_t from, uint32_t to) {
  MsSpan out = {0};
  return from <= to && ms_span_slice(source, from, to, &out) ? out : (MsSpan){0};
}

static bool has_comment(MsSpan trivia) {
  size_t at = 0;
  return ms_span_find(trivia, ms_span_of_text("//"), &at) || ms_span_find(trivia, ms_span_of_text("/*"), &at);
}

/* The position of byte `offset` of the source. */
static MsPos position_at(MsSpan source, uint32_t offset) {
  MsPos pos = {.offset = offset, .line = 1, .column = 1};
  for (uint32_t index = 0; index < offset; index++) {
    if (source.ptr[index] == '\n') {
      pos.line++;
      pos.column = 1;
    } else {
      pos.column++;
    }
  }
  return pos;
}

/* The first token at or after the statement's `import` keyword. */
static size_t statement_start(const FixInput *in) {
  size_t first = 0;
  while (first < in->count && in->tokens[first].pos.offset < in->item->pos.offset) {
    first++;
  }
  return first;
}

/* Whether the binding sits inside `import ( ... from ... )`. */
static bool in_group(const FixInput *in) {
  const size_t first = statement_start(in);
  if (first + 1 >= in->count || in->tokens[first + 1].kind != MS_T_LParen) {
    return false;
  }
  for (size_t index = first + 2; index < in->count && in->tokens[index].kind != MS_T_RParen; index++) {
    const MsToken *token = &in->tokens[index];
    if (token->kind == MS_T_Name && ms_span_is_text(text_between(in->source, token->pos.offset, token->end.offset), "from")) {
      return true;
    }
  }
  return false;
}

/* The offset after the matching close parenthesis of the group the statement opens. */
static bool statement_end(const FixInput *in, uint32_t *end) {
  size_t depth = 0;
  for (size_t index = statement_start(in) + 1; index < in->count; index++) {
    const MsTok kind = (MsTok)in->tokens[index].kind;
    depth += kind == MS_T_LParen;
    if (kind == MS_T_RParen) {
      if (depth == 0) {
        return false;
      }
      depth--;
      if (depth == 0) {
        *end = in->tokens[index].end.offset;
        return true;
      }
    }
  }
  return false;
}

/* The offset after this clause's path string and the comma that follows it. */
static bool clause_end(const FixInput *in, uint32_t *end) {
  size_t index = statement_start(in);
  while (index < in->count && in->tokens[index].pos.offset < in->item->clause.offset) {
    index++;
  }
  while (index < in->count && in->tokens[index].kind != MS_T_String) {
    index++;
  }
  if (index == in->count) {
    return false;
  }
  uint32_t at = in->tokens[index].end.offset;
  while (at < in->source.len && ms_ascii_is_blank(in->source.ptr[at])) {
    at++;
  }
  *end = at < in->source.len && in->source.ptr[at] == ',' ? at + 1 : at;
  return true;
}

/* The byte range that deletes the binding's clause from a grouped import, or the whole statement; a clause
 * alone on its line takes the line. */
static bool group_removal(const FixInput *in, bool statement, uint32_t *from, uint32_t *to) {
  const uint32_t start = statement ? in->item->pos.offset : in->item->clause.offset;
  uint32_t end = 0;
  if (!(statement ? statement_end(in, &end) : clause_end(in, &end))) {
    return false;
  }
  uint32_t line_start = start;
  while (line_start > 0 && in->source.ptr[line_start - 1] != '\n') {
    line_start--;
  }
  uint32_t line_end = end;
  while (line_end < in->source.len && in->source.ptr[line_end] != '\n') {
    line_end++;
  }
  const bool alone = all_space(text_between(in->source, line_start, start)) &&
                     all_space(text_between(in->source, end, line_end));
  *from = alone ? line_start : start;
  *to = alone ? (line_end < in->source.len ? line_end + 1 : line_end) : end;
  return true;
}

/* Whether the statement holds only this clause. */
static bool only_clause(const FixInput *in) {
  for (uint32_t index = 0; index < in->tree->nimports; index++) {
    const MsImport *other = &in->tree->imports[index];
    if (other->pos.offset == in->item->pos.offset && other->clause.offset != in->item->clause.offset) {
      return false;
    }
  }
  return true;
}

static bool fix_group(const FixInput *in, MsImportFix *fix) {
  uint32_t from = 0;
  uint32_t to = 0;
  if (!group_removal(in, only_clause(in), &from, &to)) {
    return false;
  }
  *fix = (MsImportFix){.pos = position_at(in->source, from), .end = position_at(in->source, to), .text = ms_string_empty()};
  return true;
}

/* The comments between two tokens, kept when the binding goes. */
static MsString kept_comments(const FixInput *in, uint32_t from, uint32_t to) {
  const MsSpan trivia = text_between(in->source, from, to);
  return has_comment(trivia) ? ms_string_from_span(trivia) : ms_string_empty();
}

/* One binding among several of one clause: it goes with a neighbouring comma. */
static bool fix_among(const FixInput *in, MsImportFix *fix) {
  const MsToken *tokens = in->tokens;
  const size_t at = in->at, last = in->last;
  const bool final = last + 2 >= in->count || tokens[last + 2].kind == MS_T_RParen;
  const bool previous_comma = at > 0 && tokens[at - 1].kind == MS_T_Comma;
  if (last + 1 < in->count && tokens[last + 1].kind == MS_T_Comma && !(final && previous_comma)) {
    const MsToken *comma = &tokens[last + 1];
    MsPos end = comma->end;
    if (last + 2 < in->count && tokens[last + 2].pos.line == comma->end.line) {
      end = tokens[last + 2].pos;
    }
    *fix = (MsImportFix){.pos = tokens[at].pos, .end = end,
                         .text = kept_comments(in, tokens[last].end.offset, comma->pos.offset)};
    return true;
  }
  if (previous_comma) {
    const MsToken *comma = &tokens[at - 1];
    const MsPos end = last + 1 < in->count && tokens[last + 1].kind == MS_T_Comma ? tokens[last + 1].end : tokens[last].end;
    *fix = (MsImportFix){.pos = comma->pos, .end = end, .text = kept_comments(in, comma->end.offset, tokens[at].pos.offset)};
    return true;
  }
  return false;
}

/* Extends a deletion to the rest of its line when nothing else is on it. */
static void take_line(const FixInput *in, MsImportFix *fix) {
  const MsSpan tail = text_between(in->source, fix->end.offset, (uint32_t)in->source.len);
  size_t first = 0;
  while (first < tail.len && tail.ptr[first] != '\n') {
    first++;
  }
  if (first < tail.len && all_space(ms_span_of(tail.ptr, first))) {
    fix->end.offset += (uint32_t)first + 1;
    fix->end.line += 1;
    fix->end.column = 1;
  } else if (all_space(tail)) {
    fix->end.offset = (uint32_t)in->source.len;
    fix->end.column += (uint32_t)tail.len;
  }
}

/* The only binding of its statement: the whole statement goes, with the comments inside it. */
static bool fix_statement(const FixInput *in, MsImportFix *fix) {
  MsPos end = in->tokens[in->at].end;
  MsStrBuild comments = ms_strbuild_new();
  uint32_t previous = in->item->pos.offset;
  for (size_t index = 0; index < in->count; index++) {
    const MsToken *token = &in->tokens[index];
    if (token->pos.offset < in->item->pos.offset) {
      continue;
    }
    const MsSpan trivia = text_between(in->source, previous, token->pos.offset);
    if (has_comment(trivia)) {
      ms_strbuild_append(&comments, trivia);
    }
    previous = token->end.offset;
    if (token->kind == MS_T_String) {
      end = token->end;
      break;
    }
  }
  const bool kept = ms_strbuild_length(&comments) != 0;
  *fix = (MsImportFix){.pos = in->item->pos, .end = end, .text = ms_strbuild_finish(&comments)};
  if (!kept) {
    take_line(in, fix);
  }
  return true;
}

bool ms_import_fix(MsArena *arena, const MsModule *tree, uint32_t index, MsSpan source, MsImportFix *fix) {
  MsLexed lexed = {0};
  MsDiag diag = {0};
  if (!ms_lex(arena, source, &lexed, &diag)) {
    return false;
  }
  FixInput in = {.source = source, .tokens = lexed.tokens, .count = lexed.ntokens, .tree = tree,
                 .item = &tree->imports[index]};
  while (in.at < in.count && in.tokens[in.at].pos.offset != in.item->name_pos.offset) {
    in.at++;
  }
  if (in.at == in.count) {
    return false;
  }
  in.last = in.item->local_pos.offset != in.item->name_pos.offset ? in.at + 2 : in.at;
  if (in.last >= in.count) {
    return false;
  }
  uint32_t siblings = 0;
  for (uint32_t other = 0; other < tree->nimports; other++) {
    siblings += tree->imports[other].clause.offset == in.item->clause.offset;
  }
  if (siblings == 1 && in_group(&in)) {
    return fix_group(&in, fix);
  }
  return siblings > 1 ? fix_among(&in, fix) : fix_statement(&in, fix);
}

/* ---- redundant label removal ---- */

enum { MAX_PARAMS = 64 };

typedef struct Cut {
  size_t from, to;
} Cut;

MS_LIST_DEFINE(CutList, cut_list, Cut)

typedef struct Scan {
  const MsCheckProgram *program;
  const MsFacts *facts;
  MsSpan source;
  CutList cuts;
} Scan;

static int64_t cut_order(uint8_t *env, const uint8_t *a, const uint8_t *b) {
  (void)env;
  const Cut *x = (const void *)a;
  const Cut *y = (const void *)b;
  return x->from == y->from ? 0 : (x->from < y->from ? -1 : 1);
}

/* Cuts the label `name` and its colon from the gap [from, to) that precedes the argument's value. A gap with
 * comments keeps them: only the name, and the colon with the blanks after it, go. */
static void drop_label(Scan *scan, size_t from, size_t to, size_t name_len) {
  const MsSpan gap = ms_span_of(scan->source.ptr + from, to - from);
  bool commented = false;
  for (size_t i = 0; i + 1 < gap.len; i++) {
    commented = commented || (gap.ptr[i] == '/' && (gap.ptr[i + 1] == '/' || gap.ptr[i + 1] == '*'));
  }
  if (!commented) {
    cut_list_push(&scan->cuts, (Cut){from, to});
    return;
  }
  size_t colon = name_len;
  while (colon < gap.len && gap.ptr[colon] != ':') {
    if (gap.ptr[colon] == '/' && colon + 1 < gap.len && gap.ptr[colon + 1] == '/') {
      while (colon < gap.len && gap.ptr[colon] != '\n') {
        colon++;
      }
    } else if (gap.ptr[colon] == '/' && colon + 1 < gap.len && gap.ptr[colon + 1] == '*') {
      colon += 2;
      while (colon + 1 < gap.len && !(gap.ptr[colon] == '*' && gap.ptr[colon + 1] == '/')) {
        colon++;
      }
      colon += 2;
    } else {
      colon++;
    }
  }
  if (colon >= gap.len) {
    return;
  }
  size_t spaces = colon + 1;
  while (spaces < gap.len && (gap.ptr[spaces] == ' ' || gap.ptr[spaces] == '\t')) {
    spaces++;
  }
  cut_list_push(&scan->cuts, (Cut){from, from + name_len});
  cut_list_push(&scan->cuts, (Cut){from + colon, from + spaces});
}

/* The parameter of `call` that the written expression `node` fills, or -1. */
static int parameter_of(const MsCall *call, MsNode node) {
  for (uint32_t p = 0; p < call->arg_count; p++) {
    if (call->args[p].source == MS_ARG_WRITTEN && call->args[p].node.node == node) {
      return (int)p;
    }
  }
  return -1;
}

static void scan_call(Scan *scan, const MsExpr *expr, const MsCall *call) {
  bool supplied[MAX_PARAMS] = {false};
  for (uint32_t p = 0; p < call->arg_count; p++) {
    bool written_here = false;
    for (uint32_t a = 0; a < expr->u.call.args.len; a++) {
      written_here = written_here || call->args[p].node.node == expr->u.call.args.ptr[a].value->id;
    }
    supplied[p] = call->args[p].source == MS_ARG_WRITTEN && !written_here; /* the receiver of a method */
  }
  for (uint32_t a = 0; a < expr->u.call.args.len; a++) {
    const MsArg *arg = &expr->u.call.args.ptr[a];
    const int p = parameter_of(call, arg->value->id);
    if (p < 0) {
      continue;
    }
    uint32_t first = 0;
    while (first < call->arg_count && supplied[first]) {
      first++;
    }
    const MsSpan label = arg->has_name ? ms_names_span(scan->program->names, arg->name) : (MsSpan){0};
    if (arg->has_name && first == (uint32_t)p && arg->value->kind == MS_E_NAME && arg->value->u.sym == arg->name &&
        arg->pos.offset < arg->value->pos.offset && arg->value->pos.offset <= scan->source.len) {
      drop_label(scan, arg->pos.offset, arg->value->pos.offset, label.len);
    }
    supplied[p] = true;
  }
}

static void on_expr(void *ctx, const MsExpr *expr) {
  Scan *scan = ctx;
  if (expr->kind != MS_E_CALL) {
    return;
  }
  const MsCall *call = ms_facts_call(scan->facts, expr->id);
  if (call == NULL || call->callee.kind == MS_REF_CASE || call->arg_count > MAX_PARAMS) {
    return;
  }
  scan_call(scan, expr, call);
}

MsSpan ms_drop_redundant_labels(MsArena *arena, const MsCheckProgram *program, uint32_t module, MsSpan source) {
  const MsModuleInfo *info = &program->modules.ptr[module];
  Scan scan = {.program = program, .facts = &info->facts, .source = source};
  const MsVisitor visitor = {.ctx = &scan, .expr = on_expr};
  for (uint32_t i = 0; i < info->tree->ndecls; i++) {
    ms_walk_decl(&visitor, info->tree->decls[i]);
  }
  if (scan.cuts.len == 0) {
    cut_list_free(&scan.cuts);
    return source;
  }
  ms_sort((uint8_t *)scan.cuts.ptr, scan.cuts.len, sizeof(Cut), cut_order, NULL);
  MsStrBuild edited = ms_strbuild_new();
  size_t cursor = 0;
  for (size_t i = 0; i < scan.cuts.len; i++) {
    ms_strbuild_append(&edited, ms_span_of(source.ptr + cursor, scan.cuts.ptr[i].from - cursor));
    cursor = scan.cuts.ptr[i].to;
  }
  ms_strbuild_append(&edited, ms_span_of(source.ptr + cursor, source.len - cursor));
  const MsSpan result = ms_message_take_builder(arena, &edited);
  cut_list_free(&scan.cuts);
  return result;
}

/* ---- immutable binding `var` edit ---- */

/* The offset of the first `:=` in `line`, or SIZE_MAX. */
static size_t find_walrus(MsSpan line) {
  for (size_t index = 0; index + 1 < line.len; index++) {
    if (line.ptr[index] == ':' && line.ptr[index + 1] == '=') {
      return index;
    }
  }
  return SIZE_MAX;
}

static bool has_stop(MsSpan text) {
  for (size_t index = 0; index < text.len; index++) {
    if (text.ptr[index] == ',' || text.ptr[index] == ')') {
      return true;
    }
  }
  return false;
}

static MsSpan trim_end_spaces(MsSpan text) {
  size_t end = text.len;
  while (end > 0 && ms_ascii_is_space(text.ptr[end - 1])) {
    end--;
  }
  return ms_span_of(text.ptr, end);
}

/* After `name`: how many bytes the edit covers and the text after `var name`. */
static bool var_rewrite(MsSpan name, MsSpan after, size_t *length, MsStrBuild *text) {
  size_t spaces = 0;
  while (spaces < after.len && after.ptr[spaces] == ' ') {
    spaces++;
  }
  const MsSpan rest = ms_span_of(after.ptr + spaces, after.len - spaces);
  if (ms_span_starts_with_text(rest, ":=")) {
    *length = name.len + spaces + 2;
    ms_strbuild_append_text(text, "var ");
    ms_strbuild_append(text, name);
    ms_strbuild_append_text(text, " =");
    return true;
  }
  if (rest.len == 0 || rest.ptr[0] != ':') {
    return false;
  }
  size_t line_length = 0;
  while (line_length < after.len && after.ptr[line_length] != '\n') {
    line_length++;
  }
  const MsSpan line = ms_span_of(after.ptr, line_length);
  const size_t walrus = find_walrus(line);
  ms_strbuild_append_text(text, "var ");
  ms_strbuild_append(text, name);
  if (walrus == SIZE_MAX || has_stop(ms_span_of(line.ptr, walrus))) {
    *length = name.len;
    return true;
  }
  ms_strbuild_append(text, trim_end_spaces(ms_span_of(after.ptr, walrus)));
  ms_strbuild_append_text(text, " =");
  *length = name.len + walrus + 2;
  return true;
}

bool ms_var_fix(MsSpan source, MsPos decl, MsVarFix *fix) {
  if (decl.offset >= source.len) {
    return false;
  }
  const MsSpan from = ms_span_of(source.ptr + decl.offset, source.len - decl.offset);
  size_t name_length = 0;
  while (name_length < from.len && (ms_ascii_is_alnum(from.ptr[name_length]) || from.ptr[name_length] == '_')) {
    name_length++;
  }
  if (name_length == 0) {
    return false;
  }
  MsStrBuild text = ms_strbuild_new();
  size_t length = 0;
  const MsSpan name = ms_span_of(from.ptr, name_length);
  if (!var_rewrite(name, ms_span_of(from.ptr + name_length, from.len - name_length), &length, &text)) {
    ms_strbuild_free(&text);
    return false;
  }
  fix->pos = decl;
  fix->end = (MsPos){.offset = decl.offset + (uint32_t)length, .line = decl.line,
                     .column = decl.column + (uint32_t)length};
  fix->replacement = ms_strbuild_finish(&text);
  return true;
}
