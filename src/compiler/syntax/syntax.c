/* Owns token metadata, diagnostic codes/JSON formatting, and the syntax walker. */
#include "compiler/syntax/diag.h"
#include "compiler/syntax/diag_json.h"
#include "compiler/syntax/parse_internal.h"
#include "compiler/syntax/token.h"
#include "compiler/syntax/walk.h"

#include "base/search.h"
#include "base/utf8.h"

/* ---- token metadata & keyword lookup ---- */

const MsTokMeta ms_tok_meta[MS_T_COUNT] = {
#define X(name, text, flags, prec) {text, flags, prec},
    MS_TOKENS(X)
#undef X
};

/* MS_T_And..MS_T_While are sorted by first byte (`void` precedes `var`); binary search the first byte, then scan the bucket. */
MsTok ms_tok_from_word(MsSpan word) {
  if (word.len > 9 || word.len == 0 ||
      (word.len > 1 && (word.ptr[0] < (uint8_t)ms_tok_meta[MS_T_And].str[0] ||
                        word.ptr[0] > (uint8_t)ms_tok_meta[MS_T_While].str[0]))) {
    return MS_T_Name; /* no keyword starts outside the sorted range's first and last bytes */
  }
  if (word.len == 1 && word.ptr[0] == '_') {
    return MS_T_Underscore;
  }
  _Static_assert(MS_T_While - MS_T_And == 25, "keywords contiguous");
  const uint8_t first = word.ptr[0];
  size_t low = MS_T_And, high = MS_T_While + 1;
  while (low < high) {
    const size_t mid = low + (high - low) / 2;
    if ((uint8_t)ms_tok_meta[mid].str[0] < first) {
      low = mid + 1;
    } else {
      high = mid;
    }
  }
  for (; low <= MS_T_While && (uint8_t)ms_tok_meta[low].str[0] == first; low++) {
    const char *kw = ms_tok_meta[low].str;
    size_t k = 0;
    while (k < word.len && kw[k] != '\0' && (uint8_t)kw[k] == word.ptr[k]) {
      k++;
    }
    if (k == word.len && kw[k] == '\0') {
      return (MsTok)low;
    }
  }
  return MS_T_Name;
}

/* ---- diagnostic code & subcode classification ---- */

typedef struct Subcode {
  const char *family, *needle, *code;
} Subcode;

static const Subcode SUBCODES[] = {
    {"MS2001", "unknown binding", "MS2001.1"},
    {"MS2001", "unknown type", "MS2001.2"},
    {"MS2001", "unknown or ambiguous member", "MS2001.3"},
    {"MS2001", "unknown case", "MS2001.4"},
    {"MS2001", "reuses a prelude name", "MS2001.5"},
    {"MS2001", "fixture is available only", "MS2001.6"},
    {"MS2002", "unknown standard module", "MS2002.1"},
    {"MS3000", "is never read", "MS3000.1"},
    {"MS3000", "is moved here but used again", "MS3000.2"},
    {"MS3000", "shadows an outer binding", "MS3000.4"},
    {"MS3000", "this statement discards", "MS3000.5"},
    {"MS3000", "reachable fallthrough", "MS3000.6"},
    {"MS3000", "division by zero", "MS3000.7"},
    {"MS3000", "does not satisfy", "MS3000.8"},
    {"MS3000", "cannot be constructed", "MS3000.9"},
    {"MS3000", "cannot move ", "MS3000.11"},
    {"MS3000", "requires a type field", "MS3000.12"},
    {"MS3001", "expected ", "MS3001.1"},
    {"MS3010", "overlapping implementation", "MS3010.1"},
    {"MS3012", "implementation receiver must be nominal", "MS3012.1"},
    {"MS3050", "exhaustive", "MS3050.1"},
    {"MS3000", "parameter", "MS3000.18"},
    {"MS3060", "is an immutable binding", "MS3060.2"},
    {"MS3000", "does not change its receiver", "MS3000.19"},
    {"MS3080", "cannot infer", "MS3080.1"},
    {"MS3000", "type arguments, found ", "MS3000.20"},
};

