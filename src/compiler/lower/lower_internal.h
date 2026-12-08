/* compiler/lower/lower_internal.h: internal lowering state and helpers shared across src/compiler/lower/. */
#ifndef MS_COMPILER_LOWER_LOWER_INTERNAL_H
#define MS_COMPILER_LOWER_LOWER_INTERNAL_H

#include "compiler/lower/lower.h"
#include "compiler/check/hooks.h"
#include "compiler/check/properties.h"
#include "compiler/mir/mir_builder.h"
#include "compiler/mir/mir_layout.h"
#include "compiler/mir/mir_pass.h"

MS_MAP_DEFINE(LowerTyMap, lower_ty_map, uint32_t, uint32_t, ms_hash_u32_key, ms_equal_u32_key)

/* A lowerable function or method in its declaring module, keyed per concrete instance. */
typedef struct LowerTarget {
  uint32_t module;
  uint32_t node;                 /* declaration or method node id: instance key and locals index */
  const MsFunc *func;
  MsName name;
  MsTy ty;                       /* signature, receiver first for a method */
  MsTypeParams outer;            /* enclosing `impl` type parameters, before the function's own */
  const MsTy *variables;         /* when non-NULL: type variables in method-table order */
  uint32_t nvariables;
  MsTy receiver;                 /* method receiver type, else MS_TY_NONE */
  uint8_t receiver_flags;        /* MS_PARAM_VAR for mutating, MS_PARAM_MOVE for consuming */
  bool entry;                    /* `main`: returns Int status even when declared Void */
} LowerTarget;

typedef struct LowerInstance {
  LowerTarget target;
  const MsTy *args; /* in the program arena */
  uint32_t nargs;
  uint32_t func;    /* reserved MIR function */
  bool lowered;
} LowerInstance;

MS_LIST_DEFINE(LowerInstanceList, lower_instance_list, LowerInstance)

typedef struct LowerSubst {
  const MsTy *vars;
  const MsTy *args;
  size_t count;
} LowerSubst;

/* `LowerFn.shared` states for locals modified by a lambda: slot-bound (SHARED), plain (PLAIN), or borrowed (BORROWED). */
enum { LOWER_SHARED = 1, LOWER_SHARED_PLAIN = 2, LOWER_SHARED_BORROWED = 3 };

typedef struct LowerCapture {
  uint8_t kind; /* MS_REF_PARAM or MS_REF_LOCAL */
  uint32_t index;
  MsName name;
  const MsExpr *use; /* first use lowered by the maker to read the value */
  MirTy ty;
  bool shared;  /* mutated by lambda: address of maker's slot holding `elem` */
  MirTy elem;
  bool cell;    /* with `shared`: escaping closure owns the cell in its environment */
} LowerCapture;

typedef struct LowerLambda {
  const MsExpr *expr;
  uint32_t module;
  uint32_t func; /* reserved MIR closure function */
  uint32_t nvars; /* maker locals count; lambda shares local numbering */
  LowerSubst subst;
  LowerCapture *captures;
  uint32_t ncaptures;
  bool lowered;
} LowerLambda;

MS_LIST_DEFINE(LowerLambdaList, lower_lambda_list, LowerLambda)

typedef struct LowerDefault {
  const MsExpr *expr;
  uint32_t module;
  uint32_t func; /* reserved MIR function `fn(out, record) Void` */
  MirTy ty;
  MirTy record;  /* record type whose earlier fields the default may read */
  LowerSubst subst;
  bool lowered;
} LowerDefault;

MS_LIST_DEFINE(LowerDefaultList, lower_default_list, LowerDefault)

typedef struct LowerGlue {
  MirTy ty;
  uint32_t eq, hash; /* reserved MIR functions */
  bool lowered;
} LowerGlue;

MS_LIST_DEFINE(LowerGlueList, lower_glue_list, LowerGlue)

typedef struct LowerSource {
  MirTy mir;
  MsTy checked;
} LowerSource;

MS_LIST_DEFINE(LowerSourceList, lower_source_list, LowerSource)

typedef struct Lower {
  MsCheckProgram *program;
  MirModule *module;
  MsStrBuild *error;
  uint32_t unwinding; /* extern `msrt_unwinding`, cached once created */
  bool copy_probe;    /* MS_COPY_PROBE: print implicit clones */
  bool failed;        /* set if an unlowerable type reaches lowering */
  LowerTyMap types;   /* concrete checked type -> MIR type */
  LowerTyMap views;   /* Result type -> borrowing-ok variant (`&T!`) */
  MsNames instance_keys;
  LowerInstanceList instances;
  LowerLambdaList lambdas;
  LowerDefaultList defaults;
  LowerGlueList glues;
  LowerSourceList sources;
  MsNames vtable_keys;
  MirIdList vtables;
  MirIdList hooked;   /* nominal types already walked for shape hooks */
  MirIdList files;    /* checker module index -> MIR file id (MIR_NONE until used) */
  bool per_file;      /* true in ms_lower_file: externalize cross-module non-generic user functions/methods */
  uint32_t only_module;
} Lower;

#define lower_fail(cx, ...) \
  (ms_strbuild_append_text((cx)->error, "internal compiler error: "), lower_user_fail(cx, __VA_ARGS__))
#define lower_user_fail(cx, ...) (ms_strbuild_printf((cx)->error, __VA_ARGS__), ms_strbuild_append_byte((cx)->error, '\n'), false)

/* ---- driver, targets, vtables, types ---- */

uint32_t lower_field_default(Lower *cx, uint32_t module, const MsExpr *expr, MirTy ty, MirTy record, const LowerSubst *subst);
bool lower_default_bodies(Lower *cx, bool *progressed);
bool lower_glue_bodies(Lower *cx, bool *progressed);

void lower_init(Lower *cx, MsCheckProgram *program, MirModule *module, MsStrBuild *error);
bool lower_pending(Lower *cx);
void lower_release(Lower *cx);
uint32_t lower_entry_status(Lower *cx, uint32_t entry);
uint64_t lower_vtable_type_id(const Lower *cx, MsTy iface, MsTy receiver);
MsName lower_ext_func_name(const Lower *cx, const LowerTarget *target);
LowerTarget lower_symbol_target(const Lower *cx, MsSymbolId symbol);
uint32_t lower_instance(Lower *cx, const LowerTarget *target, const MsTy *args, uint32_t nargs, const LowerSubst *caller);

