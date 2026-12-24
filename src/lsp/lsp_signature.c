/* lsp/lsp_signature.c: the call around the cursor found from the forgiving token scan, its callee resolved by the checker
 * over the document with the unfinished call closed, its parameters read from the callee's type. */
#include "lsp/lsp_signature.h"

#include <stdlib.h>

#include "compiler/syntax/lex.h"
#include "compiler/syntax/token.h"
#include "compiler/syntax/walk.h"
#include "tooling/decl_header.h"
#include "tooling/doc_comment.h"

typedef struct Open {
  uint8_t ch;
  size_t at;
  bool callee; /* a `(` that directly follows a name: a call */
  size_t callee_start, callee_end;
  size_t name_end; /* where the callee's last name ends: the occurrence to resolve */
} Open;

MS_LIST_DEFINE(OpenList, open_list, Open)

static bool is_char(MsSpan source, const LspEditorToken *token, uint8_t ch) {
  return token->kind == LSP_TOKEN_CHAR && source.ptr[token->start] == ch;
}

static bool token_is(MsSpan source, const LspEditorToken *token, const char *text) {
  return token->kind == LSP_TOKEN_NAME && ms_span_is_text(ms_span_of(source.ptr + token->start, token->end - token->start), text);
}

/* Words that may precede `(` without it being a call: the language's keywords, from the lexer's table. */
static bool is_keyword(MsSpan source, const LspEditorToken *token) {
  return token->kind == LSP_TOKEN_NAME && ms_tok_from_word(ms_span_of(source.ptr + token->start, token->end - token->start)) != MS_T_Name;
}

/* A word that begins a declaration at the start of a line ends any call before it. */
static bool starts_declaration(MsSpan source, const LspEditorToken *token) {
  if (token->kind != LSP_TOKEN_NAME || (token->start > 0 && source.ptr[token->start - 1] != '\n')) return false;
  switch (ms_tok_from_word(ms_span_of(source.ptr + token->start, token->end - token->start))) {
    case MS_T_Fn:
    case MS_T_Export:
    case MS_T_Type:
    case MS_T_Enum:
    case MS_T_Interface:
    case MS_T_Extern:
    case MS_T_Test:
    case MS_T_Import: return true;
    default: return false;
  }
}

/* The token index of the bracket matching the closer at `close`, or `close` when it has none. */
static size_t matching_opener(MsSpan source, const LspTokenList *tokens, size_t close) {
  size_t depth = 0;
  for (size_t i = close + 1; i > 0; i--) {
    const LspEditorToken *token = &tokens->ptr[i - 1];
    if (token->kind != LSP_TOKEN_CHAR) continue;
    const uint8_t ch = source.ptr[token->start];
    if (ch == ')' || ch == ']' || ch == '}') depth++;
    else if ((ch == '(' || ch == '[' || ch == '{') && --depth == 0) return i - 1;
  }
  return close;
}

/* Fills the callee of the `(` at token `at` when it directly follows a name, a name with type arguments (`first[Int](`),
 * through `.` chains whose receiver may be a parenthesised expression (`(pair).combine(`). */
static void callee_of(MsSpan source, const LspTokenList *tokens, size_t at, Open *open) {
  size_t name = at - 1;
  size_t end = tokens->ptr[at - 1].end;
  size_t after = at; /* the token that must directly follow the name */
  if (is_char(source, &tokens->ptr[name], ']') && tokens->ptr[name].end == tokens->ptr[at].start) {
    const size_t bracket = matching_opener(source, tokens, name);
    if (bracket == name || bracket == 0) return;
    after = bracket;
    name = bracket - 1;
  }
  if (tokens->ptr[name].kind != LSP_TOKEN_NAME || tokens->ptr[name].end != tokens->ptr[after].start ||
      is_keyword(source, &tokens->ptr[name])) {
    return;
  }
  open->name_end = tokens->ptr[name].end;
  size_t first = name;
  while (first >= 2 && is_char(source, &tokens->ptr[first - 1], '.') && tokens->ptr[first - 1].start == tokens->ptr[first].start - 1) {
    const LspEditorToken *before = &tokens->ptr[first - 2];
    if (before->kind == LSP_TOKEN_NAME && before->end == tokens->ptr[first - 1].start) {
      first -= 2;
    } else if (is_char(source, before, ')') && before->end == tokens->ptr[first - 1].start) {
      const size_t group = matching_opener(source, tokens, first - 2);
      if (group == first - 2) break;
      first = group;
      break;
    } else {
      break;
    }
  }
  open->callee = true;
  open->callee_start = tokens->ptr[first].start;
  open->callee_end = end;
}