typedef const char *const CodeRule[2];

static CodeRule PARSE_RULES[] = {
    {"indent", "MS1002"}, {"suite", "MS1002"},   {"tabs", "MS1002"},
    {"UTF-8", "MS1001"},  {"scalar", "MS1001"},  {"escape", "MS1001"}, {"literal", "MS1001"},
};

static CodeRule RESOLUTION_RULES[] = {
    {"module", "MS2002"}, {"import", "MS2002"}, {"path", "MS2002"}, {"alias", "MS2002"},
};

static CodeRule TYPE_RULES[] = {
    {"duplicate argument", "MS3002"},
    {"missing argument", "MS3003"},
    {"unknown argument", "MS3004"},
    {"overlapping implementation", "MS3010"},
    {"nominal source data", "MS3012"},
    {"Hashable", "MS3021"},
    {"captured", "MS3030"},
    {"recursive", "MS3040"},
    {"exhaustive", "MS3050"},
    {"immutable", "MS3060"},
    {"literal", "MS3070"},
    {"infer", "MS3080"},
    {"generic arity", "MS3080"},
    {"expected ", "MS3001"},
    {"same independently known type", "MS3001"},
};

static bool contains(MsSpan text, const char *needle) {
  MsSpan pattern = ms_span_of_text(needle);
  return ms_find(text.ptr, text.len, pattern.ptr, pattern.len) != SIZE_MAX;
}

static MsSpan before(MsSpan text, const char *separator) {
  MsSpan pattern = ms_span_of_text(separator);
  size_t at = ms_find(text.ptr, text.len, pattern.ptr, pattern.len);
  return at == SIZE_MAX ? text : ms_span_of(text.ptr, at);
}

static const char *match_code(MsSpan cause, CodeRule *rules, size_t n, const char *fallback) {
  for (size_t i = 0; i < n; i++) {
    if (contains(cause, rules[i][0])) {
      return rules[i][1];
    }
  }
  return fallback;
}

const char *ms_code_for(const char *phase, MsSpan message) {
  MsSpan cause = before(before(message, "; "), " (in ");
  MsSpan name = ms_span_of_text(phase);
  if (ms_span_is_text(name, "parse")) {
    return ms_span_starts_with_text(cause, "string-literal match patterns")
               ? "MS1000"
               : match_code(cause, PARSE_RULES, MS_COUNT_OF(PARSE_RULES), "MS1000");
  }
  if (ms_span_is_text(name, "resolution")) {
    return ms_span_starts_with_text(cause, "redundant prelude import ")
               ? "MS2003"
               : match_code(cause, RESOLUTION_RULES, MS_COUNT_OF(RESOLUTION_RULES), "MS2001");
  }
  if (ms_span_is_text(name, "type")) {
    return match_code(cause, TYPE_RULES, MS_COUNT_OF(TYPE_RULES), "MS3000");
  }
  return ms_span_is_text(name, "lowering") ? "MS4000" : "MS0000";
}

static const char *subcode_for(const char *family, MsSpan message) {
  MsSpan cause = before(message, "; ");
  for (size_t i = 0; i < MS_COUNT_OF(SUBCODES); i++) {
    if (ms_span_is_text(ms_span_of_text(family), SUBCODES[i].family) && contains(cause, SUBCODES[i].needle)) {
      return SUBCODES[i].code;
    }
  }
  return NULL;
}

/* ---- JSON diagnostic formatting ---- */

static void unicode_escape(MsStrBuild *out, uint32_t scalar) {
  ms_strbuild_append_text(out, "\\u");
  for (int shift = 12; shift >= 0; shift -= 4) {
    ms_strbuild_append_byte(out, (uint8_t)"0123456789abcdef"[(scalar >> shift) & 15U]);
  }
}