uint32_t lower_operation_method(Lower *cx, MsTy receiver, MsName name, const MsTy *args, uint32_t nargs, MsTy instantiated);
uint32_t lower_named_method(Lower *cx, MsTy receiver, MsHook hook);
uint32_t lower_own_method(Lower *cx, MsTy receiver, MsProperty property);
MsTy lower_source_type(const Lower *cx, MirTy ty);
uint32_t lower_vtable(Lower *cx, const LowerSubst *subst, MsTy receiver, MsTy iface);

uint32_t lower_forwarding_closure(Lower *cx, MirTy fn_ty, uint32_t callee);
uint32_t lower_ptr_reserve(Lower *cx, const char *what, uint32_t nparams, MirTy ret);
bool lower_install_built(Lower *cx, uint32_t slot, MirBuilder *b, bool ok, MirFuncKind kind, MirLinkage linkage);
LowerSubst lower_subst_copy(MsArena *arena, LowerSubst subst);
uint32_t lower_rt_extern(Lower *cx, const char *name, const MirParam *params, uint32_t count, MirTy ret, bool leaf);
uint32_t lower_drop_thunk(Lower *cx, const char *prefix, MirTy ty);
uint32_t lower_file(Lower *cx, uint32_t module);

MirTy lower_type(Lower *cx, const LowerSubst *subst, MsTy ty);
MirTy lower_result_view(Lower *cx, const LowerSubst *subst, MsTy ty);
void lower_type_text(Lower *cx, const LowerSubst *subst, MsTy ty, MsStrBuild *out);
MsName lower_trace_name(Lower *cx, MsTy receiver, MsName name);
MsName lower_fmt_name(Lower *cx, const char *fmt, ...) MS_PRINTF(2, 3);
MsName lower_rt_type_op_name(Lower *cx, const char *prefix, MsSpan type_span, MsSpan op);
void lower_set_uniform_fields(MirModule *m, uint32_t def_id, const char *fname, MirTy fty, uint32_t count);

/* ---- per-function lowering state ---- */

typedef enum LowerWant { LW_BORROW, LW_MOVE } LowerWant;

/* A `var` local owning its value; the declaring scope owns or closes remaining parts at scope end. */
typedef struct LowerOwnedVar {
  uint32_t scope;
  uint32_t seq;   /* order among closing owners */
  MirVar var;
  uint32_t moved; /* record fields handed on, as a bit mask */
  MsTy checked;   /* record type once a field moved */
  MirVar mask;    /* dynamic mask of fields handed on along the path taken */
  bool has_mask;
  bool leaves;    /* record with fields handed on: exit before first move closes all fields */
  uint32_t partial; /* fields that handed inner parts on (`r.f.p`); also set in `moved` */
  uint64_t nbits;   /* bit `field * 8 + part` */
  MirVar nmask;
  bool has_nmask;
  MsTy inner[8];
  bool released;  /* return handed the whole value on */
  MirValue pinned; /* value pinned to an inner scope while close failure may unwind */
} LowerOwnedVar;

typedef struct LowerLoop {
  MirBlock break_to, continue_to;
  uint32_t depth;
} LowerLoop;

typedef struct LowerVarParam {
  MirVar var;
  MirValue slot;
  MirTy ty;
} LowerVarParam;

/* Saved per-local tables while a callee default argument lowers with tables of its own. */
typedef struct LowerFnLocals {
  MirVar *vars;
  uint8_t *local_owns;
  MirValue *closing;
  bool *closing_var;
  uint8_t *shared;
  bool *holds_value;
  MirTy *closing_types;
  uint32_t nvars;
} LowerFnLocals;

typedef struct LowerOuterEnv {
  const MsFacts *facts;
  uint32_t module_index;
  uint32_t file;
  LowerSubst subst;
  LowerFnLocals locals;
  const MsCall *default_call;
  MirValue *default_args;
  const MsParams *default_params;
  bool default_has_self;
} LowerOuterEnv;

/* `if var name = place[key]?` writeback: stored back to `address` when leaving the body. */
typedef struct LowerWriteback {
  MirVar var;
  MirValue address;
  MirTy ty;
  uint32_t depth;
  uint32_t env; /* default-argument nesting depth when registered */
  struct VarSlot *lent; /* `for` over a variable: lent iterator slot written back to place */
} LowerWriteback;

enum { LOWER_MAX_CLOSING_PARAMS = 32, LOWER_MAX_ARGS = 64 };

/* Exit for a call whose default uses `?`: error leaves as the call's Result, not the caller's. */
typedef struct DefaultExit {
  MirBlock join;
  uint32_t keep; /* open scopes outside the call */
  MirTy ret;
} DefaultExit;

