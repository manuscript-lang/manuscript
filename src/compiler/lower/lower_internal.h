/* compiler/lower/lower_internal.h: internal lowering state and helpers shared across src/compiler/lower/. */
#ifndef MS_COMPILER_LOWER_LOWER_INTERNAL_H
#define MS_COMPILER_LOWER_LOWER_INTERNAL_H

#include "compiler/lower/lower.h"
#include "compiler/check/properties.h"
#include "compiler/mir/mir_analysis.h"
#include "compiler/mir/mir_builder.h"
#include "compiler/mir/mir_layout.h"
#include "compiler/mir/mir_pass.h"
#include "compiler/own/own.h"

MS_MAP_DEFINE(LowerTyMap, lower_ty_map, uint32_t, uint32_t, ms_hash_u32_key, ms_equal_u32_key)

/* A lowerable function or method in its declaring module, keyed per concrete instance. */
typedef struct LowerTarget {
  uint32_t module, node, nvariables;
  const MsFunc *func;
  MsName name;
  MsTy ty, receiver;
  MsTypeParams outer;
  const MsTy *variables;
  uint8_t receiver_flags;
  bool entry;
  bool place; /* the function itself, which takes `hold` parameters by address and returns an address; unset, a
                 call reads the result through its reader (`lower_target_place`) */
} LowerTarget;

typedef struct LowerInstance {
  LowerTarget target;
  const MsTy *args;
  uint32_t nargs, func;
  bool lowered;
} LowerInstance;
MS_LIST_DEFINE(LowerInstanceList, lower_instance_list, LowerInstance)

typedef struct LowerSubst { const MsTy *vars, *args; size_t count; } LowerSubst;

/* `LowerSlot.shared` states (`SHARED`, `PLAIN`, `BORROWED`) and `LowerSlot.flags` bitflags. */
enum { LOWER_SHARED = 1, LOWER_SHARED_PLAIN = 2, LOWER_SHARED_BORROWED = 3 };
enum { LF_HOLDS_VALUE = 1, LF_NARROWED = 2, LF_STORES_OWNED = 4, LF_CHANGED = 8 /* changed in place: a `var` call, a `var` argument or a store into a part */,
       LF_BORROW_STORED = 16 /* stored somewhere as a borrow, so the name needs the address of what it names */ };
enum { LOWER_CLOSE_OPERAND = 0, LOWER_CLOSE_BASE = 1, LOWER_CLOSE_INDEXED = 2 };
enum { LOWER_MAX_CLOSING_PARAMS = 32, LOWER_MAX_ARGS = 64 };

typedef struct LowerCapture {
  uint8_t kind;
  bool shared, cell;
  MirTy c_view; /* the C struct a captured `p.read()` binding names; its address is captured */
  uint32_t index;
  MsName name;
  const MsExpr *use;
  MirTy ty, elem;
} LowerCapture;

typedef struct LowerLambda {
  const MsExpr *expr;
  uint32_t module, func, nvars, ncaptures;
  LowerSubst subst;
  LowerCapture *captures;
  bool lowered;
} LowerLambda;
MS_LIST_DEFINE(LowerLambdaList, lower_lambda_list, LowerLambda)

typedef struct LowerDefault {
  const MsExpr *expr;
  uint32_t module, func;
  MirTy ty, record;
  LowerSubst subst;
  bool lowered;
} LowerDefault;
MS_LIST_DEFINE(LowerDefaultList, lower_default_list, LowerDefault)

typedef struct LowerGlue { MirTy ty; uint32_t eq, hash; bool lowered; } LowerGlue;
MS_LIST_DEFINE(LowerGlueList, lower_glue_list, LowerGlue)

typedef struct LowerSource { MirTy mir; MsTy checked; } LowerSource;
MS_LIST_DEFINE(LowerSourceList, lower_source_list, LowerSource)

typedef struct Lower {
  MsCheckProgram *program;
  MirModule *module;
  MsStrBuild *error;
  uint32_t unwinding, hir_lowered, hir_fallback;
  bool copy_probe, hir_lower, hir_lower_stats, failed;
  LowerTyMap types, views;
  MsNames instance_keys, vtable_keys;
  LowerInstanceList instances;
  LowerLambdaList lambdas;
  LowerDefaultList defaults;
  LowerGlueList glues;
  LowerSourceList sources;
  MirIdList vtables, hooked, files;
} Lower;

typedef enum LowerWant { LW_BORROW, LW_MOVE } LowerWant;

typedef struct LowerOwnedVar {
  uint32_t scope, seq, moved, partial;
  MirVar var, mask, nmask;
  MsTy checked, inner[8];
  uint64_t nbits;
  MirValue pinned;
  bool has_mask, leaves, has_nmask, released;
} LowerOwnedVar;

typedef struct LowerLoop { MirBlock break_to, continue_to; uint32_t depth; } LowerLoop;
typedef struct LowerVarParam { MirVar var; MirValue slot; MirTy ty; } LowerVarParam;
typedef struct LowerTaken { MirValue slot, value; } LowerTaken;
typedef struct LowerPartMoves { uint32_t partial; uint64_t bits; MirValue flag; const MsTy *inner; } LowerPartMoves;
typedef struct LowerPick { MirBlock alt, join; MirValue result; } LowerPick;

typedef struct LowerSlot {
  MirVar var;
  MirValue closing, part_addr;
  MirTy closing_ty, c_view;
  MsPos last_store;
  uint8_t owns, shared, flags;
  bool closing_var;
} LowerSlot;

typedef struct LowerFnLocals {
  LowerSlot *slots;
  uint32_t nvars;
} LowerFnLocals;

typedef struct LowerOuterEnv {
  const MsFacts *facts;
  uint32_t module_index, file;
  LowerSubst subst;
  LowerFnLocals locals;
  const MsCall *default_call;
  MirValue *default_args;
  const MsParams *default_params;
  bool default_has_self;
} LowerOuterEnv;

typedef struct LowerWriteback {
  MirVar var;
  MirValue address;
  MirTy ty;
  uint32_t depth, env;
  struct VarSlot *lent;
} LowerWriteback;

typedef struct DefaultExit { MirBlock join; uint32_t keep; MirTy ret; } DefaultExit;

typedef struct VarSlot {
  const MsExpr *place;
  MirValue slot, record, home;
  MirTy ty, optional;
  bool in_place;
  bool c_memory; /* `place` is a C place (`p.f`): the slot's value goes back to C memory at `home` */
  struct VarSlot *outer;
} VarSlot;


