// Shared type-checker state, type interning, and leaf HIR emitters.
import (
	HIR_NONE,
	HK_BLOCK,
	HK_CALL,
	HK_CLOSURE,
	HK_CMP_EQ,
	HK_CMP_GE,
	HK_CMP_GT,
	HK_CMP_LT,
	HK_ENUM_FIELD,
	HK_ENUM_INIT,
	HK_ENUM_TAG,
	HK_EXPR_STMT,
	HK_FIELD_GET,
	HK_FLOAT_LIT,
	HK_IF,
	HK_IFACE_BOX,
	HK_INLINE_SCOPE,
	HK_INT_LIT,
	HK_IS_NOT_NULL,
	HK_LIST_GET,
	HK_LIST_LEN,
	HK_LIST_LIT,
	HK_LOCAL_ADDR,
	HK_LOCAL_DEF,
	HK_LOCAL_GET,
	HK_LOCAL_SET,
	HK_MAP_GET,
	HK_MAP_KEYS,
	HK_MAP_NEW,
	HK_MATCH,
	HK_NOT,
	HK_NULL,
	HK_NULLABLE_OR,
	HK_NULLABLE_UNWRAP,
	HK_NULLABLE_WRAP,
	HK_PROMISE_WAIT,
	HK_RES_ERR,
	HK_RES_IS_OK,
	HK_RES_OK,
	HK_RES_UNWRAP_OK,
	HK_RETURN,
	HK_STRUCT_INIT,
	HK_STR_LIT,
	HK_SUB_CHECKED,
	HK_TRY,
	HK_WHILE,
	HirFunc,
	HirInlineScope,
	HirModule,
	HirStruct,
	PURITY_EFFECTFUL,
	PURITY_TOTAL,
	UnwindClose,
	hir_module_new from "./hir.ms",
	StdExportIndex, std_export_index_new from "./std_exports.ms",
	type_show from "./type_show.ms",
	TY_BOOL,
	TY_ENUM_BASE,
	TY_ERROR,
	TY_FN_BASE,
	TY_INT,
	TY_LIST_BASE,
	TY_MAP_BASE,
	TY_NEVER,
	TY_PROMISE_BASE,
	TY_RESULT_BASE,
	TY_STRING,
	TY_STRUCT_BASE,
	TY_UINT8,
	TY_VOID,
	enum_idx,
	fn_ty_idx,
	is_enum_ty,
	is_fn_ty,
	is_list_ty,
	is_map_ty,
	is_nullable_ty,
	is_promise_ty,
	is_result_ty,
	is_set_ty,
	is_struct_ty,
	list_idx,
	make_nullable_ty,
	map_idx,
	nullable_inner,
	promise_idx,
	resolve_primitive_type,
	result_idx,
	struct_idx,
	type_display from "./types.ms",
	native_sigs from "@natives/native_sigs.ms",
	AST_NONE, Ast, NK_STR_LIT from "@syntax/ast.ms",
	Diagnostic, Span, span_none from "@syntax/span.ms",
)

export type MethodDeclRef {
	mod_id Int
	decl UInt32
}

export type ConstDeclRef {
	mod_id Int
	expr_node, ty_node UInt32
}

// The names one module sees: its own declarations and what it imports, under the names
// it uses. Built once per module and never copied; the checker reads the scope of the
// module it is in (`Checker.scope_mod`).
export type ModuleScope {
	fns Map[String, UInt32] = Map[String, UInt32]()
	structs Map[String, UInt32] = Map[String, UInt32]()
	enums Map[String, UInt32] = Map[String, UInt32]()
	consts Map[String, Int] = Map[String, Int]()
	const_types Map[String, UInt32] = Map[String, UInt32]()
	const_exprs Map[String, ConstDeclRef] = Map[String, ConstDeclRef]()
	// Alias ids (into `Checker.aliases`) by name.
	aliases Map[String, UInt32] = Map[String, UInt32]()
}

// A type alias, `type Name[Params] = Target`. Its target resolves on first use, in its
// own module's scope (`check_alias.ms`), so declaration order does not matter.
export type AliasInfo {
	name String
	mod_id Int
	decl UInt32
	params List[String]
	resolving, resolved Bool
	// The target of an alias with no parameters, once resolved.
	ty UInt32 = TY_ERROR
}

export type Checker {
	hir HirModule
	// One scope per module (a single file is module 0), and the module being checked.
	scopes List[ModuleScope]
	scope_mod Int
	locals Map[String, UInt32]
	local_names List[String]
	local_types List[UInt32]
	local_mut List[Bool]
	current_ret UInt32
	current_purity UInt8
	loop_depth Int
	local_temp List[Bool] = []
	local_is_ptr List[Bool] = []
	narrowed Map[String, UInt32] = Map[String, UInt32]()
	pending_funcs List[UInt32] = []
	// Pairs of (concrete_ty, iface_sid) boxed by HK_IFACE_BOX for built-in vtable
	// method synthesis.
	pending_iface_boxes List[UInt32] = []
	// The function of `@std/core` that builds the `Error` of a failed native status
	// (`-2` before it is looked up, `-1` when core is not loaded).
	status_error_fid Int = -2
	// The `@domain` of each native that has one, read from the native table on first
	// use.
	native_domains Map[String, String] = Map[String, String]()
	iface_types Map[UInt32, Bool] = Map[UInt32, Bool]()
	type_subst Map[String, UInt32] = Map[String, UInt32]()
	mod_asts List[Ast] = []
	aliases List[AliasInfo] = []
	// Records and interfaces whose generic applications never end (`check_finite.ms`):
	// they are not instantiated.
	unbounded_structs Set[UInt32] = Set[UInt32]()
	// The function whose body is being checked, for `caller_frame()` defaults.
	current_fn String = ""
	struct_decl_nodes List[UInt32] = []
	struct_mod_ids List[Int] = []
	struct_method_decls List[List[MethodDeclRef]] = []
	method_fns Map[String, UInt32] = Map[String, UInt32]()
	ambiguous_methods Set[String] = Set[String]()
	body_nodes List[UInt32] = []
	// The directory file names in reports are relative to (empty: the file name alone).
	source_root String = ""
	body_mod_ids List[Int] = []
	fn_decl_nodes List[UInt32] = []
	fn_substs List[Map[String, UInt32]] = []
	mono_structs Map[String, UInt32] = Map[String, UInt32]()
	// A declared enum's AST node and module, by enum id; its instances by `base__args`.
	enum_decl_nodes Map[UInt32, UInt32] = Map[UInt32, UInt32]()
	enum_mod_ids Map[UInt32, Int] = Map[UInt32, Int]()
	mono_enums Map[String, UInt32] = Map[String, UInt32]()
	// The enum instance a case written as `Opt.Has(..)` is checked against, set by the
	// caller.
	expected_enum UInt32 = TY_ERROR
	// Cases written with no type arguments that nothing had fixed when they were built.
	unfixed_cases List[UInt32] = []
	// The runtime natives by name, read from the signature table on first use.
	native_names Map[String, Bool] = Map[String, Bool]()
	native_borrows Map[String, Bool] = Map[String, Bool]()
	mono_funcs Map[String, UInt32] = Map[String, UInt32]()
	scope_locals List[List[UInt32]] = []
	move_params List[UInt32] = []
	// Written bindings that may go unread: the local's declaring site, and what reads
	// there saw.
	local_sites List[String] = []
	// The block nesting each local was declared at (parameters and the body's own
	// statements share one).
	local_depths List[Int] = []
	binding_sites List[Span] = []
	binding_names List[String] = []
	site_reads Map[String, UInt8] = Map[String, UInt8]()
	feeding List[String] = []
	writebacks List[UInt32] = []
	writeback_loops List[Int] = []
	moved_locals Map[UInt32, Bool] = Map[UInt32, Bool]()
	// `alias := total`: an immutable local copy of a named function keeps the function's defaults, so calls
	// through it resolve to the function. Keyed by the function being checked and the
	// local's id.
	known_callees Map[String, UInt32] = Map[String, UInt32]()
	active_defaults Set[String] = Set[String]()
	closure_funcs Map[String, UInt32] = Map[String, UInt32]()
	bound_self_local Map[UInt32, UInt32] = Map[UInt32, UInt32]()
	result_index Map[String, UInt32] = Map[String, UInt32]()
	inferring_ret Bool = false
	// Inside the expression of an f-text interpolation, whose nodes number within their
	// own tree, so they cannot be recorded by the module tree's node ids.
	in_interpolation Bool = false
	// Returned results of a lambda whose type is only partly known (`error(e)` knows
	// its error type, `ok(v)` its value type): they are completed from one another.
	partial_rets List[UInt32] = []
	// Inside a lambda body: its result is not the enclosing function's.
	in_lambda Bool = false
	// Whether the lambda currently being checked escapes its call/statement (e.g.
	// passed to a `move` param, a `Promise`-returning call, a struct init, or
	// `return`).
	escaping_lambda Bool = false
	// The statement being checked follows a bare `void`, which drops its value on
	// purpose.
	after_void Bool = false
	// The text of each module that is not the standard library, for messages that quote
	// it.
	sources List[String] = []
	// The function whose body is being checked (index into `hir.funcs`), -1 outside
	// one; the instance each generic instance was first asked for from; where the call
	// that asks is.
	active_fn Int = -1
	mono_parent Map[UInt32, UInt32] = Map[UInt32, UInt32]()
	call_span Span = span_none()
	// Locals holding a function literal with parameter defaults: a call may leave those
	// out.
	lenient_calls Map[String, Bool] = Map[String, Bool]()
	// The block of the function body being checked: its last call is a statement, while
	// the last call of any other block may be the value of an `if` or `match`.
	body_block UInt32 = 0
	value_tail, keep_tail Bool = false
	// A bench body's last statement keeps its value, which goes to `bench_sink` (the
	// generic `keep` of `@std/test/bench.ms`) so the work that computed it stays in the
	// program.
	// `bench_last` maps each bench function to that statement; `bench_stmt` is the one
	// of the body being checked, 0 outside a bench.
	bench_last Map[Int, UInt32] = Map[Int, UInt32]()
	bench_stmt, bench_sink UInt32 = 0
	stdlib_sources Map[String, String] = Map[String, String]()
	// The bound a standard-library method puts on its receiver's element, by
	// `Head.method` (`List.max` is `Comparable`); read once from the declarations.
	member_bounds Map[String, String] = Map[String, String]()
	member_bounds_read Bool = false
	member_params Map[String, String] = Map[String, String]()
	member_params_read Bool = false
	type_sets Map[String, List[String]] = Map[String, List[String]]()
	std_exports StdExportIndex = std_export_index_new()
	intrinsic_type_ids Map[String, UInt32] = Map[String, UInt32]()
	// Root AST call allowed to be
	// pointer_to/const_pointer_to/bytes_ptr/list_ptr/pointer in current extern arg.
	c_ptr_arg UInt32 = AST_NONE
	// Module index of `@std/c.ms`, or -1 when not loaded.
	c_mod_id Int = -1
	// True when the target's C `char` is unsigned (Linux arm64).
	c_char_unsigned Bool = false
	// True while resolving fields of an `extern type` (allows `[N]T`).
	allow_c_array Bool = false
	// `name :=` of each immutable local, for the fix on an assignment to it.
	let_fix_spans Map[UInt32, Span] = Map[UInt32, Span]()
	// The constants whose values are being checked, so a cycle is not followed.
	const_active Map[String, Bool] = Map[String, Bool]()
	// Declared bound names for each synthetic bounded type variable (`[T Hashable]`).
	bounded_var_declared_bounds Map[UInt32, List[String]] = Map[UInt32, List[String]]()
	// Span of the enclosing lambda and captured outer params already reported on it.
	lambda_span Span = span_none()
	lambda_param_reported Set[Int] = Set[Int]()
	// Explicit binding spans for match pattern locals.
	local_spans Map[UInt32, Span] = Map[UInt32, Span]()
}

