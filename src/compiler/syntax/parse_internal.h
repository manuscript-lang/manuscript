/* syntax/parse_internal.h: the parser state and the functions its files share. Private to the parser. */
#ifndef MS_SYNTAX_PARSE_INTERNAL_H
#define MS_SYNTAX_PARSE_INTERNAL_H

#include <stdarg.h>

#include "base/chars.h"
#include "base/fatal.h"
#include "base/list.h"
#include "base/message.h"
#include "base/strbuild.h"
#include "base/utf8.h"
#include "compiler/syntax/parse.h"

/* Binding power of the operand of a prefix `not` or `try`, `..`, and `-`/`+`/`~`. */
enum { PREFIX_OPERAND = 3, RANGE_LEVEL = 5, UNARY_OPERAND = 12 };

MS_LIST_DEFINE(ScratchList, scratch_list, uint8_t)
MS_LIST_DEFINE(OffsetList, offset_list, MsOffsetRange)
MS_LIST_DEFINE(BodyList, body_list, MsBodyRange)

/* What a speculative parse restores when it fails: node ids and queued statements stay consumed so backtrack
 * consumes ids identically. */
typedef struct Checkpoint {
  size_t scratch, bytes;
  size_t depth;
  bool inline_statement, inline_return, block_lambda;
} Checkpoint;

typedef struct Parser {
  MsArena *arena;
  MsNames *names;
  MsSpan source;
  const MsToken *tokens;
  size_t ntokens;
  size_t at;
  const MsBounds *bounds;
  size_t source_origin;
  bool inline_statement, inline_return, block_lambda;
  bool bench_suite;   /* the next suite is a bench body: its last statement may be a bare value */
  bool ellipsis_body; /* the last function suite was `: ...` */
  size_t depth;
  MsStmt **queued;
  uint32_t nqueued;
  uint32_t next_id;
  uint32_t speculative;
  bool enter_failed; /* the last unwind came from a failed parse_enter(), which leaves depth raised */
  uint64_t *type_brackets;
  ScratchList *scratch, *bytes; /* shared with nested parsers */
  OffsetList *redundant_error;   /* see MsModule.redundant_error */
  const MsBodyRange *lazy;       /* function bodies to skip, sorted by start */
  size_t nlazy, lazy_at;
  bool has_skipped; /* the last function suite was skipped; `skipped` is its range */
  MsBodyRange skipped;
  BodyList *log; /* every skippable function body seen, or NULL */
  MsDiag *diag;
} Parser;

extern const char PARSE_HIDDEN_ITEM[];
extern const char PARSE_TRY_REMOVED[];

typedef struct TextParts {
  MsTextPart *ptr;
  uint32_t len;
} TextParts;

typedef struct Args {
  MsArg *ptr;
  uint32_t len;
} Args;

/* ---- inline cursor, stack, and token helpers ---- */

static inline MsToken parse_peek(const Parser *p) {
  return p->tokens[p->at];
}

static inline MsTok parse_kind(const Parser *p) {
  return (MsTok)p->tokens[p->at].kind;
}

static inline MsToken parse_ahead(const Parser *p, size_t n) {
  size_t index = p->at + n;
  return p->tokens[index < p->ntokens ? index : p->ntokens - 1];
}

static inline MsToken parse_previous(const Parser *p) {
  return p->tokens[p->at - 1];
}

static inline MsSpan parse_text(const Parser *p, MsToken t) {
  return ms_span_of(p->source.ptr + t.lo, t.hi - t.lo);
}

static inline bool parse_text_is(const Parser *p, MsToken t, const char *w) {
  return ms_span_is_text(parse_text(p, t), w);
}

static inline MsName parse_sym(Parser *p, MsToken t) {
  return ms_names_intern(p->names, parse_text(p, t));
}

static inline MsName parse_intern(Parser *p, const char *s) {
  return ms_names_intern(p->names, ms_span_of_text(s));
}

static inline bool parse_take(Parser *p, MsTok k) {
  if (parse_kind(p) != k) {
    return false;
  }
  p->at++;
  return true;
}

static inline MsToken parse_next(Parser *p) {
  return p->tokens[p->at++];
}

static inline uint32_t parse_new_id(Parser *p) {
  return p->next_id++;
}

static inline size_t parse_mark(const Parser *p) {
  return p->scratch->len;
}

static inline void parse_push(Parser *p, const void *item, size_t size) {
  __builtin_memcpy(scratch_list_extend(p->scratch, size), item, size);
}

static inline void parse_push_ptr(Parser *p, const void *ptr) {
  parse_push(p, &ptr, sizeof ptr);
}