typedef struct LowerFn {
  Lower *cx;
  MirBuilder b;
  const MsFacts *facts;
  const MsFunc *func;
  struct { const MsExpr *expr; MirValue value; } presolved[8]; /* early-evaluated keys of a `var` place */
  uint32_t npresolved;
  struct LowerViewed { MirValue plain, owner; } *viewed; /* borrowing Result -> owned Result pairs */
  uint32_t nviewed, cviewed;
  MirValue *native_views; /* Results of `@borrows` natives (`List.slice`) */
  uint32_t nnative_views, cnative_views;
  bool keeps_scoped;
  uint32_t module_index;
  uint32_t file;
  MirLoc stmt_loc; /* `caller_site()` source location */
  LowerSubst subst;
  MirVar *vars;        /* by checker local id */
  uint8_t *local_owns; /* by local id: 1 scope-owned, 2 borrowed view of another owner */
  MirValue *closing;   /* slot address for closed resource / shared var, else MIR_NONE (locals then params) */
  bool *closing_var;   /* same index: binding is `var` so reads load the slot */
  MirValue default_base;
  MirTy default_record_ty;
  uint32_t shared_params; /* bit i: a lambda changes `var` parameter i */
  uint8_t *shared;        /* by local id: shared with a lambda */
  bool *holds_value;      /* by local id: a field moved out, kept as variable with mask */
  uint32_t cell_old_at;   /* local + 1 during `x = rhs` when old cell value is in `cell_old` */
  MirValue cell_old;
  MirTy *closing_types;
  uint32_t nvars;
  MirVar *param_vars;
  const DefaultExit *call_exit;
  const DefaultExit *default_exit;
  const MsCall *default_call;
  MirValue *default_args;
  LowerSubst default_vars;
  const MsParams *default_params;
  bool default_has_self;
  MirValue default_self;
  struct { uint32_t local; MirValue receiver; const MsParams *params; LowerSubst vars; } bound_self[8];
  uint32_t nbound_self;
  LowerSubst last_vars;
  MirValue last_receiver;
  bool has_last_receiver;
  MirTy ret;
  MsTy ret_checked; /* checked result type of a named function (`MS_TY_NONE` for lambda) */
  uint32_t next_scope;
  uint32_t *open;
  uint32_t *open_closes; /* sequence id of latest closing owner per open scope */
  uint32_t own_seq;
  uint32_t nopen, open_cap;
  LowerOwnedVar *owned_vars;
  uint32_t nowned_vars, owned_vars_cap;
  MirValue *moved_names;
  uint32_t nmoved_names, moved_names_cap;
  const MsExpr *placing_member;
  const MsExpr *taking_member;
  bool read_moves;
  const MsExpr *narrow_take;
  const MsExpr *or_view;
  const MsExpr *moving_field;
  const MsExpr **moved_fields;
  uint32_t nmoved_fields, moved_fields_cap;
  LowerVarParam *var_params;
  uint32_t nvar_params, var_params_cap;
  MirVar refilling_var; /* plus one: `var` param currently being assigned */
  LowerWriteback *writebacks;
  uint32_t nwritebacks, writebacks_cap;
  LowerOuterEnv *outer;
  uint32_t nouter, outer_cap;
  bool failed;
  bool returns_view;   /* view lender returning owned interface box */
  bool returns_borrow; /* borrows from parameter: return hands back reference */
  MirTy comparing[8];
  uint32_t ncomparing;
  MirTy hint;
  bool decl_void; /* declared Void though entry MIR function returns Int status */
  bool terminated;
  MirValue sited; /* call result + 1 whose unwind site was emitted */
  bool leaving;   /* emitting exit closes/writebacks: suppress nested checks */
  MirValue site_value;
  MirBlock site_block;
  uint32_t site_index;
  MirValue receiver_slot;
  uint32_t native_arg_moves;
  MirTy native_value_ty;
  uint32_t native_moves;
  MsName native_view_of; /* the runtime function of the standard operation being called when its declaration returns a view, else 0 */
  uint32_t update_thunk;
  MirTy update_map;
  bool temps;
  bool temps_keep;
  const MsStmt *sink_stmt;
  uint32_t bind_scope; /* plus one: scope of bound name under `temps` */
  uint32_t nloops;
  LowerLoop *loops;
  uint32_t loops_cap;
  const LowerLambda *lambda;
  MirVar *cap_vars;
  bool var_scan_done;
  uint32_t var_scan_len;
  bool *var_stores_owned;
  MsPos *var_last_store;
  struct { const MsExpr *place; MirValue slot; MirTy ty; } c_writebacks[16];
  uint32_t nc_writebacks;
} LowerFn;

void *fn_grow(LowerFn *fn, void *items, uint32_t *cap, uint32_t used, size_t size);
void fn_loop_push(LowerFn *fn, MirBlock break_to, MirBlock continue_to);
LowerFnLocals fn_locals_save(const LowerFn *fn);
LowerOuterEnv fn_env_capture(const LowerFn *fn);
void fn_env_install(LowerFn *fn, const LowerOuterEnv *env);

#define fn_fail(fn, ...) ((fn)->failed ? false : ((fn)->failed = true, lower_fail((fn)->cx, __VA_ARGS__)))
#define fn_user_fail(fn, ...) ((fn)->failed = true, lower_user_fail((fn)->cx, __VA_ARGS__))

/* ---- scopes & ownership (lower_scope.c, lower_stmt.c) ---- */

LowerFn lower_fn_begin(Lower *cx, uint32_t module_index, const MirFunc *reserved, MirFuncKind kind, uint32_t nvars, bool init_closing);
bool lower_fn_finish(LowerFn *fn, uint32_t slot, bool ok, MirFuncKind kind, MirLinkage linkage, const char *err);
void fn_bind_var_param(LowerFn *fn, MirVar *var_out, MirValue addr, MirTy ty);
static inline LowerFn fn_begin_reserved(Lower *cx, const MirFunc *reserved) { return lower_fn_begin(cx, 0, reserved, MFK_NORMAL, 16, false); }
uint32_t fn_scope_begin(LowerFn *fn);
void fn_scope_end(LowerFn *fn);
void fn_scope_pop(LowerFn *fn);
/* Emits `scope.end` from innermost scope down to depth `keep` without popping. */
void fn_scope_unwind(LowerFn *fn, uint32_t keep);
uint32_t fn_scope(const LowerFn *fn);
bool fn_scope_own_var(LowerFn *fn, MirVar var, MsTy leaves);
bool fn_scope_own_var_in(LowerFn *fn, uint32_t scope, MirVar var, MsTy leaves);
bool fn_owned_local(LowerFn *fn, const MsExpr *place, MirVar *out);
bool fn_scope_var_moved(LowerFn *fn, MirVar var, uint32_t field, MsTy checked);
bool fn_scope_var_moved_part(LowerFn *fn, MirVar var, uint32_t field, uint32_t part, MsTy checked, MsTy field_type);

/* Record fields/parts handed on along conditional paths for `fn_close_left_fields`. */
typedef struct LowerPartMoves {
  uint32_t partial;
  uint64_t bits;
  MirValue flag;
  const MsTy *inner;
} LowerPartMoves;
uint32_t fn_close_left_fields(LowerFn *fn, MirValue value, MsTy record, uint32_t taken, const MirVar *owner,
                              uint32_t maybe, MirValue flag, const LowerPartMoves *parts);
