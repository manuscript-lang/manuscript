/* compiler/lower/lower_const.c: a module constant that is a list or map of literals becomes static data. The
 * initializer is read once, here, into a recipe (see MirListConst); the data stage lays the recipe out as bytes,
 * so a use of the constant costs an address, never a rebuild. */
#include "base/float_parse.h"
#include "compiler/lower/lower_internal.h"

typedef struct ConstRecipe {
  MirInt64List words;
} ConstRecipe;

static bool encode(LowerFn *fn, const MsExpr *expr, MirTy ty, ConstRecipe *out);

static void push(ConstRecipe *out, int64_t word) { mir_int64list_push(&out->words, word); }

static MirTy node_ty(LowerFn *fn, const MsExpr *expr) { return fn_type(fn, ms_facts_type(fn->facts, expr->id)); }

/* The initializer of the module constant `expr` names, or NULL; `*facts` is switched to its module's. */
static const MsExpr *constant_init(LowerFn *fn, const MsExpr *expr, const MsFacts **facts) {
  const MsRef *ref = expr->kind == MS_E_NAME ? ms_facts_ref(fn->facts, expr->id) : NULL;
  if (ref == NULL || ref->kind != MS_REF_CONSTANT) return NULL;
  const MsSymbolId id = fn_symbol_at(fn->cx, ref->decl);
  const MsDecl *decl = id == 0 ? NULL : fn->cx->program->symbols.ptr[id].decl;
  if (decl == NULL || decl->kind != MS_D_CONST || decl->u.konst.value == NULL) return NULL;
  *facts = fn->facts;
  fn->facts = &fn->cx->program->modules.ptr[ref->decl.module].facts;
  return decl->u.konst.value;
}

static bool literal_bits(LowerFn *fn, const MsExpr *expr, MirTy ty, bool negate, uint64_t *bits) {
  MsStrBuild digits = ms_strbuild_new();
  const MsSpan text = ms_names_span(fn->cx->program->names, expr->u.sym);
  for (size_t i = 0; i < text.len; i++) if (text.ptr[i] != '_') ms_strbuild_append_byte(&digits, text.ptr[i]);
  bool ok = false;
  if (ty == MIR_FLOAT || ty == MIR_FLOAT32) {
    double value = 0;
    ok = ms_parse_float(ms_strbuild_span(&digits), &value) == MS_PARSE_FLOAT_OK;
    if (negate) value = -value;
    __builtin_memcpy(bits, &value, sizeof *bits);
  } else {
    ok = fn_number_bits(text, bits);
    if (negate) *bits = 0 - *bits;
  }
  ms_strbuild_free(&digits);
  return ok;
}

static bool eval_number(LowerFn *fn, const MsExpr *expr, MirTy ty, uint64_t *bits);

/* The value of a constant arithmetic expression on Int or Float: literals, names of constants, `+`, unary `-`
 * and `+`, and `+ - *` that do not overflow. Anything the runtime would fault on or round in a way the
 * compiler does not reproduce is left to the run-time evaluation. */
static bool eval_operator(LowerFn *fn, const MsExpr *expr, MirTy ty, uint64_t *bits) {
  const bool unary = expr->kind == MS_E_UNARY;
  if (unary && expr->op != MS_U_NEG && expr->op != MS_U_PLUS) return false;
  if (!unary && expr->op != MS_B_ADD && expr->op != MS_B_SUB && expr->op != MS_B_MUL) return false;
  uint64_t left = 0, right = 0;
  if (!eval_number(fn, expr->u.bin.left, ty, &left)) return false;
  if (unary) {
    if (expr->op == MS_U_PLUS) { *bits = left; return true; }
    if (ty == MIR_INT) return !__builtin_sub_overflow((int64_t)0, (int64_t)left, (int64_t *)bits);
    double d = 0;
    __builtin_memcpy(&d, &left, sizeof d);
    d = -d;
    __builtin_memcpy(bits, &d, sizeof d);
    return true;
  }
  if (!eval_number(fn, expr->u.bin.right, ty, &right)) return false;
  if (ty == MIR_INT) {
    int64_t *out = (int64_t *)bits;
    return expr->op == MS_B_ADD ? !__builtin_add_overflow((int64_t)left, (int64_t)right, out)
         : expr->op == MS_B_SUB ? !__builtin_sub_overflow((int64_t)left, (int64_t)right, out)
                                : !__builtin_mul_overflow((int64_t)left, (int64_t)right, out);
  }
  double a = 0, b = 0;
  __builtin_memcpy(&a, &left, sizeof a);
  __builtin_memcpy(&b, &right, sizeof b);
  const double r = expr->op == MS_B_ADD ? a + b : expr->op == MS_B_SUB ? a - b : a * b;
  __builtin_memcpy(bits, &r, sizeof r);
  return true;
}