typedef struct LowerFn {
  Lower *cx;
  MirBuilder b;
  const MsFacts *facts;
  const MsFunc *func;
  const LowerLambda *lambda;
  struct { const MsExpr *expr; MirValue value; } presolved[8];
  struct LowerViewed { MirValue plain, owner; } *viewed;
  MirValue *native_views, *default_args, *moved_names;
  const MsExpr **moved_fields;
  const MsExpr *placing_member, *taking_member, *narrow_take, *or_view, *moving_field;
  const MsStmt *sink_stmt;
  MirLoc stmt_loc;
  LowerSubst subst, default_vars, last_vars;
  LowerSlot *slots;
  MirVar *param_vars, *cap_vars;
  const DefaultExit *call_exit, *default_exit;
  const MsCall *default_call;
  const MsParams *default_params;
  struct { uint32_t local; MirValue receiver; const MsParams *params; LowerSubst vars; } bound_self[8];
  uint32_t *open, *open_closes;
  LowerOwnedVar *owned_vars;
  LowerVarParam *var_params;
  LowerWriteback *writebacks;
  LowerOuterEnv *outer;
  LowerLoop *loops;
  struct { const MsExpr *place; MirValue slot; MirTy ty; } c_writebacks[16];
  MirValue default_base, cell_old, default_self, last_receiver, sited, site_value, receiver_slot;
  MirTy default_record_ty, ret, hint, comparing[8], native_value_ty;
  MsTy ret_checked;
  MirVar refilling_var;
  MirValue refill_hole; /* the hole a `var` parameter holds while its value is moved into the assignment refilling it */
  MirBlock site_block;
  MsName native_view_of;
  uint64_t param_writes, param_moves;
  uint32_t npresolved, nviewed, cviewed, nnative_views, cnative_views, module_index, file, shared_params;
  uint32_t cell_old_at, nvars, nbound_self, next_scope, own_seq, nopen, open_cap, nowned_vars, owned_vars_cap;
  uint32_t nmoved_names, moved_names_cap, nmoved_fields, moved_fields_cap, nvar_params, var_params_cap;
  uint32_t nwritebacks, writebacks_cap, nouter, outer_cap, ncomparing, site_index, native_arg_moves;
  uint32_t native_moves, bind_scope, nloops, loops_cap, nc_writebacks;
  bool keeps_scoped, default_has_self, has_last_receiver, read_moves, failed, returns_view, returns_borrow;
  bool decl_void, terminated, leaving, temps, temps_keep;
  bool place; /* lowering a function that returns an address (`LowerTarget.place`) */
  bool place_nullable; /* ...whose result is `&T?`: the address, or a null one for `null` */
  const MsExpr *return_match; /* the `match` a `return` yields: each arm value is returned from its own arm */
  LowerTaken held[LOWER_MAX_ARGS]; /* operands of a native call taken out of their slots while its receiver is read: every exit gives them back */
  uint32_t nheld;
} LowerFn;

#define lower_fail(cx, ...) (ms_strbuild_append_text((cx)->error, "internal compiler error: "), lower_user_fail(cx, __VA_ARGS__))
#define lower_user_fail(cx, ...) (ms_strbuild_printf((cx)->error, __VA_ARGS__), ms_strbuild_append_byte((cx)->error, '\n'), false)
#define lower_fail_val(cx, ...) (lower_fail((cx), __VA_ARGS__), MIR_NONE)
#define fn_fail(fn, ...) ((fn)->failed ? false : ((fn)->failed = true, lower_fail((fn)->cx, __VA_ARGS__)))
#define fn_user_fail(fn, ...) ((fn)->failed = true, lower_user_fail((fn)->cx, __VA_ARGS__))
#define fn_fail_val(fn, ...) (fn_fail((fn), __VA_ARGS__), MIR_NONE)
#define fn_implicit_clone(fn, value, own) fn_implicit_clone_at((fn), (value), (own), __FILE__, __LINE__)
#define FN_PUSH(fn, arr, count, cap, value) do { (arr) = fn_grow((fn), (arr), &(cap), (count), sizeof *(arr)); (arr)[(count)++] = (value); } while (0)

/* ---- driver, types & tests (lower_func.c, lower_types.c, lower_file.c) ---- */

bool lower_default_bodies(Lower *cx, bool *progressed);
bool lower_glue_bodies(Lower *cx, bool *progressed);
void lower_init(Lower *cx, MsCheckProgram *program, MirModule *module, MsStrBuild *error);
bool lower_pending(Lower *cx);
bool lower_hir_try_body(Lower *cx, uint32_t index, const MirFunc *stub, const LowerSubst *subst);
uint32_t lower_hir_try_test(Lower *cx, uint32_t module_index, const MsDecl *decl, MirTy test_fn);
void lower_release(Lower *cx);
uint32_t lower_entry_status(Lower *cx, uint32_t entry);
uint64_t lower_vtable_type_id(const Lower *cx, MsTy iface, MsTy receiver);
LowerTarget lower_symbol_target(const Lower *cx, MsSymbolId symbol);
uint32_t lower_instance(Lower *cx, const LowerTarget *target, const MsTy *args, uint32_t nargs, const LowerSubst *caller);
MirValue lower_place_read(LowerFn *fn, MirValue addr, MirTy ret, bool nullable, bool ret_borrowed);
uint32_t lower_operation_reader(Lower *cx, MirTy iface_ty, uint32_t index, bool nullable, const MirTy *params, uint32_t nparams, MirTy ret);
uint32_t lower_operation_method(Lower *cx, MsTy receiver, MsName name, const MsTy *args, uint32_t nargs, MsTy instantiated, bool place);
MsTy lower_apply_subst(Lower *cx, const LowerSubst *subst, MsTy ty);
const MsMethodEntry *lower_resolve_operation(Lower *cx, MsTy receiver, MsName name);
uint32_t lower_method_function(Lower *cx, const MsMethodEntry *entry, MsTy receiver, const MsTy *args, uint32_t nargs, MsTy instantiated, bool place);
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
void fn_bind_move_param(LowerFn *fn, uint32_t index, MsTy checked, MirValue value, MirVar *var_out, bool drop_record, bool has_write, bool has_move);
void fn_finish_body(LowerFn *fn, bool unit_result);

/* ---- scopes, closing, fields & temporaries ---- */