void fn_scope_var_released(LowerFn *fn, MirVar var, bool released);
bool fn_is_list(LowerFn *fn, const MsExpr *expr);
MirValue fn_native_scalar(LowerFn *fn, MirValue operand);
bool fn_move_field(LowerFn *fn, const MsExpr *expr, uint32_t index);
bool fn_scope_var_masked(LowerFn *fn, const MsExpr *name);
bool fn_leaves_fields(const LowerFn *fn, uint32_t local, MirTy ty);
MirTy fn_record_ty(const LowerFn *fn, MirTy ty);
bool fn_owns_fields(const LowerFn *fn, MirTy ty, MsTy checked);
bool fn_take_field(LowerFn *fn, const MsExpr *place, MirValue *record, MirValue *field);
bool fn_put_field(LowerFn *fn, const MsExpr *place, MirValue record, MirValue field);
bool fn_same_member_path(LowerFn *fn, const MsExpr *a, const MsExpr *b);
bool fn_closing_param(const LowerFn *fn, const MsExpr *place, MirValue *slot, MirVar *var);
bool fn_closing_local(const LowerFn *fn, const MsExpr *place, MirValue *slot, MirTy *ty);
MirValue fn_move_out_of_scope(LowerFn *fn, MirValue value);
MirValue fn_unlift(LowerFn *fn, MirValue opt, const MsExpr *fallback, MirTy elem, MirMode mode);
void fn_own(LowerFn *fn, uint32_t scope, MirValue value);
MirValue fn_emit(LowerFn *fn, MirOp op, const MirValue *args, uint32_t nargs, MirImm imm, MirTy ty);
MirValue fn_implicit_clone_at(LowerFn *fn, MirValue value, bool own, const char *site, int line);
MirValue fn_relay_clone(LowerFn *fn, MirValue value);
#define fn_implicit_clone(fn, value, own) fn_implicit_clone_at((fn), (value), (own), __FILE__, __LINE__)
void fn_own_result(LowerFn *fn, MirValue result);
MirValue fn_view_as_plain(LowerFn *fn, MirValue result, MirTy plain);
MirValue fn_view_owner(const LowerFn *fn, MirValue value);
bool fn_returns_view(const LowerFn *fn);
bool fn_return_view(LowerFn *fn, const MsExpr *expr, MirValue *out);
bool fn_is_borrowed_view(LowerFn *fn, MirValue value);
bool fn_is_native_view(const LowerFn *fn, MirValue value);
bool fn_fresh_owner(LowerFn *fn, MirValue value);
bool fn_owns_result(LowerFn *fn, MirValue value);
MirValue fn_closing_indexed(LowerFn *fn, const MsExpr *index, MirValue list);

/* ---- resources closed at scope end & temporaries (lower_close.c, lower_parts.c, lower_temp.c) ---- */

bool fn_closer_for(LowerFn *fn, const MsCloser *closer, MsTy checked);
bool fn_param_closer_for(LowerFn *fn, const MsCloser *closer, MsTy checked);
uint32_t lower_close_parts(Lower *cx, MsTy ty);
bool lower_parts_supported(Lower *cx, MsTy ty);
uint32_t lower_part_close(Lower *cx, MsTy ty);
uint32_t lower_close_iface(Lower *cx, MsTy ty);
uint32_t lower_vtable_close_drop(Lower *cx, MsTy receiver, MirTy data_ty);
bool fn_temp_closes(LowerFn *fn, MsTy checked);
MirValue fn_own_temporary(LowerFn *fn, MsTy checked, MirValue value);
MirValue fn_own_temporary_in(LowerFn *fn, uint32_t scope, MsTy checked, MirValue value);
MirValue fn_closing_operand(LowerFn *fn, const MsExpr *operand, MirValue value);
MirValue fn_pending_own(LowerFn *fn, MsTy checked, MirValue value);
MirImm fn_close_rest(LowerFn *fn, const MsExpr *member, MirValue base, uint32_t type_id, uint32_t moved);
MirValue fn_pending_take(LowerFn *fn, MirValue slot, MirTy ty);
MirValue fn_closing_temporary(LowerFn *fn, const MsExpr *expr, uint32_t index, const MsExpr *written, MirValue value);
bool fn_stmt_keeps_resource(LowerFn *fn, const MsStmt *stmt);
bool fn_stmt_has_temporary(LowerFn *fn, const MsStmt *stmt);
bool fn_expr_has_temporary(LowerFn *fn, const MsExpr *expr);
MirValue fn_closing_base(LowerFn *fn, const MsExpr *member, MirValue base);
bool fn_callee_target(LowerFn *fn, const MsCall *call, LowerTarget *out);
const MsExpr *fn_written_arg(const MsExpr *call, MsNode node);
MirValue fn_default_argument(LowerFn *fn, const MsCall *call, const MsCallArg *arg, MirTy expected, const LowerOuterEnv *outer);
bool fn_call_default_tries(const LowerFn *fn, const MsCall *call);

static inline const MsExpr *fn_call_callee(const MsExpr *call) {
  const MsExpr *callee = call->u.call.callee;
  return callee->kind == MS_E_APPLY && callee->u.apply.types.len != 0 && callee->u.apply.left->kind == MS_E_MEMBER
             ? callee->u.apply.left
             : callee;
}
bool fn_value_extern_call(LowerFn *fn, MsName name, const MirValue *args, uint32_t nargs, MirTy ret, MirTy first_type_arg, MirValue *out);
bool fn_arg_moves(LowerFn *fn, const MsExpr *expr, const MsCall *call, uint32_t index, const MsExpr *written);
void lower_close_check(MirBuilder *b, MirValue result);
bool fn_capture_closer(LowerFn *fn, MsTy checked, MirTy ty, uint32_t *silent);
void fn_init_closing(LowerFn *fn);
bool fn_cell_gives_up(LowerFn *fn, const MsRef *ref, MsName name, MsTy checked);
bool fn_cell_old_read(const LowerFn *fn, const MsRef *ref, MsName name, MirValue *value);
void fn_cell_takes_back(LowerFn *fn, const MsRef *ref, MsName name, MirValue value);
uint32_t fn_closing_at(const LowerFn *fn, const MsRef *ref, MsName name);
bool fn_slot_hands_over(const LowerFn *fn, const MsExpr *name);
bool fn_close_replaced(LowerFn *fn, MsTy checked, MirValue old);
bool fn_bind_parts(LowerFn *fn, const MsPattern *pattern, MirValue value, bool owned, const MirVar *owner,
                   bool reassignable, bool part_owned, MsTy checked_record);
bool fn_bind_closing_in(LowerFn *fn, uint32_t scope, uint32_t local, MsTy checked, MirValue value, bool is_var);
bool fn_bind_closing(LowerFn *fn, uint32_t local, MsTy checked, MirValue value, bool is_var);
bool fn_closing_read(LowerFn *fn, const MsRef *ref, MsName name, MirValue *view);
bool fn_closing_assign(LowerFn *fn, const MsRef *ref, MsName name, MsTy checked, MirValue value, bool *done);
bool fn_own_param(LowerFn *fn, uint32_t index, MsTy checked, MirValue value, MirVar var, bool fields_only);
bool fn_closing_take(LowerFn *fn, const MsRef *ref, MirValue view, MirValue *taken);
bool fn_closing_move(LowerFn *fn, const MsExpr *name, MirValue view, MirValue *taken);

