// Registers a project's functions, methods, and extern signatures.
import (
	C_OP_NONE,
	c_errno_inner,
	c_op_of,
	check_c_struct_bytes,
	has_non_null_nested_ptr,
	is_c_module,
	is_c_pointer,
	is_c_struct,
	is_c_value,
	is_nullable_c_pointer,
	is_stub_body,
	nested_ptr_message from "./c_ops.ms",
	resolve_type_node from "./check_expr.ms",
	arguments, type_variable from "./check_generic.ms",
	iface_param_modes,
	is_extern_flag,
	is_recv_hold_flag,
	is_recv_move_flag,
	is_recv_var_flag,
	read_fn_param_default,
	read_fn_param_type_node,
	read_fn_param_var,
	read_fn_ret_node,
	ret_is_borrow from "./check_helpers.ms",
	check_signature_unknowns, mangle_project_fn from "./check_project_defaults.ms",
	extern_decl_span from "./check_project_structs.ms",
	Checker from "./check_state.ms",
	HIR_NONE, HirFunc, HirModule, PURITY_EFFECTFUL, PURITY_TOTAL from "./hir.ms",
	check_default_type_param_order,
	check_type_node_unknowns,
	check_type_node_value_types,
	report_unknown_type,
	type_param_span_at from "./resolve_diag.ms",
	is_intrinsic_name, is_prelude_type_name from "./resolve_prelude.ms",
	declared_name, type_show from "./type_show.ms",
	TY_BOOL,
	TY_ERROR,
	TY_INT,
	TY_STRING,
	TY_VOID,
	enum_idx,
	fn_ty_idx,
	is_bytes_repr,
	is_enum_ty,
	is_fn_ty,
	is_list_ty,
	is_map_ty,
	is_nullable_ty,
	is_numeric_type,
	is_promise_ty,
	is_result_ty,
	is_set_ty,
	is_struct_ty,
	nullable_inner,
	struct_idx,
	type_display from "./types.ms",
	AST_NONE,
	Ast,
	NK_ENUM_DECL,
	NK_EXTERN_TYPE,
	NK_FN_DECL,
	NK_INTERFACE_DECL,
	NK_TYPE_DECL,
	NK_TYPE_FN,
	NK_TYPE_REF from "@syntax/ast.ms",
	Module, ProjectGraph from "@syntax/graph.ms",
	Span from "@syntax/span.ms",
)

EXTERN_CROSSES String := "sized numbers, Bool, String, Bytes, Ptr, extern types this program declares, and Lists of them"
MAX_CALLBACK_PARAMS Int := 6
MAX_FUNCTION_PARAMS Int := 32
MAX_FUNCTION_TYPE_PARAMS Int := 16

fn method_name_start(source String, recv_start UInt32) UInt32 {
	bytes := source.view_bytes()
	n := bytes.length()
	var i = recv_start.to_int()
	var depth = 0

	while i < n {
		c := bytes.get(i)

		if c == 91 {
			depth += 1
		} else if c == 93 and depth > 0 {
			depth -= 1
		} else if c == 46 and depth == 0 {
			return (i + 1).to_uint32() or recv_start
		} else if (c == 40 or c == 10) and depth == 0 {
			break
		}

		i += 1
	}

	return recv_start
}

fn type_node_has_nested_self(ast Ast, node UInt32, top_level Bool) Bool {
	if node == AST_NONE { return false }

	tag := ast.tag(node)

	if tag == NK_TYPE_FN {
		fex := ast.lhs(node).to_int()
		pc := ast.extra[fex].to_int()
		for k in 0..pc {
			if type_node_has_nested_self(ast, ast.extra[fex + 1 + k], false) {
				return true
			}
		}
		return type_node_has_nested_self(ast, ast.rhs(node), false)
	}

	if tag != NK_TYPE_REF { return false }

	name_id := ast.lhs(node)
	ex := ast.rhs(node).to_int()

	if name_id == 0 and ex + 1 < ast.extra.length() {
		kind := ast.extra[ex]
		if type_node_has_nested_self(ast, ast.extra[ex + 1], false) { return true }
		if kind == 3 and ex + 2 < ast.extra.length() {
			return type_node_has_nested_self(ast, ast.extra[ex + 2], false)
		}

		return false
	}

	if name_id != 0 and ast.strings.get(name_id) == "Self" {
		return not top_level
	}

	if name_id != 0 and ex + 1 < ast.extra.length() and ast.extra[ex + 1] > 0 {
		tc := ast.extra[ex + 1].to_int()
		for k in 0..tc {
			if type_node_has_nested_self(ast, ast.extra[ex + 2 + k], false) {
				return true
			}
		}
	}

	return false
}

fn declares_nominal_name(ast Ast, name String) Bool {
	for d in ast.decls {
		t := ast.tag(d)
		if (
			t == NK_TYPE_DECL
			or t == NK_ENUM_DECL
			or t == NK_INTERFACE_DECL
			or t == NK_EXTERN_TYPE
		) {
			if ast.strings.get(ast.lhs(d)) == name { return true }
		}
	}

	return false
}

fn receiver_decl_tparams(cx Checker, graph ProjectGraph, rty UInt32) List[String] {
	if is_struct_ty(rty) {
		sid := struct_idx(rty)

		if sid >= 0 and sid < cx.struct_mod_ids.length() {
			home := cx.struct_mod_ids[sid]
			d := cx.struct_decl_nodes[sid]
			if home >= 0 and home < graph.modules.length() and d != AST_NONE {
				return graph.modules[home].ast.type_params(d)
			}
		}

		return []
	}

	if is_enum_ty(rty) {
		eid := enum_idx(rty).to_uint32() or 0
		home := cx.enum_mod_ids.get(eid) or -1
		d := cx.enum_decl_nodes.get(eid) or AST_NONE
		if home >= 0 and home < graph.modules.length() and d != AST_NONE {
			return graph.modules[home].ast.type_params(d)
		}
	}

	return []
}

