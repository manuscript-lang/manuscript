/* compiler/check/externs_native.c: the C parameters of a bundled `extern fn` follow from its declared types.
 *
 * A native's `ms-sig:` comment (src/runtime, read through compiler/natives/native_sigs.h) spells the C parameters the
 * runtime takes. Its leading parameters are the declared ones, each with the class of its type: a String, a list or
 * bytes, a map or set, an optional (a presence flag, then the payload), or any other value. The parameters after them
 * are the runtime's own: descriptors, the result, the error string. This check holds the two to one rule, so a
 * declaration and its prototype cannot drift apart. */
#include "compiler/check/body.h"
#include "compiler/check/externs_shared.h"
#include "compiler/natives/native_sigs.h"

/* A native takes at most NS_MAX_PARAMS C parameters, and a declared parameter is at most two of them (a flag and a payload). */
enum { MAX_CLASSES = 2 * NS_MAX_PARAMS };

/* Appends the classes of one declared parameter type: `R` a record, `S` string, `V` list or bytes, `M` map or set, `H` a presence flag, `A` any value. */
static size_t declared_classes(const MsTyTable *types, MsTy ty, char *out, size_t used) {
  if (ms_ty_is(types, ty, MS_BUILTIN_Nullable) && ms_ty_arg_count(types, ty) == 1) {
    if (ms_ty_kind(types, ms_ty_args(types, ty)[0]) == MS_TY_FUNCTION) {
      out[used++] = 'A'; /* an optional closure is one pointer, null for none */
      return used;
    }
    out[used++] = 'H';
    return declared_classes(types, ms_ty_args(types, ty)[0], out, used);
  }
  char class = 'A';
  if (ms_ty_is(types, ty, MS_BUILTIN_String)) {
    class = 'S';
  } else if (ms_ty_is(types, ty, MS_BUILTIN_Bytes) || ms_ty_is(types, ty, MS_BUILTIN_List)) {
    class = 'V';
  } else if (ms_ty_is(types, ty, MS_BUILTIN_Map) || ms_ty_is(types, ty, MS_BUILTIN_Set)) {
    class = 'M';
  } else if (ms_ty_kind(types, ty) == MS_TY_TYPE && ms_ty_builtin(types, ty) == MS_BUILTIN_NONE) {
    class = 'R'; /* a record: the runtime takes its fields as separate parameters */
  }
  out[used++] = class;
  return used;
}

/* The class of one C parameter kind, or 0 for the kinds that are the runtime's own and name no source operand. */
static char sig_class(uint8_t kind) {
  switch (kind) {
  case NS_STR_IN:
  case NS_STR_MUT:
    return 'S';
  case NS_VEC_IN:
  case NS_VEC_MUT:
    return 'V';
  case NS_MAP_IN:
  case NS_MAP_MUT:
    return 'M';
  case NS_HAS_RAW:
    return 'H';
  case NS_VALUE:
  case NS_ADDR_IN:
  case NS_ADDR_MUT:
  case NS_OUT_SCALAR:
  case NS_VALUE_DESC:
    return 'A';
  default:
    return 0;
  }
}

/* Whether `declared[from..)` is a prefix of `sig[at..)`. A record takes one or more of the flags and values that follow. */
static bool prefix_matches(const char *declared, size_t wanted, size_t from, const char *sig, size_t count, size_t at,
                           size_t *furthest) {
  if (from > *furthest) {
    *furthest = from;
  }
  if (from == wanted) {
    return true;
  }
  if (declared[from] != 'R') {
    return at < count && sig[at] == declared[from] && prefix_matches(declared, wanted, from + 1, sig, count, at + 1, furthest);
  }
  for (size_t take = 1; at + take <= count && (sig[at + take - 1] == 'H' || sig[at + take - 1] == 'A'); take++) {
    if (prefix_matches(declared, wanted, from + 1, sig, count, at + take, furthest)) {
      return true;
    }
  }
  return false;
}

void externs_check_native_sig(Body *body, const MsDecl *decl, MsTy fn_ty) {
  const MsFunc *func = &decl->u.fn;
  const MsTyTable *types = &body->program->types;
  const MsSpan name = ms_names_span(body->program->names, func->name);
  const MsNativeSig *sig = ms_native_sig_find(name);
  if (sig == NULL) {
    return;
  }
  char declared[MAX_CLASSES];
  size_t wanted = 0;
  const size_t params = ms_ty_param_count(types, fn_ty);
  for (size_t index = 0; index < params; index++) {
    if (wanted + 2 > MAX_CLASSES) {
      MsStrBuild text = ms_strbuild_new();
      ms_strbuild_append_text(&text, "extern fn ");
      ms_strbuild_append(&text, name);
      ms_strbuild_append_text(&text, " declares more parameters than a native can take");
      externs_report(body, decl->pos, text);
      return;
    }
    wanted = declared_classes(types, ms_ty_params(types, fn_ty)[index].ty, declared, wanted);
  }
  char classes[NS_MAX_PARAMS];
  size_t count = 0;
  for (size_t at = 0; at < sig->count; at++) {
    if (sig_class(sig->kinds[at]) != 0) {
      classes[count++] = sig_class(sig->kinds[at]);
    }
  }
  size_t furthest = 0;
  if (prefix_matches(declared, wanted, 0, classes, count, 0, &furthest)) {
    return;
  }
  MsStrBuild text = ms_strbuild_new();
  ms_strbuild_append_text(&text, "extern fn ");
  ms_strbuild_append(&text, name);
  ms_strbuild_printf(&text, " does not match its ms-sig: operand %zu of the declaration is class ", furthest + 1);
  const char have[2] = {furthest < wanted ? declared[furthest] : '-', 0};
  ms_strbuild_append_text(&text, have);
  ms_strbuild_append_text(&text, " (S string, V list or bytes, M map or set, H presence flag, R record, A other value); change the "
                                 "declaration or the `ms-sig:` comment so both name the same parameters");
  externs_report(body, decl->pos, text);
}