/* The brackets still open at `offset`, innermost last. */
static void open_brackets(MsSpan source, const LspTokenList *tokens, size_t offset, OpenList *stack) {
  for (size_t i = 0; i < tokens->len && tokens->ptr[i].start < offset; i++) {
    const LspEditorToken *token = &tokens->ptr[i];
    if (starts_declaration(source, token)) {
      stack->len = 0;
    } else if (is_char(source, token, '(') || is_char(source, token, '[') || is_char(source, token, '{')) {
      Open open = {.ch = source.ptr[token->start], .at = token->start};
      if (open.ch == '(' && i > 0) callee_of(source, tokens, i, &open);
      open_list_push(stack, open);
    } else if ((is_char(source, token, ')') || is_char(source, token, ']') || is_char(source, token, '}')) && stack->len > 0) {
      stack->len--;
    }
  }
}

/* The written label of each argument up to the one holding `offset`: a name when written `name: value`, else empty. */
typedef struct Argument {
  MsSpan label;
} Argument;
MS_LIST_DEFINE(ArgumentList, argument_list, Argument)

static void collect_arguments(MsSpan source, const LspTokenList *tokens, size_t open, size_t offset, ArgumentList *arguments) {
  size_t depth = 0, count = 0;
  const LspEditorToken *segment[2] = {NULL, NULL};
  for (size_t i = 0; i < tokens->len; i++) {
    const LspEditorToken *token = &tokens->ptr[i];
    if (token->start <= open || token->kind == LSP_TOKEN_COMMENT) continue;
    if (token->start > offset && starts_declaration(source, token)) break;
    const bool close = depth == 0 && is_char(source, token, ')');
    if (close || (depth == 0 && is_char(source, token, ','))) {
      Argument argument = {0};
      if (count >= 2 && segment[0]->kind == LSP_TOKEN_NAME && !token_is(source, segment[0], "fn") && is_char(source, segment[1], ':')) {
        argument.label = ms_span_of(source.ptr + segment[0]->start, segment[0]->end - segment[0]->start);
      }
      argument_list_push(arguments, argument);
      if (close || token->start >= offset) return;
      count = 0;
      segment[0] = segment[1] = NULL;
      continue;
    }
    if (is_char(source, token, '(') || is_char(source, token, '[') || is_char(source, token, '{')) {
      depth++;
    } else if (is_char(source, token, ')') || is_char(source, token, ']') || is_char(source, token, '}')) {
      depth = depth > 0 ? depth - 1 : 0;
    }
    if (is_char(source, token, '\n')) continue;
    if (count < 2) segment[count] = token;
    count++;
  }
  /* An unfinished call has no closing boundary: the segment under the cursor is the last. */
  Argument argument = {0};
  if (count >= 2 && segment[0]->kind == LSP_TOKEN_NAME && !token_is(source, segment[0], "fn") && is_char(source, segment[1], ':')) {
    argument.label = ms_span_of(source.ptr + segment[0]->start, segment[0]->end - segment[0]->start);
  }
  argument_list_push(arguments, argument);
}

/* `source` with every bracket still open at the end of the cursor's line closed, and a value in an argument left empty. */
static MsString close_call(MsSpan source, const LspTokenList *tokens, size_t offset, const char *tail) {
  size_t end = offset;
  while (end < source.len && source.ptr[end] != '\n') end++;
  while (end > offset && (source.ptr[end - 1] == ' ' || source.ptr[end - 1] == '\r' || source.ptr[end - 1] == '\t')) end--;
  OpenList left = {0}; /* the brackets still open where the line is cut: the ones the text after the cursor does not close */
  open_brackets(source, tokens, end, &left);
  const OpenList *stack = &left;
  MsStrBuild text = ms_strbuild_new();
  ms_strbuild_append(&text, ms_span_of(source.ptr, end));
  const LspEditorToken *last = NULL;
  for (size_t i = 0; i < tokens->len && tokens->ptr[i].start < end; i++) {
    if (tokens->ptr[i].kind != LSP_TOKEN_COMMENT) last = &tokens->ptr[i];
  }
  if (last != NULL && (is_char(source, last, ',') || is_char(source, last, ':') || is_char(source, last, '('))) {
    ms_strbuild_append_text(&text, stack->len > 0 && last->start == stack->ptr[stack->len - 1].at && is_char(source, last, '(') ? "" : " 0");
  }
  for (size_t i = stack->len; i > 0; i--) {
    const uint8_t ch = stack->ptr[i - 1].ch;
    ms_strbuild_append_byte(&text, ch == '(' ? ')' : (ch == '[' ? ']' : '}'));
  }
  open_list_free(&left);
  if (tail != NULL) ms_strbuild_append_text(&text, tail);
  ms_strbuild_append(&text, ms_span_of(source.ptr + end, source.len - end));
  return ms_strbuild_finish(&text);
}