fn receiver_arg_count(ast Ast, decl UInt32) Int {
	args := ast.receiver_args(decl)
	if not args.is_empty() { return args.length() }

	return ast.receiver_type_param_count(decl)
}

fn is_concrete_type_name(cx Checker, name String) Bool {
	return (
		is_intrinsic_name(name)
		or is_prelude_type_name(name)
		or cx.struct_id(name) != null
		or cx.enum_id(name) != null
		or cx.alias_id(name) != null
	)
}

fn receiver_node_shape(cx Checker, ast Ast, node UInt32) String {
	if node == AST_NONE or ast.tag(
		node
	) != NK_TYPE_REF { return "VAR" }

	name_id := ast.lhs(node)
	ex := ast.rhs(node).to_int()

	if name_id == 0 {
		if ex + 1 < ast.extra.length() and ast.extra[ex] == 2 {
			return f"{receiver_node_shape(cx, ast, ast.extra[ex + 1])}?"
		}
		if ex + 2 < ast.extra.length() and ast.extra[ex] == 3 {
			return f"{receiver_node_shape(cx, ast, ast.extra[ex + 1])}!{receiver_node_shape(cx, ast, ast.extra[ex + 2])}"
		}

		return "VAR"
	}

	name := ast.strings.get(name_id)
	if not is_concrete_type_name(cx, name) { return "VAR" }

	var out = name.clone()

	if ex + 1 < ast.extra.length() {
		argc := ast.extra[ex + 1].to_int()

		if argc > 0 {
			parts := (0..argc).map(
				k => receiver_node_shape(cx, ast, ast.extra[ex + 2 + k])
			)
			out = f"{out}[{parts.join(", ")}]"
		}
	}

	return out
}

fn receiver_slot_shapes(cx Checker, ast Ast, decl UInt32) List[String] {
	args := ast.receiver_args(decl)
	if not args.is_empty() {
		return args.map(n => receiver_node_shape(cx, ast, n))
	}

	rc := ast.receiver_type_param_count(decl)
	tparams := ast.type_params(decl)
	var out = List[String]()

	for i in 0..rc {
		if i < tparams.length() and is_concrete_type_name(cx, tparams[i]) {
			out.append(tparams[i].clone())
		} else {
			out.append("VAR")
		}
	}

	return out
}

fn receiver_slot_bounds(ast Ast, decl UInt32, slot Int) String {
	infos := ast.type_param_info(decl)
	if slot < 0 or slot >= infos.length() { return "" }

	var names = infos[slot].bounds.filter(
		b => ast.tag(b) == NK_TYPE_REF and ast.lhs(b) != 0
	).map(b => ast.strings.get(ast.lhs(b)).clone())
	names.sort()
	return names.join("+")
}

fn forms_overlap(cx Checker, ast Ast, decl, prev UInt32) Bool {
	a := receiver_slot_shapes(cx, ast, decl)
	b := receiver_slot_shapes(cx, ast, prev)
	if a.length() != b.length() or a.is_empty() { return false }

	var same = true

	for i in 0..a.length() {
		sa := a[i]
		sb := b[i]

		if sa == "VAR" and sb == "VAR" {
			if receiver_slot_bounds(ast, decl, i) != receiver_slot_bounds(ast, prev, i) {
				return false
			}
		} else if sa != sb {
			same = false
			if not sa.contains("VAR") and not sb.contains("VAR") {
				return false
			}
		}
	}

	return not same
}

fn check_fn_decl_limits(
	var cx Checker,
	mod Module,
	decl UInt32,
	pcount Int,
	is_method Bool,
) Void {
	if pcount > MAX_FUNCTION_PARAMS {
		pstart := mod.ast.fn_param_start(decl, MAX_FUNCTION_PARAMS)
		f := mod.ast.span(decl).file
		cx.report(
			Span(f, pstart, pstart),
			"MS3000",
			"a function takes at most 32 parameters; pass a record instead",
		)
	}

	all_tparams := mod.ast.type_params(decl)

	if all_tparams.length() > MAX_FUNCTION_TYPE_PARAMS {
		f := mod.ast.span(decl).file

		if is_method {
			ns := method_name_start(mod.source, mod.ast.name_span(decl).start)
			cx.report(
				Span(f, ns, ns),
				"MS3000",
				"a method takes at most 16 type parameters, its receiver's included; group related ones into a record type",
			)
		} else {
			cx.report(
				type_param_span_at(
					mod.source,
					mod.ast.name_span(decl).end,
					f,
					MAX_FUNCTION_TYPE_PARAMS,
				),
				"MS3000",
				"a function takes at most 16 type parameters; group related ones into a record type",
			)
		}
	}

	check_default_type_param_order(
		cx,
		mod.source,
		mod.ast,
		decl,
		mod.ast.receiver_type_param_count(decl),
	)
}

fn check_same_module_method(
	var cx Checker,
	graph ProjectGraph,
	mod Module,
	decl,
	rty UInt32,
	recv_base,
	raw_name String,
	var seen_methods Map[String, List[UInt32]],
) Void {
	expected_tp := receiver_decl_tparams(cx, graph, rty)
	got_args := receiver_arg_count(mod.ast, decl)
	if not expected_tp.is_empty() and got_args != expected_tp.length() {
		cx.report(
			mod.ast.span(decl).clone(),
			"MS3000",
			f"a method of {recv_base} names one receiver argument per type parameter, as in 'fn {recv_base}[{expected_tp.join(", ")}].name()'",
		)
	}

	mkey := f"{recv_base}.{raw_name}"
	prevs := seen_methods.get(mkey) or []

	if expected_tp.is_empty() and not prevs.is_empty() {
		ns := method_name_start(mod.source, mod.ast.name_span(decl).start)
		cx.report(
			Span(mod.ast.span(decl).file, ns, ns),
			"MS3000",
			f"duplicate operation {raw_name}; rename or remove one of them",
		)
		cx.ambiguous_methods.add(mkey.clone())
	} else {
		for prev in prevs {
			if forms_overlap(cx, mod.ast, decl, prev) {
				ns := method_name_start(mod.source, mod.ast.name_span(decl).start)
				cx.report(
					Span(mod.ast.span(decl).file, ns, ns),
					"MS3010",
					f"duplicate or overlapping implementation of {raw_name} on {recv_base}: another receiver form of the same type could match the same application",
				)
				break
			}
		}
	}

	var next_prevs = prevs.clone()
	next_prevs.append(decl)
	seen_methods[mkey] = next_prevs
}