/* ---- places, fields & statements ---- */

bool fn_place_changeable(LowerFn *fn, const MsExpr *place);
bool fn_try_place_changeable(LowerFn *fn, const MsExpr *place);
bool fn_late_field(LowerFn *fn, const MsExpr *expr, MsRef *out);
bool fn_take_place(LowerFn *fn, const MsExpr *place, MirValue *out);
const MirInst *fn_just_made(const LowerFn *fn, MirValue value);
bool fn_made_by_call(const LowerFn *fn, MirValue value);
void fn_unwind_site(LowerFn *fn, MirValue result);
typedef struct LowerTaken { MirValue slot, value; } LowerTaken;
void fn_unwind_site_forgetting(LowerFn *fn, MirValue result, const LowerTaken *forget, uint32_t nforget);
void fn_unwind_exit(LowerFn *fn);
void fn_fault_site(LowerFn *fn, MirValue result);
MirValue fn_checked_emit(LowerFn *fn, MirOp op, const MirValue *args, uint32_t nargs, MirImm imm, MirTy ty);
MirValue fn_missing_value(LowerFn *fn, MsPos at);
bool fn_entry_read_parts(LowerFn *fn, const MsExpr *place, MsExpr **container, MsExpr **key);
bool fn_default_param_place(const LowerFn *fn, const MsExpr *place, uint32_t *at);
MirValue fn_map_get_view(LowerFn *fn, const MsExpr *call);
MirValue fn_map_entry_view(LowerFn *fn, const MsExpr *call);
bool fn_narrowed_local(const LowerFn *fn, uint32_t local, MirTy ty);
bool fn_var_stores_owned(LowerFn *fn, uint32_t local);
bool fn_stored_after(LowerFn *fn, uint32_t local, MsPos after);
bool fn_put_place(LowerFn *fn, const MsExpr *place, MirValue value);

bool fn_stmts(LowerFn *fn, MsStmts stmts);
void fn_bench_sink(LowerFn *fn, MirValue value);
MirValue fn_default_result(LowerFn *fn);
bool fn_number_bits(MsSpan text, uint64_t *out);
bool fn_is_text_literal(const MsExpr *expr);
MirValue fn_expr(LowerFn *fn, const MsExpr *expr, LowerWant want);
MirValue fn_call(LowerFn *fn, const MsExpr *expr, LowerWant want);
bool fn_call_never(const LowerFn *fn, const MsExpr *expr);
MirValue fn_runtime_call(LowerFn *fn, MsName name, const MirValue *args, uint32_t nargs, MirTy ret);
MirValue fn_empty_map(LowerFn *fn, MirTy ty);
bool fn_signature_extern_call(LowerFn *fn, MsName name, const MirValue *args, uint32_t nargs, MirTy ret, MirValue *out);
MirRole fn_native_role(const MirModule *module, MsSpan name, MirTy first);
struct MsNativeSig;
bool fn_native_takes_dying(const struct MsNativeSig *sig);
uint32_t fn_runtime_extern(LowerFn *fn, MsName name, const MirValue *args, uint32_t nargs, MirTy ret);
bool fn_native_on(LowerFn *fn, const MsExpr *place, MsTy owner, MsSpan operation, uint32_t argc, const MirValue *args, MirTy ret, MirValue *out);
bool fn_native_through(LowerFn *fn, MirValue slot, MsTy owner, MsSpan operation, uint32_t argc, const MirValue *args, MirTy ret, MirValue *out);
bool fn_native_changes_receiver(LowerFn *fn, MsTy owner, MsSpan operation, MirTy ret);
bool lists_in_place(LowerFn *fn, const MsExpr *expr);
MirValue fn_operand_slot(LowerFn *fn, const MsExpr *expr, bool lookup);
bool fn_mutable_place_address(LowerFn *fn, const MsExpr *place, bool include_closing_local, bool include_element_field, MirValue *addr);
MirValue fn_compare_values(LowerFn *fn, MsBinaryOp op, MirValue left, MirValue right);
bool fn_record_operator(LowerFn *fn, MsBinaryOp op, MirValue left, MirValue right, MirCc cc, MirValue *answer);
MirValue fn_set_from_list(LowerFn *fn, MirValue values, MirTy ty);
MirValue fn_map_literal(LowerFn *fn, const MsExpr *expr);
bool fn_set_element(LowerFn *fn, const MsExpr *container, const MsExpr *key, MirValue value);
MirValue fn_entry_address(LowerFn *fn, MirValue container, const MsExpr *key, MirTy *entry_ty);
void fn_drop_and_store(LowerFn *fn, MirValue address, MirTy ty, MirValue value);
void fn_fault_missing_key(LowerFn *fn, MirValue key, MirTy key_ty);
MirValue fn_take_field_of_old(LowerFn *fn, const MsStmt *stmt, MirVar var);
bool fn_take_field_into_slot(LowerFn *fn, const MsStmt *stmt, const MsRef *ref, MsName name, bool *done);
MirValue fn_lower_or_null(LowerFn *fn, const MsExpr *expr, LowerWant want);
bool fn_call_views_argument(const LowerFn *fn, const MsExpr *call);
MirValue fn_lower_logical(LowerFn *fn, const MsExpr *expr);
MirValue fn_native_call(LowerFn *fn, const MsExpr *expr, const MsCall *call, const MirValue *args, MirTy ret);
bool fn_object_negate(LowerFn *fn, MirValue operand, MirValue *out);
bool fn_object_binary(LowerFn *fn, MsBinaryOp op, MirValue left, MirValue right, MirValue *out);
void fn_note_value_type(LowerFn *fn, const MirValue *args, uint32_t nargs);
bool fn_is_result_kind(uint8_t kind);
MirValue fn_spill_operand(LowerFn *fn, MirValue value, bool moved);
uint32_t fn_closure_thunk(LowerFn *fn, MirTy closure, bool replaces);
bool fn_declared_generic_call(LowerFn *fn, MsName name, const MirValue *args, uint32_t argc, MirTy ret, MirValue *out);
void fn_native_returns_view(LowerFn *fn, MsTy owner, MsSpan operation, bool view);
bool fn_signature_arguments(LowerFn *fn, const struct MsNativeSig *sig, const MirValue *args, uint32_t nargs, MirTy ret, MirValue *out, uint32_t *count);
MirValue fn_scalar_result_slot(LowerFn *fn, const struct MsNativeSig *sig, MirTy ret);
bool fn_list_group_by(LowerFn *fn, const MirValue *args, MirTy ret, MirValue *out);
bool fn_inline_scalar_op(LowerFn *fn, const char *name, const MirValue *args, uint32_t argc, MirTy ret, MirValue *out);
bool fn_inline_scalar_method(LowerFn *fn, MsSpan operation, const MirValue *args, uint32_t argc, MirTy ret, MirValue *out);
bool fn_optional_extern_call(LowerFn *fn, MsName name, uint32_t module, const MirValue *args, uint32_t nargs, MirTy ret, MirValue *out);
MirValue fn_optional_from_status(LowerFn *fn, MsName name, MirValue *wanted, uint32_t count, MirTy ret, MirValue slot);
/* What a generic bundled extern adds to a status call: the type argument whose shape table is its first C parameter,
 * and the operands (bit per declared parameter) whose declared type is that type parameter, passed by address. */
