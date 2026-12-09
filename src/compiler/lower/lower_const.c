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

static bool encode_number(LowerFn *fn, const MsExpr *expr, MirTy ty, bool negate, ConstRecipe *out) {
  MsStrBuild digits = ms_strbuild_new();
  const MsSpan text = ms_names_span(fn->cx->program->names, expr->u.sym);
  for (size_t i = 0; i < text.len; i++) if (text.ptr[i] != '_') ms_strbuild_append_byte(&digits, text.ptr[i]);
  bool ok = false;
  uint64_t bits = 0;
  if (ty == MIR_FLOAT || ty == MIR_FLOAT32) {
    double value = 0;
    ok = ms_parse_float(ms_strbuild_span(&digits), &value) == MS_PARSE_FLOAT_OK;
    if (negate) value = -value;
    __builtin_memcpy(&bits, &value, sizeof bits);
  } else {
    ok = fn_number_bits(text, &bits);
    if (negate) bits = 0 - bits;
  }
  ms_strbuild_free(&digits);
  if (ok) push(out, (int64_t)bits);
  return ok;
}

static bool encode_scalar(LowerFn *fn, const MsExpr *expr, MirTy ty, ConstRecipe *out) {
  if (expr->kind == MS_E_BOOL) { push(out, expr->u.flag ? 1 : 0); return ty == MIR_BOOL; }
  const bool negate = expr->kind == MS_E_UNARY && expr->op == MS_U_NEG;
  const MsExpr *number = negate ? expr->u.bin.left : expr;
  return ty != MIR_BOOL && number->kind == MS_E_NUMBER && fn_type(fn, ms_facts_type(fn->facts, number->id)) == ty &&
         encode_number(fn, number, ty, negate, out);
}

static bool encode_text(LowerFn *fn, const MsExpr *expr, ConstRecipe *out) {
  if (expr->u.text.len > 1 || (expr->u.text.len == 1 && expr->u.text.ptr[0].expr != NULL)) return false;
  push(out, (int64_t)mir_add_string(fn->cx->module, expr->u.text.len == 0 ? ms_span_of_text("") : expr->u.text.ptr[0].lit));
  return true;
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
  if (ty == MIR_STR) return expr->kind == MS_E_TEXT && encode_text(fn, expr, out);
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
