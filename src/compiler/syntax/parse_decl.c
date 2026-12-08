/* Owns top-level declarations and declaration pieces (test blocks, constants, variants, fields, methods). */
#include "compiler/syntax/parse_internal.h"

static const char IMPL_REMOVED[] =
    "'impl' was removed: declare each method beside its type as 'fn Type.name(...)' ('fn var Type.name(...)' "
    "when it changes self); a type satisfies an interface by having methods that match it, so nothing "
    "declares it";

/* ---- shared declaration helpers ---- */

MS_NODISCARD bool parse_single_line(Parser *p, MsToken token, const char *what) {
  MsSpan full = parse_text(p, token);
  if (ms_span_starts_with_text(full, "\"\"\"") || ms_span_starts_with_text(full, "r\"\"\"")) {
    parse_fail(p, token, parse_fmt(p, "%s are one-line text; write them with a single pair of quotes", what));
    return false;
  }
  return true;
}

bool parse_plain_text(TextParts parts, MsSpan *out) {
  if (parts.len == 1 && parts.ptr[0].expr == NULL) {
    *out = parts.ptr[0].lit;
    return true;
  }
  return false;
}

MS_NODISCARD bool parse_need_immutable_bind(Parser *p) {
  if (parse_kind(p) == MS_T_Assign) {
    parse_fail_fix(p, parse_peek(p),
                   ms_span_of_text("an immutable binding uses ':=' after its type: write 'x Type := value'; "
                                   "'=' binds only after 'var'"),
                   ms_span_of_text(":="));
    return false;
  }
  return parse_need(p, MS_T_ColonAssign);
}

static bool parse_positive_i64(MsSpan s, int64_t *out) {
  if (s.len == 0) {
    return false;
  }
  uint64_t v = 0;
  for (uint32_t i = 0; i < s.len; i++) {
    if (!ms_ascii_is_digit(s.ptr[i]) || v > (UINT64_MAX - (uint64_t)(s.ptr[i] - '0')) / 10) {
      return false;
    }
    v = v * 10 + (uint64_t)(s.ptr[i] - '0');
  }
  if (v == 0 || v > (uint64_t)INT64_MAX) {
    return false;
  }
  *out = (int64_t)v;
  return true;
}

static MsDecl *new_decl(Parser *p, MsPos pos, MsDeclKind k) {
  MsDecl *d = MS_ARENA_NEW(p->arena, MsDecl);
  d->id = parse_new_id(p);
  d->pos = pos;
  d->kind = (uint8_t)k;
  return d;
}

MS_NODISCARD static bool method_signature(Parser *p, MsToken name, bool generics, bool body, bool mutating,
                                          MsPos var_at, MsMethod **out) {
  MsTypeParams tps = {NULL, 0};
  if (generics && !parse_type_params(p, &tps)) {
    return false;
  }
  MsParams params = {0};
  MsTypeRef *result = NULL;
  if (!parse_parameters(p, true, false, &params) || !parse_result_type(p, &result)) {
    return false;
  }
  MsStmts stmts = {NULL, 0};
  if (body && !parse_statement_suite(p, false, true, &stmts)) {
    return false;
  }
  MsMethod *m = MS_ARENA_NEW(p->arena, MsMethod);
  m->id = parse_new_id(p);
  m->pos = name.pos;
  m->var_at = var_at;
  m->func = (MsFunc){.name = parse_sym(p, name),
                     .type_params = tps,
                     .params = params,
                     .result = result,
                     .body = stmts,
                     .lazy = body && p->has_skipped ? p->skipped : (MsBodyRange){0},
                     .deferred = body && p->has_skipped};
  m->mutating = mutating;
  *out = m;
  return true;
}

