/* A `&` on a parameter whose type copies: there is nothing to borrow. Only ownership knows which records and enums copy
 * (`ms_class_of`), so this walks every written parameter list, whether of a function, an interface operation or a
 * function type, with the type each written type resolved to. */
#include "base/alloc.h"
#include "compiler/own/own_internal.h"

typedef struct {
  MsCheckProgram *program;
  MsClassifier *classes;
  uint32_t module;
  const MsTy *by_node; /* the type each written type of this module resolved to, by node id */
  uint32_t nodes;
} Marks;

static void visit_type(Marks *m, const MsTypeRef *t);

static void visit_params(Marks *m, MsParams params) {
  for (uint32_t i = 0; i < params.len; i++) {
    const MsParam *param = params.ptr[i];
    if (param->ty == NULL) continue;
    const MsTy ty = param->ty->id < m->nodes ? m->by_node[param->ty->id] : MS_TY_NONE;
    if (param->borrowing && !param->is_mutable && ty != MS_TY_NONE && !ms_ty_has_variable(&m->program->types, ty) &&
        ms_class_of(m->classes, ty) == MS_CLASS_COPY) {
      const MsSpan name = ms_names_span(m->program->names, param->name);
      const bool unnamed = name.len > 1 && name.ptr[0] == '_' && name.ptr[1] >= '0' && name.ptr[1] <= '9'; /* a function type's */
      if (unnamed)
        ms_own_reportf(m->program, m->module, param->ty->pos, MS_CHECK_TYPE,
                       "a plain value copies, so there is nothing to borrow; delete the `&`");
      else
        ms_own_reportf(m->program, m->module, param->ty->pos, MS_CHECK_TYPE,
                       "`%N` is a plain value that copies, so there is nothing to borrow; delete the `&`", param->name);
    }
    visit_type(m, param->ty);
  }
}

static void visit_type(Marks *m, const MsTypeRef *t) {
  if (t == NULL) return;
  if (t->kind == MS_TYPE_FN) visit_params(m, t->params);
  for (uint32_t i = 0; i < t->args.len; i++) visit_type(m, t->args.ptr[i]);
  visit_type(m, t->result);
}

static void visit_func(Marks *m, const MsFunc *func) {
  visit_params(m, func->params);
  visit_type(m, func->result);
}

static void visit_decl(Marks *m, const MsDecl *d) {
  switch ((MsDeclKind)d->kind) {
  case MS_D_FN: visit_func(m, &d->u.fn); break;
  case MS_D_CONST: visit_type(m, d->u.konst.ty); break;
  case MS_D_TYPE: visit_params(m, d->u.type.fields); break;
  case MS_D_ENUM:
    for (uint32_t i = 0; i < d->u.enumeration.cases.len; i++) visit_params(m, d->u.enumeration.cases.ptr[i]->fields);
    break;
  case MS_D_ALIAS:
    for (uint32_t i = 0; i < d->u.alias.targets.len; i++) visit_type(m, d->u.alias.targets.ptr[i]);
    break;
  case MS_D_INTERFACE:
    for (uint32_t i = 0; i < d->u.iface.methods.len; i++) visit_func(m, &d->u.iface.methods.ptr[i]->func);
    break;
  case MS_D_IMPL:
    for (uint32_t i = 0; i < d->u.impl.methods.len; i++) visit_func(m, &d->u.impl.methods.ptr[i]->func);
    break;
  case MS_D_TEST: break;
  }
}

void ms_own_report_plain_borrows(MsCheckProgram *program, MsClassifier *classes, uint32_t module) {
  const MsModule *tree = program->modules.ptr[module].tree;
  MsTy *by_node = tree->node_count ? ms_alloc_zeroed((size_t)tree->node_count * sizeof *by_node) : NULL;
  for (size_t i = 0; i < program->type_refs.len; i++) {
    const MsTypeRefRecord *r = &program->type_refs.ptr[i];
    if (r->module == module && r->node < tree->node_count) by_node[r->node] = r->ty;
  }
  Marks marks = {program, classes, module, by_node, tree->node_count};
  for (uint32_t i = 0; i < tree->ndecls; i++) visit_decl(&marks, tree->decls[i]);
  ms_free(by_node);
}