export fn checker_new() Checker => Checker(
	hir_module_new(), [ModuleScope()], 0, Map[String, UInt32](), [], [], [], TY_VOID,
	PURITY_TOTAL, 0
)

fn var Checker.intern_list_ty(elem UInt32) UInt32 {
	for i in 0..self.hir.list_elems.length().to_int_wrapping() {
		if self.hir.list_elems[i] == elem {
			return TY_LIST_BASE + (i.to_uint32() or 0)
		}
	}

	idx := self.hir.list_elems.length().to_uint32() or 0
	self.hir.list_elems.append(elem)
	return TY_LIST_BASE + idx
}

fn Checker.list_elem(lty UInt32) UInt32 => self.hir.list_elems[list_idx(lty)]

fn var Checker.intern_map_ty(key, val UInt32) UInt32 {
	for i in 0..self.hir.map_keys.length().to_int_wrapping() {
		if self.hir.map_keys[i] == key and self.hir.map_vals[i] == val {
			return TY_MAP_BASE + (i.to_uint32() or 0)
		}
	}

	idx := self.hir.map_keys.length().to_uint32() or 0
	self.hir.map_keys.append(key)
	self.hir.map_vals.append(val)
	return TY_MAP_BASE + idx
}

fn Checker.map_key(mty UInt32) UInt32 => self.hir.map_keys[map_idx(mty)]

fn Checker.map_val(mty UInt32) UInt32 => self.hir.map_vals[map_idx(mty)]

// Whether `ty` stands for a type parameter nothing bounds (`T` in `fn f[T]`): an
// interface of its own with no declaration and no members.
fn Checker.is_free_type_variable(ty UInt32) Bool {
	if not is_struct_ty(ty) { return false }

	sid := struct_idx(ty)
	return (
		sid >= 0 and sid < self.hir.structs.length().to_int_wrapping()
		and self.hir.structs[sid].unbounded
	)
}

fn var Checker.intern_promise_ty(inner UInt32) UInt32 {
	for i in 0..self.hir.promise_inners.length().to_int_wrapping() {
		if self.hir.promise_inners[i] == inner {
			return TY_PROMISE_BASE + (i.to_uint32() or 0)
		}
	}

	idx := self.hir.promise_inners.length().to_uint32() or 0
	self.hir.promise_inners.append(inner)
	return TY_PROMISE_BASE + idx
}

fn Checker.promise_inner(pty UInt32) UInt32 => self.hir.promise_inners[promise_idx(pty)]

fn var Checker.intern_fn_ty_full(
	params &List[UInt32], pvars &List[Bool], pmodes &List[UInt32], ret UInt32,
	ret_borrow Bool = false
) UInt32 {
	for i in 0..self.hir.fn_sig_rets.length().to_int_wrapping() {
		if self.hir.fn_sig_rets[i] != ret { continue }

		rb_old := (
			i < self.hir.fn_sig_ret_borrows.length().to_int_wrapping()
			and self.hir.fn_sig_ret_borrows[i]
		)
		if rb_old != ret_borrow { continue }

		ps := self.hir.fn_sig_params[i]
		pvs := self.hir.fn_sig_param_vars[i]
		pms := self.hir.fn_sig_param_modes[i]
		if ps.length() != params.length() { continue }

		var same = true

		for k in 0..ps.length().to_int_wrapping() {
			pv_old := k < pvs.length().to_int_wrapping() and pvs[k]
			pv_new := k < pvars.length().to_int_wrapping() and pvars[k]
			pm_old := if k < pms.length().to_int_wrapping() { pms[k] } else { 0 }
			pm_new := if k < pmodes.length().to_int_wrapping() { pmodes[k] } else { 0 }
			if ps[k] != params[k] or pv_old != pv_new or pm_old != pm_new {
				same = false
			}
		}

		if same { return TY_FN_BASE + (i.to_uint32() or 0) }
	}

	idx := self.hir.fn_sig_rets.length().to_uint32() or 0
	self.hir.fn_sig_params.append(params.clone())
	self.hir.fn_sig_param_vars.append(pvars.clone())
	self.hir.fn_sig_param_modes.append(pmodes.clone())
	self.hir.fn_sig_rets.append(ret)
	self.hir.fn_sig_ret_borrows.append(ret_borrow)
	return TY_FN_BASE + idx
}

fn var Checker.intern_fn_ty_vars(
	params &List[UInt32], pvars &List[Bool], ret UInt32
) UInt32 {
	return self.intern_fn_ty_full(params, pvars, [], ret)
}

fn var Checker.intern_fn_ty(params &List[UInt32], ret UInt32) UInt32 {
	return self.intern_fn_ty_full(params, [], [], ret)
}

// The record a failed native answers (`status`, and the text it `said`); the runtime
// call of an extern that returns `T!` is typed `Result[T, NativeFailure]`.
fn var Checker.native_failure_ty() UInt32 {
	if self.hir.native_failure_ty != 0 { return self.hir.native_failure_ty }

	sid := self.hir.structs.length().to_uint32() or 0
	self.hir.structs.append(
		HirStruct(
			sid, "NativeFailure", ["status", "said"], [TY_UINT8, TY_STRING]
		)
	)
	self.struct_decl_nodes.append(AST_NONE)
	self.struct_mod_ids.append(-1)
	self.struct_method_decls.append([])
	self.hir.native_failure_ty = TY_STRUCT_BASE + sid
	return self.hir.native_failure_ty
}

// A call of the extern `fid` that returns `T!` reaches the function that builds its
// `Error` from the failure, and gives the runtime call its own result type.
fn var Checker.note_status_call(fid UInt32) Void {
	callee := self.hir.funcs[fid.to_int()].clone()
	if not callee.is_extern or not is_result_ty(callee.ret_type) { return }
	if self.result_err(callee.ret_type) != self.hir.error_struct_ty { return }

	if self.status_error_fid == -2 {
		self.status_error_fid = -1
		for i in 0..self.hir.funcs.length().to_int_wrapping() {
			if self.hir.funcs[i].name.ends_with("__msstd_status_error") {
				self.status_error_fid = i
			}
		}
	}

	if self.status_error_fid < 0 { return }

	self.pending_funcs.append(self.status_error_fid.to_uint32() or 0)
	self.hir.status_error_fn = self.status_error_fid
	if self.native_domains.is_empty() {
		for sig in native_sigs() {
			if not sig.domain.is_empty() {
				self.native_domains[sig.name.clone()] = sig.domain.clone()
			}
		}
	}

	domain := self.native_domains.get(callee.name.split("__M")[0].clone())
	if domain != null { self.hir.funcs[fid.to_int()].status_domain = domain.clone() }
	self.hir.funcs[fid.to_int()].raw_ret_type = self.intern_result_ty(
		self.result_ok(callee.ret_type), self.native_failure_ty()
	)
}

// Whether the runtime has a native called `name`.
fn var Checker.has_native(name &String) Bool {
	if self.native_names.is_empty() {
		for sig in native_sigs() {
			self.native_names[sig.name.clone()] = true
			if sig.borrows { self.native_borrows[sig.name.clone()] = true }
		}
	}

	return self.native_names.contains(name)
}

// Whether the runtime native `name` returns a value borrowing from its argument.
fn var Checker.is_native_borrows(name &String) Bool {
	void self.has_native(name)
	return self.native_borrows.contains(name)
}