MS_NODISCARD static bool test_block(Parser *p, bool bench, MsDecl *d) {
  MsToken name = {0};
  if (!parse_need_token(p, MS_T_String, &name) ||
      !parse_single_line(p, name, bench ? "bench names" : "test names")) {
    return false;
  }
  TextParts parts = {0};
  MsSpan plain;
  if (!parse_text_parts_of(p, name, &parts)) {
    return false;
  }
  if (!parse_plain_text(parts, &plain)) {
    parse_fail(p, name,
               ms_span_of_text(bench ? "bench names cannot interpolate; use plain text, e.g. bench \"sums a list\":"
                                     : "test names cannot interpolate; use plain text, e.g. test \"adds numbers\":"));
    return false;
  }
  int64_t per = 1;
  if (bench && parse_kind(p) == MS_T_Name && parse_text_is(p, parse_peek(p), "per")) {
    p->at++;
    MsToken count = {0};
    if (!parse_need_token(p, MS_T_Number, &count)) {
      return false;
    }
    if (!parse_positive_i64(parse_text(p, count), &per)) {
      parse_fail(
          p, count,
          ms_span_of_text("'per' takes a positive whole number of operations, e.g. bench \"sums a list\" per 1000:"));
      return false;
    }
  }
  MsStmts body = {0};
  p->bench_suite = bench;
  if (!parse_statement_suite(p, false, false, &body)) {
    return false;
  }
  d->kind = MS_D_TEST;
  d->u.test.name = plain;
  d->u.test.body = body;
  d->u.test.bench = bench;
  d->u.test.per = per;
  return true;
}

static bool constant_fix(Parser *p, MsToken word, MsToken *first, MsToken *last, MsSpan *replacement) {
  MsToken name = parse_ahead(p, 1);
  if (name.kind != MS_T_Name || name.pos.line != word.pos.line) {
    return false;
  }
  for (size_t n = 2;; n++) {
    MsToken t = parse_ahead(p, n);
    if (t.pos.line != word.pos.line || t.kind == MS_T_Newline || t.kind == MS_T_Eof) {
      return false;
    }
    if (t.kind == MS_T_Assign) {
      size_t hi = t.lo;
      while (hi > name.lo && ms_ascii_is_space(p->source.ptr[hi - 1])) {
        hi--;
      }
      *replacement = parse_fmt(p, "%S :=", ms_span_of(p->source.ptr + name.lo, hi - name.lo));
      *first = word;
      *last = t;
      return true;
    }
  }
}

/* Whether the `fn` at the cursor starts a receiver method (`fn [var] Type[T].name`). */
static bool receiver_method_ahead(const Parser *p) {
  size_t at = 1;
  if (parse_ahead(p, at).kind == MS_T_Name && parse_text_is(p, parse_ahead(p, at), "move") &&
      (parse_ahead(p, at + 1).kind == MS_T_Name || parse_ahead(p, at + 1).kind == MS_T_Var)) {
    at++;
  }
  if (parse_ahead(p, at).kind == MS_T_Var) {
    at++;
  }
  if (parse_ahead(p, at).kind == MS_T_Name && parse_text_is(p, parse_ahead(p, at), "hold") &&
      parse_ahead(p, at + 1).kind == MS_T_Name) {
    at++;
  }
  if (parse_ahead(p, at).kind != MS_T_Name) {
    return false;
  }
  at++;
  if (parse_ahead(p, at).kind == MS_T_LBracket) {
    size_t depth = 0;
    for (;;) {
      MsTok k = (MsTok)parse_ahead(p, at).kind;
      if (k == MS_T_LBracket) {
        depth++;
      } else if (k == MS_T_RBracket && --depth == 0) {
        at++;
        break;
      } else if (k == MS_T_Newline || k == MS_T_Eof) {
        return false;
      }
      at++;
    }
  }
  return parse_ahead(p, at).kind == MS_T_Dot;
}

static void type_param_names(Parser *p, MsStrBuild *out, MsTypeParams tps) {
  if (tps.len == 0) {
    return;
  }
  ms_strbuild_append_byte(out, '[');
  for (uint32_t i = 0; i < tps.len; i++) {
    if (i > 0) {
      ms_strbuild_append_text(out, ", ");
    }
    ms_strbuild_append(out, ms_names_span(p->names, tps.ptr[i]->name));
  }
  ms_strbuild_append_byte(out, ']');
}

MS_NODISCARD static bool alias_declaration(Parser *p, MsToken token, MsName name, MsTypeParams tps, MsDecl **out) {
  size_t m = parse_mark(p);
  if (!parse_push_typ(p)) {
    return false;
  }
  while (parse_take(p, MS_T_Pipe)) {
    if (!parse_push_typ(p)) {
      return false;
    }
  }
  MsTypeRefs targets;
  targets.ptr = parse_finish(p, m, &targets.len, sizeof(void *), _Alignof(void *));
  if (!parse_end(p)) {
    return false;
  }
  MsDecl *d = new_decl(p, token.pos, MS_D_ALIAS);
  d->u.alias.name = name;
  d->u.alias.type_params = tps;
  d->u.alias.targets = targets;
  *out = d;
  return true;
}