void *fn_grow(LowerFn *fn, void *items, uint32_t *cap, uint32_t used, size_t size);
LowerOuterEnv fn_env_capture(const LowerFn *fn);
void fn_env_install(LowerFn *fn, const LowerOuterEnv *env);
LowerFn lower_fn_begin(Lower *cx, uint32_t module_index, const MirFunc *reserved, MirFuncKind kind, uint32_t nvars, bool init_closing);
bool lower_fn_finish(LowerFn *fn, uint32_t slot, bool ok, MirFuncKind kind, MirLinkage linkage, const char *err);
void fn_bind_var_param(LowerFn *fn, MirVar *var_out, MirValue addr, MirTy ty);
uint32_t fn_scope_begin(LowerFn *fn);
void fn_scope_end(LowerFn *fn);
void fn_scope_pop(LowerFn *fn);
void fn_scope_unwind(LowerFn *fn, uint32_t keep);
bool fn_scope_own_var_in(LowerFn *fn, uint32_t scope, MirVar var, MsTy leaves);
bool fn_owned_local(LowerFn *fn, const MsExpr *place, MirVar *out);
bool fn_scope_var_moved(LowerFn *fn, MirVar var, uint32_t field, MsTy checked);
bool fn_scope_var_moved_part(LowerFn *fn, MirVar var, uint32_t field, uint32_t part, MsTy checked, MsTy field_type);
uint32_t fn_close_left_fields(LowerFn *fn, MirValue value, MsTy record, uint32_t taken, const MirVar *owner, uint32_t maybe, MirValue flag, const LowerPartMoves *parts);
void fn_scope_var_released(LowerFn *fn, MirVar var, bool released);
bool fn_is_list(LowerFn *fn, const MsExpr *expr);
bool fn_move_field(LowerFn *fn, const MsExpr *expr, uint32_t index);
bool fn_scope_var_masked(LowerFn *fn, const MsExpr *name);
bool fn_owns_fields(const LowerFn *fn, MirTy ty, MsTy checked);
bool fn_take_field(LowerFn *fn, const MsExpr *place, MirValue *record, MirValue *field);
bool fn_put_field(LowerFn *fn, const MsExpr *place, MirValue record, MirValue field);
bool fn_closing_param(const LowerFn *fn, const MsExpr *place, MirValue *slot, MirVar *var);
MirValue fn_move_out_of_scope(LowerFn *fn, MirValue value);
MirValue fn_emit(LowerFn *fn, MirOp op, const MirValue *args, uint32_t nargs, MirImm imm, MirTy ty);
MirValue fn_implicit_clone_at(LowerFn *fn, MirValue value, bool own, const char *site, int line);
void fn_own_result(LowerFn *fn, MirValue result);
MirValue fn_view_as_plain(LowerFn *fn, MirValue result, MirTy plain);
MirValue fn_view_owner(const LowerFn *fn, MirValue value);
bool fn_return_view(LowerFn *fn, const MsExpr *expr, MirValue *out);
bool fn_is_borrowed_view(LowerFn *fn, MirValue value);
bool fn_is_native_view(const LowerFn *fn, MirValue value);
bool fn_fresh_owner(LowerFn *fn, MirValue value);
bool fn_owns_result(LowerFn *fn, MirValue value);
bool fn_closer_for(LowerFn *fn, const MsCloser *closer, MsTy checked, bool in_slot);
uint32_t lower_part_close(Lower *cx, MsTy ty);
uint32_t lower_resource_closer(Lower *cx, MsTy concrete, MirTy data_ty);
uint32_t lower_resource_parts_closer(Lower *cx, MsTy concrete, MirTy data_ty);
uint32_t lower_vtable_close_drop(Lower *cx, MsTy receiver, MirTy data_ty);
bool fn_temp_closes(LowerFn *fn, MsTy checked);
MirValue fn_own_temporary_in(LowerFn *fn, uint32_t scope, MsTy checked, MirValue value);
MirValue fn_closing_expr(LowerFn *fn, const MsExpr *expr, MirValue value, uint8_t kind);
MirValue fn_pending_own(LowerFn *fn, MsTy checked, MirValue value);
MirImm fn_close_rest(LowerFn *fn, const MsExpr *member, MirValue base, uint32_t type_id, uint32_t moved);
MirValue fn_pending_take(LowerFn *fn, MirValue slot, MirTy ty);
MirValue fn_closing_temporary(LowerFn *fn, const MsExpr *expr, uint32_t index, const MsExpr *written, MirValue value);
bool fn_stmt_has_temporary(LowerFn *fn, const MsStmt *stmt, bool *keeps_out);
bool fn_expr_has_temporary(LowerFn *fn, const MsExpr *expr);
bool fn_arg_moves(LowerFn *fn, const MsExpr *expr, const MsCall *call, uint32_t index, const MsExpr *written);
void lower_close_check(MirBuilder *b, MirValue result);
bool fn_capture_closer(LowerFn *fn, MsTy checked, MirTy ty, uint32_t *silent);
void fn_slots_init(LowerFn *fn, uint32_t nvars);
bool fn_cell_gives_up(LowerFn *fn, const MsRef *ref, MsName name, MsTy checked);
bool fn_cell_old_read(const LowerFn *fn, const MsRef *ref, MsName name, MirValue *value);
void fn_cell_takes_back(LowerFn *fn, const MsRef *ref, MsName name, MirValue value);
uint32_t fn_closing_at(const LowerFn *fn, const MsRef *ref, MsName name);
bool fn_slot_hands_over(const LowerFn *fn, const MsExpr *name);
bool fn_close_replaced(LowerFn *fn, MsTy checked, MirValue old);
bool fn_bind_closing_in(LowerFn *fn, uint32_t scope, uint32_t local, MsTy checked, MirValue value, bool is_var);
bool fn_closing_read(LowerFn *fn, const MsRef *ref, MsName name, MirValue *view);
bool fn_closing_assign(LowerFn *fn, const MsRef *ref, MsName name, MsTy checked, MirValue value, bool *done);
bool fn_own_param(LowerFn *fn, uint32_t index, MsTy checked, MirValue value, MirVar var, bool fields_only);
bool fn_closing_take(LowerFn *fn, const MsRef *ref, MirValue view, MirValue *taken);
bool fn_discard_replaced(LowerFn *fn, MsTy checked, MirValue old);

/* ---- statements, places, expressions, calls, natives, C, lists, closures ---- */

bool fn_place_changeable(LowerFn *fn, const MsExpr *place);
bool fn_try_place_changeable(LowerFn *fn, const MsExpr *place);
bool fn_late_field(LowerFn *fn, const MsExpr *expr, MsRef *out);
bool fn_take_place(LowerFn *fn, const MsExpr *place, MirValue *out);
bool fn_assign_member(LowerFn *fn, const MsStmt *stmt);
const MirInst *fn_just_made(const LowerFn *fn, MirValue value);
bool fn_made_by_call(const LowerFn *fn, MirValue value);
void fn_unwind_site_forgetting(LowerFn *fn, MirValue result, const LowerTaken *forget, uint32_t nforget);
void fn_unwind_exit(LowerFn *fn);
void fn_fault_site(LowerFn *fn, MirValue result);
MirValue fn_checked_emit(LowerFn *fn, MirOp op, const MirValue *args, uint32_t nargs, MirImm imm, MirTy ty);
MirValue fn_missing_value(LowerFn *fn, MsPos at);
bool fn_default_param_place(const LowerFn *fn, const MsExpr *place, uint32_t *at);
MirValue fn_map_get_view(LowerFn *fn, const MsExpr *call);
MirValue fn_map_entry_view(LowerFn *fn, const MsExpr *call);
bool fn_put_place(LowerFn *fn, const MsExpr *place, MirValue value);
bool fn_stmts(LowerFn *fn, MsStmts stmts);
void fn_bench_sink(LowerFn *fn, MirValue value);
bool fn_number_bits(MsSpan text, uint64_t *out);
MirValue fn_expr(LowerFn *fn, const MsExpr *expr, LowerWant want);
MirValue fn_array_fill(LowerFn *fn, const MsExpr *expr);
/* `Simd[T, N]` (lower_list.c): the lane-wise methods, list loads and stores, and `Simd[T, N](fill: x)`. */
bool fn_simd_method(LowerFn *fn, MsSpan op, const MirValue *args, uint32_t argc, MirTy ret, MirValue *out);
bool fn_simd_unary(LowerFn *fn, MsUnaryOp op, MirValue operand, MirValue *out);
bool fn_simd_operator(LowerFn *fn, MsBinaryOp op, MirValue left, MirValue right, MirValue *out);
MirValue fn_simd_load(LowerFn *fn, MirValue list, MirValue index, MirTy vec);
MirValue fn_simd_check_range(LowerFn *fn, MirValue list, MirValue index, MirTy vec);
void fn_simd_store(LowerFn *fn, MirValue list, MirValue first, MirValue vec);
MirValue fn_simd_fill(LowerFn *fn, MirValue lane, MirTy vec);
void fn_array_move_into(LowerFn *fn, MirValue dst, MirValue src, MirTy array_ty);
bool fn_array_store(LowerFn *fn, MirValue arr, MirValue at, MirValue item, uint32_t len);
bool fn_array_set(LowerFn *fn, const MsExpr *array, const MsExpr *index, const MsExpr *value, uint32_t len);
MirValue fn_call(LowerFn *fn, const MsExpr *expr, LowerWant want);
bool fn_call_never(const LowerFn *fn, const MsExpr *expr);
MirValue fn_runtime_call(LowerFn *fn, MsName name, const MirValue *args, uint32_t nargs, MirTy ret);
MirValue fn_empty_map(LowerFn *fn, MirTy ty);
MirRole fn_native_role(MsSpan name);
uint32_t fn_runtime_extern(LowerFn *fn, MsName name, const MirValue *args, uint32_t nargs, MirTy ret);
bool fn_native_on(LowerFn *fn, const MsExpr *place, MsTy owner, MsSpan operation, uint32_t argc, const MirValue *args, MirTy ret, MirValue *out);
bool fn_native_through(LowerFn *fn, MirValue slot, MsTy owner, MsSpan operation, uint32_t argc, const MirValue *args, MirTy ret, MirValue *out);
bool fn_native_changes_receiver(LowerFn *fn, MsTy owner, MsSpan operation);
bool lists_in_place(LowerFn *fn, const MsExpr *expr);
MirValue fn_operand_slot(LowerFn *fn, const MsExpr *expr, bool lookup);
bool fn_mutable_place_address(LowerFn *fn, const MsExpr *place, bool include_closing_local, bool include_element_field, MirValue *addr);
MirValue fn_array_equal(LowerFn *fn, MirValue left, MirValue right, MirTy array);
MirValue fn_array_hash(LowerFn *fn, MirValue value, MirTy array, MirValue (*element)(LowerFn *, MirValue),
                       MirValue (*combine)(LowerFn *, MirValue, MirValue));