// The function of the runtime symbol `sym`, made on first use: no source declares it,
// and its span is the first use.
fn var Checker.runtime_fn(
	sym &String, ptypes &List[UInt32], rty UInt32, span Span
) UInt32 {
	existing := self.fn_id(sym)
	var key = sym.clone()

	if existing != null {
		ef := self.hir.funcs[existing.to_int()]
		if ef.param_types == ptypes and ef.ret_type == rty { return existing }

		parts := ptypes.map(t => t.to_string()).join("_")
		key = f"{sym}__M{parts}_{rty}"

		again := self.method_fns.get(key)
		if again != null { return again }
	}

	fid := self.hir.funcs.length().to_uint32() or 0
	pnames := (0..ptypes.length().to_int_wrapping()).map(k => f"p{k}")
	pvars := ptypes.map(_t => false)
	pdefs := ptypes.map(_t => HIR_NONE)
	borrows := self.is_native_borrows(sym)
	self.method_fns[key.clone()] = fid
	self.body_nodes.append(AST_NONE)
	self.body_mod_ids.append(0)
	self.fn_decl_nodes.append(AST_NONE)
	self.fn_substs.append(Map[String, UInt32]())
	self.hir.funcs.append(HirFunc(
		id: fid, name: key, exported: false, is_extern: true, purity: PURITY_EFFECTFUL,
		param_names: pnames, param_types: ptypes.clone(), ret_type: rty,
		local_names: [], local_types: [], local_mut: [], body: HIR_NONE, span: span,
		param_is_var: pvars, param_defaults: pdefs, ret_borrow: borrows, synthetic: true
	))
	return fid
}

fn var Checker.extern_runtime_call(
	sym &String, ptypes &List[UInt32], rty UInt32, args &List[UInt32], span Span
) UInt32 {
	fid := self.runtime_fn(sym, ptypes, rty, span.clone())
	self.bump_purity(PURITY_EFFECTFUL)

	ex := self.hir.push_extra(args.length().to_uint32() or 0)
	for a in args { void self.hir.push_extra(a) }
	self.note_status_call(fid)
	return self.hir.add_node(HK_CALL, rty, fid, ex, span)
}

// A call that panics with `message`: the runtime's panic never returns.
fn var Checker.panic_call(message UInt32, span Span) UInt32 {
	call := self.extern_runtime_call(
		"msrt_panic", [TY_STRING], TY_VOID, [message], span
	)
	self.hir.funcs[self.hir.lhs(call).to_int()].diverges = true
	return call
}

// Returns the file index for a stdlib display path (e.g. `@std/core.ms`),
// interning it into `hir.source_files` if not already loaded.
fn var Checker.stdlib_file_id(display_path &String) UInt32 {
	for i in 0..self.hir.source_files.length().to_int_wrapping() {
		if self.hir.source_files[i] == display_path {
			return i.to_uint32() or 0
		}
	}

	idx := self.hir.source_files.length().to_uint32() or 0
	self.hir.source_files.append(display_path.clone())
	self.hir.source_line_starts.append([0])
	return idx
}

// Wraps `inner` in an inline fault-trace scope so faults inside it report
// `name` in `file`, called from `call`.
fn var Checker.wrap_inline_scope(
	name &String, file UInt32, call Span, inner UInt32
) UInt32 {
	if inner == HIR_NONE { return inner }

	idx := self.hir.inline_scopes.length().to_uint32() or 0
	self.hir.inline_scopes.append(HirInlineScope(name.clone(), file, call.clone()))
	return self.hir.add_node(HK_INLINE_SCOPE, self.hir.ty(inner), idx, inner, call)
}

fn var Checker.resource_close_fn(ty UInt32) UInt32? {
	if not is_struct_ty(ty) { return null }

	st := self.hir.structs[struct_idx(ty)]
	if st.is_iface { return null }

	cfid := self.fn_id(f"{st.name}__close")
	if cfid == null { return null }

	// Only a close that takes its value (`fn move T.close()`) ends a resource: another
	// `close` is an ordinary method, like `Network.close`, which closes what the network
	// opened.
	modes := self.hir.funcs[cfid.to_int()].param_modes
	if modes.is_empty() or modes[0] != 1 { return null }

	self.pending_funcs.append(cfid)
	return cfid
}

fn var Checker.needs_close(ty UInt32, depth Int = 0) Bool {
	if depth >= 8 { return false }

	if is_struct_ty(ty) {
		if self.resource_close_fn(ty) != null { return true }

		sid := struct_idx(ty)
		if self.hir.structs[sid].is_iface { return false }

		fc := self.hir.structs[sid].field_types.length()

		for fi in 0..fc {
			if (
				fi < self.hir.structs[sid].field_is_ptr.length()
				and self.hir.structs[sid].field_is_ptr[fi]
			) {
				continue
			}
			if (
				fi < self.hir.structs[sid].field_borrows.length()
				and self.hir.structs[sid].field_borrows[fi]
			) {
				continue
			}

			ft := self.hir.structs[sid].field_types[fi]
			if self.needs_close(ft, depth + 1) { return true }
		}

		return false
	}

	if is_nullable_ty(ty) {
		return self.needs_close(nullable_inner(ty), depth + 1)
	}
	if is_list_ty(ty) {
		return self.needs_close(self.list_elem(ty), depth + 1)
	}
	if is_map_ty(ty) {
		return self.needs_close(self.map_val(ty), depth + 1)
	}
	if is_result_ty(ty) {
		return self.needs_close(self.result_ok(ty), depth + 1)
	}

	if is_enum_ty(ty) {
		en := self.hir.enums[enum_idx(ty)].clone()
		for cfts in en.case_field_types {
			for ft in cfts {
				if self.needs_close(ft, depth + 1) { return true }
			}
		}
		return false
	}

	return false
}