static bool eval_number(LowerFn *fn, const MsExpr *expr, MirTy ty, uint64_t *bits) {
  const MsFacts *saved = fn->facts;
  const MsExpr *init = constant_init(fn, expr, &saved);
  if (init != NULL) {
    const bool ok = eval_number(fn, init, ty, bits);
    fn->facts = saved;
    return ok;
  }
  if (node_ty(fn, expr) != ty) return false;
  if (expr->kind == MS_E_NUMBER) return literal_bits(fn, expr, ty, false, bits);
  const bool wide_negative = expr->kind == MS_E_UNARY && expr->op == MS_U_NEG && expr->u.bin.left->kind == MS_E_NUMBER;
  if (wide_negative) return node_ty(fn, expr->u.bin.left) == ty && literal_bits(fn, expr->u.bin.left, ty, true, bits);
  return (expr->kind == MS_E_UNARY || expr->kind == MS_E_BINARY) && (ty == MIR_INT || ty == MIR_FLOAT) && eval_operator(fn, expr, ty, bits);
}

static bool encode_scalar(LowerFn *fn, const MsExpr *expr, MirTy ty, ConstRecipe *out) {
  uint64_t bits = 0;
  if (expr->kind == MS_E_BOOL) { push(out, expr->u.flag ? 1 : 0); return ty == MIR_BOOL; }
  if (ty == MIR_BOOL || !eval_number(fn, expr, ty, &bits)) return false;
  push(out, (int64_t)bits);
  return true;
}

/* The text of a constant String expression: literals, f-text holes that are constant String, Int or Bool,
 * `+`, and names of constants. */
static bool eval_text(LowerFn *fn, const MsExpr *expr, MsStrBuild *text) {
  const MsFacts *saved = fn->facts;
  const MsExpr *init = constant_init(fn, expr, &saved);
  if (init != NULL) {
    const bool ok = eval_text(fn, init, text);
    fn->facts = saved;
    return ok;
  }
  if (expr->kind == MS_E_BINARY) return expr->op == MS_B_ADD && node_ty(fn, expr) == MIR_STR && eval_text(fn, expr->u.bin.left, text) && eval_text(fn, expr->u.bin.right, text);
  if (expr->kind != MS_E_TEXT || node_ty(fn, expr) != MIR_STR) return false;
  for (uint32_t i = 0; i < expr->u.text.len; i++) {
    const MsTextPart *part = &expr->u.text.ptr[i];
    if (part->expr == NULL) { ms_strbuild_append(text, part->lit); continue; }
    const MirTy hole = node_ty(fn, part->expr);
    uint64_t bits = 0;
    if (hole == MIR_STR) { if (!eval_text(fn, part->expr, text)) return false; }
    else if (hole == MIR_INT && eval_number(fn, part->expr, MIR_INT, &bits)) ms_strbuild_append_i64(text, (int64_t)bits);
    else if (hole == MIR_BOOL && part->expr->kind == MS_E_BOOL) ms_strbuild_append_text(text, part->expr->u.flag ? "true" : "false");
    else return false;
  }
  return true;
}

static bool encode_text(LowerFn *fn, const MsExpr *expr, ConstRecipe *out) {
  MsStrBuild text = ms_strbuild_new();
  const bool ok = eval_text(fn, expr, &text);
  if (ok) push(out, (int64_t)mir_add_string(fn->cx->module, ms_strbuild_span(&text)));
  ms_strbuild_free(&text);
  return ok;
}

/* Keys of a constant map are Int or String, whose hashes the data stage computes. A repeated key is not
 * encoded: the map built at run time decides which entry wins. */