static inline void parse_bytes_byte(Parser *p, uint8_t byte) {
  scratch_list_push(p->bytes, byte);
}

static inline MsSpan parse_bytes_since(const Parser *p, size_t mark) {
  return ms_span_of(p->bytes->ptr + mark, p->bytes->len - mark);
}

static inline bool parse_type_bracket(const Parser *p, size_t at) {
  return (p->type_brackets[at / 64] >> (at % 64)) & 1;
}

static inline bool parse_starts_type(MsTok k) {
  return k == MS_T_Name || k == MS_T_Fn || k == MS_T_LParen;
}

/* Consumes an item separator comma; stops the loop when no comma follows or `close` sits right after it. */
static inline bool parse_list_stop(Parser *p, MsTok close) {
  return !parse_take(p, MS_T_Comma) || parse_kind(p) == close;
}

/* ---- parse_core.c ---- */

MsDiag *parse_diag(Parser *p, MsPos pos, MsSpan message);
Checkpoint parse_checkpoint_take(const Parser *p);
void parse_checkpoint_restore(Parser *p, const Checkpoint *c);
MsSpan parse_fmt_(Parser *p, const char *format, ...);
#define parse_fmt(p, ...) parse_fmt_((p), MS_FMT_ARGS(__VA_ARGS__))
void *parse_finish(Parser *p, size_t m, uint32_t *len, size_t size, size_t align);
void parse_bytes_append(Parser *p, MsSpan text);
MsSpan parse_bytes_take(Parser *p, size_t mark);
MsName parse_numbered_name(Parser *p, const char *prefix, uint32_t number);
MsSpan parse_describe(Parser *p, MsToken t);
void parse_fail(Parser *p, MsToken t, MsSpan message);
void parse_fail_fix_range(Parser *p, MsToken first, MsToken last, MsSpan message, MsSpan replacement);
void parse_fail_fix(Parser *p, MsToken t, MsSpan message, MsSpan replacement);
void parse_fail_word_operator(Parser *p, MsToken first, MsToken last, MsSpan message, const char *word);
bool parse_doubled_operator(Parser *p, MsToken first);
MS_NODISCARD bool parse_need_token(Parser *p, MsTok k, MsToken *out);
MS_NODISCARD bool parse_need(Parser *p, MsTok k);
MS_NODISCARD bool parse_need_from(Parser *p);
bool parse_legacy_case_prefix(const Parser *p, MsToken *out);
void parse_newlines(Parser *p);
MS_NODISCARD bool parse_link(Parser *p, size_t *links);
MS_NODISCARD bool parse_enter(Parser *p);
MS_NODISCARD bool parse_end(Parser *p);
MsExpr *parse_mk(Parser *p, MsPos pos, MsExprKind k);
MsExpr *parse_mk_name(Parser *p, MsPos pos, MsName name);
MsExpr *parse_mk_member(Parser *p, MsPos pos, MsExpr *left, MsName name);
MsExpr *parse_mk_call(Parser *p, MsPos pos, MsExpr *callee, MsArg *args, uint32_t nargs);
MsTypeRef *parse_mk_named_type(Parser *p, MsPos pos, MsName name, MsTypeRefs args);
MsParam *parse_mk_param(Parser *p, MsPos pos, MsName name, MsTypeRef *ty, MsExpr *def, bool is_mutable,
                        bool moving);
uint64_t *parse_compute_type_brackets(MsArena *a, const MsToken *tokens, size_t n);
bool parse_binary_op(MsTok k, MsBinaryOp *op);
bool parse_arith_op(MsTok k, MsBinaryOp *op);
bool parse_foreign_declaration(Parser *p, MsToken t, MsSpan *message, const char **replacement);
bool parse_balanced_followed_by(const Parser *p, size_t open_at, MsTok next_kind);

/* ---- parse_type.c ---- */

bool parse_take_move(Parser *p, const MsTok *nexts, size_t count);
bool parse_take_hold(Parser *p, const MsTok *nexts, size_t count);
MS_NODISCARD bool parse_param_modes(Parser *p, bool allow_fn, bool method_msg, bool *moving, bool *is_mutable,
                                    bool *holding);