MirValue fn_compare_values(LowerFn *fn, MsBinaryOp op, MirValue left, MirValue right);
bool fn_record_operator(LowerFn *fn, MsBinaryOp op, MirValue left, MirValue right, MirCc cc, MirValue *answer);
MirValue fn_set_from_list(LowerFn *fn, MirValue values, MirTy ty);
MirValue fn_map_literal(LowerFn *fn, const MsExpr *expr);
MirValue fn_entry_address(LowerFn *fn, MirValue container, const MsExpr *key, MirTy *entry_ty);
/* The address form of an entry read with no Manuscript body (`get` of a map): the entry it names, or a null
 * address. `key` is the key's address. An interface operation that returns an address reaches it this way. */
bool fn_native_address(LowerFn *fn, MsSpan op, MirValue container, MirValue key, MirValue *addr);
void fn_fault_missing_key(LowerFn *fn, MirValue key, MirTy key_ty);
bool fn_take_opt_field(LowerFn *fn, const MsStmt *stmt, const MsRef *ref, MsName name, MirVar var, MirValue *out);
bool fn_call_views_argument(const LowerFn *fn, const MsExpr *call);
MirValue fn_native_call(LowerFn *fn, const MsExpr *expr, const MsCall *call, const MirValue *args, MirTy ret);
bool fn_object_negate(LowerFn *fn, MirValue operand, MirValue *out);
bool fn_object_binary(LowerFn *fn, MsBinaryOp op, MirValue left, MirValue right, MirValue *out);
void fn_note_value_type(LowerFn *fn, const MirValue *args, uint32_t nargs);
MirValue fn_spill_operand(LowerFn *fn, MirValue value, bool moved);
uint32_t fn_closure_thunk(LowerFn *fn, MirTy closure, bool replaces);
bool fn_shape_native(MsSpan name);
const char *fn_native_repr(MsSpan type);
/* `type_arg` is the first type argument: a result of that type is `T?` of a nullable `T`, which the native writes whole. */
bool fn_declared_generic_call(LowerFn *fn, MsName name, const MirValue *args, uint32_t argc, MirTy ret, MirTy type_arg,
                              MirValue *out);
void fn_native_returns_view(LowerFn *fn, MsTy owner, MsSpan operation, bool view);
int fn_inline_scalar_name(LowerFn *fn, MsSpan name, const MirValue *args, uint32_t argc, MirTy ret, MirValue *out);
MirValue fn_optional_from_status(LowerFn *fn, MsName name, MirValue *wanted, uint32_t count, MirTy ret, MirValue slot);
/* What a generic bundled extern adds to a status call: the type argument whose shape table is its first C parameter,
 * and the operands (bit per declared parameter) whose declared type is that type parameter, passed by address. */
typedef struct StatusGeneric {
  MirTy type_arg;
  uint32_t by_address;
  bool lists; /* the extern is generic over a list's element: the first list operand is followed by its element descriptor */
} StatusGeneric;
bool fn_status_call(LowerFn *fn, MsName name, uint32_t module, const MirValue *args, uint32_t nargs, MirTy ret,
                    const StatusGeneric *generic, MirValue *out);
MirValue lower_shape(Lower *cx, MirBuilder *b, MirTy ty);
MirValue fn_shape(LowerFn *fn, MirTy ty);
bool fn_map_from_entries(LowerFn *fn, const MirValue *args, MirTy ret, MirValue *out);
MirValue fn_native_default(LowerFn *fn, MsTy owner, MsSpan operation, uint32_t argc, const MirValue *args, MirTy ret);
MirValue fn_extern_call(LowerFn *fn, const MsExpr *expr, const MsCall *call, const MirValue *args, MirTy ret);
const MsSymbol *lower_find_std_fn(const Lower *cx, MsSpan name, bool require_external);
bool fn_panic_with_repr(LowerFn *fn, const char *prefix, MirValue val, MirTy ty);
uint32_t fn_closing_index(const LowerFn *fn, const MsRef *ref, MsName name);
void fn_restore_taken(LowerFn *fn, const LowerTaken *items, uint32_t count);

bool fn_is_c_function(LowerFn *fn, MsSymbolId id);
bool fn_is_raw_function(LowerFn *fn, MsSymbolId id);
MirValue fn_buf_checked_slot(LowerFn *fn, MirValue base_opt, MirValue bound, MirValue index, MirTy elem);
MirValue fn_raw_function(LowerFn *fn, MsSymbolId id, const MsCall *call, const MirValue *args, uint32_t argc);
MirValue fn_c_function(LowerFn *fn, MsSymbolId id, const MsExpr *expr, const MsCall *call, const MirValue *args, uint32_t argc, MirTy ret);
bool fn_is_c_memory(LowerFn *fn, MsTy owner);
MirValue fn_c_memory_get(LowerFn *fn, MirValue memory, MirValue index, MirTy elem_ty);
bool fn_c_writebacks_finish(LowerFn *fn, uint32_t mark);
bool fn_c_array_info(const LowerFn *fn, MsTy ty, uint32_t *len, MsTy *elem);
MirValue fn_c_array_lit(LowerFn *fn, const MsExpr *expr, MirTy ty, MirTy elem_ty);
MirValue fn_c_array_get(LowerFn *fn, MirValue arr, MirValue idx, MirTy arr_ty, uint32_t len, MirTy elem_ty);
MirValue fn_c_array_set(LowerFn *fn, MirValue arr, MirValue idx, MirValue val, MirTy arr_ty, uint32_t len, MirTy elem_ty);
bool fn_c_native_call(LowerFn *fn, MsTy receiver, MsSpan operation, const MirValue *args, uint32_t argc, MirTy ret, MirValue *out);
bool fn_c_array_call(LowerFn *fn, const MsExpr *expr, const MsExpr *callee, MirValue *out);
/* A field or fixed-array element of a `CMemory` element: its address,
 * a read (one load), a write (one store), an element set, and a `var` argument copied in and stored back once. */
bool fn_is_c_place(LowerFn *fn, const MsExpr *expr);
bool fn_bind_c_view(LowerFn *fn, uint32_t local, const MsExpr *value);
bool fn_c_view_assign(LowerFn *fn, uint32_t local, MirValue value);
MirValue fn_c_view_read(LowerFn *fn, uint32_t local);
MirValue fn_c_place_address(LowerFn *fn, const MsExpr *place);
MirValue fn_c_place_read(LowerFn *fn, const MsExpr *place);
bool fn_c_place_write(LowerFn *fn, const MsExpr *place, MirValue value);
bool fn_c_place_set_element(LowerFn *fn, const MsExpr *array, const MsExpr *key, const MsExpr *value);
MirValue fn_c_place_var_slot(LowerFn *fn, const MsExpr *place, VarSlot *out);
bool fn_c_place_back(LowerFn *fn, const VarSlot *slot);
MirValue fn_c_zero(LowerFn *fn, MirTy ty);
MirValue fn_c_union_new(LowerFn *fn, const MsCall *call, const MirValue *args, MirTy ty);
MirValue fn_c_union_get(LowerFn *fn, MirValue base, MirTy field_ty);
MirValue fn_c_union_set(LowerFn *fn, MirValue value, MirTy union_ty);
bool fn_c_errno_info(const LowerFn *fn, MsTy ty, MsTy *inner_out, bool *is_last_error);
MirValue fn_c_callback_address(LowerFn *fn, const MsExpr *expr);
bool fn_is_c_function_pointer(LowerFn *fn, const MsExpr *callee);
MirValue fn_call_c_function_pointer(LowerFn *fn, const MsExpr *expr);
MirValue fn_builtin_call(LowerFn *fn, const MsExpr *expr, const MsCall *call, const MirValue *args, MirTy ret);
MirValue fn_builtin_named(LowerFn *fn, MsSymbolId id, uint32_t arg_count, const MirValue *args, MirTy ret);
MirValue fn_convert_until(LowerFn *fn, const MsExpr *expr, MirValue value, const MsConversion *stop);
static inline MirValue fn_convert(LowerFn *fn, const MsExpr *expr, MirValue value) { return fn_convert_until(fn, expr, value, NULL); }
/* Whether a function with a body takes a parameter with `flags` by address because something outlives the call
 * and keeps stored borrows (`keeps`): its result, or what the caller passes for a `var` parameter. A `hold` parameter
 * is what those borrows point into, so the callee needs where the caller keeps it. Read from the signature alone, so
 * the caller and the callee agree. */