fn is_user_extern(cx Checker, graph ProjectGraph, ty UInt32) Bool {
	if not is_struct_ty(ty) { return false }

	sid := struct_idx(ty)
	if (
		sid < 0
		or sid >= cx.struct_decl_nodes.length()
		or sid >= cx.struct_mod_ids.length()
	) {
		return false
	}

	home := cx.struct_mod_ids[sid]
	if home < 0 or home >= graph.modules.length() or graph.modules[home].is_stdlib {
		return false
	}

	decl := cx.struct_decl_nodes[sid]
	if graph.modules[home].ast.tag(decl) != NK_EXTERN_TYPE { return false }

	return (
		cx.hir.structs[sid].type_args.is_empty()
		and graph.modules[home].ast.type_params(decl).is_empty()
	)
}

fn crosses_element(cx Checker, graph ProjectGraph, ty UInt32) Bool {
	return (
		is_numeric_type(ty)
		or ty == TY_BOOL
		or ty == TY_STRING
		or is_bytes_repr(ty)
		or is_c_pointer(cx, ty)
		or is_nullable_c_pointer(cx, ty)
		or is_user_extern(cx, graph, ty)
	)
}

fn crosses_native(cx Checker, graph ProjectGraph, ty UInt32) Bool {
	// A C struct passes by value, as C passes a struct.
	if is_c_struct(cx, ty) { return true }
	if is_list_ty(ty) { return crosses_element(cx, graph, cx.list_elem(ty)) }

	return crosses_element(cx, graph, ty)
}

fn crosses_callback(cx Checker, graph ProjectGraph, ty UInt32) Bool {
	fi := fn_ty_idx(ty)
	params := cx.hir.fn_sig_params[fi]
	ret := cx.hir.fn_sig_rets[fi]
	result_ok := (
		ret == TY_VOID
		or (
			crosses_element(cx, graph, ret)
			and not is_user_extern(cx, graph, ret)
		)
	)
	if params.length() > MAX_CALLBACK_PARAMS or not result_ok { return false }

	for pty in params {
		if not crosses_element(cx, graph, pty) { return false }
	}
	return true
}

// What C itself can take or return: a C value, a C struct, an opaque C type, or (as
// a result) Void.
fn c_type(cx Checker, graph ProjectGraph, ty UInt32) Bool {
	return (
		is_c_value(cx, ty)
		or is_c_struct(cx, ty)
		or is_user_extern(cx, graph, ty)
		or ty == TY_VOID
	)
}

// An extern that passes a C struct is a C function: every parameter and its result
// are C types.
fn check_c_function(
	var cx Checker,
	graph ProjectGraph,
	ast Ast,
	decl UInt32,
	ex Int,
	raw_name String,
	file UInt32,
	pnames List[String],
	ptypes List[UInt32],
	poff,
	pcount Int,
	ret_node,
	ret_ty UInt32,
) Void {
	errno_inner := c_errno_inner(cx, ret_ty)
	eff_ret := if errno_inner != TY_ERROR { errno_inner } else { ret_ty }
	var any = is_c_struct(cx, eff_ret)
	for i in 0..pcount {
		any = any or is_c_struct(cx, ptypes[poff + i])
	}
	if not any { return }

	lead := f"extern fn {raw_name} passes a C struct by value, so it is a C function, and its"
	tail := "which C cannot take; a C function takes sized numbers, Int, Float, Bool, Ptr and C structs (extern types with fields)"

	for i in 0..pcount {
		ty := ptypes[poff + i]
		pstart := ast.fn_param_start(decl, i)
		check_c_struct_bytes(
			cx,
			raw_name,
			f"passes parameter {pnames[poff + i]} as",
			ty,
			Span(file, pstart, pstart),
		)
		if ty == TY_ERROR or c_type(cx, graph, ty) { continue }

		cx.report(
			Span(file, pstart, pstart),
			"MS3000",
			f"{lead} parameter {pnames[poff + i]} has type {extern_type_name(cx.hir, ty)}, {tail}",
		)
	}

	if ret_node != AST_NONE {
		rstart := ast.span(ret_node).start
		check_c_struct_bytes(
			cx,
			raw_name,
			"returns",
			eff_ret,
			Span(file, rstart, rstart),
		)
	}

	if ret_node != AST_NONE and ret_ty != TY_ERROR and not c_type(cx, graph, ret_ty) {
		rstart := ast.span(ret_node).start
		cx.report(
			Span(file, rstart, rstart),
			"MS3000",
			f"{lead} result has type {extern_type_name(cx.hir, ret_ty)}, {tail}",
		)
	}
}

fn reportable_extern_error(cx Checker, err_ty UInt32) Bool {
	if not is_enum_ty(err_ty) { return false }

	eid := enum_idx(err_ty)
	if eid < 0 or eid >= cx.hir.enums.length() { return false }

	en := cx.hir.enums[eid]
	if en.case_names.is_empty() { return false }

	for i in 0..en.flat_field_types.length() {
		fname := if i < en.flat_field_names.length() {
			en.flat_field_names[i].clone()
		} else {
			""
		}
		fty := en.flat_field_types[i]
		is_code := fname == "code" and fty == TY_INT
		is_msg := fname == "message" and fty == TY_STRING
		if not is_code and not is_msg { return false }
	}

	return true
}