fn var Checker.emit_close_for_val(
	val_h, ty, local_lid UInt32, has_local Bool, span Span, depth Int = 0,
	fault_on_err Bool = true
) UInt32 {
	if depth >= 8 or not self.needs_close(ty, depth) { return HIR_NONE }

	var lid = local_lid
	var pre = List[UInt32]()

	if not has_local {
		tag_n := self.hir.tags.length()
		lid = self.declare_temp(f"__cl_{tag_n}", ty, true)
		self.moved_locals[lid] = true
		pre.append(self.hir.add_node(HK_LOCAL_DEF, TY_VOID, lid, val_h, span.clone()))
	}

	if is_struct_ty(ty) {
		cfid := self.resource_close_fn(ty)

		if cfid != null {
			cf := self.hir.funcs[cfid.to_int()].clone()

			if cf.param_types.length() == 1 {
				recv := if not cf.param_is_var.is_empty() and cf.param_is_var[0] {
					self.hir.add_node(HK_LOCAL_ADDR, ty, lid, 0, span.clone())
				} else {
					self.hir.add_node(HK_LOCAL_GET, ty, lid, 0, span.clone())
				}
				ex := self.hir.push_extra(1)
				void self.hir.push_extra(recv)
				self.pending_funcs.append(cfid)

				call_h := self.hir.add_node(
					HK_CALL, cf.ret_type, cfid, ex, span.clone()
				)

				if (
					fault_on_err and is_result_ty(cf.ret_type)
					and not is_result_ty(self.current_ret)
				) {
					tag_r := self.hir.tags.length()
					r_id := self.declare_compiler(f"__clr_{tag_r}", cf.ret_type, false)
					pre.append(self.hir.add_node(
						HK_LOCAL_DEF, TY_VOID, r_id, call_h, span.clone()
					))

					g_r := self.hir.add_node(
						HK_LOCAL_GET, cf.ret_type, r_id, 0, span.clone()
					)
					is_ok := self.hir.add_node(
						HK_RES_IS_OK, TY_BOOL, g_r, 0, span.clone()
					)
					is_err := self.hir.add_node(HK_NOT, TY_BOOL, is_ok, 0, span.clone())
					msg := self.emit_str_lit(
						"a resource could not be closed: its close returned an error",
						span.clone()
					)
					panic_h := self.panic_call(msg, span.clone())
					pex := self.hir.push_extra(panic_h)
					void self.hir.push_extra(HIR_NONE)
					pre.append(
						self.hir.add_node(
							HK_IF, TY_VOID, is_err, pex, span.clone()
						)
					)
				} else {
					if cf.ret_type != TY_VOID {
						self.hir.close_temps.add(call_h)
					}
					pre.append(self.hir.add_node(
						HK_EXPR_STMT, TY_VOID, call_h, 0, span.clone()
					))
				}

				if pre.length() == 1 { return pre[0] }

				return self.emit_block_expr(TY_VOID, pre, span)
			}
		}

		sid := struct_idx(ty)
		var fi = self.hir.structs[sid].field_types.length().to_int_wrapping() - 1

		while fi >= 0 {
			if (
				fi < self.hir.structs[sid].field_is_ptr.length().to_int_wrapping()
				and self.hir.structs[sid].field_is_ptr[fi]
			) {
				fi -= 1
				continue
			}

			if (
				fi < self.hir.structs[sid].field_borrows.length().to_int_wrapping()
				and self.hir.structs[sid].field_borrows[fi]
			) {
				fi -= 1
				continue
			}

			fty := self.hir.structs[sid].field_types[fi]

			if self.needs_close(fty, depth + 1) {
				g_s := self.hir.add_node(HK_LOCAL_GET, ty, lid, 0, span.clone())
				fval := self.hir.add_node(
					HK_FIELD_GET, fty, g_s, fi.to_uint32() or 0, span.clone()
				)
				fc := self.emit_close_for_val(
					fval, fty, 0, false, span.clone(), depth + 1, fault_on_err
				)
				if fc != HIR_NONE { pre.append(fc) }
			}

			fi -= 1
		}

		if pre.is_empty() { return HIR_NONE }
		if pre.length() == 1 { return pre[0] }

		return self.emit_block_expr(TY_VOID, pre, span)
	}

	if is_nullable_ty(ty) {
		inner := nullable_inner(ty)
		g0 := self.hir.add_node(HK_LOCAL_GET, ty, lid, 0, span.clone())
		has_v := self.hir.add_node(HK_IS_NOT_NULL, TY_BOOL, g0, 0, span.clone())
		g1 := self.hir.add_node(HK_LOCAL_GET, ty, lid, 0, span.clone())
		unw := self.hir.add_node(HK_NULLABLE_UNWRAP, inner, g1, 0, span.clone())
		cl_in := self.emit_close_for_val(
			unw, inner, 0, false, span.clone(), depth + 1, fault_on_err
		)
		if cl_in == HIR_NONE { return HIR_NONE }

		t_blk := self.emit_block_expr(TY_VOID, [cl_in], span.clone())
		ie := self.hir.push_extra(t_blk)
		void self.hir.push_extra(HIR_NONE)
		pre.append(self.hir.add_node(HK_IF, TY_VOID, has_v, ie, span.clone()))
		if pre.length() == 1 { return pre[0] }

		return self.emit_block_expr(TY_VOID, pre, span)
	}

	if is_list_ty(ty) {
		ety := self.list_elem(ty)
		tag_n := self.hir.tags.length()
		idx_id := self.declare_temp(f"__cli_{tag_n}", TY_INT, true)
		self.moved_locals[idx_id] = true

		g_l0 := self.hir.add_node(HK_LOCAL_GET, ty, lid, 0, span.clone())
		ln := self.hir.add_node(HK_LIST_LEN, TY_INT, g_l0, 0, span.clone())
		one0 := self.emit_int_lit(TY_INT, 1, span.clone())
		start_i := self.hir.add_node(HK_SUB_CHECKED, TY_INT, ln, one0, span.clone())
		pre.append(
			self.hir.add_node(
				HK_LOCAL_DEF, TY_VOID, idx_id, start_i, span.clone()
			)
		)

		g_i0 := self.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
		z0 := self.emit_int_lit(TY_INT, 0, span.clone())
		cond := self.hir.add_node(HK_CMP_GE, TY_BOOL, g_i0, z0, span.clone())
		g_l1 := self.hir.add_node(HK_LOCAL_GET, ty, lid, 0, span.clone())
		g_i1 := self.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
		el := self.hir.add_node(HK_LIST_GET, ety, g_l1, g_i1, span.clone())
		cl_el := self.emit_close_for_val(
			el, ety, 0, false, span.clone(), depth + 1, fault_on_err
		)
		g_i2 := self.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
		one1 := self.emit_int_lit(TY_INT, 1, span.clone())
		dec := self.hir.add_node(HK_SUB_CHECKED, TY_INT, g_i2, one1, span.clone())
		s_i := self.hir.add_node(HK_LOCAL_SET, TY_VOID, idx_id, dec, span.clone())
		wb := self.emit_block_expr(TY_VOID, [cl_el, s_i], span.clone())
		pre.append(self.hir.add_node(HK_WHILE, TY_VOID, cond, wb, span.clone()))
		return self.emit_block_expr(TY_VOID, pre, span)
	}

	if is_map_ty(ty) {
		kt := self.map_key(ty)
		vt := self.map_val(ty)
		klty := self.intern_list_ty(kt)
		void self.intern_list_ty(vt)

		tag_n := self.hir.tags.length()
		ks_id := self.declare_temp(f"__cmk_{tag_n}", klty, false)
		idx_id := self.declare_temp(f"__cmi_{tag_n}", TY_INT, true)
		self.moved_locals[ks_id] = true
		self.moved_locals[idx_id] = true

		g_m0 := self.hir.add_node(HK_LOCAL_GET, ty, lid, 0, span.clone())
		kh := self.hir.add_node(HK_MAP_KEYS, klty, g_m0, 0, span.clone())
		pre.append(self.hir.add_node(HK_LOCAL_DEF, TY_VOID, ks_id, kh, span.clone()))

		g_k0 := self.hir.add_node(HK_LOCAL_GET, klty, ks_id, 0, span.clone())
		ln := self.hir.add_node(HK_LIST_LEN, TY_INT, g_k0, 0, span.clone())
		one0 := self.emit_int_lit(TY_INT, 1, span.clone())
		start_i := self.hir.add_node(HK_SUB_CHECKED, TY_INT, ln, one0, span.clone())
		pre.append(
			self.hir.add_node(
				HK_LOCAL_DEF, TY_VOID, idx_id, start_i, span.clone()
			)
		)

		g_i0 := self.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
		z0 := self.emit_int_lit(TY_INT, 0, span.clone())
		cond := self.hir.add_node(HK_CMP_GE, TY_BOOL, g_i0, z0, span.clone())
		g_k1 := self.hir.add_node(HK_LOCAL_GET, klty, ks_id, 0, span.clone())
		g_i1 := self.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
		kv := self.hir.add_node(HK_LIST_GET, kt, g_k1, g_i1, span.clone())
		g_m1 := self.hir.add_node(HK_LOCAL_GET, ty, lid, 0, span.clone())
		gv := self.hir.add_node(
			HK_MAP_GET, make_nullable_ty(vt), g_m1, kv, span.clone()
		)
		direct_move_close := is_struct_ty(vt) and self.resource_close_fn(vt) != null
		var wb_stmts = List[UInt32]()
		var gv_drop_id UInt32? = null
		var vv = HIR_NONE

		if direct_move_close {
			vv = if is_nullable_ty(vt) {
				gv
			} else {
				self.hir.add_node(HK_NULLABLE_UNWRAP, vt, gv, 0, span.clone())
			}
		} else {
			gv_id := self.declare_temp(f"__cmv_{tag_n}", make_nullable_ty(vt), false)
			self.moved_locals[gv_id] = true
			wb_stmts.append(
				self.hir.add_node(
					HK_LOCAL_DEF, TY_VOID, gv_id, gv, span.clone()
				)
			)

			gv_get := self.hir.add_node(
				HK_LOCAL_GET, make_nullable_ty(vt), gv_id, 0, span.clone()
			)
			vv = if is_nullable_ty(vt) {
				gv_get
			} else {
				self.hir.add_node(HK_NULLABLE_UNWRAP, vt, gv_get, 0, span.clone())
			}
			gv_drop_id = gv_id
		}

		cl_v := self.emit_close_for_val(
			vv, vt, 0, false, span.clone(), depth + 1, fault_on_err
		)
		g_i2 := self.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
		one := self.emit_int_lit(TY_INT, 1, span.clone())
		dec := self.hir.add_node(HK_SUB_CHECKED, TY_INT, g_i2, one, span.clone())
		s_i := self.hir.add_node(HK_LOCAL_SET, TY_VOID, idx_id, dec, span.clone())
		wb_stmts.append(cl_v)
		wb_stmts.append(s_i)

		wb := self.emit_block_expr(TY_VOID, wb_stmts, span.clone())
		if gv_drop_id != null {
			self.hir.close_drops[wb] = [gv_drop_id or 0]
		}
		pre.append(self.hir.add_node(HK_WHILE, TY_VOID, cond, wb, span.clone()))

		blk := self.emit_block_expr(TY_VOID, pre, span)
		self.hir.close_drops[blk] = [ks_id]
		return blk
	}

	if is_result_ty(ty) {
		ok_ty := self.result_ok(ty)
		g0 := self.hir.add_node(HK_LOCAL_GET, ty, lid, 0, span.clone())
		is_ok := self.hir.add_node(HK_RES_IS_OK, TY_BOOL, g0, 0, span.clone())
		var ok_cl = HIR_NONE

		if self.needs_close(ok_ty, depth + 1) {
			g1 := self.hir.add_node(HK_LOCAL_GET, ty, lid, 0, span.clone())
			uok := self.hir.add_node(HK_RES_UNWRAP_OK, ok_ty, g1, 0, span.clone())
			c := self.emit_close_for_val(
				uok, ok_ty, 0, false, span.clone(), depth + 1, fault_on_err
			)
			if c != HIR_NONE {
				ok_cl = self.emit_block_expr(TY_VOID, [c], span.clone())
			}
		}

		err_cl := HIR_NONE
		ie := self.hir.push_extra(ok_cl)
		void self.hir.push_extra(err_cl)
		pre.append(self.hir.add_node(HK_IF, TY_VOID, is_ok, ie, span.clone()))
		if pre.length() == 1 { return pre[0] }

		return self.emit_block_expr(TY_VOID, pre, span)
	}

	if is_enum_ty(ty) {
		en := self.hir.enums[enum_idx(ty)].clone()

		for cidx in 0..en.case_field_types.length().to_int_wrapping() {
			cfts := en.case_field_types[cidx]
			var c_stmts = List[UInt32]()
			var fi = cfts.length().to_int_wrapping() - 1

			while fi >= 0 {
				fty := cfts[fi]

				if self.needs_close(fty, depth + 1) {
					g_e := self.hir.add_node(HK_LOCAL_GET, ty, lid, 0, span.clone())
					ef := self.hir.add_node(
						HK_ENUM_FIELD, fty, g_e,
						en.case_flat_offsets[cidx] + (fi.to_uint32() or 0), span.clone()
					)
					fc := self.emit_close_for_val(
						ef, fty, 0, false, span.clone(), depth + 1, fault_on_err
					)
					if fc != HIR_NONE { c_stmts.append(fc) }
				}

				fi -= 1
			}

			if not c_stmts.is_empty() {
				g_t := self.hir.add_node(HK_LOCAL_GET, ty, lid, 0, span.clone())
				et := self.hir.add_node(HK_ENUM_TAG, TY_INT, g_t, 0, span.clone())
				ci := self.emit_int_lit(TY_INT, cidx, span.clone())
				eq := self.hir.add_node(HK_CMP_EQ, TY_BOOL, et, ci, span.clone())
				tb := self.emit_block_expr(TY_VOID, c_stmts, span.clone())
				ie := self.hir.push_extra(tb)
				void self.hir.push_extra(HIR_NONE)
				pre.append(self.hir.add_node(HK_IF, TY_VOID, eq, ie, span.clone()))
			}
		}

		if pre.is_empty() { return HIR_NONE }
		if pre.length() == 1 { return pre[0] }

		return self.emit_block_expr(TY_VOID, pre, span)
	}

	return HIR_NONE
}