MS_NODISCARD static bool empty_declaration(Parser *p, MsToken token, MsName name, MsTypeParams tps, MsDecl **out) {
  if (!parse_end(p)) {
    return false;
  }
  MsDecl *d = new_decl(p, token.pos, token.kind == MS_T_Interface ? MS_D_INTERFACE : MS_D_TYPE);
  if (token.kind == MS_T_Interface) {
    d->u.iface.name = name;
    d->u.iface.type_params = tps;
  } else {
    d->u.type.name = name;
    d->u.type.type_params = tps;
  }
  *out = d;
  return true;
}

static bool at_move_fn(const Parser *p) {
  return parse_kind(p) == MS_T_Name &&
         (parse_text_is(p, parse_peek(p), "move") || parse_text_is(p, parse_peek(p), "hold")) &&
         parse_ahead(p, 1).kind == MS_T_Fn;
}

static bool at_enum_variant_start(const Parser *p) {
  MsToken next = parse_ahead(p, 1);
  bool payload = next.kind == MS_T_LParen && next.lo == parse_peek(p).hi;
  return parse_kind(p) == MS_T_Name &&
         (payload || next.kind == MS_T_Newline || next.kind == MS_T_BlockClose || next.kind == MS_T_Eof);
}

static bool report_misplaced_member(Parser *p, MsToken token) {
  MsToken prefix;
  if (token.kind == MS_T_Type && at_enum_variant_start(p)) {
    parse_fail(p, token,
               ms_span_of_text("a type declared with 'type' cannot contain enum variants; replace 'type' "
                               "with 'enum' and remove any legacy 'case' prefixes"));
    return true;
  }
  if (token.kind == MS_T_Enum && parse_legacy_case_prefix(p, &prefix)) {
    parse_fail(
        p, prefix,
        ms_span_of_text(
            "enum variants do not use 'case'; remove the prefix and write 'Name' or 'Name(field Type)'"));
    return true;
  }
  if (token.kind == MS_T_Enum && parse_kind(p) != MS_T_Name) {
    parse_fail(p, parse_peek(p),
               ms_span_of_text("an enum contains only variants; write 'Name' or 'Name(field Type)', use "
                               "'type' for type fields, and write methods after the enum as 'fn Name.method(...)'"));
    return true;
  }
  if (token.kind == MS_T_Interface && !at_move_fn(p) && parse_kind(p) != MS_T_Fn && parse_kind(p) != MS_T_Var) {
    parse_fail(p, parse_peek(p),
               ms_span_of_text("an interface contains only operation signatures; write 'fn name(...) Type' "
                               "and write each method body beside the type that provides it, as 'fn Type.name(...)'"));
    return true;
  }
  return false;
}

MS_NODISCARD static bool variant_payload(Parser *p, MsToken variant, MsParams *payload) {
  if (!parse_parameters(p, false, false, payload)) {
    return false;
  }
  for (uint32_t i = 0; i < payload->len; i++) {
    if (payload->ptr[i]->is_mutable) {
      parse_fail(
          p, parse_previous(p),
          ms_span_of_text(
              "case payload fields cannot be 'var'; mutability belongs to the binding that holds the value"));
      return false;
    }
  }
  if (payload->len == 0) {
    MsSpan n = parse_text(p, variant);
    parse_fail(p, variant,
               parse_fmt(p, "payloadless variants omit parentheses; write '%S' instead of '%S()'", n, n));
    return false;
  }
  return true;
}