void ms_json_string(MsStrBuild *out, MsSpan text) {
  static const uint8_t ESC_CH[] = {'"', '\\', '\n', '\r', '\t', 0x08, 0x0c};
  static const char *const ESC_TEXT[] = {"\\\"", "\\\\", "\\n", "\\r", "\\t", "\\b", "\\f"};
  ms_strbuild_append_byte(out, '"');
  for (size_t at = 0; at < text.len;) {
    const MsRune rune = ms_utf8_decode(text.ptr + at, text.len - at);
    const uint32_t scalar = rune.rune;
    size_t ei = 0;
    if (scalar < 0x80 && ms_span_find_byte(ms_span_of(ESC_CH, sizeof(ESC_CH)), (uint8_t)scalar, &ei)) {
      ms_strbuild_append_text(out, ESC_TEXT[ei]);
    } else if (scalar < 0x20 || scalar == '<' || scalar == '>' || scalar == '&' || scalar == 0x2028 ||
               scalar == 0x2029) {
      unicode_escape(out, scalar);
    } else {
      ms_strbuild_append(out, ms_span_of(text.ptr + at, rune.width));
    }
    at += rune.width;
  }
  ms_strbuild_append_byte(out, '"');
}

static void member(MsStrBuild *out, size_t depth, const char *name, uint64_t value, bool last) {
  ms_strbuild_append_indent(out, depth);
  ms_strbuild_append_byte(out, '"');
  ms_strbuild_append_text(out, name);
  ms_strbuild_append_text(out, "\": ");
  ms_strbuild_append_u64(out, value);
  ms_strbuild_append_text(out, last ? "\n" : ",\n");
}

void ms_json_position(MsStrBuild *out, MsSpan file, MsPos pos, size_t depth) {
  ms_strbuild_append_text(out, "{\n");
  ms_strbuild_append_indent(out, depth + 1);
  ms_strbuild_append_text(out, "\"file\": ");
  ms_json_string(out, file);
  ms_strbuild_append_text(out, ",\n");
  member(out, depth + 1, "line", pos.line, false);
  member(out, depth + 1, "column", pos.column, false);
  member(out, depth + 1, "offset", pos.offset, true);
  ms_strbuild_append_indent(out, depth);
  ms_strbuild_append_byte(out, '}');
}

static void text_field(MsStrBuild *out, const char *name, MsSpan value) {
  ms_strbuild_append_text(out, ",\n      \"");
  ms_strbuild_append_text(out, name);
  ms_strbuild_append_text(out, "\": ");
  ms_json_string(out, value);
}

static void diag_finish(MsStrBuild *out, MsSpan file, const MsDiag *diag) {
  text_field(out, "message", diag->message);
  ms_strbuild_append_text(out, ",\n      \"position\": ");
  ms_json_position(out, file, diag->pos, 3);
  if (diag->has_end) {
    ms_strbuild_append_text(out, ",\n      \"end\": ");
    ms_json_position(out, file, diag->end, 3);
  }
  if (diag->has_fix) {
    ms_strbuild_append_text(out, ",\n      \"fix\": {\n        \"position\": ");
    ms_json_position(out, file, diag->fix_pos, 4);
    ms_strbuild_append_text(out, ",\n        \"end\": ");
    ms_json_position(out, file, diag->fix_end, 4);
    ms_strbuild_append_text(out, ",\n        \"replacement\": ");
    ms_json_string(out, diag->replacement);
    ms_strbuild_append_text(out, "\n      }");
  }
  ms_strbuild_append_text(out, "\n    }");
}

void ms_json_diag(MsStrBuild *out, MsSpan file, const char *phase, const MsDiag *diag) {
  const char *family = ms_code_for(phase, diag->message);
  const char *subcode = subcode_for(family, diag->message);
  ms_strbuild_append_text(out, "    {\n      \"code\": ");
  ms_json_string(out, ms_span_of_text(family));
  if (subcode != NULL) {
    text_field(out, "subcode", ms_span_of_text(subcode));
  }
  text_field(out, "phase", ms_span_of_text(phase));
  diag_finish(out, file, diag);
}