fn var Checker.emit_close_for_local(lid UInt32, span Span) UInt32 {
	lty := self.local_types[lid.to_int()]
	if not self.needs_close(lty) { return HIR_NONE }

	stmt := self.emit_close_for_val(HIR_NONE, lty, lid, true, span, 0)

	if stmt != HIR_NONE {
		self.hir.scope_closes.append(stmt)
		self.hir.scope_close_locals.append(lid)
	}

	return stmt
}

// Makes, for each resource local of function `fid` that is so far declared, the
// statement that closes it, for the exit a cancelled task takes (see `UnwindClose`).
fn var Checker.record_unwind_closes(fid UInt32, span &Span) Void {
	for lid in 0..self.local_types.length().to_int_wrapping() {
		if lid < self.local_temp.length().to_int_wrapping() and self.local_temp[lid] {
			continue
		}

		lu := lid.to_uint32() or 0
		if not self.needs_close(self.local_types[lid]) { continue }

		stmt := self.emit_close_for_val(
			HIR_NONE, self.local_types[lid], lu, true, span.clone(), 0, false
		)
		if stmt == HIR_NONE { continue }

		self.hir.unwind_closes.append(UnwindClose(fid, lu, stmt))
	}
}

// The statement that ends a discarded expression `expr`: closing a result that owns a
// resource, else dropping it. The close runs after the expression, so it is placed at
// the expression's end, not over its source. Tooling reads an expression's type from
// the nodes that cover its source, and this must not become the type of
// `promise(work)`.
fn var Checker.emit_discard_close(expr UInt32, span Span) UInt32 {
	if expr == HIR_NONE { return HIR_NONE }

	ety := self.hir.ty(expr)
	etag := self.hir.tag(expr)
	is_borrow_call := (
		etag == HK_CALL
		and self.hir.lhs(expr).to_int() < self.hir.funcs.length().to_int_wrapping()
		and self.hir.funcs[self.hir.lhs(expr).to_int()].ret_borrow
	)

	if etag != HK_LOCAL_GET and not is_borrow_call and self.needs_close(ety) {
		after := Span(span.file, span.end, span.end)
		tag_n := self.hir.tags.length()
		lid := self.declare_temp(f"__cl_{tag_n}", ety, true)
		self.moved_locals[lid] = true

		def_st := self.hir.add_node(HK_LOCAL_DEF, TY_VOID, lid, expr, span.clone())
		cl := self.emit_close_for_val(HIR_NONE, ety, lid, true, after.clone(), 0)

		if cl != HIR_NONE {
			self.hir.discard_closes.add(cl)
			return self.emit_block_expr(TY_VOID, [def_st, cl], after)
		}
	}

	return self.hir.add_node(HK_EXPR_STMT, TY_VOID, expr, 0, span)
}

fn var Checker.emit_int_lit(ty UInt32, v Int, span Span) UInt32 {
	iid := self.hir.add_int(v)
	return self.hir.add_node(HK_INT_LIT, ty, iid, 0, span)
}

fn var Checker.emit_float_lit(ty UInt32, text &String, span Span) UInt32 {
	sid := self.hir.strings.intern(text)
	return self.hir.add_node(HK_FLOAT_LIT, ty, sid, 0, span)
}

fn var Checker.emit_sign_cmp(a, b UInt32, span Span) UInt32 {
	lt := self.hir.add_node(HK_CMP_LT, TY_BOOL, a, b, span.clone())
	gt := self.hir.add_node(HK_CMP_GT, TY_BOOL, a, b, span.clone())
	m1 := self.emit_int_lit(TY_INT, -1, span.clone())
	p1 := self.emit_int_lit(TY_INT, 1, span.clone())
	z0 := self.emit_int_lit(TY_INT, 0, span.clone())
	ie2 := self.hir.push_extra(p1)
	void self.hir.push_extra(z0)

	inner := self.hir.add_node(HK_IF, TY_INT, gt, ie2, span.clone())
	ie1 := self.hir.push_extra(m1)
	void self.hir.push_extra(inner)
	return self.hir.add_node(HK_IF, TY_INT, lt, ie1, span)
}

fn var Checker.emit_str_lit(text &String, span Span) UInt32 {
	sid := self.hir.strings.intern(text)
	return self.hir.add_node(HK_STR_LIT, TY_STRING, sid, 0, span)
}

fn var Checker.emit_block_expr(ty UInt32, stmts &List[UInt32], span Span) UInt32 {
	bex := self.hir.extra.length().to_uint32() or 0
	for st in stmts { void self.hir.push_extra(st) }
	return self.hir.add_node(HK_BLOCK, ty, bex, stmts.length().to_uint32() or 0, span)
}

// The function `name` names in the module being checked: the module's own and imported
// ones first, then methods and runtime functions, which every module shares.
fn Checker.fn_id(name &String) UInt32? {
	found := self.scopes[self.scope_mod].fns.get(name)
	if found != null { return found }

	return self.method_fns.get(name)
}

fn Checker.struct_id(name &String) UInt32? {
	found := self.scopes[self.scope_mod].structs.get(name)
	if found != null { return found }
	if name == "Error" and self.hir.error_struct_ty != TY_ERROR {
		return self.hir.error_struct_ty - TY_STRUCT_BASE
	}

	return null
}

fn Checker.alias_id(
	name &String
) UInt32? => (self.scopes[self.scope_mod].aliases.get(name))

fn Checker.enum_id(name &String) UInt32? => self.scopes[self.scope_mod].enums.get(name)

// Every function name the module being checked can use.
fn Checker.fn_names() List[String] {
	var out = self.method_fns.keys().clone()
	for k in self.scopes[self.scope_mod].fns.keys() {
		if not self.method_fns.contains(k) { out.append(k.clone()) }
	}
	return out
}

fn Checker.resolve_type(name &String) UInt32 {
	sub := self.type_subst.get(name)
	if sub != null { return sub }
	if name == "Bytes" and self.scope_mod >= 0 and self.struct_id("Bytes") == null {
		return TY_ERROR
	}

	p := resolve_primitive_type(name)
	if p != TY_ERROR { return p }

	s := self.struct_id(name)
	if s != null { return TY_STRUCT_BASE + s }

	e := self.enum_id(name)
	if e != null { return TY_ENUM_BASE + e }

	return TY_ERROR
}

fn var Checker.error_ty() UInt32 {
	if self.hir.error_struct_ty != TY_ERROR { return self.hir.error_struct_ty }

	s := self.struct_id("Error")

	if s != null {
		self.hir.error_struct_ty = TY_STRUCT_BASE + s
		return self.hir.error_struct_ty
	}

	sid := self.hir.structs.length().to_uint32() or 0
	kind_ty := make_nullable_ty(TY_STRING)
	details_ty := self.intern_map_ty(TY_STRING, TY_STRING)
	kind_def := self.hir.add_node(HK_NULL, kind_ty, 0, 0, span_none())
	details_def := self.hir.add_node(HK_MAP_NEW, details_ty, 0, 0, span_none())
	self.hir.structs.append(HirStruct(
		sid, "Error", ["message", "kind", "details"], [TY_STRING, kind_ty, details_ty],
		field_defaults: [HIR_NONE, kind_def, details_def]
	))
	self.struct_decl_nodes.append(AST_NONE)
	self.struct_mod_ids.append(0)
	self.struct_method_decls.append([])
	self.hir.error_struct_ty = TY_STRUCT_BASE + sid
	return self.hir.error_struct_ty
}

fn var Checker.emit_error_msg(msg &String, span Span) UInt32 {
	err_ty := self.error_ty()
	sid := struct_idx(err_ty)
	kind_ty := make_nullable_ty(TY_STRING)
	details_ty := self.intern_map_ty(TY_STRING, TY_STRING)
	msg_h := self.emit_str_lit(msg, span.clone())
	kind_h := self.hir.add_node(HK_NULL, kind_ty, 0, 0, span.clone())
	det_h := self.hir.add_node(HK_MAP_NEW, details_ty, 0, 0, span.clone())
	ex := self.hir.push_extra(3)
	void self.hir.push_extra(msg_h)
	void self.hir.push_extra(kind_h)
	void self.hir.push_extra(det_h)
	return self.hir.add_node(HK_STRUCT_INIT, err_ty, sid.to_uint32() or 0, ex, span)
}

fn var Checker.emit_error_with_kind(msg_h UInt32, kind &String, span Span) UInt32 {
	err_ty := self.error_ty()
	sid := struct_idx(err_ty)
	kind_ty := make_nullable_ty(TY_STRING)
	details_ty := self.intern_map_ty(TY_STRING, TY_STRING)
	kind_s := self.emit_str_lit(kind, span.clone())
	kind_h := self.hir.add_node(HK_NULLABLE_WRAP, kind_ty, kind_s, 0, span.clone())
	det_h := self.hir.add_node(HK_MAP_NEW, details_ty, 0, 0, span.clone())
	ex := self.hir.push_extra(3)
	void self.hir.push_extra(msg_h)
	void self.hir.push_extra(kind_h)
	void self.hir.push_extra(det_h)
	return self.hir.add_node(HK_STRUCT_INIT, err_ty, sid.to_uint32() or 0, ex, span)
}