MS_NODISCARD static bool enum_variant(Parser *p) {
  MsToken cname = {0};
  if (!parse_need_token(p, MS_T_Name, &cname)) {
    return false;
  }
  MsParams payload = {NULL, 0};
  if (parse_kind(p) == MS_T_LParen && !variant_payload(p, cname, &payload)) {
    return false;
  }
  if (parse_kind(p) == MS_T_Colon) {
    parse_fail(p, parse_peek(p),
               ms_span_of_text("enum variants have no field or method bodies; write 'Name' or 'Name(field: "
                               "Type)', use 'type' for type fields, and write methods after the enum as 'fn Name.method(...)'"));
    return false;
  }
  if (parse_kind(p) == MS_T_Assign) {
    parse_fail(p, parse_peek(p),
               ms_span_of_text("enum variants cannot have defaults; write 'Name' or 'Name(field Type)' and "
                               "supply payload values when constructing a variant"));
    return false;
  }
  MsCase *c = MS_ARENA_NEW(p->arena, MsCase);
  *c = (MsCase){.id = parse_new_id(p), .pos = cname.pos, .name = parse_sym(p, cname), .fields = payload};
  parse_push_ptr(p, c);
  return parse_end(p);
}

MS_NODISCARD static bool member_signature(Parser *p, MsToken token, MsName name, MsTypeParams tps) {
  bool consuming = parse_take_move(p, (const MsTok[]){MS_T_Fn}, 1);
  bool mutating = parse_take(p, MS_T_Var);
  bool holding = !consuming && parse_take_hold(p, (const MsTok[]){MS_T_Fn}, 1);
  MsToken fn_token = {0};
  if (!parse_need_token(p, MS_T_Fn, &fn_token)) {
    return false;
  }
  if (token.kind == MS_T_Type) {
    MsStrBuild names = ms_strbuild_new();
    type_param_names(p, &names, tps);
    MsSpan msg =
        parse_fmt(p, "a type declares only fields; write its methods after it as 'fn %S%S.name(...)'",
                  ms_names_span(p->names, name), ms_strbuild_span(&names));
    ms_strbuild_free(&names);
    parse_fail(p, parse_previous(p), msg);
    return false;
  }
  MsToken mname = {0};
  MsMethod *me = NULL;
  if (!parse_need_token(p, MS_T_Name, &mname) || !method_signature(p, mname, true, false, mutating, fn_token.pos, &me)) {
    return false;
  }
  me->consuming = consuming;
  me->holding = holding;
  if (parse_kind(p) == MS_T_BlockOpen || parse_kind(p) == MS_T_LBrace) {
    parse_fail(p, parse_peek(p),
               parse_fmt(p, "an interface operation has no body; write it in each type's method, or as a function "
                            "that takes the interface, e.g. fn %S(value %S) ... { ... }",
                         parse_text(p, mname), ms_names_span(p->names, name)));
    return false;
  }
  if (!parse_end(p)) {
    return false;
  }
  parse_push_ptr(p, me);
  return true;
}

MS_NODISCARD static bool type_field(Parser *p) {
  MsToken names[MS_GROUP_MAX];
  size_t nnames = 1;
  if (!parse_member_name(p, &names[0]) || !parse_group_names(p, names, &nnames)) {
    return false;
  }
  const size_t type_at = p->at;
  size_t end = type_at;
  for (size_t i = 0; i < nnames; i++) {
    p->at = type_at;
    MsTypeRef *ty = NULL;
    if (!(parse_kind(p) == MS_T_Amp ? parse_typ(p, &ty) : parse_name_type(p, names[i], &ty))) {
      return false;
    }
    MsExpr *def = NULL;
    if (parse_take(p, MS_T_Assign)) {
      if (!parse_expression(p, 0, &def)) {
        return false;
      }
    } else {
      def = parse_implicit_none(p, ty);
    }
    end = p->at;
    parse_push_ptr(p, parse_mk_param(p, names[i].pos, parse_sym(p, names[i]), ty, def, false, false));
  }
  p->at = end;
  return parse_end(p);
}

MS_NODISCARD static bool declaration_member(Parser *p, MsToken token, MsName name, MsTypeParams tps) {
  if (report_misplaced_member(p, token)) {
    return false;
  }
  if (token.kind == MS_T_Enum) {
    return enum_variant(p);
  }
  bool starts_sig = parse_kind(p) == MS_T_Fn || at_move_fn(p) ||
                    (parse_kind(p) == MS_T_Var &&
                     (parse_ahead(p, 1).kind == MS_T_Fn ||
                      (parse_ahead(p, 1).kind == MS_T_Name && parse_text_is(p, parse_ahead(p, 1), "hold") &&
                       parse_ahead(p, 2).kind == MS_T_Fn)));
  return starts_sig ? member_signature(p, token, name, tps) : type_field(p);
}