void ms_json_lint(MsStrBuild *out, MsSpan file, const char *code, const char *severity, const MsDiag *diag) {
  ms_strbuild_append_text(out, "    {\n      \"code\": ");
  ms_json_string(out, ms_span_of_text(code));
  text_field(out, "severity", ms_span_of_text(severity));
  diag_finish(out, file, diag);
}

/* ---- source-order syntax walker ---- */

static void walk_params(const MsVisitor *v, MsParams params, bool call_hook);

static void walk_type(const MsVisitor *v, const MsTypeRef *t) {
  if (t == NULL || v->params == NULL) {
    return;
  }
  if (t->kind == MS_TYPE_NAMED) {
    for (uint32_t i = 0; i < t->args.len; i++) {
      walk_type(v, t->args.ptr[i]);
    }
  } else if (t->kind == MS_TYPE_ARRAY) {
    walk_type(v, t->result);
    for (uint32_t i = 0; i < t->args.len; i++) walk_type(v, t->args.ptr[i]);
  } else {
    walk_params(v, t->params, true);
    walk_type(v, t->result);
  }
}

static void walk_params(const MsVisitor *v, MsParams params, bool call_hook) {
  if (call_hook && v->params != NULL) {
    v->params(v->ctx, params);
  }
  for (uint32_t i = 0; i < params.len; i++) {
    walk_type(v, params.ptr[i]->ty);
    if (params.ptr[i]->def != NULL) {
      ms_walk_expr(v, params.ptr[i]->def);
    }
  }
}

static void walk_methods(const MsVisitor *v, MsMethod *const *methods, uint32_t count) {
  for (uint32_t i = 0; i < count; i++) {
    ms_walk_callable(v, methods[i]->func.params, methods[i]->func.body);
    walk_type(v, methods[i]->func.result);
  }
}

void ms_walk_decl(const MsVisitor *v, const MsDecl *d) {
  switch ((MsDeclKind)d->kind) {
  case MS_D_FN: ms_walk_callable(v, d->u.fn.params, d->u.fn.body); walk_type(v, d->u.fn.result); break;
  case MS_D_CONST: ms_walk_expr(v, d->u.konst.value); break;
  case MS_D_TYPE: walk_params(v, d->u.type.fields, false); break;
  case MS_D_ENUM:
    for (uint32_t i = 0; i < d->u.enumeration.cases.len; i++) {
      walk_params(v, d->u.enumeration.cases.ptr[i]->fields, true);
    }
    break;
  case MS_D_ALIAS:
    for (uint32_t i = 0; i < d->u.alias.targets.len; i++) {
      walk_type(v, d->u.alias.targets.ptr[i]);
    }
    break;
  case MS_D_INTERFACE: walk_methods(v, d->u.iface.methods.ptr, d->u.iface.methods.len); break;
  case MS_D_IMPL: walk_methods(v, d->u.impl.methods.ptr, d->u.impl.methods.len); break;
  case MS_D_TEST: ms_walk_block(v, d->u.test.body); break;
  }
}

void ms_walk_callable(const MsVisitor *v, MsParams params, MsStmts body) {
  walk_params(v, params, true);
  ms_walk_block(v, body);
}

void ms_walk_block(const MsVisitor *v, MsStmts body) {
  if (body.len == 0) {
    return;
  }
  if (v->block != NULL) {
    v->block(v->ctx, body);
  }
  for (uint32_t i = 0; i < body.len; i++) {
    ms_walk_stmt(v, body.ptr[i]);
  }
}