fn extern_type_name(hir HirModule, ty UInt32) String {
	if is_nullable_ty(ty) {
		inner := nullable_inner(ty)
		if is_struct_ty(inner) and hir.structs[struct_idx(inner)].is_c_ptr {
			return type_show(hir, ty)
		}

		return "Nullable"
	}

	if is_result_ty(ty) { return "Result" }
	if is_list_ty(ty) { return "List" }
	if is_map_ty(ty) { return "Map" }
	if is_set_ty(ty) { return "Set" }
	if is_promise_ty(ty) { return "Promise" }

	if is_struct_ty(ty) {
		st := hir.structs[struct_idx(ty)]
		if st.is_c_ptr { return type_show(hir, ty) }

		return declared_name(st.name)
	}

	if is_enum_ty(ty) { return declared_name(hir.enums[enum_idx(ty)].name) }
	if is_fn_ty(ty) { return type_show(hir, ty) }

	return type_display(ty)
}

fn type_param_ref_name(ast Ast, node UInt32, tparam_set Set[String]) String {
	if tparam_set.is_empty() or node == AST_NONE { return "" }
	if ast.tag(node) != NK_TYPE_REF { return "" }

	name_id := ast.lhs(node)
	if name_id == 0 { return "" }

	nm := ast.strings.get(name_id)
	if tparam_set.contains(nm) { return nm.clone() }

	return ""
}

fn check_extern_result(
	var cx Checker,
	graph ProjectGraph,
	move span Span,
	ret_ty UInt32,
) Void {
	errno_inner := c_errno_inner(cx, ret_ty)

	if errno_inner != TY_ERROR {
		if errno_inner == TY_VOID {
			shown := type_show(cx.hir, ret_ty)
			cx.report(
				span,
				"MS3000",
				f"extern result {shown} cannot wrap Void; wrap the C return value type instead",
			)
			return
		}

		if is_c_pointer(cx, errno_inner) {
			shown := type_show(cx.hir, errno_inner)
			cx.report(
				span,
				"MS3000",
				f"extern result has non-null pointer type {shown}; C may return NULL, so write {shown}?",
			)
			return
		}

		if not is_c_value(cx, errno_inner) and not is_c_struct(cx, errno_inner) {
			shown := type_show(cx.hir, ret_ty)
			inner_s := type_show(cx.hir, errno_inner)
			cx.report(
				span,
				"MS3000",
				f"extern result {shown} wraps non-C type {inner_s}; CErrno and CLastError wrap sized numbers, Int, Float, Bool, nullable Ptr/ConstPtr, or C structs",
			)
			return
		}

		if has_non_null_nested_ptr(cx, errno_inner) {
			shown := type_show(cx.hir, errno_inner)
			cx.report(
				span,
				"MS3000",
				f"extern result points at a non-null pointer in {shown}; C can write NULL through it, so make the inner pointer nullable",
			)
		}

		return
	}

	if is_result_ty(ret_ty) {
		ok_ty := cx.result_ok(ret_ty)
		err_ty := cx.result_err(ret_ty)

		if (
			ok_ty != TY_VOID
			and (
				not crosses_native(cx, graph, ok_ty)
				or is_c_struct(cx, ok_ty)
			)
		) {
			tname := extern_type_name(cx.hir, ok_ty)
			cx.report(
				span,
				"MS3000",
				f"extern Result value has type {tname}, which cannot cross the native boundary; an extern Result holds {EXTERN_CROSSES}, or Void",
			)
		} else if not reportable_extern_error(cx, err_ty) {
			ename := extern_type_name(cx.hir, err_ty)
			cx.report(
				span,
				"MS3000",
				f"extern error type {ename} must be an alternative whose cases carry nothing, `code Int`, `message String`, or both; the native returns the status 1 + the case index and fills code_out and message_out",
			)
		}

		return
	}

	if is_c_pointer(cx, ret_ty) {
		shown := type_show(cx.hir, ret_ty)
		cx.report(
			span,
			"MS3000",
			f"extern result has non-null pointer type {shown}; C may return null, so write {shown}?",
		)
		return
	}

	if has_non_null_nested_ptr(cx, ret_ty) {
		cx.report(span, "MS3000", nested_ptr_message(cx, ret_ty))
		return
	}

	if ret_ty != TY_VOID and not crosses_native(cx, graph, ret_ty) {
		tname := extern_type_name(cx.hir, ret_ty)
		cx.report(
			span,
			"MS3000",
			f"extern result has type {tname}, which cannot cross the native boundary; an extern returns {EXTERN_CROSSES}, Void, or a Result of one",
		)
	}
}