fn var Checker.intern_result_ty(ok_ty, err_ty UInt32) UInt32 {
	key := f"{ok_ty}_{err_ty}"
	existing := self.result_index.get(key)
	if existing != null { return TY_RESULT_BASE + existing }

	idx := self.hir.result_oks.length().to_uint32() or 0
	self.hir.result_oks.append(ok_ty)
	self.hir.result_errs.append(err_ty)
	self.result_index[key] = idx
	return TY_RESULT_BASE + idx
}

fn var Checker.make_result_ty(ok_ty UInt32) UInt32 {
	return self.intern_result_ty(ok_ty, self.error_ty())
}

fn Checker.result_ok(ty UInt32) UInt32 {
	idx := result_idx(ty)
	if idx < self.hir.result_oks.length().to_int_wrapping() {
		return self.hir.result_oks[idx]
	}

	return TY_ERROR
}

fn Checker.result_err(ty UInt32) UInt32 {
	idx := result_idx(ty)
	if idx < self.hir.result_errs.length().to_int_wrapping() {
		return self.hir.result_errs[idx]
	}

	return TY_ERROR
}

fn Checker.find_field(sty UInt32, field_name &String) Int {
	if not is_struct_ty(sty) { return -1 }

	st := self.hir.structs[struct_idx(sty)]

	// A C pointer's one word is its address, not a field the program names.
	if st.is_foreign { return -1 }

	for i in 0..st.field_names.length().to_int_wrapping() {
		if st.field_names[i] == field_name { return i }
	}
	return -1
}

fn var Checker.report(span Span, code, message &String) Void {
	self.hir.diags.append(Diagnostic("type", span, message.clone(), code: code.clone()))
}

fn var Checker.report_with_fix(
	span Span, code, message &String, fix_span Span, replacement &String
) Void {
	self.hir.diags.append(Diagnostic(
		"type", span, message.clone(), code: code.clone(), has_fix: true,
		fix_span: fix_span, fix_replacement: replacement.clone()
	))
}

fn var Checker.report_resolution(span Span, code, message &String) Void {
	self.hir.diags.append(
		Diagnostic("resolution", span, message.clone(), code: code.clone())
	)
}

fn Checker.has_error_ty(ty UInt32) Bool {
	if ty == TY_ERROR { return true }
	if is_result_ty(ty) {
		return (
			self.has_error_ty(self.result_ok(ty))
			or self.has_error_ty(self.result_err(ty))
		)
	}
	if is_nullable_ty(ty) {
		return self.has_error_ty(nullable_inner(ty))
	}
	if is_list_ty(ty) {
		return self.has_error_ty(self.list_elem(ty))
	}
	if is_map_ty(ty) {
		return (
			self.has_error_ty(self.map_key(ty)) or self.has_error_ty(self.map_val(ty))
		)
	}
	if is_promise_ty(ty) {
		return self.has_error_ty(self.promise_inner(ty))
	}

	if is_fn_ty(ty) {
		fi := fn_ty_idx(ty)
		for p in self.hir.fn_sig_params[fi] {
			if self.has_error_ty(p) { return true }
		}
		return self.has_error_ty(self.hir.fn_sig_rets[fi])
	}

	return false
}

fn var Checker.bump_purity(p UInt8) Void {
	if p > self.current_purity { self.current_purity = p }
}

fn var Checker.declare_local(name &String, ty UInt32, mutable Bool) UInt32 {
	return self.declare(name, ty, mutable, false, true)
}

// A local the compiler makes for itself that a scope still closes: no name in the
// program refers to it, and its value is read in place.
fn var Checker.declare_compiler(name &String, ty UInt32, mutable Bool) UInt32 {
	return self.declare(name, ty, mutable, true, true)
}

// A local the compiler makes for itself: no name in the program refers to it, and no
// scope closes it.
fn var Checker.declare_temp(name &String, ty UInt32, mutable Bool) UInt32 {
	return self.declare(name, ty, mutable, true, false)
}

fn var Checker.declare(name &String, ty UInt32, mutable, temp, scoped Bool) UInt32 {
	id := self.local_names.length().to_uint32() or 0
	self.local_names.append(name.clone())
	while self.local_sites.length().to_int_wrapping() <= id.to_int() {
		self.local_sites.append("")
	}
	while self.local_depths.length().to_int_wrapping() <= id.to_int() {
		self.local_depths.append(0)
	}
	self.local_sites[id.to_int().to_uint64_wrapping()] = ""
	self.local_depths[id.to_int().to_uint64_wrapping()] = (
		self
		.scope_locals
		.length()
		.to_int_wrapping()
	)
	self.local_types.append(ty)
	self.local_mut.append(mutable)
	self.local_temp.append(temp)
	if not self.local_is_ptr.is_empty() { self.local_is_ptr.append(false) }
	self.locals[name.clone()] = id
	if not self.scope_locals.is_empty() and scoped {
		self.scope_locals[self.scope_locals.length() - 1].append(id)
	}
	return id
}

fn var Checker.mark_local_ptr(id UInt32) Void {
	idx := id.to_int()
	while self.local_is_ptr.length().to_int_wrapping() <= idx {
		self.local_is_ptr.append(false)
	}
	self.local_is_ptr[idx.to_uint64_wrapping()] = true
}

fn Checker.block_depth() Int {
	if self.scope_locals.is_empty() { return 1 }
	return self.scope_locals.length().to_int_wrapping()
}

// The written name of a binding whose statement starts at `stmt_span`, after its `var`
// or `for` keyword if it has one.
fn Checker.name_span(stmt_span &Span, name &String, keyword Bool) Span {
	var at = stmt_span.start

	if keyword and stmt_span.file.to_int() < self.sources.length().to_int_wrapping() {
		bytes := self.sources[stmt_span.file.to_int()].view_bytes()
		while (
			bytes.get_or(at.to_int().to_uint64_wrapping(), 32) != 32
			and bytes.get_or(at.to_int().to_uint64_wrapping(), 32) != 9
		) {
			at += 1
		}
		while (
			bytes.get_or(at.to_int().to_uint64_wrapping(), 0) == 32
			or bytes.get_or(at.to_int().to_uint64_wrapping(), 0) == 9
		) {
			at += 1
		}
	}

	return Span(stmt_span.file, at, at + (name.length().to_uint32() or 0))
}

// A binding written inside a block that reuses the name of one from an enclosing block.
fn var Checker.check_shadow(
	name &String, depth Int, stmt_span Span, keyword Bool
) Void {
	if name.starts_with("_") or name == "self" or name.starts_with("__") { return }

	// The library's own sources are not kept, and are not held to this.
	file := stmt_span.file.to_int()
	if file >= self.sources.length().to_int_wrapping() or self.sources[file].is_empty() {
		return
	}

	prev := self.locals.get(name)
	if prev == null or self.local_depths.length().to_int_wrapping() <= prev.to_int() {
		return
	}

	// A block's names stay in `locals` after it closes: only a parameter or a name in
	// an open block counts.
	raw := self.local_depths[prev.to_int()]
	if (if raw < 1 { 1 } else { raw }) >= depth { return }
	if raw > 0 and not self.scope_locals.any(frame => frame.contains(prev)) { return }

	self.report(
		self.name_span(stmt_span, name, keyword),
		"MS3000",
		f"binding {name} shadows an outer binding of the same name; rename one of them, or assign to the outer 'var'",
	)
}

// A loop variable, which belongs to the loop's block.
fn var Checker.declare_loop_var(name &String, ty UInt32, stmt_span Span) UInt32 {
	depth := self.block_depth() + 1
	self.check_shadow(name, depth, stmt_span, false)

	id := self.declare_local(name, ty, false)
	self.local_depths[id.to_int().to_uint64_wrapping()] = depth
	return id
}

fn var Checker.track_binding(lid UInt32, stmt_span Span) Void {
	name := self.local_names[lid.to_int()].clone()
	if name.starts_with("_") { return }

	span := self.name_span(stmt_span, name, self.local_mut[lid.to_int()])
	key := f"{span.file}:{span.start}"
	self.local_sites[lid.to_int().to_uint64_wrapping()] = key.clone()
	if self.site_reads.contains(key) { return }

	self.site_reads[key] = 0
	self.binding_sites.append(span)
	self.binding_names.append(self.local_names[lid.to_int()].clone())
}

// The local a written name denotes, which counts as read there (0 unread, 1 only
// feeding its own assignment, 2 read).
fn var Checker.local_read(name &String) UInt32? {
	found := self.locals.get(name)
	if found == null { return null }

	lid := found
	key := self.local_sites[lid.to_int()].clone()
	if key.is_empty() { return found }

	if self.feeding.contains(key) {
		if (self.site_reads.get(key) or 0) == 0 { self.site_reads[key.clone()] = 1 }
		return found
	}

	self.site_reads[key.clone()] = 2
	return found
}

fn Checker.line_of_offset(file Int, offset UInt32) Int {
	if file < 0 or file >= self.hir.source_line_starts.length().to_int_wrapping() {
		return 1
	}

	starts := self.hir.source_line_starts[file]
	var line = 1

	for s in starts {
		if s > offset { break }

		line += 1
	}

	return if line > 1 { line - 1 } else { 1 }
}

fn Checker.plain_string_mention_line(file Int, after_start UInt32, name &String) Int? {
	if (
		file < 0 or file >= self.mod_asts.length().to_int_wrapping()
		or file >= self.sources.length().to_int_wrapping()
	) {
		return null
	}

	source := self.sources[file]
	if source.is_empty() { return null }

	bytes := source.view_bytes()
	ast := self.mod_asts[file]
	needle := f"\{{name}\}"

	for ni in 1..ast.tags.length().to_int_wrapping() {
		if ast.tags[ni] != NK_STR_LIT { continue }

		sp := ast.spans[ni]
		if sp.start <= after_start { continue }

		off := sp.start.to_int()
		if (
			off < 0 or off >= bytes.length().to_int_wrapping()
			or bytes.get(off.to_uint64_wrapping()) != 34
		) {
			continue
		}
		if ast.strings.get(ast.a[ni]).contains(needle) {
			return self.line_of_offset(file, sp.start)
		}
	}

	return null
}