/* ---- top-level declarations ---- */

MS_NODISCARD static bool type_declaration(Parser *p, MsToken token, MsDecl **out) {
  p->at++;
  MsToken name_tok = {0};
  if (!parse_need_token(p, MS_T_Name, &name_tok)) {
    return false;
  }
  MsName name = parse_sym(p, name_tok);
  MsTypeParams tps = {0};
  if (!parse_type_params(p, &tps)) {
    return false;
  }
  if (token.kind == MS_T_Type && parse_take(p, MS_T_Assign)) {
    return alias_declaration(p, token, name, tps, out);
  }
  if (!parse_need(p, MS_T_BlockOpen)) {
    return false;
  }
  parse_newlines(p);
  if ((token.kind == MS_T_Interface || token.kind == MS_T_Type) && parse_take(p, MS_T_Ellipsis)) {
    parse_newlines(p);
    return parse_need(p, MS_T_BlockClose) && empty_declaration(p, token, name, tps, out);
  }
  if (token.kind == MS_T_Enum && parse_kind(p) == MS_T_Ellipsis) {
    parse_fail(
        p, parse_peek(p),
        ms_span_of_text("an enum must declare at least one variant; replace '...' with 'Name' or 'Name(field Type)'"));
    return false;
  }
  if (token.kind == MS_T_Enum && parse_kind(p) == MS_T_BlockClose) {
    parse_fail(
        p, parse_peek(p),
        ms_span_of_text("an enum must declare at least one variant; write 'Name' or 'Name(field Type)' inside the braces"));
    return false;
  }
  size_t m = parse_mark(p);
  while (parse_kind(p) != MS_T_BlockClose) {
    parse_newlines(p);
    if (parse_kind(p) == MS_T_BlockClose) {
      break;
    }
    if (!declaration_member(p, token, name, tps)) {
      return false;
    }
  }
  if (!parse_need(p, MS_T_BlockClose)) {
    return false;
  }
  uint32_t count = 0;
  void **items = parse_finish(p, m, &count, sizeof(void *), _Alignof(void *));
  if (token.kind == MS_T_Interface && count == 0) {
    parse_fail(p, token,
               ms_span_of_text("declaration body cannot be empty; an interface needs at least one 'fn "
                               "name(...) Type' operation"));
    return false;
  }
  if (token.kind == MS_T_Enum && count == 0) {
    parse_fail(p, token, ms_span_of_text("an enum must declare at least one variant; add 'Name' or 'Name(field Type)'"));
    return false;
  }
  MsDecl *d = new_decl(p, token.pos,
                       token.kind == MS_T_Interface ? MS_D_INTERFACE : token.kind == MS_T_Enum ? MS_D_ENUM : MS_D_TYPE);
  if (token.kind == MS_T_Interface) {
    d->u.iface.name = name;
    d->u.iface.type_params = tps;
    d->u.iface.methods.ptr = (MsMethod **)items;
    d->u.iface.methods.len = count;
  } else if (token.kind == MS_T_Enum) {
    d->u.enumeration.name = name;
    d->u.enumeration.type_params = tps;
    d->u.enumeration.cases.ptr = (MsCase **)items;
    d->u.enumeration.cases.len = count;
  } else {
    d->u.type.name = name;
    d->u.type.type_params = tps;
    d->u.type.fields.ptr = (MsParam **)items;
    d->u.type.fields.len = count;
  }
  *out = d;
  return true;
}

MS_NODISCARD static bool receiver_arguments(Parser *p, MsTypeParams *bounds, MsTypeRefs *args) {
  bool bounded = parse_kind(p) == MS_T_LBracket && parse_ahead(p, 1).kind == MS_T_Name &&
                 (parse_ahead(p, 2).kind == MS_T_Name || parse_ahead(p, 2).kind == MS_T_Colon);
  if (!bounded) {
    return !parse_take(p, MS_T_LBracket) || parse_type_args(p, args);
  }
  if (!parse_type_params(p, bounds)) {
    return false;
  }
  args->ptr = MS_ARENA_NEW_ARRAY(p->arena, MsTypeRef *, bounds->len ? bounds->len : 1);
  args->len = bounds->len;
  for (uint32_t i = 0; i < bounds->len; i++) {
    args->ptr[i] = parse_mk_named_type(p, bounds->ptr[i]->pos, bounds->ptr[i]->name, (MsTypeRefs){NULL, 0});
  }
  return true;
}