void ms_walk_stmt(const MsVisitor *v, const MsStmt *s) {
  if (v->stmt != NULL) {
    v->stmt(v->ctx, s);
  }
  if (v->enter_stmt != NULL && v->enter_stmt(v->ctx, s)) {
    return;
  }
  switch ((MsStmtKind)s->kind) {
  case MS_S_BIND: ms_walk_expr(v, s->u.bind.value); break;
  case MS_S_ASSIGN:
    if (s->u.assign.member_target) {
      ms_walk_expr(v, s->u.assign.target);
    }
    ms_walk_expr(v, s->u.assign.value);
    break;
  case MS_S_CALL: ms_walk_expr(v, s->u.expr); break;
  case MS_S_RETURN:
    if (s->u.expr != NULL) {
      ms_walk_expr(v, s->u.expr);
    }
    break;
  case MS_S_BREAK:
  case MS_S_CONTINUE: break;
  case MS_S_IF:
    ms_walk_expr(v, s->u.branch.cond);
    ms_walk_block(v, s->u.branch.body);
    ms_walk_block(v, s->u.branch.else_body);
    break;
  case MS_S_WHILE: ms_walk_expr(v, s->u.loop.cond); ms_walk_block(v, s->u.loop.body); break;
  case MS_S_FOR: ms_walk_expr(v, s->u.each.iter); ms_walk_block(v, s->u.each.body); break;
  }
}

static void walk_children(const MsVisitor *v, const MsExpr *e);

void ms_walk_expr(const MsVisitor *v, const MsExpr *e) {
  if (v->expr != NULL) {
    v->expr(v->ctx, e);
  }
  if (v->enter_expr != NULL && v->enter_expr(v->ctx, e)) {
    return;
  }
  if (e->kind != MS_E_NUMBER && e->kind != MS_E_BOOL && e->kind != MS_E_VOID && e->kind != MS_E_NAME) walk_children(v, e);
  if (v->leave_expr != NULL) {
    v->leave_expr(v->ctx, e);
  }
}

__attribute__((noinline)) static void walk_children(const MsVisitor *v, const MsExpr *e) {
  switch ((MsExprKind)e->kind) {
  case MS_E_NUMBER:
  case MS_E_BOOL:
  case MS_E_VOID:
  case MS_E_NAME: break;
  case MS_E_TEXT:
    for (uint32_t i = 0; i < e->u.text.len; i++) {
      if (e->u.text.ptr[i].expr != NULL) {
        ms_walk_expr(v, e->u.text.ptr[i].expr);
      }
    }
    break;
  case MS_E_MEMBER: ms_walk_expr(v, e->u.member.left); break;
  case MS_E_APPLY:
    ms_walk_expr(v, e->u.apply.left);
    if (e->u.apply.value != NULL) {
      ms_walk_expr(v, e->u.apply.value);
    }
    break;
  case MS_E_INDEX:
  case MS_E_BINARY:
    ms_walk_expr(v, e->u.bin.left);
    ms_walk_expr(v, e->u.bin.right);
    break;
  case MS_E_PROBE:
  case MS_E_UNARY: ms_walk_expr(v, e->u.bin.left); break;
  case MS_E_LIST:
    for (uint32_t i = 0; i < e->u.list.len; i++) {
      ms_walk_expr(v, e->u.list.ptr[i]);
    }
    break;
  case MS_E_MAP:
    for (uint32_t i = 0; i < e->u.map.len; i++) {
      ms_walk_expr(v, e->u.map.ptr[i].key);
      ms_walk_expr(v, e->u.map.ptr[i].value);
    }
    break;
  case MS_E_LAMBDA:
    ms_walk_callable(v, e->u.lambda.params, e->u.lambda.body);
    walk_type(v, e->u.lambda.result);
    break;
  case MS_E_CALL:
    ms_walk_expr(v, e->u.call.callee);
    for (uint32_t i = 0; i < e->u.call.args.len; i++) {
      ms_walk_expr(v, e->u.call.args.ptr[i].value);
    }
    break;
  case MS_E_MATCH:
    ms_walk_expr(v, e->u.match.scrutinee);
    for (uint32_t i = 0; i < e->u.match.arms.len; i++) {
      const MsArm *arm = e->u.match.arms.ptr[i];
      ms_walk_block(v, arm->body);
      if (arm->value != NULL) {
        ms_walk_expr(v, arm->value);
      }
    }
    break;
  }
}