fn validate_extern_fn(
	var cx Checker,
	graph ProjectGraph,
	mi Int,
	decl UInt32,
	raw_name String,
	ex,
	pcount Int,
	has_recv Bool,
	pnames List[String],
	ptypes List[UInt32],
	pvars List[Bool],
	pmodes List[UInt32],
	ret_node,
	ret_ty UInt32,
) Void {
	mod := graph.modules[mi]
	decl_span := extern_decl_span(mod.source, mod.ast.span(decl))
	link_sym := mod.ast.extern_link_name(decl)
	check_sym := if not link_sym.is_empty() { link_sym } else { raw_name.clone() }
	if check_sym.starts_with("msrt_") or check_sym.starts_with("msstd_") {
		cx.report(
			decl_span.clone(),
			"MS3000",
			f"extern fn {raw_name} names a runtime-internal symbol; msrt_ and msstd_ natives are reserved for bundled standard modules, so call the standard library instead",
		)
	}

	tparams := mod.ast.type_params(decl)
	var tparam_set = Set[String]()
	for tp in tparams {
		tparam_set.add(tp.clone())
	}
	if not tparams.is_empty() {
		cx.report(
			decl_span.clone(),
			"MS3000",
			"an extern fn cannot be generic; declare the concrete types the native symbol takes",
		)
	}

	poff := if has_recv { 1 } else { 0 }

	for i in 0..pcount {
		pn := pnames[poff + i]
		ty := ptypes[poff + i]
		is_var := pvars[poff + i]
		pmode := if poff + i < pmodes.length() { pmodes[poff + i] } else { 0.to_uint32() or 0 }
		has_def := read_fn_param_default(mod.ast, ex, pcount, i) != AST_NONE
		pstart := mod.ast.fn_param_start(decl, i)
		pspan := Span(decl_span.file, pstart, pstart)
		pt_node := read_fn_param_type_node(mod.ast, ex, pcount, i)
		tp_name := type_param_ref_name(mod.ast, pt_node, tparam_set)

		if is_var {
			cx.report(
				pspan,
				"MS3000",
				f"extern parameter {pn} cannot be var; a native borrows its arguments",
			)
		} else if (pmode == 1 and not is_fn_ty(ty)) or pmode == 2 {
			kind := if pmode == 1 { "move" } else { "hold" }
			cx.report(
				pspan,
				"MS3000",
				f"extern parameter {pn} cannot be {kind}; a native borrows its arguments",
			)
		} else if has_def {
			cx.report(
				pspan,
				"MS3000",
				f"extern parameter {pn} cannot have a default; the native symbol takes every argument",
			)
		} else if ty != TY_ERROR and is_fn_ty(ty) {
			if not crosses_callback(cx, graph, ty) {
				shown := type_show(cx.hir, ty)
				cx.report(
					pspan,
					"MS3000",
					f"extern parameter {pn} has type {shown}, which cannot cross the native boundary; a function an extern takes has at most {MAX_CALLBACK_PARAMS} parameters of sized numbers, Bool, String, Bytes or extern types this program declares, and returns a number, Bool, String, Bytes or Void",
				)
			}
		} else if not tp_name.is_empty() {
			cx.report(
				pspan,
				"MS3000",
				f"extern parameter {pn} has type {tp_name}, which cannot cross the native boundary; an extern takes sized numbers, Bool, String, Bytes, Ptr, extern types this program declares, Lists of them, and functions of them",
			)
		} else if ty != TY_ERROR and has_non_null_nested_ptr(cx, ty) {
			cx.report(pspan, "MS3000", nested_ptr_message(cx, ty))
		} else if (
			ty != TY_ERROR
			and not cx.has_error_ty(ty)
			and not crosses_native(cx, graph, ty)
		) {
			tname := extern_type_name(cx.hir, ty)
			cx.report(
				pspan,
				"MS3000",
				f"extern parameter {pn} has type {tname}, which cannot cross the native boundary; an extern takes sized numbers, Bool, String, Bytes, Ptr, extern types this program declares, Lists of them, and functions of them",
			)
		}
	}

	check_c_function(
		cx,
		graph,
		mod.ast,
		decl,
		ex,
		raw_name,
		decl_span.file,
		pnames,
		ptypes,
		poff,
		pcount,
		ret_node,
		ret_ty,
	)

	if ret_node != AST_NONE {
		rstart := mod.ast.span(ret_node).start
		rspan := Span(decl_span.file, rstart, rstart)
		ret_tp := type_param_ref_name(mod.ast, ret_node, tparam_set)

		if not ret_tp.is_empty() {
			cx.report(
				rspan,
				"MS3000",
				f"extern result has type {ret_tp}, which cannot cross the native boundary; an extern returns {EXTERN_CROSSES}, Void, or a Result of one",
			)
		} else if ret_ty != TY_ERROR and not cx.has_error_ty(ret_ty) {
			check_extern_result(cx, graph, rspan, ret_ty)
		}
	}
}