MS_NODISCARD static bool method_declaration(Parser *p, MsToken token, MsDecl **out) {
  p->at++;
  bool consuming = false, mutating = false, holding = false;
  if (!parse_param_modes(p, false, true, &consuming, &mutating, &holding)) {
    return false;
  }
  MsToken receiver_name = {0};
  if (!parse_need_token(p, MS_T_Name, &receiver_name)) {
    return false;
  }
  MsTypeParams bounds = {NULL, 0};
  MsTypeRefs args = {NULL, 0};
  if (!receiver_arguments(p, &bounds, &args)) {
    return false;
  }
  MsTypeRef *receiver = parse_mk_named_type(p, receiver_name.pos, parse_sym(p, receiver_name), args);
  MsToken name = {0};
  MsMethod *method = NULL;
  if (!parse_need(p, MS_T_Dot) || !parse_need_token(p, MS_T_Name, &name) ||
      !method_signature(p, name, true, true, mutating, receiver_name.pos, &method)) {
    return false;
  }
  method->consuming = consuming;
  method->holding = holding;
  method->receiver_args = args;
  /* The declaration's id is allocated after the method's. */
  MsDecl *d = new_decl(p, token.pos, MS_D_IMPL);
  d->u.impl.receiver = receiver;
  d->u.impl.bounds = bounds;
  d->u.impl.methods.ptr = MS_ARENA_NEW_ARRAY(p->arena, MsMethod *, 1);
  d->u.impl.methods.ptr[0] = method;
  d->u.impl.methods.len = 1;
  *out = d;
  return true;
}

MS_NODISCARD static bool fn_declaration(Parser *p, MsToken token, MsDecl **out) {
  p->at++;
  if (parse_kind(p) == MS_T_Var && parse_ahead(p, 1).kind == MS_T_Name) {
    parse_fail(p, parse_peek(p),
               ms_span_of_text("'fn var' marks a method that changes its receiver, as in 'fn var "
                               "Counter.add(n Int) Void { ... }'; a free function takes 'var' on the parameter "
                               "instead: 'fn add(var counter Counter, n Int) Void { ... }'"));
    return false;
  }
  MsToken name = {0};
  MsTypeParams tps = {0};
  MsParams params = {0};
  MsTypeRef *result = NULL;
  MsStmts body = {0};
  if (!parse_need_token(p, MS_T_Name, &name) || !parse_type_params(p, &tps) ||
      !parse_parameters(p, true, false, &params) || !parse_result_type(p, &result)) {
    return false;
  }
  p->ellipsis_body = false;
  if (!parse_statement_suite(p, false, true, &body)) {
    return false;
  }
  MsDecl *d = new_decl(p, token.pos, MS_D_FN);
  d->u.fn = (MsFunc){.name = parse_sym(p, name),
                     .type_params = tps,
                     .params = params,
                     .result = result,
                     .body = body,
                     .bodiless = p->ellipsis_body,
                     .lazy = p->has_skipped ? p->skipped : (MsBodyRange){0},
                     .deferred = p->has_skipped};
  *out = d;
  return true;
}