void ms_walk_pattern(const MsPattern *pattern, void (*on_name)(void *ctx, const MsPattern *name), void *ctx) {
  if (pattern == NULL) {
    return;
  }
  switch ((MsPatternKind)pattern->kind) {
  case MS_P_NAME: on_name(ctx, pattern); return;
  case MS_P_LIST:
    for (uint32_t i = 0; i < pattern->u.list.len; i++) {
      ms_walk_pattern(pattern->u.list.ptr[i], on_name, ctx);
    }
    return;
  case MS_P_TYPE:
    for (uint32_t i = 0; i < pattern->u.fields.len; i++) {
      ms_walk_pattern(pattern->u.fields.ptr[i].pattern, on_name, ctx);
    }
    return;
  }
}

MsPos ms_expr_start(const MsExpr *e) {
  for (;;) {
    switch ((MsExprKind)e->kind) {
    case MS_E_MEMBER: e = e->u.member.left; break;
    case MS_E_APPLY: e = e->u.apply.left; break;
    case MS_E_INDEX:
    case MS_E_BINARY:
    case MS_E_PROBE: e = e->u.bin.left; break;
    case MS_E_CALL: e = e->u.call.callee; break;
    case MS_E_UNARY:
      if (e->op == MS_U_TRY) {
        e = e->u.bin.left; /* a postfix `?` starts where its operand does */
        break;
      }
      return e->pos;
    default: return e->pos;
    }
  }
}

/* ---- operator tables and names ---- */

static const uint8_t BIN_OP_TOK[] = {
    [MS_B_OR] = MS_T_Or,       [MS_B_AND] = MS_T_And,     [MS_B_EQ] = MS_T_EqEq,     [MS_B_NE] = MS_T_NotEq,
    [MS_B_LT] = MS_T_Lt,       [MS_B_GT] = MS_T_Gt,       [MS_B_LE] = MS_T_Le,       [MS_B_GE] = MS_T_Ge,
    [MS_B_ADD] = MS_T_Plus,    [MS_B_SUB] = MS_T_Minus,   [MS_B_MUL] = MS_T_Star,    [MS_B_DIV] = MS_T_Slash,
    [MS_B_REM] = MS_T_Percent, [MS_B_BITAND] = MS_T_Amp,  [MS_B_BITOR] = MS_T_Pipe,  [MS_B_BITXOR] = MS_T_Caret,
    [MS_B_SHL] = MS_T_Shl,     [MS_B_SHR] = MS_T_Shr,     [MS_B_USHR] = MS_T_Ushr,
};

bool parse_binary_op(MsTok k, MsBinaryOp *op) {
  for (size_t i = 0; i < MS_COUNT_OF(BIN_OP_TOK); i++) {
    if (BIN_OP_TOK[i] == k) {
      *op = (MsBinaryOp)i;
      return true;
    }
  }
  return false;
}

bool parse_arith_op(MsTok k, MsBinaryOp *op) {
  return (ms_tok_meta[k].flags & MS_TF_ARITH) != 0 && parse_binary_op(k, op);
}

const char *ms_unary_str(MsUnaryOp op) {
  static const char *const s[] = {"not", "-", "+", "try", "~"};
  return op < MS_COUNT_OF(s) ? s[op] : "try";
}

const char *ms_binary_str(MsBinaryOp op) { return ms_tok_meta[BIN_OP_TOK[op]].str; }
int ms_binary_precedence(MsBinaryOp op) { return ms_tok_meta[BIN_OP_TOK[op]].prec; }