export fn register_project_funcs(
	var cx Checker,
	graph ProjectGraph,
	mod_structs,
	mod_enums List[Map[String, UInt32]],
	var mod_fns List[Map[String, UInt32]],
) Void {
	for mid_u in graph.topo_order {
		mi := mid_u.to_int()
		mod := graph.modules[mi]
		cx.scope_mod = mi

		var reported_bad_receivers = Set[String]()
		var seen_methods = Map[String, List[UInt32]]()

		for decl in mod.ast.decls {
			if mod.ast.tag(decl) == NK_INTERFACE_DECL {
				iname := mod.ast.strings.get(mod.ast.lhs(decl)).clone()
				iex := mod.ast.rhs(decl).to_int()
				mc := mod.ast.extra[iex + 1].to_int()
				rty := cx.resolve_type(iname)
				if not is_struct_ty(rty) { continue }

				saved_self := cx.type_subst.get("Self")
				cx.type_subst["Self"] = rty

				for m_i in 0..mc {
					mdecl := mod.ast.extra[iex + 2 + m_i]
					if mod.ast.tag(mdecl) != NK_FN_DECL { continue }

					// A generic interface or method names type parameters that are
					// not types of the module.
					names_unknowns := (
						not mod.is_stdlib
						and mod.ast.type_params(decl).is_empty()
						and mod.ast.type_params(
							mdecl
						).is_empty()
					)
					mname := mod.ast.strings.get(mod.ast.lhs(mdecl)).clone()
					mex := mod.ast.rhs(mdecl).to_int()
					mret_name := mod.ast.strings.get(mod.ast.extra[mex]).clone()
					mpcount := mod.ast.extra[mex + 2].to_int()
					var mpnames = List[String]()
					var mptypes = List[UInt32]()
					var mpvars = List[Bool]()
					var mpdefs = List[UInt32]()
					mpnames.append("self")
					mptypes.append(rty)
					mpvars.append(false)
					mpdefs.append(HIR_NONE)

					for pi in 0..mpcount {
						pn := mod.ast.strings.get(
							mod.ast.extra[mex + 3 + pi * 2]
						).clone()
						pt_name := mod.ast.strings.get(
							mod.ast.extra[mex + 4 + pi * 2]
						).clone()
						pt_node := read_fn_param_type_node(mod.ast, mex, mpcount, pi)
						pt := if pt_node != AST_NONE {
							resolve_type_node(cx, mod.ast, pt_node)
						} else {
							cx.resolve_type(pt_name)
						}

						if pt_node != AST_NONE and not mod.is_stdlib {
							if type_node_has_nested_self(mod.ast, pt_node, true) {
								cx.report(
									mod.ast.name_span(
										mdecl
									),
									"MS3000",
									"Self can only be a whole parameter or result type of an interface operation; write 'other: Self', not 'List[Self]'",
								)
							} else {
								if names_unknowns {
									check_type_node_unknowns(cx, mod.ast, pt_node)
								}
								check_type_node_value_types(cx, mod.ast, pt_node)
							}
						}

						mpnames.append(pn)
						mptypes.append(pt)
						mpvars.append(read_fn_param_var(mod.ast, mex, mpcount, pi))
						mpdefs.append(HIR_NONE)
					}

					mret_node := read_fn_ret_node(mod.ast, mex, mpcount)

					if mret_node != AST_NONE and not mod.is_stdlib {
						if type_node_has_nested_self(mod.ast, mret_node, true) {
							cx.report(
								mod.ast.name_span(
									mdecl
								),
								"MS3000",
								"Self can only be a whole parameter or result type of an interface operation; write 'other: Self', not 'List[Self]'",
							)
						} else {
							if names_unknowns {
								check_type_node_unknowns(cx, mod.ast, mret_node)
							}
							check_type_node_value_types(cx, mod.ast, mret_node)
						}
					}

					mret_ty := if mret_node != AST_NONE {
						resolve_type_node(cx, mod.ast, mret_node)
					} else {
						cx.resolve_type(mret_name)
					}
					mmangled := f"m{mi}__{iname}__{mname}"
					mid_fn := cx.hir.funcs.length().to_uint32() or 0
					cx.method_fns[mmangled.clone()] = mid_fn
					cx.hir.structs[struct_idx(rty)].iface_methods.append(mid_fn)
					cx.body_nodes.append(AST_NONE)
					cx.body_mod_ids.append(mi)
					cx.fn_decl_nodes.append(mdecl)
					cx.fn_substs.append(Map[String, UInt32]())
					cx.hir.funcs.append(
						HirFunc(
							id: mid_fn,
							name: mmangled,
							exported: true,
							is_extern: true,
							purity: PURITY_EFFECTFUL,
							param_names: mpnames,
							param_types: mptypes,
							ret_type: mret_ty,
							ret_borrow: ret_is_borrow(
								mod.ast,
								mex,
								mpcount,
							),
							local_names: [],
							local_types: [],
							local_mut: [],
							body: HIR_NONE,
							span: mod.ast.span(
								mdecl
							).clone(),
							param_is_var: mpvars,
							param_modes: iface_param_modes(
								mod.ast,
								mdecl,
								mpcount,
							),
							param_defaults: mpdefs,
						)
					)
				}

				if saved_self != null {
					cx.type_subst["Self"] = saved_self
				} else {
					_old := cx.type_subst.remove("Self")
				}

				continue
			}

			if mod.ast.tag(
				decl
			) != NK_FN_DECL { continue }

			raw_name := mod.ast.strings.get(mod.ast.lhs(decl)).clone()
			ex := mod.ast.rhs(decl).to_int()
			ret_name := mod.ast.strings.get(mod.ast.extra[ex]).clone()
			flags := mod.ast.extra[ex + 1]
			pcount := mod.ast.extra[ex + 2].to_int()
			body_node := mod.ast.extra[ex + 3 + pcount * 2]
			recv_var := is_recv_var_flag(flags)
			recv_idx := ex + 3 + pcount * 2 + 1
			recv_id := if recv_idx < mod.ast.extra.length() {
				mod.ast.extra[recv_idx]
			} else {
				0
			}
			recv_name := if recv_id != 0 {
				mod.ast.strings.get(recv_id).clone()
			} else {
				""
			}

			// A stdlib stub (`fn panic(...) Never { ... }`,
			// `fn List[T].fill(...) { ... }`) of something the runtime has under
			// `msrt_` or `msstd_` followed by
			// `<name>` or `<receiver>_<method>` is that native.
			recv_base := recv_name.slice(
				0,
				recv_name.index_of("[") or recv_name.length(),
			)
			stem := if recv_id == 0 { raw_name.clone() } else { f"{recv_base.lower()}_{raw_name}" }

			// An operation of @std/c.ms (`Ptr[T].read`, `null_ptr`) is the compiler's
			// own: lowering writes it as MIR instructions (`c_op_of`), never as a call.
			c_op := if is_c_module(graph, mi) and is_stub_body(mod.ast, body_node) {
				c_op_of(f"ms_c_{stem}")
			} else {
				C_OP_NONE
			}
			native_sym := if c_op != C_OP_NONE {
				f"ms_c_{stem}"
			} else if pcount > 0 and cx.has_native(f"msrt_{stem}_n") {
				f"msrt_{stem}_n"
			} else if cx.has_native(f"msrt_{stem}") {
				f"msrt_{stem}"
			} else {
				f"msstd_{stem}"
			}
			is_native_stub := (
				mod.is_stdlib
				and not is_extern_flag(flags)
				and is_stub_body(mod.ast, body_node)
				and (cx.has_native(native_sym) or c_op != C_OP_NONE)
			)
			is_ext := is_extern_flag(flags) or is_native_stub
			var pnames = List[String]()
			var ptypes = List[UInt32]()
			var pvars = List[Bool]()
			var pmodes = List[UInt32]()
			var pdefs = List[UInt32]()
			is_gen_fn := not mod.ast.type_params(decl).is_empty()
			if not mod.is_stdlib {
				check_fn_decl_limits(cx, mod, decl, pcount, recv_id != 0)
			}

			if recv_id != 0 {
				if (
					not mod.is_stdlib
					and mod_structs[mi].get(recv_base) == null
					and mod_enums[mi].get(recv_base) == null
					and declares_nominal_name(mod.ast, recv_base)
				) {
					if not reported_bad_receivers.contains(recv_base) {
						reported_bad_receivers.add(recv_base.clone())
						cx.report(
							mod.ast.span(decl).clone(),
							"MS3012",
							"implementation receiver must be nominal source data; declare methods on a type or enum you declare, such as 'fn Point.show() String { ... }', not on built-in or function types",
						)
					}

					continue
				}

				var rty = cx.resolve_type(recv_name)

				if rty == TY_ERROR and cx.type_sets.contains(recv_base) {
					rty = type_variable(cx, "Self", mi, false)
					cx.bounded_var_declared_bounds[rty] = [recv_base.clone()]
				} else if not mod.is_stdlib and rty != TY_ERROR {
					var home = -1

					if is_struct_ty(rty) {
						sid := struct_idx(rty)
						if sid >= 0 and sid < cx.struct_mod_ids.length() {
							home = cx.struct_mod_ids[sid]
						}
					} else if is_enum_ty(rty) {
						eid := enum_idx(rty).to_uint32() or 0
						home = cx.enum_mod_ids.get(eid) or -1
					}

					if home >= 0 and home != mi {
						cx.report(
							mod.ast.span(decl).clone(),
							"MS3000",
							f"inherent methods belong in the module that declares {recv_name}; to add operations to another module's type, write a free function or a wrapper type",
						)
					} else if home == mi {
						check_same_module_method(
							cx,
							graph,
							mod,
							decl,
							rty,
							recv_base,
							raw_name,
							seen_methods,
						)
					}
				}

				pnames.append("self")
				ptypes.append(rty)
				cx.type_subst["Self"] = ptypes[0]
				pvars.append(recv_var)
				pmodes.append(
					if is_recv_move_flag(flags) {
						1
					} else if is_recv_hold_flag(flags) {
						2
					} else {
						0
					}
				)
				pdefs.append(HIR_NONE)
			}

			saved_subst := cx.type_subst.clone()
			var bad_recv_tparams = List[Int]()
			var bad_recv_names = List[String]()

			if is_gen_fn and not mod.is_stdlib {
				tparams := mod.ast.type_params(decl)
				targs := arguments(cx, mod.ast, decl, mi)
				recv_tpc := mod.ast.receiver_type_param_count(decl)
				var expected_tp = List[String]()
				if recv_id != 0 and not ptypes.is_empty() and ptypes[0] != TY_ERROR {
					expected_tp = receiver_decl_tparams(cx, graph, ptypes[0])
				}

				has_recv_pat := not mod.ast.receiver_args(decl).is_empty()

				for ti in 0..tparams.length() {
					if (
						not has_recv_pat
						and ti < recv_tpc
						and not expected_tp.is_empty()
						and (
							ti >= expected_tp.length()
							or tparams[ti] != expected_tp[
								ti
							]
						)
					) {
						if cx.resolve_type(tparams[ti]) == TY_ERROR {
							bad_recv_tparams.append(ti)
							bad_recv_names.append(tparams[ti].clone())
						}

						continue
					}

					if (
						has_recv_pat
						and ti < recv_tpc
						and cx.resolve_type(
							tparams[ti]
						) != TY_ERROR
					) {
						continue
					}

					if ti < targs.length() {
						cx.type_subst[tparams[ti].clone()] = targs[ti]
					}
				}
			}

			var seen_params = Set[String]()

			for i in 0..pcount {
				pn := mod.ast.strings.get(mod.ast.extra[ex + 3 + i * 2]).clone()

				if not mod.is_stdlib and pn != "_" {
					if seen_params.contains(pn) {
						pstart := mod.ast.fn_param_start(decl, i)
						cx.report(
							Span(
								mod.ast.span(decl).file,
								pstart,
								pstart,
							),
							"MS3000",
							f"duplicate parameter or field {pn}; each name may appear once, so rename one",
						)
					} else {
						seen_params.add(pn.clone())
					}
				}

				pt_name := mod.ast.strings.get(mod.ast.extra[ex + 4 + i * 2]).clone()
				pt_node := read_fn_param_type_node(mod.ast, ex, pcount, i)
				pt := if pt_node != AST_NONE {
					resolve_type_node(cx, mod.ast, pt_node)
				} else {
					cx.resolve_type(pt_name)
				}

				if not mod.is_stdlib {
					if pt_node != AST_NONE {
						if bad_recv_tparams.is_empty() {
							check_signature_unknowns(cx, mod, decl, pt_node)
						} else {
							check_type_node_unknowns(cx, mod.ast, pt_node)
						}

						check_type_node_value_types(cx, mod.ast, pt_node)
					} else if (
						pt == TY_ERROR
						and not pt_name.is_empty()
						and not is_gen_fn
					) {
						report_unknown_type(cx, mod.ast.span(decl).clone(), pt_name)
					}
				}

				pnames.append(pn)
				ptypes.append(pt)
				pvars.append(read_fn_param_var(mod.ast, ex, pcount, i))
				pmodes.append(mod.ast.fn_param_mode(decl, i))
				pdefs.append(HIR_NONE)
			}

			mangled := mangle_project_fn(cx, mi, raw_name, is_ext, recv_name)
			link_sym := if is_extern_flag(flags) {
				mod.ast.extern_link_name(decl)
			} else {
				""
			}
			fn_name := if not link_sym.is_empty() {
				link_sym
			} else if is_native_stub {
				native_sym.clone()
			} else {
				mangled.clone()
			}
			ret_node := read_fn_ret_node(mod.ast, ex, pcount)
			ret_ty := if ret_node != AST_NONE {
				resolve_type_node(cx, mod.ast, ret_node)
			} else {
				cx.resolve_type(ret_name)
			}

			if not mod.is_stdlib {
				if ret_node != AST_NONE {
					if bad_recv_tparams.is_empty() {
						check_signature_unknowns(cx, mod, decl, ret_node)
					} else {
						check_type_node_unknowns(cx, mod.ast, ret_node)
					}

					check_type_node_value_types(cx, mod.ast, ret_node)
				} else if (
					ret_ty == TY_ERROR
					and not ret_name.is_empty()
					and not is_gen_fn
				) {
					report_unknown_type(cx, mod.ast.span(decl).clone(), ret_name)
				}

				for bi in 0..bad_recv_tparams.length() {
					report_unknown_type(
						cx,
						type_param_span_at(
							mod.source,
							mod.ast.span(decl).start,
							mod.ast.span(decl).file,
							bad_recv_tparams[bi],
						),
						bad_recv_names[bi],
					)
				}
			}

			cx.type_subst = saved_subst
			if not mod.is_stdlib {
				if is_extern_flag(flags) {
					validate_extern_fn(
						cx,
						graph,
						mi,
						decl,
						raw_name,
						ex,
						pcount,
						recv_id != 0,
						pnames,
						ptypes,
						pvars,
						pmodes,
						ret_node,
						ret_ty,
					)
				}
			}

			id := cx.hir.funcs.length().to_uint32() or 0

			if recv_id != 0 {
				cx.method_fns[mangled.clone()] = id
			} else {
				mod_fns[mi][raw_name.clone()] = id
			}

			cx.body_nodes.append(body_node)
			cx.body_mod_ids.append(mi)
			cx.fn_decl_nodes.append(decl)
			cx.fn_substs.append(cx.type_subst.clone())
			cx.type_subst = Map[String, UInt32]()
			cx.hir.funcs.append(
				HirFunc(
					id: id,
					name: fn_name,
					exported: (flags % 2) == 1,
					is_extern: is_ext,
					c_op: c_op,
					// An extern of a standard module is the runtime's own (`msrt_`,
					// `msstd_`) and takes the native convention; any other symbol is
					// C's, as in a program.
					is_c_abi: is_extern_flag(flags) and (
						not mod.is_stdlib
						or is_c_module(graph, mi)
						or not (
							raw_name.starts_with("msrt_")
							or raw_name.starts_with(
								"msstd_"
							)
						)
					),
					is_variadic: is_extern_flag(
						flags
					) and mod.ast.is_variadic_decl(decl),
					purity: if is_ext { PURITY_EFFECTFUL } else { PURITY_TOTAL },
					param_names: pnames.clone(),
					param_types: ptypes.clone(),
					ret_type: ret_ty,
					ret_borrow: ret_is_borrow(mod.ast, ex, pcount),
					local_names: [],
					local_types: [],
					local_mut: [],
					body: HIR_NONE,
					span: mod.ast.span(decl).clone(),
					param_is_var: pvars.clone(),
					param_modes: pmodes.clone(),
					param_defaults: pdefs.clone(),
					is_stdlib: mod.is_stdlib,
				)
			)
			if not mod.is_stdlib { cx.hir.record_ast_decl(mod.id, decl, id) }

			// A method declared on a type set (`type Length = Meters | Feet`) is
			// expanded onto each concrete member type with `Self` bound to that member.
			if recv_id != 0 and cx.type_sets.contains(recv_base) {
				cx.body_nodes[id.to_int()] = AST_NONE

				var ts_queue = List[String]()
				ts_queue.append(recv_base.clone())

				var ts_seen = Set[String]()
				var ts_members = List[String]()

				while not ts_queue.is_empty() {
					cur_ts := ts_queue.pop() or ""
					if ts_seen.contains(cur_ts) { continue }

					ts_seen.add(cur_ts.clone())

					sub := cx.type_sets.get(cur_ts)

					if sub != null {
						ts_queue.extend(sub.clone())
					} else {
						ts_members.append(cur_ts)
					}
				}

				for m_name in ts_members {
					m_rty := cx.resolve_type(m_name)
					if m_rty == TY_ERROR { continue }

					var m_subst = Map[String, UInt32]()
					m_subst["Self"] = m_rty
					cx.type_subst = m_subst.clone()

					var m_ptypes = [m_rty]

					for pi in 0..pcount {
						pt_name := mod.ast.strings.get(
							mod.ast.extra[ex + 4 + pi * 2]
						).clone()
						pt_node := read_fn_param_type_node(mod.ast, ex, pcount, pi)
						m_pt := if pt_node != AST_NONE {
							resolve_type_node(cx, mod.ast, pt_node)
						} else {
							cx.resolve_type(pt_name)
						}
						m_ptypes.append(m_pt)
					}

					m_ret_ty := if ret_node != AST_NONE {
						resolve_type_node(cx, mod.ast, ret_node)
					} else {
						cx.resolve_type(ret_name)
					}
					m_sname := if is_struct_ty(m_rty) {
						cx.hir.structs[struct_idx(m_rty)].name.clone()
					} else if is_enum_ty(m_rty) {
						cx.hir.enums[enum_idx(m_rty)].name.clone()
					} else {
						m_name.clone()
					}
					m_mangled := f"{m_sname}__{raw_name}"
					m_fn_name := m_mangled.clone()
					m_id := cx.hir.funcs.length().to_uint32() or 0
					cx.method_fns[m_mangled.clone()] = m_id
					cx.body_nodes.append(body_node)
					cx.body_mod_ids.append(mi)
					cx.fn_decl_nodes.append(decl)
					cx.fn_substs.append(m_subst)
					cx.type_subst = Map[String, UInt32]()
					cx.hir.funcs.append(
						HirFunc(
							id: m_id,
							name: m_fn_name,
							exported: (flags % 2) == 1,
							is_extern: is_ext,
							c_op: c_op,
							purity: if is_ext { PURITY_EFFECTFUL } else { PURITY_TOTAL },
							param_names: pnames.clone(),
							param_types: m_ptypes,
							ret_type: m_ret_ty,
							ret_borrow: ret_is_borrow(
								mod.ast,
								ex,
								pcount,
							),
							local_names: [],
							local_types: [],
							local_mut: [],
							body: HIR_NONE,
							span: mod.ast.span(
								decl
							).clone(),
							param_is_var: pvars.clone(),
							param_modes: pmodes.clone(),
							param_defaults: pdefs.clone(),
							is_stdlib: mod.is_stdlib,
						)
					)
				}
			}
		}
	}
}
// The functions module `mi` names: its own and the ones it imports, by the name it
// uses.