/* The parameters (or fields of a constructed type) and result of the callee's type; false when it is not callable. */
static bool callable(const MsCheckProgram *program, MsTy ty, const MsTyParam **params, size_t *count, MsTy *result) {
  const MsTyTable *types = &program->types;
  switch (ms_ty_kind(types, ty)) {
    case MS_TY_FUNCTION:
      *params = ms_ty_params(types, ty);
      *count = ms_ty_param_count(types, ty);
      *result = ms_ty_result(types, ty);
      return true;
    case MS_TY_TYPE: {
      const uint32_t def = ms_ty_row(types, ty)->def;
      if (def == 0) return false;
      const MsDef *record = ms_defs_get(&program->defs, def);
      *params = record->fields.ptr;
      *count = record->fields.len;
      *result = ty;
      return true;
    }
    default:
      return false;
  }
}

/* The declared function of the callee, for its parameters: function types keep no parameter names in their identity, so the names (and the
 * defaults) come from the declaration. NULL for a callee with no declaration in the program. */
static const MsFunc *declared_func(const MsCheckProgram *program, const MsOccurrence *callee, uint32_t *site_module, size_t *site_offset) {
  if (callee->symbol != 0 && callee->symbol < program->symbols.len) {
    const MsDecl *decl = program->symbols.ptr[callee->symbol].decl;
    if (decl != NULL && decl->kind == MS_D_FN) {
      *site_module = program->symbols.ptr[callee->symbol].module;
      *site_offset = decl->pos.offset;
      return &decl->u.fn;
    }
  }
  const MsMethodEntry *entry = ms_occurrence_method(program, &callee->id);
  if (entry == NULL) return NULL;
  *site_module = entry->module;
  *site_offset = entry->source->pos.offset;
  return &entry->source->func;
}

/* A generic function named with type arguments (`first[Int](...)`): its occurrence is typed with the generic signature, so the
 * callee is read from the checker's facts instead: the application ending at `name_end`. */
typedef struct Instantiated {
  const MsFacts *facts;
  size_t name_end;
  const MsExpr *apply;
} Instantiated;

static void find_instantiated(void *ctx, const MsExpr *e) {
  Instantiated *found = ctx;
  if (e->kind != MS_E_APPLY || e->u.apply.left->kind != MS_E_NAME) return;
  const MsExpr *name = e->u.apply.left;
  const MsRef *ref = ms_facts_ref(found->facts, name->id);
  if (ref != NULL && ref->kind == MS_REF_FUNCTION && name->pos.offset <= found->name_end && name->end.offset == found->name_end) {
    found->apply = e;
  }
}

static bool instantiated_callee(const LspAnalysis *analysis, const LspDoc *doc, size_t name_end, MsOccurrence *out) {
  const MsCheckProgram *program = &analysis->checked.program;
  for (uint32_t m = 0; m < program->user_modules; m++) {
      if (!ms_span_equal(analysis->paths[m], ms_string_span(&doc->path))) continue;
    Instantiated found = {&program->modules.ptr[m].facts, name_end, NULL};
    const MsVisitor visitor = {.ctx = &found, .expr = find_instantiated};
    const MsModule *tree = program->modules.ptr[m].tree;
    for (uint32_t i = 0; i < tree->ndecls; i++) ms_walk_decl(&visitor, tree->decls[i]);
    if (found.apply == NULL) return false;
    const MsRef *ref = ms_facts_ref(found.facts, found.apply->u.apply.left->id);
    *out = (MsOccurrence){.module = m, .offset = (uint32_t)found.apply->u.apply.left->pos.offset, .end = (uint32_t)name_end,
                          .ty = ms_facts_type(found.facts, found.apply->id)};
    for (size_t s = 1; s < program->symbols.len; s++) {
      const MsSymbol *symbol = &program->symbols.ptr[s];
      if (symbol->module == ref->decl.module && symbol->decl != NULL && symbol->decl->id == ref->decl.node) {
        out->symbol = (MsSymbolId)s;
        out->name = ms_names_span(program->names, symbol->name);
      }
    }
    return true;
  }
  return false;
}

/* The text of `ty` as the compiler prints it, kept in `scratch`. */
static MsSpan type_text(MsArena *scratch, const LspAnalysis *analysis, MsTy ty) {
  MsStrBuild text = ms_strbuild_new();
  if (ty != MS_TY_NONE) ms_ty_show(&text, analysis->checked.program.names, &analysis->checked.program.types, ty);
  const MsSpan kept = ms_arena_copy(scratch, ms_strbuild_span(&text));
  ms_strbuild_free(&text);
  return kept;
}