fn var Checker.report_unread_bindings(is_stdlib &List[Bool]) Void {
	if not self.hir.diags.is_empty() { return }

	for k in 0..self.binding_sites.length().to_int_wrapping() {
		span := self.binding_sites[k].clone()
		file := span.file.to_int()
		if file < is_stdlib.length().to_int_wrapping() and is_stdlib[file] { continue }

		state := self.site_reads.get(f"{span.file}:{span.start}") or 2
		if state == 2 { continue }

		name := self.binding_names[k].clone()
		tail := "remove it, use it, or name it with a leading '_' to ignore it"
		plain_line := self.plain_string_mention_line(file, span.start, name) or 0
		message := if plain_line > 0 {
			f"local binding {name} is never read: the string on line {plain_line} writes \{{name}\} as text, but only an f\"...\" string interpolates"
		} else if state == 1 {
			f"local binding {name} is never read: it is only read to compute its own next value, so nothing observes it; remove it, use it elsewhere, or name it with a leading '_' to ignore it"
		} else {
			f"local binding {name} is never read; {tail}"
		}
		self.report(span.clone(), "MS3000", message)
		self.hir.diags[self.hir.diags.length() - 1].late = true
	}
}

fn var Checker.emit_return_with_closes(
	expr, skip_lid UInt32, has_skip Bool, span Span
) UInt32 {
	var closes = List[UInt32]()
	var wi = self.writebacks.length().to_int_wrapping() - 1

	while wi >= 0 {
		closes.append(self.writebacks[wi])
		wi -= 1
	}

	var si = self.scope_locals.length().to_int_wrapping() - 1

	while si >= 0 {
		frame := self.scope_locals[si].clone()
		var fi = frame.length().to_int_wrapping() - 1

		while fi >= 0 {
			lid := frame[fi]

			if not (has_skip and lid == skip_lid) {
				cs := self.emit_close_for_local(lid, span.clone())
				if cs != HIR_NONE { closes.append(cs) }
			}

			fi -= 1
		}

		si -= 1
	}

	var mi = self.move_params.length().to_int_wrapping() - 1

	while mi >= 0 {
		lid := self.move_params[mi]

		if not (has_skip and lid == skip_lid) {
			cs := self.emit_close_for_local(lid, span.clone())
			if cs != HIR_NONE { closes.append(cs) }
		}

		mi -= 1
	}

	if closes.is_empty() {
		return self.hir.add_node(HK_RETURN, TY_VOID, expr, 0, span.clone())
	}

	// The value is computed before anything closes, since it may still use what is
	// about to close.
	var value = expr
	var stmts = List[UInt32]()
	ety := self.hir.ty(expr)
	etag := self.hir.tag(expr)

	if (
		ety != TY_VOID and ety != TY_NEVER and etag != HK_LOCAL_GET
		and etag != HK_INT_LIT and etag != HK_STR_LIT
	) {
		tmp := self.declare_temp("__ret", ety, false)
		stmts.append(self.hir.add_node(HK_LOCAL_DEF, TY_VOID, tmp, expr, span.clone()))
		value = self.hir.add_node(HK_LOCAL_GET, ety, tmp, 0, span.clone())
	}

	stmts.extend(closes)
	stmts.append(self.hir.add_node(HK_RETURN, TY_VOID, value, 0, span.clone()))
	closes = stmts

	bex := self.hir.extra.length().to_uint32() or 0
	for st in closes { void self.hir.push_extra(st) }
	return self.hir.add_node(
		HK_BLOCK, TY_VOID, bex, closes.length().to_uint32() or 0, span
	)
}

// A `break` or `continue` leaves the loop body, so it puts back the `if var`
// entries opened inside that body first.
fn var Checker.exit_with_writebacks(exit_h UInt32, span Span) UInt32 {
	var stmts = List[UInt32]()
	var wi = self.writebacks.length().to_int_wrapping() - 1

	while wi >= 0 {
		if self.writeback_loops[wi] == self.loop_depth {
			stmts.append(self.writebacks[wi])
		}
		wi -= 1
	}

	if stmts.is_empty() { return exit_h }

	stmts.append(exit_h)

	bex := self.hir.extra.length().to_uint32() or 0
	for st in stmts { void self.hir.push_extra(st) }
	return self.hir.add_node(
		HK_BLOCK, TY_VOID, bex, stmts.length().to_uint32() or 0, span
	)
}

fn Checker.lookup_method_fn(rty UInt32, mname &String) UInt32? {
	sname := if is_struct_ty(rty) {
		self.hir.structs[struct_idx(rty)].name.clone()
	} else if is_enum_ty(rty) {
		self.hir.enums[enum_idx(rty)].name.clone()
	} else if is_list_ty(rty) {
		"List"
	} else if is_map_ty(rty) {
		"Map"
	} else if is_set_ty(rty) {
		"Set"
	} else {
		type_display(rty)
	}
	found := self.fn_id(f"{sname}__{mname}")
	if found != null { return found }

	return null
}

fn short_mod_file(path &String) String {
	slash := path.last_index_of("/")
	if slash != null {
		return path.slice(slash + 1, path.length()).clone()
	}

	return path.clone()
}

fn Checker.type_home_file(ty UInt32) String {
	var home = -1

	if is_struct_ty(ty) {
		sid := struct_idx(ty)
		if sid >= 0 and sid < self.struct_mod_ids.length().to_int_wrapping() {
			home = self.struct_mod_ids[sid]
		}
	} else if is_enum_ty(ty) {
		eid := enum_idx(ty)
		if eid >= 0 {
			home = self.enum_mod_ids.get(eid.to_uint32() or 0) or -1
		}
	}

	if home < 0 or home >= self.hir.source_files.length().to_int_wrapping() {
		return ""
	}

	return short_mod_file(self.hir.source_files[home])
}

fn var Checker.opaque_denied(span &Span, ty UInt32, what &String) Bool {
	if self.scope_mod < 0 { return false }

	var home = -1
	var opaque = false

	if is_struct_ty(ty) {
		sid := struct_idx(ty)

		if sid >= 0 and sid < self.hir.structs.length().to_int_wrapping() {
			base := self.hir.structs[sid].generic_base
			bi := if base != null { (base or 0).to_int() } else { sid }

			if (
				bi >= 0 and bi < self.hir.structs.length().to_int_wrapping()
				and bi < self.struct_mod_ids.length().to_int_wrapping()
			) {
				opaque = self.hir.structs[bi].is_opaque
				home = self.struct_mod_ids[bi]
			}
		}
	} else if is_enum_ty(ty) {
		eid := enum_idx(ty)

		if eid >= 0 and eid < self.hir.enums.length().to_int_wrapping() {
			base := self.hir.enums[eid].generic_base
			bi := base or (eid.to_uint32() or 0)

			if (
				bi.to_int() >= 0
				and bi.to_int() < self.hir.enums.length().to_int_wrapping()
			) {
				opaque = self.hir.enums[bi.to_int()].is_opaque
				home = self.enum_mod_ids.get(bi) or -1
			}
		}
	}

	if not opaque or home < 0 or home == self.scope_mod { return false }

	file := if home < self.hir.source_files.length().to_int_wrapping() {
		short_mod_file(self.hir.source_files[home])
	} else {
		"its module"
	}
	shown := type_show(self.hir, ty)
	self.report(
		span.clone(), "MS3000",
		f"{shown} is opaque outside {file}: {what}; use the functions {file} exports"
	)
	return true
}

// Records the resource close function for struct `sid` (for owned interface boxes and
// capturing closure environments). Direct resources use `T__close`
// (`close_moves_self`); structs containing nested resources get a synthesized
// `__struct_close_{sid}` helper.
fn var Checker.ensure_struct_close_fn(sid Int, span Span) Void {
	if sid < 0 or sid >= self.hir.structs.length().to_int_wrapping() { return }
	if self.hir.structs[sid].is_iface { return }

	cname := f"__struct_close_{sid}"
	if self.fn_id(cname) != null { return }

	ty := TY_STRUCT_BASE + (sid.to_uint32() or 0)
	if self.resource_close_fn(ty) != null { return }
	if not self.needs_close(ty) { return }

	saved_locals := self.locals
	saved_lnames := self.local_names
	saved_lsites := self.local_sites
	saved_ldepths := self.local_depths
	saved_ltypes := self.local_types
	saved_lmut := self.local_mut
	saved_ltemp := self.local_temp
	saved_lptr := self.local_is_ptr
	saved_narrowed := self.narrowed
	saved_scope_locals := self.scope_locals
	saved_move_params := self.move_params
	saved_moved := self.moved_locals
	saved_ret := self.current_ret
	saved_purity := self.current_purity
	saved_loop := self.loop_depth
	saved_infer := self.inferring_ret
	saved_in_lambda := self.in_lambda
	self.locals = Map[String, UInt32]()
	self.local_names = []
	self.local_sites = []
	self.local_depths = []
	self.local_types = []
	self.local_mut = []
	self.local_temp = []
	self.local_is_ptr = []
	self.narrowed = Map[String, UInt32]()
	self.scope_locals = []
	self.move_params = []
	self.moved_locals = Map[UInt32, Bool]()
	self.current_ret = TY_VOID
	self.current_purity = PURITY_EFFECTFUL
	self.loop_depth = 0
	self.inferring_ret = false
	self.in_lambda = false
	void self.declare_temp("__self", ty, false)

	body := self.emit_close_for_val(HIR_NONE, ty, 0, true, span.clone(), 0)
	var stmts = List[UInt32]()
	if body != HIR_NONE {
		stmts.append(body)
	}
	stmts.append(self.hir.add_node(HK_RETURN, TY_VOID, HIR_NONE, 0, span.clone()))

	blk := self.emit_block_expr(TY_VOID, stmts, span.clone())
	fid := self.hir.funcs.length().to_uint32() or 0
	self.body_nodes.append(AST_NONE)
	self.body_mod_ids.append(0)
	self.fn_decl_nodes.append(AST_NONE)
	self.fn_substs.append(Map[String, UInt32]())
	self.method_fns[cname.clone()] = fid
	self.hir.funcs.append(HirFunc(
		id: fid, name: cname, exported: true, is_extern: false,
		purity: PURITY_EFFECTFUL, param_names: ["__self"], param_types: [ty],
		ret_type: TY_VOID, local_names: self.local_names.clone(),
		local_types: self.local_types.clone(), local_mut: self.local_mut.clone(),
		local_temp: self.local_temp.clone(), body: blk, span: span.clone(),
		param_modes: [0], local_is_ptr: self.local_is_ptr.clone()
	))
	self.locals = saved_locals
	self.local_names = saved_lnames
	self.local_sites = saved_lsites
	self.local_depths = saved_ldepths
	self.local_types = saved_ltypes
	self.local_mut = saved_lmut
	self.local_temp = saved_ltemp
	self.local_is_ptr = saved_lptr
	self.narrowed = saved_narrowed
	self.scope_locals = saved_scope_locals
	self.move_params = saved_move_params
	self.moved_locals = saved_moved
	self.current_ret = saved_ret
	self.current_purity = saved_purity
	self.loop_depth = saved_loop
	self.inferring_ret = saved_infer
	self.in_lambda = saved_in_lambda
}