static inline bool lower_held_by_address(bool keeps, uint8_t flags) {
  return keeps && (flags & MS_PARAM_HOLD) != 0 && (flags & (MS_PARAM_VAR | MS_PARAM_MOVE)) == 0;
}
/* Whether the function or method `call` names takes argument `index` by address (`lower_held_by_address`). */
bool fn_held_by_address(LowerFn *fn, const MsExpr *expr, const MsCall *call, uint32_t index);
/* The address of a place reached through a stored borrow (`vs[0]`, `holder.big`) or a field path from one: the
 * borrow is that address. False when `place` is no such path. */
bool fn_stored_place_address(LowerFn *fn, const MsExpr *place, MirValue *addr);
/* The conversion of `kind` the checker recorded on `expr`, or NULL. */
const MsConversion *fn_conversion(const LowerFn *fn, const MsExpr *expr, MsConversionKind kind);
MsTy fn_read_type(const LowerFn *fn, const MsExpr *expr);
bool fn_for(LowerFn *fn, const MsStmt *stmt);
MirValue fn_text(LowerFn *fn, const MsExpr *expr);
MirValue fn_text_append(LowerFn *fn, MirValue prefix, const MsExpr *expr);
MirValue fn_value_operation(LowerFn *fn, MsSpan operation, const MirValue *args, uint32_t nargs, MirTy ret);
MirValue fn_value_text(LowerFn *fn, MirValue value, MirTy ty);
bool fn_is_bitwise_op(MsBinaryOp op);
MirValue fn_bitwise_binary(LowerFn *fn, MsBinaryOp op, MirValue left, MirValue right);
MirValue fn_bitwise_not(LowerFn *fn, MirValue operand);
MirValue fn_string_concat(LowerFn *fn, MirValue left, MirValue right);
bool fn_return_error(LowerFn *fn, MirValue value);
MirValue fn_result_wrap(LowerFn *fn, MirValue value);
MirValue fn_lambda(LowerFn *fn, const MsExpr *expr);
void fn_find_shared(LowerFn *fn, MsStmts body);
void fn_lambda_mark_shared(LowerFn *fn, const MsExpr *lambda);
uint32_t lower_closure_func(Lower *cx, MirTy fn_ty, const LowerCapture *captures, uint32_t count);
uint32_t fn_operation_index(LowerFn *fn, const MsExpr *callee, uint32_t index);
MirValue fn_call_value(LowerFn *fn, const MsExpr *expr, const MsRef *ref);
bool fn_held_argument(LowerFn *fn, const MsCall *call, uint32_t at, const MsExpr *written, MirValue *out);
bool fn_adapt_function_args(LowerFn *fn, uint32_t func, const MsCall *call, MirValue *args);
MirValue fn_adapt_function(LowerFn *fn, MirValue value, MirTy to_ty, MsTy to_checked);
bool fn_callee_target(LowerFn *fn, const MsCall *call, LowerTarget *out);
const MsExpr *fn_written_arg(const MsExpr *call, MsNode node);
uint32_t fn_target_instance(LowerFn *fn, const MsExpr *expr, const MsCall *call, const LowerTarget *target);
MirValue fn_default_argument(LowerFn *fn, const MsCall *call, const MsCallArg *arg, MirTy expected, const LowerOuterEnv *outer);
const MsMethodEntry *fn_method_entry(const Lower *cx, uint32_t module, MsNode node);
MirValue fn_function_value(LowerFn *fn, const MsExpr *expr, const MsRef *ref);
MirValue fn_bound_method(LowerFn *fn, const MsExpr *expr, const MsRef *ref, const MsExpr *typed);
MirValue fn_name_ref(LowerFn *fn, const MsExpr *expr, const MsRef *ref);
bool fn_lambda_name(LowerFn *fn, const MsExpr *expr, const MsRef *ref, MirValue *out);
bool lower_lambda_bodies(Lower *cx, bool *progressed);
MirValue fn_index(LowerFn *fn, const MsExpr *expr, LowerWant want);
MirValue fn_list(LowerFn *fn, const MsExpr *expr);
/* A module constant collection read as static data (lower_vtable.c), or MIR_NONE when it is not a constant list or map of literals. */
MirValue lower_constant_view(Lower *cx, MirBuilder *b, const MsFacts *facts, const MsExpr *expr);
MirValue fn_constant_view(LowerFn *fn, const MsExpr *expr);
MirValue fn_iflet_test(LowerFn *fn, MirValue value);
MirValue fn_take_payload(LowerFn *fn, MirValue value, MirTy *ty);
MirValue fn_take_from_temporary(LowerFn *fn, const MsExpr *call, MirValue value);
bool fn_view_keeps_resource(LowerFn *fn, const MsExpr *call, MsTy bound);
bool fn_names_borrowed_place(LowerFn *fn, const MsExpr *expr);
bool fn_lend_writeback(LowerFn *fn, VarSlot *lent);
void fn_probe_end(LowerFn *fn, bool falls_out);
MirValue fn_match(LowerFn *fn, const MsExpr *expr, LowerWant want);
MirVar fn_local(LowerFn *fn, uint32_t local, MirTy ty);
bool fn_place_address(LowerFn *fn, const MsExpr *place, MirValue *addr, MirTy *ty);
/* lower_field.c: place calls. A borrowing call that names a real part of its held arguments (`ms_own_call_is_place`)
 * gives that part's address when called in its place form. */
bool fn_borrow_address(LowerFn *fn, const MsExpr *expr, MirValue *addr);
bool fn_bind_place_call(LowerFn *fn, const MsStmt *stmt, uint32_t local);
bool fn_names_outer_part(LowerFn *fn, const MsExpr *expr);
bool fn_if_part(LowerFn *fn, const MsExpr *cnd, MirValue *tested, MirValue *cell);
bool fn_if_part_bound(LowerFn *fn, uint32_t local, MirTy ty, MirValue cell);
bool fn_result_address(LowerFn *fn, const MsExpr *expr, MirValue *addr);
bool fn_bind_address(LowerFn *fn, uint32_t local, MirTy ty, MirValue addr);
bool fn_bind_place_alias(LowerFn *fn, const MsStmt *stmt, uint32_t local);
bool fn_bind_var_field(LowerFn *fn, const MsStmt *stmt, uint32_t local);
void fn_share_place_owners(LowerFn *fn, const MsExpr *call);
void fn_share_owner(LowerFn *fn, const MsExpr *root);
void fn_place_call_owners(LowerFn *fn, const MsExpr *call, void (*on)(void *ctx, const MsExpr *root), void *ctx);
bool fn_var_slots_back(LowerFn *fn, VarSlot *slots, uint32_t count);
MirValue fn_var_slot(LowerFn *fn, const MsExpr *place, VarSlot *out, const VarSlot *earlier, uint32_t nearlier);
void fn_presolve_keys(LowerFn *fn, const MsExpr *place);
void fn_presolve_receiver_keys(LowerFn *fn, const MsExpr *place);
bool fn_read_field_in_place(LowerFn *fn, const MsExpr *expr, MirValue *value);
bool fn_take_field_out(LowerFn *fn, const MsExpr *expr, MirValue *value);
MirValue fn_unlift(LowerFn *fn, MirValue opt, const MsExpr *fallback, MirTy elem, MirMode mode);
MirValue fn_try_var_slot(LowerFn *fn, const MsExpr *expr, VarSlot *out);