static bool is_sig_ws(uint8_t c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

static bool is_sig_word(uint8_t c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}

static size_t skip_sig_comment(MsSpan s, size_t i, size_t end) {
  if (i + 1 >= end || s.ptr[i] != '/') return i;
  if (s.ptr[i + 1] == '/') {
    i += 2;
    while (i < end && s.ptr[i] != '\n') i++;
    return i;
  }
  if (s.ptr[i + 1] == '*') {
    i += 2;
    while (i + 1 < end && !(s.ptr[i] == '*' && s.ptr[i + 1] == '/')) i++;
    return i + 1 < end ? i + 2 : end;
  }
  return i;
}

static size_t skip_sig_ws_comments(MsSpan s, size_t i, size_t end) {
  for (;;) {
    while (i < end && is_sig_ws(s.ptr[i])) i++;
    const size_t next = skip_sig_comment(s, i, end);
    if (next == i) return i;
    i = next;
  }
}

static size_t trim_sig_segment_end(MsSpan s, size_t start, size_t end) {
  size_t last = start;
  uint8_t quote = 0;
  bool raw_str = false;
  for (size_t i = start; i < end; i++) {
    const uint8_t c = s.ptr[i];
    if (quote != 0) {
      if (!raw_str && c == '\\' && i + 1 < end) i++;
      else if (c == quote) { quote = 0; raw_str = false; }
      last = i + 1;
      continue;
    }
    const size_t after = skip_sig_comment(s, i, end);
    if (after > i) {
      i = after - 1;
      continue;
    }
    if (c == '"' || c == '\'') {
      quote = c;
      raw_str = c == '"' && i > start && s.ptr[i - 1] == 'r' && (i < start + 2 || !is_sig_word(s.ptr[i - 2]));
      last = i + 1;
      continue;
    }
    if (!is_sig_ws(c)) last = i + 1;
  }
  return last;
}

static bool is_sig_modifier(MsSpan word) {
  return ms_span_is_text(word, "var") || ms_span_is_text(word, "move") || ms_span_is_text(word, "hold");
}

/* Whether a parameter segment `[start, end)` has only optional modifiers and a parameter name (no type of its own). */
static bool segment_is_bare_name(MsSpan list, size_t start, size_t end) {
  size_t at = start;
  end = trim_sig_segment_end(list, start, end);
  for (;;) {
    at = skip_sig_ws_comments(list, at, end);
    size_t word_end = at;
    while (word_end < end && is_sig_word(list.ptr[word_end])) word_end++;
    if (word_end == at) return false;
    if (!is_sig_modifier(ms_span_of(list.ptr + at, word_end - at))) {
      at = word_end;
      break;
    }
    at = word_end;
  }
  at = skip_sig_ws_comments(list, at, end);
  return at == end;
}

/* Appends `list` (`(a, b Int) Int`) to the label and one entry per parameter to `parameters`: the list split at its top-level
 * commas, where a bare name (no type of its own) shares the next segment's label (`low, high Int` labels both). Positional
 * lists (function values) have no names, so every segment is a whole parameter. */
static bool finish_label(MsStrBuild *label, MsStrBuild *parameters, MsSpan list, size_t count, bool positional) {
  if (list.len == 0 || list.ptr[0] != '(') return false;
  ms_strbuild_append(label, list);
  size_t emitted = 0;
  size_t start = skip_sig_ws_comments(list, 1, list.len);
  size_t group_start = start;
  size_t group_size = 0;
  int depth = 0;
  uint8_t quote = 0;
  bool raw_str = false;
  for (size_t i = 1; i < list.len && emitted < count; i++) {
    const uint8_t c = list.ptr[i];
    if (quote != 0) {
      if (!raw_str && c == '\\' && i + 1 < list.len) i++;
      else if (c == quote) { quote = 0; raw_str = false; }
      continue;
    }
    const size_t after = skip_sig_comment(list, i, list.len);
    if (after > i) {
      i = after - 1;
      continue;
    }
    if (c == '"' || c == '\'') {
      quote = c;
      raw_str = c == '"' && i > 0 && list.ptr[i - 1] == 'r' && (i < 2 || !is_sig_word(list.ptr[i - 2]));
      continue;
    }
    depth += (c == '(' || c == '[' || c == '{') - (c == ')' || c == ']' || c == '}');
    if (!(depth < 0 || (c == ',' && depth == 0))) continue;
    const size_t seg_end = trim_sig_segment_end(list, start, i);
    if (seg_end <= start && depth < 0) {
      if (group_size > 0) {
        size_t g_end = trim_sig_segment_end(list, group_start, i);
        if (g_end > group_start && list.ptr[g_end - 1] == ',') g_end = trim_sig_segment_end(list, group_start, g_end - 1);
        for (size_t n = 0; n < group_size && emitted < count; n++, emitted++) {
          if (emitted > 0) ms_strbuild_append_byte(parameters, ',');
          ms_strbuild_append_text(parameters, "{\"label\":");
          lsp_json_string(parameters, ms_span_of(list.ptr + group_start, g_end - group_start));
          ms_strbuild_append_byte(parameters, '}');
        }
      }
      break;
    }
    const bool bare = !positional && segment_is_bare_name(list, start, seg_end);
    group_size++;
    const size_t next = skip_sig_ws_comments(list, i + 1, list.len);
    if (!bare || depth < 0) {
      const size_t seg_len = seg_end > group_start ? seg_end - group_start : 0;
      for (size_t n = 0; n < group_size && emitted < count; n++, emitted++) {
        if (emitted > 0) ms_strbuild_append_byte(parameters, ',');
        ms_strbuild_append_text(parameters, "{\"label\":");
        lsp_json_string(parameters, ms_span_of(list.ptr + group_start, seg_len));
        ms_strbuild_append_byte(parameters, '}');
      }
      group_size = 0;
      group_start = next;
    }
    start = next;
    if (depth < 0) break;
  }
  return true;
}

/* `list` without the type parameters before its `(`: the callee as written carries its type arguments. */
static MsSpan from_parameters(MsSpan list) {
  size_t open = 0;
  while (open < list.len && list.ptr[open] != '(') open++;
  return ms_span_of(list.ptr + open, list.len - open);
}

/* The label of a callee with a declaration: the declaration's parameter list and result as the formatter writes them, with
 * the types of this call in place of the written ones. `record` is the type declaration of a constructor; its fields' source
 * lines make the header, since a record has no function header. */
static bool declared_label(const LspAnalysis *analysis, MsStrBuild *label, MsStrBuild *parameters, const MsOccurrence *callee,
                           const MsDecl *record, uint32_t module, size_t offset, const MsTyParam *params, size_t count,
                           MsTy result) {
  const MsCheckProgram *program = &analysis->checked.program;
  const MsSpan source = program->modules.ptr[module].source;
  MsArena scratch = ms_arena_new();
  MsSpan *written = count == 0 ? NULL : MS_ARENA_NEW_ARRAY(&scratch, MsSpan, count);
  for (size_t i = 0; i < count; i++) written[i] = type_text(&scratch, analysis, params[i].ty);
  const MsSigTypes types = {.params = written, .count = count, .result = type_text(&scratch, analysis, result)};
  MsSpan list;
  if (record != NULL) {
    const MsSpan name = ms_names_span(program->names, record->u.type.name);
    MsStrBuild raw = ms_strbuild_new();
    ms_strbuild_append_text(&raw, "fn ");
    ms_strbuild_append(&raw, name);
    ms_strbuild_append_byte(&raw, '(');
    size_t line_start = SIZE_MAX;
    bool first = true;
    for (uint32_t i = 0; i < record->u.type.fields.len; i++) {
      const size_t field_offset = record->u.type.fields.ptr[i]->pos.offset;
      size_t from = field_offset;
      while (from > 0 && source.ptr[from - 1] != '\n') from--;
      if (from == line_start) continue; /* fields sharing a declaration line (`x, y Int`) are written once */
      line_start = from;
      size_t to = from;
      while (to < source.len && source.ptr[to] != '\n') to++;
      const MsSpan line_span = ms_span_of(source.ptr + from, to - from);
      MsSkimSpan *skims = NULL;
      const size_t nskims = ms_lex_skim(&scratch, line_span, &skims);
      for (size_t k = 0; k < nskims; k++) {
        if (skims[k].kind == MS_SKIM_COMMENT && skims[k].start > field_offset - from) {
          to = from + skims[k].start;
          break;
        }
      }
      while (from < to && (source.ptr[from] == ' ' || source.ptr[from] == '\t')) from++;
      while (to > from && (source.ptr[to - 1] == ' ' || source.ptr[to - 1] == '\t' || source.ptr[to - 1] == '\r')) to--;
      if (!first) ms_strbuild_append_text(&raw, ", ");
      first = false;
      ms_strbuild_append(&raw, ms_span_of(source.ptr + from, to - from));
    }
    ms_strbuild_append_text(&raw, ") ");
    ms_strbuild_append(&raw, name);
    list = ms_signature_text(&scratch, ms_strbuild_span(&raw), name, &types);
    ms_strbuild_free(&raw);
  } else {
    MsSpan decl_name = callee->name;
    if (callee->id.kind == MS_ID_SYMBOL && callee->symbol != 0 && callee->symbol < program->symbols.len) {
      decl_name = ms_names_span(program->names, program->symbols.ptr[callee->symbol].name);
    } else {
      const MsMethodEntry *method = ms_occurrence_method(program, &callee->id);
      if (method != NULL && method->source != NULL) decl_name = ms_names_span(program->names, method->source->func.name);
    }
    size_t at;
    if (!lsp_header(source, offset, decl_name, &at)) {
      ms_arena_free(&scratch);
      return false;
    }
    list = ms_declaration_signature(&scratch, source, at, decl_name, &types);
  }
  const bool ok = finish_label(label, parameters, from_parameters(list), count, false);
  ms_arena_free(&scratch);
  return ok;
}

/* A callee with no declaration to read (a function value): the compiler's printing of its type, `(move Box) Int`. */
static bool type_label(const LspAnalysis *analysis, MsStrBuild *label, MsStrBuild *parameters, MsTy ty, size_t count) {
  MsArena scratch = ms_arena_new();
  const MsSpan shown = type_text(&scratch, analysis, ty);
  const bool ok = ms_span_starts_with_text(shown, "fn(") &&
                  finish_label(label, parameters, ms_span_of(shown.ptr + 2, shown.len - 2), count, true);
  ms_arena_free(&scratch);
  return ok;
}

static void signature_for(LspAnalysis *analysis, const LspDocList *docs, MsSpan source, const Open *call, const ArgumentList *arguments,
                          const MsOccurrence *callee, MsStrBuild *out) {
  (void)docs;
  const MsCheckProgram *program = &analysis->checked.program;
  const MsTyParam *params;
  size_t count;
  MsTy result;
  if (!callable(program, callee->ty, &params, &count, &result)) {
    ms_strbuild_append_text(out, "null");
    return;
  }
  uint32_t site_module = 0;
  size_t site_offset = 0;
  const MsFunc *declared = ms_ty_kind(&program->types, callee->ty) == MS_TY_FUNCTION
                               ? declared_func(program, callee, &site_module, &site_offset) : NULL;
  const MsParams *ast = declared != NULL ? &declared->params : NULL;
  if (ast != NULL && ast->len != count) ast = NULL;
  /* A constructed type's fields are declared on the type. */
  const MsDecl *record = NULL;
  if (ms_ty_kind(&program->types, callee->ty) == MS_TY_TYPE) {
    const MsSymbolId owner = ms_defs_get(&program->defs, ms_ty_row(&program->types, callee->ty)->def)->symbol;
    const MsDecl *decl = owner != 0 ? program->symbols.ptr[owner].decl : NULL;
    if (decl != NULL && decl->kind == MS_D_TYPE && decl->u.type.fields.len == count) {
      record = decl;
      site_module = program->symbols.ptr[owner].module;
    }
  }
  MsStrBuild label = ms_strbuild_new();
  MsStrBuild parameters = ms_strbuild_new();
  ms_strbuild_append(&label, ms_span_of(source.ptr + call->callee_start, call->callee_end - call->callee_start));
  const bool shown = (declared != NULL || record != NULL)
                         ? declared_label(analysis, &label, &parameters, callee, record, site_module, site_offset, params, count, result)
                         : type_label(analysis, &label, &parameters, callee->ty, count);
  if (!shown) {
    ms_strbuild_free(&label);
    ms_strbuild_free(&parameters);
    ms_strbuild_append_text(out, "null");
    return;
  }
  /* The active parameter: a written label picks its slot, an unlabeled argument the first slot not yet taken. */
  size_t active = 0;
  bool *used = count == 0 ? NULL : calloc(count, sizeof *used);
  for (size_t i = 0; i < arguments->len; i++) {
    size_t slot = count;
    if (arguments->ptr[i].label.len > 0) {
      for (size_t p = 0; p < count; p++) {
        const MsName name = ast != NULL ? ast->ptr[p]->name : params[p].name;
        if (ms_span_equal(ms_names_span(program->names, name), arguments->ptr[i].label)) {
          slot = p;
          break;
        }
      }
    } else {
      for (size_t p = 0; p < count; p++) {
        if (!used[p]) {
          slot = p;
          break;
        }
      }
    }
    if (slot < count) {
      active = slot;
      used[slot] = true;
    }
  }
  free(used);
  ms_strbuild_append_text(out, "{\"signatures\":[{\"label\":");
  lsp_json_string(out, ms_strbuild_span(&label));
  ms_strbuild_append_text(out, ",\"parameters\":[");
  ms_strbuild_append(out, ms_strbuild_span(&parameters));
  ms_strbuild_append_text(out, "],\"documentation\":");
  /* The declaration's documentation, when its source is in the graph. */
  MsArena scratch = ms_arena_new();
  bool documented = false;
  for (size_t i = 0; i < analysis->index.len && !documented; i++) {
    const MsOccurrence *entry = &analysis->index.ptr[i];
    if (!entry->declaration || !ms_identity_equal(program->names, &entry->id, program->names, &callee->id)) continue;
    const MsSpan text = program->modules.ptr[entry->module].source;
    size_t line = 1;
    for (size_t at = 0; at < entry->offset; at++) line += text.ptr[at] == '\n';
    const MsSpan comment = ms_declaration_comment(&scratch, text, entry->offset, (uint32_t)line);
    if (comment.len > 0) {
      ms_strbuild_append_text(out, "{\"kind\":\"markdown\",\"value\":");
      lsp_json_string(out, comment);
      ms_strbuild_append_byte(out, '}');
      documented = true;
    }
  }
  if (!documented && callee->symbol != 0 && callee->id.kind == MS_ID_NONE) {
    const MsSymbol *symbol = &program->symbols.ptr[callee->symbol];
    const MsSpan text = program->modules.ptr[symbol->module].source;
    size_t line = 1;
    for (size_t at = 0; at < symbol->decl->pos.offset; at++) line += text.ptr[at] == '\n';
    const MsSpan comment = ms_declaration_comment(&scratch, text, symbol->decl->pos.offset, (uint32_t)line);
    if (comment.len > 0) {
      ms_strbuild_append_text(out, "{\"kind\":\"markdown\",\"value\":");
      lsp_json_string(out, comment);
      ms_strbuild_append_byte(out, '}');
      documented = true;
    }
  }
  ms_arena_free(&scratch);
  if (!documented) ms_strbuild_append_text(out, "null");
  ms_strbuild_printf(out, "}],\"activeSignature\":0,\"activeParameter\":%zu}", active);
  ms_strbuild_free(&label);
  ms_strbuild_free(&parameters);
}

/* Where the interpolation holding `offset` starts (just after its `{`) when `token` is an f-string, else SIZE_MAX. An
 * unfinished literal reaches the end of the text. */
static bool is_interp_ident(uint8_t b) {
  return b == '_' || (b >= '0' && b <= '9') || (b >= 'a' && b <= 'z') || (b >= 'A' && b <= 'Z');
}

/* Scan an f-string body `[at, limit)` for the innermost interpolation holding `offset`. Sets `*from_out` to the offset
 * just after its opening `{` (or `SIZE_MAX` if `offset` lies outside any interpolation or inside a nested non-f literal)
 * and advances `*at_out` past the closing quote when `nested` is true. */
static bool scan_fstring_interp(MsSpan source, size_t at, size_t limit, size_t offset, bool nested, int nest_depth,
                                size_t *at_out, size_t *from_out) {
  size_t depth = 0, from = SIZE_MAX;
  while (at < limit) {
    if (at >= offset) {
      *at_out = at;
      *from_out = depth > 0 ? from : SIZE_MAX;
      return true;
    }
    const uint8_t ch = source.ptr[at];
    if (depth == 0) {
      if (ch == '\\') {
        at += (at + 1 < limit) ? 2 : 1;
      } else if (nested && ch == '"') {
        *at_out = at + 1;
        *from_out = SIZE_MAX;
        return false;
      } else if (ch == '{') {
        depth = 1;
        from = at + 1;
        at++;
      } else {
        at++;
      }
      continue;
    }
    const bool after_word = at > 0 && is_interp_ident(source.ptr[at - 1]);
    if (ch == '"') {
      at++;
      while (at < limit && source.ptr[at] != '"' && source.ptr[at] != '\n') {
        at += (source.ptr[at] == '\\' && at + 1 < limit) ? 2 : 1;
      }
      if (at >= offset) { *at_out = at; *from_out = SIZE_MAX; return true; }
      if (at < limit && source.ptr[at] == '"') at++;
    } else if (!after_word && ch == 'r' && at + 1 < limit && source.ptr[at + 1] == '"') {
      at += 2;
      while (at < limit && source.ptr[at] != '"' && source.ptr[at] != '\n') at++;
      if (at >= offset) { *at_out = at; *from_out = SIZE_MAX; return true; }
      if (at < limit && source.ptr[at] == '"') at++;
    } else if (!after_word && ch == 'b' && at + 1 < limit && source.ptr[at + 1] == '\'') {
      at += 2;
      while (at < limit && source.ptr[at] != '\'' && source.ptr[at] != '\n') {
        at += (source.ptr[at] == '\\' && at + 1 < limit) ? 2 : 1;
      }
      if (at >= offset) { *at_out = at; *from_out = SIZE_MAX; return true; }
      if (at < limit && source.ptr[at] == '\'') at++;
    } else if (!after_word && ch == 'f' && at + 1 < limit && source.ptr[at + 1] == '"' && nest_depth < 16) {
      size_t inner_at = at + 2, inner_from = SIZE_MAX;
      if (scan_fstring_interp(source, at + 2, limit, offset, true, nest_depth + 1, &inner_at, &inner_from)) {
        *at_out = inner_at;
        *from_out = inner_from;
        return true;
      }
      at = inner_at;
    } else if (ch == '{') {
      depth++;
      at++;
    } else if (ch == '}') {
      if (--depth == 0) from = SIZE_MAX;
      at++;
    } else {
      at++;
    }
  }
  *at_out = at;
  *from_out = depth > 0 ? from : SIZE_MAX;
  return at >= offset;
}

static size_t interpolation_start(MsSpan source, const LspEditorToken *token, size_t offset, const char **tail) {
  if (tail != NULL) *tail = NULL;
  const size_t length = token->end - token->start;
  if (length < 2 || source.ptr[token->start] != 'f') return SIZE_MAX;
  const bool triple = length >= 4 && source.ptr[token->start + 2] == '"' && source.ptr[token->start + 3] == '"';
  const size_t open = triple ? 4 : 2;
  const bool closed = triple ? length >= 7 && source.ptr[token->end - 1] == '"' && source.ptr[token->end - 2] == '"' && source.ptr[token->end - 3] == '"'
                             : length >= 3 && source.ptr[token->end - 1] == '"';
  if (tail != NULL && !closed) *tail = triple ? "}\n\"\"\"" : "}\"";
  if (offset <= token->start + open - 1 || offset > token->end || (offset == token->end && closed)) return SIZE_MAX;
  size_t at = token->start + open, from = SIZE_MAX;
  (void)scan_fstring_interp(source, token->start + open, token->end, offset, false, 0, &at, &from);
  return from;
}

void lsp_signature_help(const LspDocList *docs, const LspDoc *doc, LspPosition position, MsStrBuild *out) {
  const MsSpan source = ms_string_span(&doc->text);
  size_t offset;
  if (!lsp_offset(source, position, false, &offset)) {
    ms_strbuild_append_text(out, "null");
    return;
  }
  const char *tail = NULL;
  LspTokenList tokens = {0};
  lsp_scan_tokens(source, &tokens);
  for (size_t i = 0; i < tokens.len; i++) {
    const LspEditorToken *token = &tokens.ptr[i];
    if (token->kind != LSP_TOKEN_STRING && token->kind != LSP_TOKEN_COMMENT) continue;
    if (!(offset > token->start && offset < token->end)) {
      if (!(token->kind == LSP_TOKEN_STRING && offset == token->end && interpolation_start(source, token, offset, NULL) != SIZE_MAX)) continue;
    }
    const size_t from = token->kind == LSP_TOKEN_STRING ? interpolation_start(source, token, offset, &tail) : SIZE_MAX;
    if (from == SIZE_MAX) {
      /* Inside a comment or a literal, there is no call to help with. */
      ms_strbuild_append_text(out, "null");
      lsp_token_list_free(&tokens);
      return;
    }
    /* Inside an interpolation the cursor is in ordinary code: scan from there. */
    lsp_token_list_free(&tokens);
    lsp_scan_tokens(ms_span_of(source.ptr + from, source.len - from), &tokens);
    for (size_t t = 0; t < tokens.len; t++) {
      tokens.ptr[t].start += from;
      tokens.ptr[t].end += from;
    }
    break;
  }
  OpenList stack = {0};
  open_brackets(source, &tokens, offset, &stack);
  const Open *call = NULL;
  for (size_t i = stack.len; i > 0 && call == NULL; i--) {
    if (stack.ptr[i - 1].ch == '(' && stack.ptr[i - 1].callee) call = &stack.ptr[i - 1];
  }
  if (call == NULL) {
    ms_strbuild_append_text(out, "null");
    goto done;
  }
  ArgumentList arguments = {0};
  collect_arguments(source, &tokens, call->at, offset, &arguments);
  /* The document as written first; when its declaration did not parse, with the call closed so that it does. */
  LspAnalysis analysis;
  lsp_analyze(docs, doc, &analysis);
  /* A generic function written with type arguments (`first[Int](`) takes its signature from the instantiation. */
  MsOccurrence instantiated;
  const MsOccurrence *callee = NULL;
  if (analysis.resolved && instantiated_callee(&analysis, doc, call->name_end, &instantiated)) callee = &instantiated;
  if (callee == NULL && analysis.resolved) callee = lsp_occurrence_at(&analysis, doc, call->name_end - 1);
  MsString repaired = {0};
  if (callee == NULL || ms_ty_is_invalid(&analysis.checked.program.types, callee->ty)) {
    lsp_analysis_release(&analysis);
    repaired = close_call(source, &tokens, offset, tail);
    const MsOverlayFile changed = {ms_string_span(&doc->path), ms_string_span(&repaired)};
    lsp_analyze_changed(docs, doc, &changed, 1, &analysis);
    callee = NULL;
    if (analysis.resolved && instantiated_callee(&analysis, doc, call->name_end, &instantiated)) callee = &instantiated;
    if (callee == NULL && analysis.resolved) callee = lsp_occurrence_at(&analysis, doc, call->name_end - 1);
  }
  if (callee == NULL) {
    ms_strbuild_append_text(out, "null");
  } else {
    signature_for(&analysis, docs, source, call, &arguments, callee, out);
  }
  lsp_analysis_release(&analysis);
  ms_string_release(&repaired);
  argument_list_free(&arguments);
done:
  open_list_free(&stack);
  lsp_token_list_free(&tokens);
}