typedef struct StatusGeneric {
  MirTy type_arg;
  uint32_t by_address;
} StatusGeneric;
bool fn_status_call(LowerFn *fn, MsName name, uint32_t module, const MirValue *args, uint32_t nargs, MirTy ret,
                    const StatusGeneric *generic, MirValue *out);
MirValue fn_shape(LowerFn *fn, MirTy ty);
bool fn_map_from_entries(LowerFn *fn, const MirValue *args, MirTy ret, MirValue *out);
MirValue fn_native_default(LowerFn *fn, MsTy owner, MsSpan operation, uint32_t argc, const MirValue *args, MirTy ret);

/* ---- C FFI, conversions, loops, text, closures, results ---- */

bool fn_is_c_function(LowerFn *fn, MsSymbolId id);
bool fn_is_c_pointer_owner(LowerFn *fn, MsTy owner);
MirValue fn_c_function(LowerFn *fn, MsSymbolId id, const MsExpr *expr, const MsCall *call, const MirValue *args, uint32_t argc, MirTy ret);
MirValue fn_c_pointer_method(LowerFn *fn, MsTy owner, const MirValue *args, uint32_t argc);
bool fn_is_c_memory(LowerFn *fn, MsTy owner);
MirValue fn_c_memory_get(LowerFn *fn, MirValue memory, MirValue index, MirTy elem_ty);
MirValue fn_c_memory_set(LowerFn *fn, MirValue memory, MirValue index, MirValue value);
bool fn_c_writebacks_finish(LowerFn *fn, uint32_t mark);
bool fn_c_array_info(const LowerFn *fn, MsTy ty, uint32_t *len, MsTy *elem);
MirValue fn_c_array_zero(LowerFn *fn, MirTy ty);
MirValue fn_c_array_lit(LowerFn *fn, const MsExpr *expr, MirTy ty, MirTy elem_ty);
MirValue fn_c_array_get(LowerFn *fn, MirValue arr, MirValue idx, MirTy arr_ty, uint32_t len, MirTy elem_ty);
MirValue fn_c_array_set(LowerFn *fn, MirValue arr, MirValue idx, MirValue val, MirTy arr_ty, uint32_t len, MirTy elem_ty);
MirValue fn_c_zero(LowerFn *fn, MirTy ty);
MirValue fn_c_union_new(LowerFn *fn, const MsCall *call, const MirValue *args, MirTy ty);
MirValue fn_c_union_get(LowerFn *fn, MirValue base, MirTy field_ty);
MirValue fn_c_union_set(LowerFn *fn, MirValue value, MirTy union_ty);
bool fn_c_errno_info(const LowerFn *fn, MsTy ty, MsTy *inner_out, bool *is_last_error);
MirValue fn_c_callback_address(LowerFn *fn, const MsExpr *expr);
bool fn_is_c_function_pointer(LowerFn *fn, const MsExpr *callee);
MirValue fn_call_c_function_pointer(LowerFn *fn, const MsExpr *expr);
MirValue fn_ptr_operation(LowerFn *fn, MsSpan operation, const MirValue *args, uint32_t argc, MirTy ret);
/* A field or fixed-array element in C memory reached through a `Ptr`, `ConstPtr` or `CMemory` element: its address,
 * a read (one load) and a write (one store). */
bool fn_is_c_place(LowerFn *fn, const MsExpr *expr);
MirValue fn_c_place_address(LowerFn *fn, const MsExpr *place);
MirValue fn_c_place_read(LowerFn *fn, const MsExpr *place);
bool fn_c_place_write(LowerFn *fn, const MsExpr *place, MirValue value);
/* `array[key] = value` for a fixed C array `array` that is itself a C place: one store where the element lies. */
bool fn_c_place_set_element(LowerFn *fn, const MsExpr *array, const MsExpr *key, const MsExpr *value);
MirValue fn_builtin_call(LowerFn *fn, const MsExpr *expr, const MsCall *call, const MirValue *args, MirTy ret);
MirValue fn_builtin_named(LowerFn *fn, MsSymbolId id, uint32_t arg_count, const MirValue *args, MirTy ret);

MirValue fn_convert(LowerFn *fn, const MsExpr *expr, MirValue value);
MsTy fn_read_type(const LowerFn *fn, const MsExpr *expr);
bool fn_for(LowerFn *fn, const MsStmt *stmt);
MirValue fn_text(LowerFn *fn, const MsExpr *expr);
MirValue fn_text_append(LowerFn *fn, MirValue prefix, const MsExpr *expr);
MirValue fn_value_operation(LowerFn *fn, MsSpan operation, const MirValue *args, uint32_t nargs, MirTy ret);
MirValue fn_value_text(LowerFn *fn, MirValue value, MirTy ty);
MirValue fn_value_repr(LowerFn *fn, MirValue value, MirTy ty);
bool fn_is_bitwise_op(MsBinaryOp op);
MirValue fn_bitwise_binary(LowerFn *fn, MsBinaryOp op, MirValue left, MirValue right);
MirValue fn_bitwise_not(LowerFn *fn, MirValue operand);
MirValue fn_string_concat(LowerFn *fn, MirValue left, MirValue right);
MirValue fn_unary(LowerFn *fn, const MsExpr *expr, LowerWant want);
bool fn_return_error(LowerFn *fn, MirValue value);
bool fn_end_is_reachable(LowerFn *fn);
MirValue fn_result_wrap(LowerFn *fn, MirValue value);