/* ---- inline helpers ---- */

static inline const MsExpr *fn_call_callee(const MsExpr *call) {
  const MsExpr *c = call->u.call.callee;
  return c->kind == MS_E_APPLY && c->u.apply.types.len != 0 && c->u.apply.left->kind == MS_E_MEMBER ? c->u.apply.left : c;
}
static inline const MsExpr *fn_call_arg(const MsExpr *call, const MsExpr *callee, bool has_recv, uint32_t pos) {
  if (has_recv && pos == 0) return callee->u.member.left;
  const uint32_t arg = pos - (has_recv ? 1u : 0u);
  return arg < call->u.call.args.len ? call->u.call.args.ptr[arg].value : NULL;
}
static inline const MsExpr *fn_place_root(const MsExpr *e, bool index, bool unwrap_try) {
  for (MsExpr *l = NULL, *k = NULL; e != NULL;) {
    if (e->kind == MS_E_MEMBER) e = e->u.member.left;
    else if (unwrap_try && e->kind == MS_E_UNARY && e->op == MS_U_TRY) e = e->u.bin.left;
    else if (index && ms_expr_index(e, &l, &k)) e = l;
    else break;
  }
  return e;
}
/* A function written with a plain `&T` result and a body returns the address of a part of a `hold` parameter:
 * each `hold` parameter arrives as an address and the result is an address. Its body is lowered once, in that
 * form. A call that only reads goes through the function's reader, a generated adapter that puts each held
 * argument in a slot, calls the function and loads the part. */
static inline MsPlaceResult lower_target_place(const Lower *cx, const LowerTarget *t) {
  return t->func == NULL || t->entry ? MS_PLACE_NONE : ms_own_place_result(cx->program, t->module, t->node, t->func);
}
static inline bool fn_borrows_var_field(const LowerFn *fn, const MsStmt *stmt) {
  return stmt->kind == MS_S_BIND && stmt->u.bind.is_mutable && stmt->u.bind.value != NULL && stmt->u.bind.value->kind == MS_E_MEMBER &&
         ms_facts_use(fn->facts, stmt->u.bind.value->id) == MS_USE_BORROW;
}
static inline const MsExpr *fn_member_root(const MsExpr *e) { return fn_place_root(e, false, false); }
static inline MsSymbolId fn_symbol_at(const Lower *cx, MsNodeRef d) { return ms_check_decl_symbol(cx->program, d.module, d.node); }
static inline LowerTarget lower_method_target(const MsMethodEntry *e) {
  return (LowerTarget){e->module, e->source->id, (uint32_t)e->variables.len, &e->source->func, e->source->func.name, e->ty, e->receiver, {NULL, 0}, e->variables.ptr, (uint8_t)((e->source->mutating ? MS_PARAM_VAR : 0) | (e->source->consuming ? MS_PARAM_MOVE : 0) | (e->source->holding ? MS_PARAM_HOLD : 0)), false, false};
}
static inline bool fn_is_text_literal(const MsExpr *e) { return e->kind == MS_E_TEXT && (e->u.text.len == 0 || (e->u.text.len == 1 && e->u.text.ptr[0].expr == NULL)); }
static inline bool mir_is_narrow_int(MirTy ty) { return ty == MIR_INT8 || ty == MIR_INT16 || ty == MIR_INT32 || ty == MIR_UINT8 || ty == MIR_UINT16 || ty == MIR_UINT32; }
static inline bool fn_is_c_ptr_builtin(const MsTyTable *t, MsTy ty) { return ms_ty_is(t, ty, MS_BUILTIN_Ptr) || ms_ty_is(t, ty, MS_BUILTIN_ConstPtr); }
static inline bool fn_is_standard_ty(const Lower *cx, MsTy ty) { return ms_ty_kind(&cx->program->types, ty) == MS_TY_NATIVE || ms_builtin_name(ms_ty_builtin(&cx->program->types, ty))[0] != '\0'; }
static inline bool lower_name_is(const Lower *cx, MsName n, const char *t) { return ms_span_is_text(ms_names_span(cx->program->names, n), t); }
static inline bool fn_drops(const LowerFn *fn, MirTy ty) { return mir_needs_drop(fn->cx->module, ty); }
static inline const MirTyData *fn_ty_data(const LowerFn *fn, MirTy ty) { return mir_ty_data(fn->cx->module, ty); }
static inline MirTy fn_val_ty(const LowerFn *fn, MirValue v) { return mir_b_ty(&fn->b, v); }
static inline bool fn_val_drops(const LowerFn *fn, MirValue v) { return fn_drops(fn, fn_val_ty(fn, v)); }
static inline uint8_t fn_val_kind(const LowerFn *fn, MirValue v) { return fn_ty_data(fn, fn_val_ty(fn, v))->kind; }
static inline const MsRef *fn_name_fact(const LowerFn *fn, const MsExpr *e) { return e != NULL && e->kind == MS_E_NAME ? ms_facts_ref(fn->facts, e->id) : NULL; }
static inline MsTy fn_subst(const LowerFn *fn, MsTy ty) { return ms_ty_subst(&fn->cx->program->types, ty, fn->subst.vars, fn->subst.args, fn->subst.count); }
static inline MsTy fn_subst_or_none(const LowerFn *fn, MsTy ty) { return ty == MS_TY_NONE ? MS_TY_NONE : fn_subst(fn, ty); }
static inline MirTy fn_type(LowerFn *fn, MsTy ty) { return lower_type(fn->cx, &fn->subst, ty); }
static inline MsTy fn_node_checked(const LowerFn *fn, MsNode id) { return fn_subst(fn, ms_facts_type(fn->facts, id)); }
static inline MirTy fn_node_ty(LowerFn *fn, MsNode id) { return fn_type(fn, ms_facts_type(fn->facts, id)); }
static inline MirLoc fn_loc(const LowerFn *fn, MsPos pos) { return (MirLoc){fn->file, pos.line, pos.column, fn->b.loc.scope}; }
/* Whether the name at `id` is its owner's last use, so the value can leave it there. A local stored somewhere as a
 * borrow keeps its value to the end of its scope: what borrows it may be used after the owner's last use. */
static inline void fn_slot_set_cell(LowerFn *fn, uint32_t at, MirValue slot, MirTy ty, bool is_var) {
  fn->slots[at].closing = slot; fn->slots[at].closing_ty = ty; fn->slots[at].closing_var = is_var;
}
static inline bool fn_borrow_stored(const LowerFn *fn, uint32_t local) {
  return fn->slots != NULL && local < fn->nvars && (fn->slots[local].flags & LF_BORROW_STORED) != 0;
}
static inline bool fn_is_last(const LowerFn *fn, MsNode id) {
  if (fn->facts->last == NULL || fn->facts->last[id] == 0) return false;
  const MsRef *ref = ms_facts_ref(fn->facts, id);
  return ref == NULL || ref->kind != MS_REF_LOCAL || !fn_borrow_stored(fn, ref->local);
}
static inline bool fn_is_narrowed(const LowerFn *fn, const MsExpr *e) { return fn_read_type(fn, e) != ms_facts_type(fn->facts, e->id); }
static inline bool fn_can_try_opt(const LowerFn *fn) { return fn_ty_data(fn, fn->ret)->is_opt || fn->ret == MIR_VOID || fn->decl_void; }
static inline bool lower_result_def(const MirModule *m, MirTy ty, uint32_t *id_out) {
  const MirTyData *d = mir_ty_data(m, ty);
  if (d->kind != MK_ALT || m->alts.ptr[d->id].std != MSTD_RESULT) return false;
  if (id_out != NULL) *id_out = d->id;
  return true;
}
/* Text, bytes and interface values are views by nature (own/own.c), whatever spelled the type: a `&` result of
 * one of them, or of a nullable one, is the view by value, never an address. A generic function or operation
 * is decided by the type its result has in each use. */