MS_NODISCARD static bool extern_type_declaration(Parser *p, MsToken token, MsDecl **out) {
  bool is_packed = parse_ahead(p, 1).kind == MS_T_Name && parse_text_is(p, parse_ahead(p, 1), "packed");
  bool is_union = !is_packed && parse_ahead(p, 1).kind == MS_T_Name && parse_text_is(p, parse_ahead(p, 1), "union");
  size_t keyword = p->at + (is_packed ? 2 : 1);
  p->at += is_packed ? 3 : 2;
  MsToken name_tok = {0};
  if (!parse_need_token(p, MS_T_Name, &name_tok)) {
    return false;
  }
  MsName name = parse_sym(p, name_tok);
  MsTypeParams tps = {0};
  if (!parse_type_params(p, &tps)) {
    return false;
  }
  if (parse_kind(p) == MS_T_BlockOpen) {
    p->at = keyword;
    MsToken kw_tok = parse_peek(p);
    kw_tok.kind = MS_T_Type;
    if (!type_declaration(p, kw_tok, out)) {
      return false;
    }
    (*out)->pos = token.pos;
    (*out)->u.type.external = true;
    (*out)->u.type.packed = is_packed;
    (*out)->u.type.is_union = is_union;
    return true;
  }
  if (is_packed || is_union) {
    parse_fail(p, token,
               ms_span_of_text(is_packed ? "`extern packed type` requires a `{ ... }` body of C fields"
                                         : "`extern union` requires a `{ ... }` body of C fields"));
    return false;
  }
  if (!parse_end(p)) {
    return false;
  }
  MsDecl *d = new_decl(p, token.pos, MS_D_TYPE);
  d->u.type.name = name;
  d->u.type.type_params = tps;
  d->u.type.external = true;
  *out = d;
  return true;
}

MS_NODISCARD static bool extern_fn_declaration(Parser *p, MsToken token, MsDecl **out) {
  p->at++;
  MsToken name = {0};
  MsTypeParams tps = {0};
  MsParams params = {0};
  MsTypeRef *result = NULL;
  bool variadic = false;
  if (!parse_need(p, MS_T_Fn) || !parse_need_token(p, MS_T_Name, &name) || !parse_type_params(p, &tps) ||
      !parse_parameters_variadic(p, true, false, &params, &variadic) || !parse_result_type(p, &result)) {
    return false;
  }
  if (parse_kind(p) == MS_T_Name && parse_text_is(p, parse_peek(p), "from")) {
    parse_fail(p, parse_peek(p),
               ms_span_of_text("an extern fn is called by its C name, so it takes no `from`; declare it under that name and "
                               "rename it where it is imported (`import name as other`)"));
    return false;
  }
  for (uint32_t index = 0; index < params.len; index++) {
    if (params.ptr[index]->ty != NULL && params.ptr[index]->ty->kind == MS_TYPE_FN) {
      params.ptr[index]->moving = true;
    }
  }
  if (parse_kind(p) == MS_T_BlockOpen) {
    parse_fail(p, parse_peek(p), ms_span_of_text("an extern fn has no body; remove the braces"));
    return false;
  }
  if (!parse_end(p)) {
    return false;
  }
  MsDecl *d = new_decl(p, token.pos, MS_D_FN);
  d->u.fn = (MsFunc){
      .name = parse_sym(p, name), .variadic = variadic, .type_params = tps, .params = params, .result = result, .external = true};
  *out = d;
  return true;
}

MS_NODISCARD static bool constant_declaration(Parser *p, MsToken token, MsDecl **out) {
  MsToken name = {0};
  if (!parse_need_token(p, MS_T_Name, &name)) {
    return false;
  }
  MsTypeRef *ty = NULL;
  if (parse_kind(p) != MS_T_ColonAssign && !parse_name_type(p, name, &ty)) {
    return false;
  }
  if (!parse_need_immutable_bind(p)) {
    return false;
  }
  MsPos init_pos = parse_peek(p).pos;
  MsExpr *value = NULL;
  if (!parse_expression(p, 0, &value) || !parse_end(p)) {
    return false;
  }
  MsDecl *d = new_decl(p, token.pos, MS_D_CONST);
  d->u.konst.name = parse_sym(p, name);
  d->u.konst.ty = ty;
  d->u.konst.value = value;
  d->u.konst.init_pos = init_pos;
  *out = d;
  return true;
}

MS_NODISCARD static bool test_declaration(Parser *p, MsToken token, bool bench, MsDecl **out) {
  p->at++;
  MsDecl block = {0};
  if (!test_block(p, bench, &block)) {
    return false;
  }
  MsDecl *d = new_decl(p, token.pos, MS_D_TEST);
  d->u = block.u;
  *out = d;
  return true;
}

MS_NODISCARD static bool opaque_declaration(Parser *p, MsToken token, MsDecl **out) {
  p->at++;
  MsDecl *decl = NULL;
  if (!type_declaration(p, parse_peek(p), &decl)) {
    return false;
  }
  decl->pos = token.pos;
  if (decl->kind == MS_D_TYPE) {
    decl->u.type.opaque = true;
  } else if (decl->kind == MS_D_ENUM) {
    decl->u.enumeration.opaque = true;
  }
  *out = decl;
  return true;
}