fn mark_fn_param_if_local(
	hir &HirModule, node UInt32, param_types &List[UInt32],
	local_closures &Map[UInt32, UInt32], var taken &List[Bool]
) Bool {
	if node == HIR_NONE { return false }

	tag := hir.tag(node)

	if tag == HK_LOCAL_GET {
		lid := hir.lhs(node).to_int()

		if (
			lid >= 0 and lid < param_types.length().to_int_wrapping()
			and is_fn_ty(param_types[lid])
		) {
			if taken[lid] { return false }

			taken[lid.to_uint64_wrapping()] = true
			return true
		}

		cl := local_closures.get(hir.lhs(node))
		if cl != null {
			return mark_fn_param_if_local(hir, cl, param_types, local_closures, taken)
		}

		return false
	}

	if tag == HK_CLOSURE {
		env := hir.rhs(node)
		if env == HIR_NONE or hir.tag(env) != HK_STRUCT_INIT { return false }

		ex := hir.rhs(env).to_int()
		fc := hir.extra[ex].to_int()
		var changed = false
		for k in 0..fc {
			if mark_fn_param_if_local(
				hir, hir.extra[ex + 1 + k], param_types, local_closures, taken
			) {
				changed = true
			}
		}
		return changed
	}

	return false
}

fn scan_taken_fn_params(
	hir &HirModule, root UInt32, param_types &List[UInt32], all_taken &List[List[Bool]],
	var taken &List[Bool]
) Bool {
	if root == HIR_NONE { return false }

	var changed = false
	var local_closures = Map[UInt32, UInt32]()
	var stack = [root]

	while not stack.is_empty() {
		n := stack.pop() or HIR_NONE
		if n == HIR_NONE { continue }

		tag := hir.tag(n)
		a := hir.lhs(n)
		b := hir.rhs(n)

		if tag == HK_BLOCK {
			ex := a.to_int()
			var k = b.to_int() - 1

			while k >= 0 {
				stack.append(hir.extra[ex + k])
				k -= 1
			}
		} else if tag == HK_EXPR_STMT {
			stack.append(a)
		} else if tag == HK_LOCAL_DEF or tag == HK_LOCAL_SET {
			if b != HIR_NONE {
				var cur = b
				while cur != HIR_NONE and hir.tag(cur) == HK_INLINE_SCOPE {
					cur = hir.rhs(cur)
				}
				if cur != HIR_NONE and hir.tag(cur) == HK_CLOSURE {
					local_closures[a] = cur
				}
			}

			stack.append(b)
		} else if tag == HK_RETURN {
			if mark_fn_param_if_local(hir, a, param_types, local_closures, taken) {
				changed = true
			}
			stack.append(a)
		} else if tag == HK_IF {
			ex := b.to_int()
			stack.append(a)
			stack.append(hir.extra[ex])
			stack.append(hir.extra[ex + 1])
		} else if tag == HK_WHILE {
			stack.append(a)
			stack.append(b)
		} else if tag == HK_MATCH {
			ex := b.to_int()
			ac := hir.extra[ex].to_int()
			stack.append(a)

			var at = ex + 1

			for _arm in 0..ac {
				bc := hir.extra[at + 2].to_int()
				stack.append(hir.extra[at + 3 + bc * 2])
				at += 4 + bc * 2
			}
		} else if tag == HK_TRY or tag == HK_NULLABLE_UNWRAP or tag == HK_RES_UNWRAP_OK {
			stack.append(a)
		} else if tag == HK_PROMISE_WAIT {
			// An immediately awaited `promise(...)` does not outlive this statement,
			// so its closure argument does not take captured `fn` parameters.
			if a != HIR_NONE and hir.tag(a) != HK_CALL { stack.append(a) }
		} else if tag == HK_NULLABLE_OR {
			stack.append(a)
			stack.append(b)
		} else if (
			tag == HK_RES_OK or tag == HK_RES_ERR or tag == HK_NULLABLE_WRAP
			or tag == HK_IFACE_BOX
		) {
			if mark_fn_param_if_local(hir, a, param_types, local_closures, taken) {
				changed = true
			}
			stack.append(a)
		} else if tag == HK_CLOSURE {
			// Captures of a closure only escape when the closure itself is in an
			// escaping position (handled by `mark_fn_param_if_local`).
			continue
		} else if tag == HK_STRUCT_INIT {
			ex := b.to_int()
			fc := hir.extra[ex].to_int()

			for k in 0..fc {
				arg := hir.extra[ex + 1 + k]
				if mark_fn_param_if_local(hir, arg, param_types, local_closures, taken) {
					changed = true
				}
				stack.append(arg)
			}
		} else if tag == HK_LIST_LIT {
			ex := a.to_int()
			ec := hir.extra[ex].to_int()

			for k in 0..ec {
				arg := hir.extra[ex + 1 + k]
				if mark_fn_param_if_local(hir, arg, param_types, local_closures, taken) {
					changed = true
				}
				stack.append(arg)
			}
		} else if tag == HK_ENUM_INIT {
			ex := b.to_int()
			fc := hir.extra[ex + 1].to_int()

			for k in 0..fc {
				arg := hir.extra[ex + 2 + k]
				if mark_fn_param_if_local(hir, arg, param_types, local_closures, taken) {
					changed = true
				}
				stack.append(arg)
			}
		} else if tag == HK_CALL {
			cid := a.to_int()
			ex := b.to_int()
			argc := hir.extra[ex].to_int()
			is_wait := (
				cid < hir.funcs.length().to_int_wrapping()
				and (
					hir.funcs[cid].name.ends_with("__wait")
					or hir.funcs[cid].name.ends_with(".wait")
					or hir.funcs[cid].name.contains("__wait__M")
				)
			)

			for k in 0..argc {
				arg := hir.extra[ex + 1 + k]

				if is_wait and k == 0 and arg != HIR_NONE {
					var inner = arg

					while inner != HIR_NONE {
						itag := hir.tag(inner)

						if itag == HK_INLINE_SCOPE {
							inner = hir.rhs(inner)
						} else if itag == HK_EXPR_STMT {
							inner = hir.lhs(inner)
						} else if itag == HK_BLOCK and hir.rhs(inner) > 0 {
							bex := hir.lhs(inner).to_int()
							bcnt := hir.rhs(inner).to_int()
							inner = hir.extra[bex + bcnt - 1]
						} else {
							break
						}
					}

					if inner != HIR_NONE and hir.tag(inner) == HK_CALL {
						continue
					}
				}

				if (
					cid < all_taken.length().to_int_wrapping()
					and k < all_taken[cid].length().to_int_wrapping()
					and all_taken[cid][k]
				) {
					if mark_fn_param_if_local(
						hir, arg, param_types, local_closures, taken
					) {
						changed = true
					}
				}
				stack.append(arg)
			}
		}
	}

	return changed
}

// Per function and parameter: whether a `fn`-typed parameter is transferred to an
// extern runtime closure (such as `msrt_promise_start`), captured into a closure
// environment, stored in a value, or returned.
export fn taken_fn_params(hir &HirModule) List[List[Bool]] {
	var all = List[List[Bool]]()

	for i in 0..hir.funcs.length().to_int_wrapping() {
		f := hir.funcs[i]
		pcount := f.param_types.length()
		var row = (0..pcount).map(
			p => (
				is_fn_ty(f.param_types[p])
				and (
					f.is_extern
					or (p < f.param_modes.length() and f.param_modes[p] == 1)
				)
			)
		)
		all.append(row)
	}

	var changed = true

	while changed {
		changed = false

		for i in 0..hir.funcs.length().to_int_wrapping() {
			if hir.funcs[i].is_extern or hir.funcs[i].body == HIR_NONE { continue }
			if not hir.funcs[i].param_types.any(pt => is_fn_ty(pt)) { continue }

			var row = all[i].clone()

			if scan_taken_fn_params(
				hir, hir.funcs[i].body, hir.funcs[i].param_types, all, row
			) {
				all[i.to_uint64_wrapping()] = row
				changed = true
			}
		}
	}

	return all
}