static inline bool lower_ty_is_view(const MirModule *m, MirTy ty) {
  const MirTyData *d = mir_ty_data(m, ty);
  if (d->is_opt) d = mir_ty_data(m, d->elem);
  return d->kind == MK_STR || (d->kind == MK_TYPE && m->type_defs.ptr[d->id].bytes) || d->kind == MK_IFACE;
}
static inline bool lower_is_iface_or_opt(const MirModule *m, MirTy ty) {
  const MirTyData *d = mir_ty_data(m, ty);
  return d->kind == MK_IFACE || (d->is_opt && mir_ty_data(m, d->elem)->kind == MK_IFACE);
}
static inline uint32_t fn_scope(const LowerFn *fn) { return fn->open[fn->nopen - 1]; }
static inline void fn_own(LowerFn *fn, uint32_t scope, MirValue v) { mir_b_emit1(&fn->b, MOP_Scope, v, (MirImm){.tag = MI_SCOPE, .i = MSO_OWN, .a = scope, .b = 0}, MIR_NONE); }
static inline bool fn_scope_own_var(LowerFn *fn, MirVar var, MsTy leaves) { return fn_scope_own_var_in(fn, fn_scope(fn), var, leaves); }
static inline void fn_loop_push(LowerFn *fn, MirBlock b, MirBlock c) { FN_PUSH(fn, fn->loops, fn->nloops, fn->loops_cap, ((LowerLoop){b, c, fn->nopen})); }
static inline LowerFnLocals fn_locals_save(const LowerFn *fn) { return (LowerFnLocals){fn->slots, fn->nvars}; }
static inline void fn_unwind_site(LowerFn *fn, MirValue r) { fn_unwind_site_forgetting(fn, r, NULL, 0); }
static inline MirValue fn_relay_clone(LowerFn *fn, MirValue v) { return mir_b_clone(&fn->b, v, fn_val_ty(fn, v)); }
static inline bool fn_bind_closing(LowerFn *fn, uint32_t local, MsTy checked, MirValue val, bool var) { return fn_bind_closing_in(fn, fn_scope(fn), local, checked, val, var); }
static inline MirValue fn_own_temporary(LowerFn *fn, MsTy checked, MirValue val) { return fn_own_temporary_in(fn, fn_scope(fn), checked, val); }
static inline bool fn_narrowed_local(const LowerFn *fn, uint32_t l, MirTy ty) { return fn->slots != NULL && l < fn->nvars && (fn->slots[l].flags & LF_NARROWED) != 0 && fn_ty_data(fn, ty)->is_opt; }
static inline bool fn_var_stores_owned(const LowerFn *fn, uint32_t l) { return fn->slots != NULL && l < fn->nvars && (fn->slots[l].flags & LF_STORES_OWNED) != 0; }
static inline bool fn_stored_after(const LowerFn *fn, uint32_t l, MsPos after) {
  return fn->slots != NULL && l < fn->nvars &&
         (fn->slots[l].last_store.line > after.line || (fn->slots[l].last_store.line == after.line && fn->slots[l].last_store.column > after.column));
}
static inline MirTy fn_record_ty(const LowerFn *fn, MirTy ty) {
  const MirTyData *d = fn_ty_data(fn, ty);
  return fn_ty_data(fn, d->is_opt ? d->elem : ty)->kind == MK_TYPE ? (d->is_opt ? d->elem : ty) : MIR_VOID;
}
static inline bool fn_leaves_fields(const LowerFn *fn, uint32_t l, MirTy ty) { return fn->slots != NULL && l < fn->nvars && (fn->slots[l].flags & LF_HOLDS_VALUE) != 0 && fn_record_ty(fn, ty) != MIR_VOID; }
static inline bool fn_leaves_binding(const LowerFn *fn, const MsExpr *e) { return ms_facts_use(fn->facts, e->id) == MS_USE_MOVE || fn->narrow_take == e || (e->kind == MS_E_NAME && fn_is_last(fn, e->id)); }
static inline bool fn_returns_view(const LowerFn *fn) { const MirTyData *d = fn_ty_data(fn, fn->ret); return d->kind == MK_ALT && fn->cx->module->alts.ptr[d->id].borrowed != 0 && fn->cx->module->alts.ptr[d->id].std == MSTD_RESULT; }
static inline MirValue fn_default_result(LowerFn *fn) { return fn_ty_data(fn, fn->ret)->is_opt ? mir_b_opt_none(&fn->b, fn->ret) : (fn->ret == MIR_INT && fn->b.func.ret == MIR_INT && fn->decl_void ? mir_b_iconst(&fn->b, 0) : MIR_NONE); }
static inline bool fn_was_moved(const LowerFn *fn, MirValue v) { for (uint32_t i = 0; i < fn->nmoved_names; i++) if (fn->moved_names[i] == v) return true; return false; }
static inline bool fn_closing_move(LowerFn *fn, const MsExpr *name, MirValue view, MirValue *taken) {
  const MsRef *ref = ms_facts_ref(fn->facts, name->id);
  return ref != NULL && ms_facts_use(fn->facts, name->id) == MS_USE_MOVE && fn_closing_take(fn, ref, view, taken);
}
static inline MirValue fn_closing_indexed(LowerFn *fn, const MsExpr *index, MirValue list) { return fn_closing_expr(fn, index, list, LOWER_CLOSE_INDEXED); }
static inline bool fn_entry_read_parts(LowerFn *fn, const MsExpr *place, MsExpr **c, MsExpr **k) { return ms_own_entry_read_parts(fn->cx->program, fn->facts, place, c, k); }
static inline bool fn_probe_parts(const LowerFn *fn, const MsStmt *stmt, MsExpr **l, MsExpr **i) { return ms_own_probe_parts(fn->cx->program, fn->facts, stmt, l, i); }
static inline uint32_t fn_arg_move_mask(const MsCall *call, uint32_t from) {
  uint32_t m = 0;
  for (uint32_t i = from; i < call->arg_count && i < 32; i++) if ((call->args[i].flags & MS_PARAM_MOVE) != 0) m |= 1u << i;
  return m;
}
static inline MirValue lower_bytes_blob(LowerFn *fn, MsSpan bytes, MirTy ty) {
  ms_span_list_push(&fn->cx->module->blobs, bytes);
  return mir_b_emit0(&fn->b, MOP_Lit, mir_imm_int((int64_t)fn->cx->module->blobs.len - 1), ty);
}
static inline uint32_t *lower_mask_words(Lower *cx, uint32_t nfields, uint32_t *single, uint32_t *nwords) {
  *nwords = (nfields + 31u) / 32u;
  *single = 0;
  return *nwords <= 1 ? single : MS_ARENA_NEW_ARRAY(&cx->module->arena, uint32_t, *nwords);
}
static inline void lower_mask_set(uint32_t *words, uint32_t i) { words[i / 32u] |= UINT32_C(1) << (i % 32u); }
static inline void lower_ret_undef(MirBuilder *b, bool borrowed) {
  const MirValue u = b->func.ret != MIR_VOID ? mir_b_emit0(b, MOP_Undef, borrowed ? mir_imm_int(1) : mir_imm_none(), b->func.ret) : MIR_NONE;
  mir_b_ret(b, u);
}
static inline MirValue fn_emit0(LowerFn *fn, MirOp op, MirImm imm, MirTy ty) { return fn_emit(fn, op, NULL, 0, imm, ty); }
static inline MirValue fn_emit1(LowerFn *fn, MirOp op, MirValue a, MirImm imm, MirTy ty) { return fn_emit(fn, op, &a, 1, imm, ty); }
static inline MirValue fn_emit2(LowerFn *fn, MirOp op, MirValue a, MirValue b, MirImm imm, MirTy ty) { return fn_emit(fn, op, (const MirValue[2]){a, b}, 2, imm, ty); }
static inline MirValue fn_checked_emit2(LowerFn *fn, MirOp op, MirValue a, MirValue b, MirImm imm, MirTy ty) { return fn_checked_emit(fn, op, (const MirValue[2]){a, b}, 2, imm, ty); }
MirValue fn_seq_len(LowerFn *fn, MirValue seq);
MirValue fn_seq_addr(LowerFn *fn, MirValue seq, MirValue index, MirTy elem);
MirValue fn_build_list_new(LowerFn *fn, MirTy list_ty, MirTy elem, MirValue cap);
MirValue fn_build_list_lit(LowerFn *fn, MirTy list_ty, MirTy elem, const MirValue *items, uint32_t count);
static inline MirValue fn_clone(LowerFn *fn, MirValue v, MirTy ty) { return fn_emit1(fn, MOP_Clone, v, mir_imm_none(), ty); }
static inline MirValue fn_move_out(LowerFn *fn, MirValue v, MirTy ty) { return fn_emit1(fn, MOP_MoveOut, v, mir_imm_none(), ty); }
static inline MirValue fn_opt_some(LowerFn *fn, MirValue v, MirTy opt) { return fn_emit1(fn, MOP_AltNew, v, mir_imm_case(mir_b_opt_alt(&fn->b, opt), MIR_OPT_SOME), opt); }
static inline MirValue fn_take(LowerFn *fn, MirValue a, MirTy ty) { return fn_emit1(fn, MOP_Take, a, mir_imm_ty(ty), ty); }
static inline MirValue fn_load_or_take(LowerFn *fn, MirValue a, MirTy ty, bool owns) { return fn_emit1(fn, owns ? MOP_Take : MOP_Load, a, mir_imm_ty(ty), ty); }
static inline MsName fn_rt_name(LowerFn *fn, const char *text) { return mir_name(fn->cx->module, ms_span_of_text(text)); }
static inline MirValue fn_rt_cstr1(LowerFn *fn, const char *text, MirValue a, MirTy ret) { return fn_runtime_call(fn, fn_rt_name(fn, text), &a, 1, ret); }
static inline MirValue fn_rt_cstr2(LowerFn *fn, const char *text, MirValue a, MirValue b, MirTy ret) { return fn_runtime_call(fn, fn_rt_name(fn, text), (const MirValue[2]){a, b}, 2, ret); }
static inline MirValue fn_rt_cstr3(LowerFn *fn, const char *text, MirValue a, MirValue b, MirValue c, MirTy ret) { return fn_runtime_call(fn, fn_rt_name(fn, text), (const MirValue[3]){a, b, c}, 3, ret); }
static inline void fn_switch_to(LowerFn *fn, MirBlock blk) { mir_b_switch_to(&fn->b, blk); fn->terminated = false; }
static inline void fn_enter(LowerFn *fn, MirBlock blk) { mir_b_enter(&fn->b, blk); fn->terminated = false; }
/* The hole of a type: its zero, which drops as nothing. It stands where a value was moved out of storage. */
static inline MirValue fn_hole(LowerFn *fn, MirTy ty) { return mir_b_take(&fn->b, mir_b_slot(&fn->b, ty), ty); }
static inline void fn_own_if_drop(LowerFn *fn, MirValue v) { if (fn_val_drops(fn, v)) fn_own(fn, fn_scope(fn), v); }
static inline void fn_scope_finish(LowerFn *fn) { if (fn->terminated) fn->nopen--; else fn_scope_end(fn); }
static inline void fn_disown_if_drop(LowerFn *fn, MirValue v) { if (fn_val_drops(fn, v)) mir_b_disown(&fn->b, v); }
static inline LowerFn fn_begin_reserved(Lower *cx, const MirFunc *reserved) { return lower_fn_begin(cx, 0, reserved, MFK_NORMAL, 16, false); }
static inline uint32_t lower_b_finish(MirBuilder *b) { uint32_t id = MIR_NONE; return mir_b_finish(b, &id) ? id : MIR_NONE; }
static inline MirValue lower_b_thunk_begin(Lower *cx, MirBuilder *b, MsName name, MirTy ty, MirMode mode, MirTy ret) {
  mir_b_init(b, cx->module, name, &(const MirParam){ty, (uint8_t)mode}, 1, ret);
  b->func.linkage = ML_INTERNAL;
  MirValue arg = MIR_NONE;
  mir_b_params(b, &arg, 1);
  return arg;
}
static inline LowerPick lower_pick_begin(MirBuilder *b, MirValue cond, MirTy ty, MirMode mode) {
  const MirBlock then_blk = mir_b_new_block(b), alt_blk = mir_b_new_block(b), join_blk = mir_b_new_block(b);
  const MirValue result = mir_b_add_block_param(b, join_blk, ty, mode);
  mir_b_cond_enter(b, cond, then_blk, alt_blk);
  return (LowerPick){alt_blk, join_blk, result};
}
static inline void lower_pick_else(MirBuilder *b, const LowerPick *p, MirValue then_val) { mir_b_br(b, p->join, &then_val, 1); mir_b_switch_to(b, p->alt); }
static inline MirValue lower_pick_end(MirBuilder *b, const LowerPick *p, MirValue else_val) { mir_b_br(b, p->join, &else_val, 1); mir_b_enter(b, p->join); return p->result; }
/* A nullable view of the part at `addr`, where a null address means none. A boxed nullable is that address. */
static inline MirValue lower_opt_view_at(MirBuilder *b, MirValue addr, MirTy opt) {
  const MirTy elem = mir_ty_data(b->module, opt)->elem;
  if (mir_ty_opt_boxed(b->module, elem)) return mir_b_emit1(b, MOP_Conv, addr, mir_imm_none(), opt);
  const LowerPick pick = lower_pick_begin(b, mir_b_ptr_is_null(b, addr), opt, MM_BORROW);
  lower_pick_else(b, &pick, mir_b_opt_none(b, opt));
  return lower_pick_end(b, &pick, mir_b_opt_view(b, mir_b_load(b, addr, elem), opt));
}
/* A nullable view of the value a nullable borrow points at. */
static inline MirValue lower_opt_view_through(MirBuilder *b, MirValue held, MirTy opt) {
  const MirTy elem = mir_ty_data(b->module, opt)->elem, ref = mir_ty_data(b->module, mir_b_ty(b, held))->elem;
  const LowerPick pick = lower_pick_begin(b, mir_b_opt_is_some(b, held), opt, MM_BORROW);
  const MirValue addr = mir_b_emit1(b, MOP_Conv, mir_b_opt_get(b, held, ref), mir_imm_none(), MIR_PTR);
  lower_pick_else(b, &pick, mir_ty_opt_boxed(b->module, elem) ? mir_b_emit1(b, MOP_Conv, addr, mir_imm_none(), opt)
                                                               : mir_b_opt_view(b, mir_b_load(b, addr, elem), opt));
  return lower_pick_end(b, &pick, mir_b_opt_none(b, opt));
}
static inline MirBlock lower_branch_fail(MirBuilder *b, MirValue cond, bool fail_when_true, bool cold) {
  const MirBlock fail = mir_b_new_block(b), pass = mir_b_new_block(b);
  mir_b_cond_seal(b, cond, fail_when_true ? fail : pass, fail_when_true ? pass : fail);
  if (cold) b->func.blocks.ptr[fail].cold = true;
  mir_b_switch_to(b, fail);
  return pass;
}

#endif