static bool encode_map(LowerFn *fn, const MsExpr *expr, const MirTyData *map, ConstRecipe *out) {
  const MirTy key_ty = map->args[0], value_ty = map->args[1];
  if (key_ty != MIR_INT && key_ty != MIR_STR) return false;
  push(out, expr->u.map.len);
  size_t *key_at = MS_ARENA_NEW_ARRAY(&fn->cx->module->arena, size_t, (size_t)expr->u.map.len + 1);
  for (uint32_t i = 0; i < expr->u.map.len; i++) {
    const MsMapEntry *entry = &expr->u.map.ptr[i];
    key_at[i] = out->words.len;
    if (entry->value == NULL || !encode(fn, entry->key, key_ty, out) || !encode(fn, entry->value, value_ty, out)) return false;
    for (uint32_t before = 0; before < i; before++) if (out->words.ptr[key_at[before]] == out->words.ptr[key_at[i]]) return false;
  }
  return true;
}

static bool encode(LowerFn *fn, const MsExpr *expr, MirTy ty, ConstRecipe *out) {
  const MirTyData *data = fn_ty_data(fn, ty);
  if (expr->kind == MS_E_NAME) {
    const MsRef *ref = ms_facts_ref(fn->facts, expr->id);
    if (ref == NULL || ref->kind != MS_REF_CONSTANT) return false;
    const MsSymbolId id = fn_symbol_at(fn->cx, ref->decl);
    const MsDecl *decl = id == 0 ? NULL : fn->cx->program->symbols.ptr[id].decl;
    if (decl == NULL || decl->kind != MS_D_CONST || decl->u.konst.value == NULL) return false;
    const MsFacts *facts = fn->facts;
    fn->facts = &fn->cx->program->modules.ptr[ref->decl.module].facts;
    const bool ok = encode(fn, decl->u.konst.value, ty, out);
    fn->facts = facts;
    return ok;
  }
  if (fn_type(fn, ms_facts_type(fn->facts, expr->id)) != ty) return false;
  if (data->kind == MK_LIST) {
    if (expr->kind != MS_E_LIST) return false;
    push(out, expr->u.list.len);
    for (uint32_t i = 0; i < expr->u.list.len; i++) if (!encode(fn, expr->u.list.ptr[i], data->elem, out)) return false;
    return true;
  }
  if (mir_ty_is_map_or_set(fn->cx->module, ty)) return expr->kind == MS_E_MAP && data->nargs >= 2 && encode_map(fn, expr, data, out);
  if (ty == MIR_STR) return encode_text(fn, expr, out);
  return mir_is_scalar(fn->cx->module, ty) && encode_scalar(fn, expr, ty, out);
}

static uint32_t recipe_id(MirModule *module, const ConstRecipe *recipe, uint32_t count, MirTy ty) {
  const uint32_t words = (uint32_t)recipe->words.len;
  for (uint32_t id = 0; id < module->list_consts.len; id++) {
    const MirListConst *k = &module->list_consts.ptr[id];
    if (k->ty == ty && k->words == words && k->count == count && __builtin_memcmp(&module->list_const_values.ptr[k->start], recipe->words.ptr, words * sizeof(int64_t)) == 0) return id;
  }
  const MirListConst added = {.start = (uint32_t)module->list_const_values.len, .words = words, .count = count, .ty = ty};
  for (uint32_t i = 0; i < words; i++) mir_int64list_push(&module->list_const_values, recipe->words.ptr[i]);
  mir_list_const_list_push(&module->list_consts, added);
  return (uint32_t)module->list_consts.len - 1;
}

MirValue fn_constant_view(LowerFn *fn, const MsExpr *expr) {
  if (expr->kind != MS_E_LIST && expr->kind != MS_E_MAP) return MIR_NONE;
  const MirTy ty = fn_type(fn, ms_facts_type(fn->facts, expr->id));
  const MirTyData *data = fn_ty_data(fn, ty);
  if (data->kind != MK_LIST && !mir_ty_is_map_or_set(fn->cx->module, ty)) return MIR_NONE;
  ConstRecipe recipe = {0};
  const bool ok = encode(fn, expr, ty, &recipe) && recipe.words.len != 0 && recipe.words.ptr[0] != 0;
  const uint32_t id = ok ? recipe_id(fn->cx->module, &recipe, (uint32_t)recipe.words.ptr[0], ty) : 0;
  mir_int64list_free(&recipe.words);
  return ok ? fn_emit0(fn, MOP_ConstView, mir_imm_int((int64_t)id), ty) : MIR_NONE;
}