MirValue fn_lambda(LowerFn *fn, const MsExpr *expr);
void fn_find_shared(LowerFn *fn, MsStmts body);
uint32_t lower_closure_func(Lower *cx, MirTy fn_ty, const LowerCapture *captures, uint32_t count);
uint32_t fn_operation_index(LowerFn *fn, const MsExpr *callee, uint32_t index);
MirValue fn_call_value(LowerFn *fn, const MsExpr *expr, const MsRef *ref);
bool fn_adapt_function_args(LowerFn *fn, uint32_t func, const MsCall *call, MirValue *args);
MirValue fn_adapt_function(LowerFn *fn, MirValue value, MirTy to_ty, MsTy to_checked);

/* A `var` argument slot lent from a place, written back after the call. */
typedef struct VarSlot {
  const MsExpr *place;
  MirValue slot;
  MirTy ty;
  MirValue record; /* record `place` is a field of, taken by `fn_take_field`, else MIR_NONE */
  bool in_place;   /* `slot` is an in-place address: nothing goes back */
  MirValue home;   /* list-element address for `place?` receiver, the address of a `c_memory` place, else MIR_NONE */
  MirTy optional;  /* optional holding `ty` when changed by a `place?` receiver, else MIR_NONE */
  struct VarSlot *outer; /* `a?.b?.change()`: outer `a` payload slot filled back after this */
  bool c_memory;         /* `place` is a C place (`p.f`): the slot's value goes back to C memory at `home` */
} VarSlot;
/* `var` argument `place`, a C place: a slot holding its value, which `fn_c_place_back` stores where it lies. */
MirValue fn_c_place_var_slot(LowerFn *fn, const MsExpr *place, VarSlot *out);
bool fn_c_place_back(LowerFn *fn, const VarSlot *slot);
bool fn_list_element_addr(LowerFn *fn, const MsExpr *place, MirValue *addr);
bool fn_field_address(LowerFn *fn, const MsExpr *place, MirValue *addr);
bool fn_element_field_address(LowerFn *fn, const MsExpr *place, MirValue *addr);
void fn_field_hole(LowerFn *fn, MirValue address, MirTy ty);
bool fn_store_field_in_place(LowerFn *fn, const MsExpr *place, MirValue address, MirValue value);
bool fn_read_field_in_place(LowerFn *fn, const MsExpr *expr, MirValue *value);
bool fn_take_field_out(LowerFn *fn, const MsExpr *expr, MirValue *value);
bool fn_place_address(LowerFn *fn, const MsExpr *place, MirValue *addr, MirTy *ty);
MirValue fn_try_var_slot(LowerFn *fn, const MsExpr *expr, VarSlot *out);
void fn_presolve_keys(LowerFn *fn, const MsExpr *place);
MirValue fn_var_slot(LowerFn *fn, const MsExpr *place, VarSlot *out, const VarSlot *earlier, uint32_t nearlier);
bool fn_default_var_slot(const LowerFn *fn, const MsExpr *place, MirValue *slot);
bool fn_var_slots_back(LowerFn *fn, VarSlot *slots, uint32_t count);
MsSymbolId fn_symbol_at(const Lower *cx, MsNodeRef decl);
const MsMethodEntry *fn_method_entry(const Lower *cx, uint32_t module, MsNode node);
MirValue fn_function_value(LowerFn *fn, const MsExpr *expr, const MsRef *ref);
MirValue fn_bound_method(LowerFn *fn, const MsExpr *expr, const MsRef *ref, const MsExpr *typed);
MirValue fn_name_ref(LowerFn *fn, const MsExpr *expr, const MsRef *ref);
bool fn_lambda_name(LowerFn *fn, const MsExpr *expr, const MsRef *ref, MirValue *out);
bool lower_lambda_bodies(Lower *cx, bool *progressed);

MirValue fn_index(LowerFn *fn, const MsExpr *expr, LowerWant want);
MirValue fn_list(LowerFn *fn, const MsExpr *expr);
MirValue fn_constant_list_view(LowerFn *fn, const MsExpr *expr);
MirValue fn_iflet_test(LowerFn *fn, MirValue value);
bool fn_iflet_bind(LowerFn *fn, const MsPattern *pattern, MirValue value, bool owns);
bool fn_iflet_owns(LowerFn *fn, const MsStmt *stmt);
MirValue fn_take_payload(LowerFn *fn, MirValue value, MirTy *ty);
MirValue fn_take_from_temporary(LowerFn *fn, const MsExpr *call, MirValue value);
bool fn_view_keeps_resource(LowerFn *fn, const MsExpr *call, MsTy bound);
bool fn_leaves_binding(const LowerFn *fn, const MsExpr *expr);
bool fn_names_borrowed_place(LowerFn *fn, const MsExpr *expr);
bool fn_probe_parts(const LowerFn *fn, const MsStmt *stmt, MsExpr **left, MsExpr **index);
bool fn_probe_begin(LowerFn *fn, const MsStmt *stmt, MirValue *cond, MirValue *address, MirTy *ty);
bool fn_lend_writeback(LowerFn *fn, struct VarSlot *lent);
bool fn_probe_bind(LowerFn *fn, const MsStmt *stmt, MirValue address, MirTy ty);
void fn_probe_end(LowerFn *fn, bool falls_out);
void fn_writebacks_put(LowerFn *fn, uint32_t keep);
MirValue fn_match(LowerFn *fn, const MsExpr *expr, LowerWant want);
bool fn_match_names_places(const LowerFn *fn, const MsExpr *expr);
MirVar fn_local(LowerFn *fn, uint32_t local, MirTy ty);

