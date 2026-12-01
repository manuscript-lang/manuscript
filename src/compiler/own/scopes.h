/* compiler/own/scopes.h: lexical scope tree and declaration order for ownership checks.
 *
 * Collects every lexical block, branch, match arm, loop body, and binding declaration in a top-level
 * declaration (including all pattern forms: MS_P_NAME, MS_P_LIST, MS_P_TYPE, match arm payloads,
 * `for` variables, and `if` bindings).
 *
 * Ownership: caller owns MsOwnScopes and frees it with ms_own_scopes_free. */
#ifndef MS_COMPILER_OWN_SCOPES_H
#define MS_COMPILER_OWN_SCOPES_H

#include "base/list.h"
#include "base/map.h"
#include "compiler/check/program.h"
#include "compiler/syntax/ast.h"

typedef struct MsOwnScope {
  uint32_t parent;     /* 0 for a callable's root scope, else 1-based scope id */
  uint32_t loop_scope; /* nearest enclosing loop scope (including self), else 0 */
  uint32_t lo;         /* start offset of the scope/loop */
  uint32_t hi;         /* furthest expression end offset inside this scope */
  bool is_loop;
} MsOwnScope;

typedef struct MsOwnBinding {
  uint32_t binding;     /* node id of the binding site */
  uint32_t scope;       /* 1-based scope id */
  uint32_t decl_index;  /* sequential declaration order inside `scope` */
  uint32_t decl_offset; /* source offset of the binding */
  MsPos at;
  MsName name;
  bool is_closeable; /* holds a Closeable resource */
  bool is_param;     /* callable parameter: outlives every local of the callable */
} MsOwnBinding;

MS_LIST_DEFINE(MsOwnScopeList, ms_own_scope_list, MsOwnScope)
MS_LIST_DEFINE(MsOwnBindingList, ms_own_binding_list, MsOwnBinding)
MS_MAP_DEFINE(MsOwnBindMap, ms_own_bind_map, uint32_t, uint32_t, ms_hash_u32_key, ms_equal_u32_key)

typedef struct MsOwnScopes {
  MsOwnScopeList scopes;
  MsOwnBindingList bindings;
  MsOwnBindMap by_binding;
} MsOwnScopes;

void ms_own_scopes_collect(MsOwnScopes *out, MsCheckProgram *program, const MsFacts *facts, const MsDecl *decl);
void ms_own_scopes_clear(MsOwnScopes *scopes);
void ms_own_scopes_free(MsOwnScopes *scopes);

const MsOwnBinding *ms_own_scopes_binding(const MsOwnScopes *scopes, uint32_t binding);
const MsOwnScope *ms_own_scopes_scope(const MsOwnScopes *scopes, uint32_t scope_id);
/* Whether `ancestor` equals `descendant` or lexically encloses it. */
bool ms_own_scopes_contains(const MsOwnScopes *scopes, uint32_t ancestor, uint32_t descendant);

#endif
