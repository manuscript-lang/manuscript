// Shared type-checker state, type interning, and leaf HIR emitters.
import (
	HIR_NONE,
	HK_BLOCK,
	HK_CALL,
	HK_CMP_GT,
	HK_CMP_LT,
	HK_EXPR_STMT,
	HK_FLOAT_LIT,
	HK_IF,
	HK_INT_LIT,
	HK_LOCAL_ADDR,
	HK_LOCAL_GET,
	HK_MAP_NEW,
	HK_NULL,
	HK_RETURN,
	HK_STRUCT_INIT,
	HK_STR_LIT,
	HirFunc,
	HirModule,
	HirStruct,
	PURITY_EFFECTFUL from "./hir.ms",
	StdExportIndex, std_export_index_new from "./std_exports.ms",
	TY_BOOL,
	TY_BYTES,
	TY_ENUM_BASE,
	TY_ERROR,
	TY_FN_BASE,
	TY_INT,
	TY_LIST_BASE,
	TY_MAP_BASE,
	TY_PROMISE_BASE,
	TY_RESULT_BASE,
	TY_STRING,
	TY_STRUCT_BASE,
	TY_VOID,
	enum_idx,
	is_enum_ty,
	is_list_ty,
	is_map_ty,
	is_nullable_ty,
	is_promise_ty,
	is_result_ty,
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
	AST_NONE, Ast from "@syntax/ast.ms",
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

export type Checker {
	hir HirModule
	fn_index Map[String, UInt32]
	struct_index Map[String, UInt32]
	consts Map[String, Int]
	locals Map[String, UInt32]
	local_names List[String]
	local_types List[UInt32]
	local_mut List[Bool]
	current_ret UInt32
	current_purity UInt8
	loop_depth Int
	narrowed Map[String, UInt32] = Map[String, UInt32]()
	enum_index Map[String, UInt32] = Map[String, UInt32]()
	pending_funcs List[UInt32] = []
	const_types Map[String, UInt32] = Map[String, UInt32]()
	const_exprs Map[String, ConstDeclRef] = Map[String, ConstDeclRef]()
	iface_types Map[UInt32, Bool] = Map[UInt32, Bool]()
	type_subst Map[String, UInt32] = Map[String, UInt32]()
	mod_asts List[Ast] = []
	mod_struct_scopes List[Map[String, UInt32]] = []
	mod_enum_scopes List[Map[String, UInt32]] = []
	struct_decl_nodes List[UInt32] = []
	struct_mod_ids List[Int] = []
	struct_method_decls List[List[MethodDeclRef]] = []
	method_fns Map[String, UInt32] = Map[String, UInt32]()
	body_nodes List[UInt32] = []
	body_mod_ids List[Int] = []
	fn_decl_nodes List[UInt32] = []
	fn_substs List[Map[String, UInt32]] = []
	mono_structs Map[String, UInt32] = Map[String, UInt32]()
	mono_funcs Map[String, UInt32] = Map[String, UInt32]()
	scope_locals List[List[UInt32]] = []
	moved_locals Map[UInt32, Bool] = Map[UInt32, Bool]()
	inferring_ret Bool = false
	stdlib_root String = ""
	std_exports StdExportIndex = std_export_index_new()
	error_struct_ty UInt32 = 0
	result_intern Map[String, UInt32] = Map[String, UInt32]()
}

fn var Checker.intern_list_ty(elem UInt32) UInt32 {
	for i in 0..self.hir.list_elems.length() {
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
	for i in 0..self.hir.map_keys.length() {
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

fn var Checker.intern_promise_ty(inner UInt32) UInt32 {
	for i in 0..self.hir.promise_inners.length() {
		if self.hir.promise_inners[i] == inner {
			return TY_PROMISE_BASE + (i.to_uint32() or 0)
		}
	}

	idx := self.hir.promise_inners.length().to_uint32() or 0
	self.hir.promise_inners.append(inner)
	return TY_PROMISE_BASE + idx
}

fn Checker.promise_inner(pty UInt32) UInt32 => self.hir.promise_inners[promise_idx(pty)]

fn var Checker.ensure_error_struct() UInt32 {
	if self.error_struct_ty != 0 { return self.error_struct_ty }

	sid := self.hir.structs.length().to_uint32() or 0
	kind_ty := make_nullable_ty(TY_STRING)
	details_ty := self.intern_map_ty(TY_STRING, TY_STRING)
	null_def := self.hir.add_node(HK_NULL, kind_ty, 0, 0, span_none())
	map_def := self.hir.add_node(HK_MAP_NEW, details_ty, 0, 0, span_none())
	self.hir.structs.append(
		HirStruct(
			id: sid,
			name: "Error",
			field_names: ["message", "kind", "details"],
			field_types: [TY_STRING, kind_ty, details_ty],
			field_defaults: [HIR_NONE, null_def, map_def],
		)
	)
	self.struct_decl_nodes.append(AST_NONE)
	self.struct_mod_ids.append(-1)
	self.struct_method_decls.append([])
	self.error_struct_ty = TY_STRUCT_BASE + sid
	self.hir.error_struct_ty = self.error_struct_ty
	return self.error_struct_ty
}

fn var Checker.intern_result_ty(ok_ty, err_ty UInt32) UInt32 {
	key := f"{ok_ty}:{err_ty}"
	existing := self.result_intern.get(key)
	if existing != null { return existing }

	idx := self.hir.result_oks.length().to_uint32() or 0
	self.hir.result_oks.append(ok_ty)
	self.hir.result_errs.append(err_ty)

	rty := TY_RESULT_BASE + idx
	self.result_intern[key] = rty
	return rty
}

fn var Checker.intern_default_result_ty(ok_ty UInt32) UInt32 {
	err_ty := self.ensure_error_struct()
	return self.intern_result_ty(ok_ty, err_ty)
}

fn Checker.result_ok(rty UInt32) UInt32 {
	idx := result_idx(rty)
	if idx < self.hir.result_oks.length() { return self.hir.result_oks[idx] }

	return TY_VOID
}

fn Checker.result_err(rty UInt32) UInt32 {
	idx := result_idx(rty)
	if idx < self.hir.result_errs.length() { return self.hir.result_errs[idx] }

	return self.error_struct_ty
}

fn var Checker.make_error_from_string(msg_h UInt32, move span Span) UInt32 {
	err_ty := self.ensure_error_struct()
	err_sid := struct_idx(err_ty).to_uint32() or 0
	kind_ty := make_nullable_ty(TY_STRING)
	details_ty := self.intern_map_ty(TY_STRING, TY_STRING)
	null_h := self.hir.add_node(HK_NULL, kind_ty, 0, 0, span.clone())
	map_h := self.hir.add_node(HK_MAP_NEW, details_ty, 0, 0, span.clone())
	ex := self.hir.push_extra(3)
	_a := self.hir.push_extra(msg_h)
	_b := self.hir.push_extra(null_h)
	_c := self.hir.push_extra(map_h)
	return self.hir.add_node(HK_STRUCT_INIT, err_ty, err_sid, ex, span)
}

fn var Checker.intern_fn_ty_vars(
	params List[UInt32],
	pvars List[Bool],
	ret UInt32,
) UInt32 {
	for i in 0..self.hir.fn_sig_rets.length() {
		if self.hir.fn_sig_rets[i] != ret { continue }

		ps := self.hir.fn_sig_params[i]
		pvs := self.hir.fn_sig_param_vars[i]
		if ps.length() != params.length() { continue }

		var same = true

		for k in 0..ps.length() {
			pv_old := k < pvs.length() and pvs[k]
			pv_new := k < pvars.length() and pvars[k]
			if ps[k] != params[k] or pv_old != pv_new { same = false }
		}

		if same { return TY_FN_BASE + (i.to_uint32() or 0) }
	}

	idx := self.hir.fn_sig_rets.length().to_uint32() or 0
	self.hir.fn_sig_params.append(params.clone())
	self.hir.fn_sig_param_vars.append(pvars.clone())
	self.hir.fn_sig_rets.append(ret)
	return TY_FN_BASE + idx
}

fn var Checker.intern_fn_ty(params List[UInt32], ret UInt32) UInt32 {
	return self.intern_fn_ty_vars(params, [], ret)
}

fn var Checker.extern_runtime_call(
	sym String,
	ptypes List[UInt32],
	rty UInt32,
	args List[UInt32],
	move span Span,
) UInt32 {
	var fid UInt32 = 0
	existing := self.fn_index.get(sym)

	if existing != null {
		fid = existing
	} else {
		fid = self.hir.funcs.length().to_uint32() or 0

		pnames := (0..ptypes.length()).map(k => f"p{k}")
		pvars := ptypes.map(_t => false)
		pdefs := ptypes.map(_t => HIR_NONE)
		self.fn_index[sym.clone()] = fid
		self.body_nodes.append(AST_NONE)
		self.body_mod_ids.append(0)
		self.fn_decl_nodes.append(AST_NONE)
		self.fn_substs.append(Map[String, UInt32]())
		self.hir.funcs.append(
			HirFunc(
				id: fid,
				name: sym.clone(),
				exported: false,
				is_extern: true,
				purity: PURITY_EFFECTFUL,
				param_names: pnames,
				param_types: ptypes.clone(),
				ret_type: rty,
				local_names: [],
				local_types: [],
				local_mut: [],
				body: HIR_NONE,
				span: span.clone(),
				param_is_var: pvars,
				param_defaults: pdefs,
			)
		)
	}

	self.bump_purity(PURITY_EFFECTFUL)

	ex := self.hir.push_extra(args.length().to_uint32() or 0)
	for a in args { _p := self.hir.push_extra(a) }
	return self.hir.add_node(HK_CALL, rty, fid, ex, span)
}

fn var Checker.resource_close_fn(ty UInt32) UInt32 {
	if not is_struct_ty(ty) { return 0 }

	st := self.hir.structs[struct_idx(ty)]
	if st.is_iface { return 0 }

	cfid := self.fn_index.get(f"{st.name}__close")
	if cfid == null { return 0 }

	self.pending_funcs.append(cfid)
	return cfid
}

fn var Checker.emit_close_for_local(lid UInt32, move span Span) UInt32 {
	if self.moved_locals.contains(lid) { return HIR_NONE }

	lty := self.local_types[lid.to_int()]
	cfid := self.resource_close_fn(lty)
	if cfid == 0 { return HIR_NONE }

	cf := self.hir.funcs[cfid.to_int()].clone()
	if cf.param_types.length() != 1 { return HIR_NONE }

	recv := if not cf.param_is_var.is_empty() and cf.param_is_var[0] {
		self.hir.add_node(HK_LOCAL_ADDR, lty, lid, 0, span.clone())
	} else {
		self.hir.add_node(HK_LOCAL_GET, lty, lid, 0, span.clone())
	}
	ex := self.hir.push_extra(1)
	_r := self.hir.push_extra(recv)
	call_h := self.hir.add_node(HK_CALL, cf.ret_type, cfid, ex, span.clone())
	return self.hir.add_node(HK_EXPR_STMT, TY_VOID, call_h, 0, span)
}

fn var Checker.emit_int_lit(ty UInt32, v Int, move span Span) UInt32 {
	iid := self.hir.add_int(v)
	return self.hir.add_node(HK_INT_LIT, ty, iid, 0, span)
}

fn var Checker.emit_float_lit(ty UInt32, text String, move span Span) UInt32 {
	sid := self.hir.strings.intern(text)
	return self.hir.add_node(HK_FLOAT_LIT, ty, sid, 0, span)
}

fn var Checker.emit_sign_cmp(a, b UInt32, move span Span) UInt32 {
	lt := self.hir.add_node(HK_CMP_LT, TY_BOOL, a, b, span.clone())
	gt := self.hir.add_node(HK_CMP_GT, TY_BOOL, a, b, span.clone())
	m1 := self.emit_int_lit(TY_INT, -1, span.clone())
	p1 := self.emit_int_lit(TY_INT, 1, span.clone())
	z0 := self.emit_int_lit(TY_INT, 0, span.clone())
	ie2 := self.hir.push_extra(p1)
	_e2 := self.hir.push_extra(z0)
	inner := self.hir.add_node(HK_IF, TY_INT, gt, ie2, span.clone())
	ie1 := self.hir.push_extra(m1)
	_e1 := self.hir.push_extra(inner)
	return self.hir.add_node(HK_IF, TY_INT, lt, ie1, span)
}

fn var Checker.emit_str_lit(text String, move span Span) UInt32 {
	sid := self.hir.strings.intern(text)
	return self.hir.add_node(HK_STR_LIT, TY_STRING, sid, 0, span)
}

fn var Checker.emit_block_expr(ty UInt32, stmts List[UInt32], move span Span) UInt32 {
	bex := self.hir.extra.length().to_uint32() or 0
	for st in stmts { _p := self.hir.push_extra(st) }
	return self.hir.add_node(HK_BLOCK, ty, bex, stmts.length().to_uint32() or 0, span)
}

fn Checker.lookup_struct_id(name String) UInt32? {
	s := self.struct_index.get(name)
	if s != null { return s }
	if name == "Error" and self.error_struct_ty != 0 {
		return struct_idx(self.error_struct_ty).to_uint32()
	}

	return null
}

fn Checker.resolve_type(name String) UInt32 {
	sub := self.type_subst.get(name)
	if sub != null { return sub }

	p := resolve_primitive_type(name)
	if p != TY_ERROR { return p }

	s := self.struct_index.get(name)
	if s != null { return TY_STRUCT_BASE + s }

	e := self.enum_index.get(name)
	if e != null { return TY_ENUM_BASE + e }
	if name == "Error" and self.error_struct_ty != 0 { return self.error_struct_ty }

	return TY_ERROR
}

fn Checker.find_field(sty UInt32, field_name String) Int {
	if not is_struct_ty(sty) { return -1 }

	st := self.hir.structs[struct_idx(sty)]
	for i in 0..st.field_names.length() {
		if st.field_names[i] == field_name { return i }
	}
	return -1
}

fn var Checker.report(move span Span, message String) Void {
	self.hir.diags.append(Diagnostic("type", span, message.clone()))
}

fn var Checker.report_resolution(move span Span, message String) Void {
	self.hir.diags.append(Diagnostic("resolution", span, message.clone()))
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
			self.has_error_ty(self.map_key(ty))
			or self.has_error_ty(self.map_val(ty))
		)
	}
	if is_promise_ty(ty) {
		return self.has_error_ty(self.promise_inner(ty))
	}

	return false
}

fn var Checker.bump_purity(p UInt8) Void {
	if p > self.current_purity { self.current_purity = p }
}

fn var Checker.declare_local(name String, ty UInt32, mutable Bool) UInt32 {
	id := self.local_names.length().to_uint32() or 0
	self.local_names.append(name.clone())
	self.local_types.append(ty)
	self.local_mut.append(mutable)
	self.locals[name.clone()] = id
	if not self.scope_locals.is_empty() and not name.starts_with("__") {
		self.scope_locals[self.scope_locals.length() - 1].append(id)
	}
	return id
}

fn var Checker.emit_return_with_closes(
	expr,
	skip_lid UInt32,
	has_skip Bool,
	move span Span,
) UInt32 {
	var closes = List[UInt32]()
	var si = self.scope_locals.length() - 1

	while si >= 0 {
		frame := self.scope_locals[si].clone()
		var fi = frame.length() - 1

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

	ret_h := self.hir.add_node(HK_RETURN, TY_VOID, expr, 0, span.clone())
	if closes.is_empty() { return ret_h }

	closes.append(ret_h)

	bex := self.hir.extra.length().to_uint32() or 0
	for st in closes { _p := self.hir.push_extra(st) }
	return self.hir.add_node(
		HK_BLOCK,
		TY_VOID,
		bex,
		closes.length().to_uint32() or 0,
		span,
	)
}

fn Checker.lookup_method_fn(rty UInt32, mname String) UInt32? {
	sname := if is_struct_ty(rty) {
		self.hir.structs[struct_idx(rty)].name.clone()
	} else if is_enum_ty(rty) {
		self.hir.enums[enum_idx(rty)].name.clone()
	} else {
		type_display(rty)
	}
	found := self.fn_index.get(f"{sname}__{mname}")
	if found != null { return found }
	if rty == TY_BYTES {
		return self.fn_index.get(f"BytesBuilder__{mname}")
	}

	return null
}