static inline MirTy fn_type(LowerFn *fn, MsTy ty) { return lower_type(fn->cx, &fn->subst, ty); }
static inline MirLoc fn_loc(const LowerFn *fn, MsPos pos) { return (MirLoc){fn->file, pos.line, pos.column, fn->b.loc.scope}; }
static inline MirValue fn_emit0(LowerFn *fn, MirOp op, MirImm imm, MirTy ty) { return fn_emit(fn, op, NULL, 0, imm, ty); }
static inline MirValue fn_emit1(LowerFn *fn, MirOp op, MirValue a, MirImm imm, MirTy ty) { return fn_emit(fn, op, &a, 1, imm, ty); }
static inline MirValue fn_emit2(LowerFn *fn, MirOp op, MirValue a, MirValue b, MirImm imm, MirTy ty) {
  return fn_emit(fn, op, (const MirValue[2]){a, b}, 2, imm, ty);
}
static inline MirValue fn_checked_emit2(LowerFn *fn, MirOp op, MirValue a, MirValue b, MirImm imm, MirTy ty) {
  return fn_checked_emit(fn, op, (const MirValue[2]){a, b}, 2, imm, ty);
}
static inline MirValue fn_clone(LowerFn *fn, MirValue v, MirTy ty) { return fn_emit1(fn, MOP_Clone, v, mir_imm_none(), ty); }
static inline MirValue fn_move_out(LowerFn *fn, MirValue v, MirTy ty) { return fn_emit1(fn, MOP_MoveOut, v, mir_imm_none(), ty); }
static inline MirValue fn_opt_some(LowerFn *fn, MirValue v, MirTy opt) { return fn_emit1(fn, MOP_OptSome, v, mir_imm_none(), opt); }
static inline MirValue fn_take(LowerFn *fn, MirValue a, MirTy ty) { return fn_emit1(fn, MOP_Take, a, mir_imm_ty(ty), ty); }
static inline MirValue fn_load_or_take(LowerFn *fn, MirValue a, MirTy ty, bool owns) {
  return fn_emit1(fn, owns ? MOP_Take : MOP_Load, a, mir_imm_ty(ty), ty);
}
static inline MsName fn_rt_name(LowerFn *fn, const char *text) { return mir_name(fn->cx->module, ms_span_of_text(text)); }
static inline MirValue fn_rt_cstr1(LowerFn *fn, const char *text, MirValue a, MirTy ret) { return fn_runtime_call(fn, fn_rt_name(fn, text), &a, 1, ret); }
static inline MirValue fn_rt_cstr2(LowerFn *fn, const char *text, MirValue a, MirValue b, MirTy ret) {
  return fn_runtime_call(fn, fn_rt_name(fn, text), (const MirValue[2]){a, b}, 2, ret);
}
static inline MirValue fn_rt_cstr3(LowerFn *fn, const char *text, MirValue a, MirValue b, MirValue c, MirTy ret) {
  return fn_runtime_call(fn, fn_rt_name(fn, text), (const MirValue[3]){a, b, c}, 3, ret);
}
static inline void fn_switch_to(LowerFn *fn, MirBlock blk) { mir_b_switch_to(&fn->b, blk); fn->terminated = false; }
static inline void fn_enter(LowerFn *fn, MirBlock blk) { mir_b_enter(&fn->b, blk); fn->terminated = false; }
static inline MsTy fn_subst(const LowerFn *fn, MsTy ty) { return ms_ty_subst(&fn->cx->program->types, ty, fn->subst.vars, fn->subst.args, fn->subst.count); }
static inline void fn_own_if_drop(LowerFn *fn, MirValue value) {
  if (mir_needs_drop(fn->cx->module, mir_b_ty(&fn->b, value))) { fn_own(fn, fn_scope(fn), value); }
}
static inline void fn_scope_finish(LowerFn *fn) {
  if (fn->terminated) { fn->nopen--; } else { fn_scope_end(fn); }
}
static inline void fn_disown_if_drop(LowerFn *fn, MirValue value) {
  if (mir_needs_drop(fn->cx->module, mir_b_ty(&fn->b, value))) { mir_b_disown(&fn->b, value); }
}
static inline bool fn_is_last(const LowerFn *fn, MsNode id) { return fn->facts->last != NULL && fn->facts->last[id] != 0; }
static inline MsTy fn_node_checked(const LowerFn *fn, MsNode id) { return fn_subst(fn, ms_facts_type(fn->facts, id)); }
static inline MirTy fn_node_ty(LowerFn *fn, MsNode id) { return fn_type(fn, ms_facts_type(fn->facts, id)); }
static inline const MsExpr *fn_member_root(const MsExpr *expr) { while (expr->kind == MS_E_MEMBER) { expr = expr->u.member.left; } return expr; }
static inline bool fn_is_standard_ty(const Lower *cx, MsTy ty) {
  const MsTyTable *types = &cx->program->types;
  return ms_ty_kind(types, ty) == MS_TY_NATIVE || ms_builtin_name(ms_ty_builtin(types, ty))[0] != '\0';
}
#define FN_PUSH(fn, arr, count, cap, value) do { (arr) = fn_grow((fn), (arr), &(cap), (count), sizeof *(arr)); (arr)[(count)++] = (value); } while (0)
static inline uint32_t lower_b_finish(MirBuilder *b) { uint32_t id = MIR_NONE; return mir_b_finish(b, &id) ? id : MIR_NONE; }
static inline MirValue lower_b_thunk_begin(Lower *cx, MirBuilder *b, MsName name, MirTy ty, MirMode mode, MirTy ret) {
  const MirParam param = {ty, (uint8_t)mode};
  mir_b_init(b, cx->module, name, &param, 1, ret);
  b->func.linkage = ML_INTERNAL;
  MirValue arg = MIR_NONE;
  mir_b_params(b, &arg, 1);
  return arg;
}
typedef struct LowerPick { MirBlock alt, join; MirValue result; } LowerPick;
static inline LowerPick lower_pick_begin(MirBuilder *b, MirValue cond, MirTy ty, MirMode mode) {
  const MirBlock then_blk = mir_b_new_block(b), alt_blk = mir_b_new_block(b), join_blk = mir_b_new_block(b);
  const MirValue result = mir_b_add_block_param(b, join_blk, ty, mode);
  mir_b_cond_enter(b, cond, then_blk, alt_blk);
  return (LowerPick){alt_blk, join_blk, result};
}
static inline void lower_pick_else(MirBuilder *b, const LowerPick *pick, MirValue then_val) { mir_b_br(b, pick->join, &then_val, 1); mir_b_switch_to(b, pick->alt); }
static inline MirValue lower_pick_end(MirBuilder *b, const LowerPick *pick, MirValue else_val) { mir_b_br(b, pick->join, &else_val, 1); mir_b_enter(b, pick->join); return pick->result; }
static inline MirBlock lower_branch_fail(MirBuilder *b, MirValue cond, bool fail_when_true, bool cold) {
  const MirBlock fail = mir_b_new_block(b), pass = mir_b_new_block(b);
  mir_b_cond_seal(b, cond, fail_when_true ? fail : pass, fail_when_true ? pass : fail);
  if (cold) { b->func.blocks.ptr[fail].cold = true; }
  mir_b_switch_to(b, fail);
  return pass;
}

#endif
