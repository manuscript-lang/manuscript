/* compiler/own/callable.c: shared classification of bound method values across ownership passes. */
#include "compiler/own/own_internal.h"

#include "compiler/check/methods.h"
#include "compiler/natives/native_sigs.h"

const MsExpr *ms_own_unwrap_callable(const MsExpr *expr) {
  return expr != NULL && expr->kind == MS_E_APPLY ? expr->u.apply.left : expr;
}

bool ms_own_is_method_value(const MsFacts *facts, const MsExpr *expr) {
  const MsExpr *inner = ms_own_unwrap_callable(expr);
  if (inner == NULL || inner->kind != MS_E_MEMBER) {
    return false;
  }
  const MsRef *ref = ms_facts_ref(facts, inner->id);
  return ref != NULL && (ref->kind == MS_REF_METHOD || ref->kind == MS_REF_NATIVE || ref->kind == MS_REF_OPERATION);
}

bool ms_own_method_mutates(const MsCheckProgram *program, const MsFacts *facts, const MsExpr *expr, bool include_consuming) {
  const MsExpr *inner = ms_own_unwrap_callable(expr);
  if (inner == NULL || inner->kind != MS_E_MEMBER) {
    return false;
  }
  const MsRef *ref = ms_facts_ref(facts, inner->id);
  if (ref == NULL) {
    return false;
  }
  if (ref->kind == MS_REF_METHOD || ref->kind == MS_REF_NATIVE) {
    const MsMethodEntry *entry = ms_check_method_at(program, ref->decl.module, ref->decl.node);
    if (entry != NULL) {
      return entry->source->mutating || (include_consuming && entry->source->consuming);
    }
    const MsTy receiver = ms_facts_type(facts, inner->u.member.left->id);
    const char *type_name = receiver == MS_TY_NONE ? NULL : ms_builtin_name(ms_ty_builtin(&program->types, receiver));
    const MsNativeSig *sig =
        type_name == NULL ? NULL : ms_native_sig_find_method(ms_span_of_text(type_name), ms_names_span(program->names, inner->u.member.name));
    return sig != NULL && (sig->keeps || (sig->count > 0 && (sig->kinds[0] == NS_VEC_MUT || sig->kinds[0] == NS_STR_MUT ||
                                                             sig->kinds[0] == NS_MAP_MUT || sig->kinds[0] == NS_ADDR_MUT)));
  }
  if (ref->kind == MS_REF_OPERATION && ref->decl.module < program->modules.len) {
    const MsModule *tree = program->modules.ptr[ref->decl.module].tree;
    for (uint32_t i = 0; i < tree->ndecls; i++) {
      const MsDecl *decl = tree->decls[i];
      if (decl->kind == MS_D_INTERFACE && decl->id == ref->decl.node && ref->index < decl->u.iface.methods.len) {
        const MsMethod *op = decl->u.iface.methods.ptr[ref->index];
        return op->mutating || (include_consuming && op->consuming);
      }
    }
  }
  return false;
}