MS_NODISCARD bool parse_named_type(Parser *p, MsTypeRef **out);
MS_NODISCARD bool parse_type_args(Parser *p, MsTypeRefs *out);
MS_NODISCARD bool parse_result_type(Parser *p, MsTypeRef **out);
MS_NODISCARD bool parse_typ(Parser *p, MsTypeRef **out);
MsExpr *parse_implicit_none(Parser *p, const MsTypeRef *t);
MS_NODISCARD bool parse_type_params(Parser *p, MsTypeParams *out);
MS_NODISCARD bool parse_member_name(Parser *p, MsToken *out);
enum { MS_GROUP_MAX = 32 };
MS_NODISCARD bool parse_group_names(Parser *p, MsToken *names, size_t *n);
MS_NODISCARD bool parse_name_type(Parser *p, MsToken name, MsTypeRef **out);
MS_NODISCARD bool parse_parameters(Parser *p, bool defaults, bool inferred, MsParams *out);
MS_NODISCARD bool parse_parameters_variadic(Parser *p, bool defaults, bool inferred, MsParams *out, bool *variadic);

/* ---- parse.c / parse_decl.c / parse_bind.c / parse_stmt.c / parse_expr.c / parse_primary.c ---- */

MS_NODISCARD bool parse_text_parts_of(Parser *p, MsToken token, TextParts *out);
MS_NODISCARD bool parse_declaration(Parser *p, MsDecl **out);
MS_NODISCARD bool parse_single_line(Parser *p, MsToken token, const char *what);
bool parse_plain_text(TextParts parts, MsSpan *out);
MS_NODISCARD bool parse_need_immutable_bind(Parser *p);

MS_NODISCARD bool parse_pattern(Parser *p, MsPattern **out);
MsStmt *parse_finish_stmt(Parser *p, const MsStmt *st);
MsStmt *parse_destructure(Parser *p, MsPattern *pat, MsName hidden);
bool parse_binding_ahead(const Parser *p);
MS_NODISCARD bool parse_binding(Parser *p, bool is_mutable, const MsPos *group, MsPos pos, MsStmt **out);
MS_NODISCARD bool parse_binding_group(Parser *p, MsToken keyword, MsStmts *out);
MS_NODISCARD bool parse_statements(Parser *p, bool allow_value);
MsTypeRefs parse_copy_types(Parser *p, MsTypeRefs types);
MsTypeRef *parse_copy_type(Parser *p, const MsTypeRef *t);
MsExpr *parse_index_set(Parser *p, MsPos pos, MsExpr *left, MsExpr *index, MsExpr *value, bool reread);
MS_NODISCARD bool parse_assign_target(Parser *p, MsToken start, MsExpr *e, MsStmt *st);
bool parse_compound_assignment(const Parser *p);
MS_NODISCARD bool parse_compound(Parser *p, MsToken start, MsExpr *e, MsStmt *st);

MS_NODISCARD bool parse_statement(Parser *p, bool allow_value, MsStmt **out);
MS_NODISCARD bool parse_statement_suite(Parser *p, bool is_expression, bool fn_body, MsStmts *out);
static inline bool parse_suite(Parser *p, MsStmts *out) {
  return parse_statement_suite(p, false, false, out);
}

MsExpr *parse_mk_unary(Parser *p, MsPos pos, MsUnaryOp op, MsExpr *operand);
MS_NODISCARD bool parse_expression(Parser *p, int min, MsExpr **out);
MS_NODISCARD bool parse_if_expression(Parser *p, MsToken t, MsExpr **out);
MS_NODISCARD bool parse_match_arms(Parser *p, MsToken header, MsExpr *m);

MS_NODISCARD bool parse_postfix(Parser *p, MsExpr *e, MsExpr **out);
MS_NODISCARD bool parse_call_arguments(Parser *p, Args *out);
MS_NODISCARD bool parse_primary(Parser *p, MsExpr **out);

/* ---- inline scratch-push wrappers ---- */

static inline bool parse_push_typ(Parser *p) {
  MsTypeRef *el = NULL;
  if (!parse_typ(p, &el)) {
    return false;
  }
  parse_push_ptr(p, el);
  return true;
}

static inline bool parse_push_named_type(Parser *p) {
  MsTypeRef *el = NULL;
  if (!parse_named_type(p, &el)) {
    return false;
  }
  parse_push_ptr(p, el);
  return true;
}

static inline bool parse_push_pattern(Parser *p) {
  MsPattern *el = NULL;
  if (!parse_pattern(p, &el)) {
    return false;
  }
  parse_push_ptr(p, el);
  return true;
}

static inline bool parse_push_expression(Parser *p, int min) {
  MsExpr *el = NULL;
  if (!parse_expression(p, min, &el)) {
    return false;
  }
  parse_push_ptr(p, el);
  return true;
}

static inline bool parse_push_binding(Parser *p, bool is_mutable, const MsPos *group, MsPos pos) {
  MsStmt *el = NULL;
  if (!parse_binding(p, is_mutable, group, pos, &el)) {
    return false;
  }
  parse_push_ptr(p, el);
  return true;
}

#endif