static void report_bad_declaration(Parser *p, MsToken token) {
  MsTok k = (MsTok)token.kind;
  if (k == MS_T_Name && parse_text_is(p, token, "impl")) {
    parse_fail(p, token, ms_span_of_text(IMPL_REMOVED));
    return;
  }
  if (k == MS_T_Var && parse_ahead(p, 1).kind == MS_T_Fn) {
    parse_fail_fix_range(
        p, token, parse_ahead(p, 1),
        ms_span_of_text("a method that changes its receiver is written fn var Type.name(), with var after fn"),
        ms_span_of_text("fn var"));
    return;
  }
  MsSpan message;
  const char *replacement;
  if (parse_foreign_declaration(p, token, &message, &replacement)) {
    MsSpan word = parse_text(p, token);
    MsToken first, last;
    MsSpan rewrite;
    if (replacement == NULL &&
        (ms_span_is_text(word, "const") || ms_span_is_text(word, "val") || ms_span_is_text(word, "final")) &&
        constant_fix(p, token, &first, &last, &rewrite)) {
      parse_fail_fix_range(p, first, last, message, rewrite);
    } else if (replacement != NULL) {
      parse_fail_fix(p, token, message, ms_span_of_text(replacement));
    } else {
      parse_fail(p, token, message);
    }
    return;
  }
  if (k == MS_T_Export) {
    parse_fail_fix(p, token, ms_span_of_text("'export' appears twice; write it once before the declaration"),
                   ms_span_of_text(""));
    return;
  }
  if (k == MS_T_Name && parse_text_is(p, token, "opaque")) {
    MsSpan advice = ms_span_of_text("'opaque' applies only to a type or enum; write 'opaque type Name { ... }' or "
                                    "'opaque enum Name { ... }', optionally after 'export'");
    if (parse_ahead(p, 1).kind == MS_T_Export) {
      advice = parse_fmt(p, "write 'export opaque %s Name { ... }', with export first",
                         parse_ahead(p, 2).kind == MS_T_Enum ? "enum" : "type");
    }
    parse_fail(p, token, parse_fmt(p, "misplaced 'opaque'; %S", advice));
    return;
  }
  parse_fail(p, token,
             parse_fmt(p,
                       "expected a module declaration or import, found %S; top level holds only import, "
                       "constants (NAME := value), fn, type, enum, interface, and test (optionally "
                       "prefixed by export), so put statements inside a fn",
                       parse_describe(p, token)));
}

MS_NODISCARD bool parse_declaration(Parser *p, MsDecl **out) {
  MsToken token = parse_peek(p);
  MsTok k = (MsTok)token.kind;
  MsTok next_kind = (MsTok)parse_ahead(p, 1).kind;
  if (k == MS_T_Fn) {
    return receiver_method_ahead(p) ? method_declaration(p, token, out) : fn_declaration(p, token, out);
  }
  if (k == MS_T_Extern) {
    const MsToken next_tok = parse_ahead(p, 1);
    const bool is_type_like =
        next_kind == MS_T_Type || (next_kind == MS_T_Name && parse_text_is(p, next_tok, "union")) ||
        (next_kind == MS_T_Name && parse_text_is(p, next_tok, "packed") && parse_ahead(p, 2).kind == MS_T_Type);
    return is_type_like ? extern_type_declaration(p, token, out) : extern_fn_declaration(p, token, out);
  }
  if (k == MS_T_Test) {
    return test_declaration(p, token, false, out);
  }
  if (k == MS_T_Name && parse_text_is(p, token, "bench") && next_kind == MS_T_String) {
    return test_declaration(p, token, true, out);
  }
  if (k == MS_T_Type || k == MS_T_Enum || k == MS_T_Interface) {
    return type_declaration(p, token, out);
  }
  if (k == MS_T_Name && parse_text_is(p, token, "opaque") && (next_kind == MS_T_Type || next_kind == MS_T_Enum)) {
    return opaque_declaration(p, token, out);
  }
  if (k == MS_T_Name && parse_binding_ahead(p)) {
    return constant_declaration(p, token, out);
  }
  report_bad_declaration(p, token);
  return false;
}
