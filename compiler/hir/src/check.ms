// Two-pass type checker and AST -> packed SoA HIR lowerer.
// Pass 1 collects function signatures; Pass 2 checks bodies, mutability, and purity.
import (
	block_always_exits,
	branch_value_ty,
	collect_non_null_vars,
	eval_const_int,
	find_enum_case,
	find_param_index,
	infer_if_ty,
	is_extern_flag,
	is_recv_move_flag,
	is_recv_var_flag,
	null_check_var,
	read_fn_param_default,
	read_fn_param_type_node,
	read_fn_param_var,
	read_fn_ret_node,
	unescape_str from "./check_helpers.ms",
	FnSummary,
	HIR_NONE,
	HK_ADD_CHECKED,
	HK_AND,
	HK_BLOCK,
	HK_BOOL_LIT,
	HK_BREAK,
	HK_BYTES_DECODE_UTF8,
	HK_BYTES_INDEX_OF_BYTE,
	HK_BYTES_VIEW,
	HK_CALL,
	HK_CAST,
	HK_CLOSURE,
	HK_CMP_EQ,
	HK_CMP_GE,
	HK_CMP_GT,
	HK_CMP_LE,
	HK_CMP_LT,
	HK_CMP_NE,
	HK_CONTINUE,
	HK_DIV_CHECKED,
	HK_ENUM_INIT,
	HK_ENUM_TAG,
	HK_EXPR_STMT,
	HK_FIELD_ADDR,
	HK_FIELD_GET,
	HK_FLOAT_LIT,
	HK_FLOAT_TO_STR,
	HK_FOR_LIST,
	HK_FOR_RANGE,
	HK_IF,
	HK_IFACE_BOX,
	HK_IFACE_CALL,
	HK_INDIRECT_CALL,
	HK_INT_LIT,
	HK_INT_TO_STR,
	HK_INT_TO_U32,
	HK_IS_NOT_NULL,
	HK_LIST_APPEND,
	HK_LIST_CLEAR,
	HK_LIST_CLONE,
	HK_LIST_ELEM_ADDR,
	HK_LIST_EXTEND,
	HK_LIST_FILTER,
	HK_LIST_GET,
	HK_LIST_GET_OPT,
	HK_LIST_JOIN,
	HK_LIST_LEN,
	HK_LIST_LIT,
	HK_LIST_MAP,
	HK_LIST_NEW,
	HK_LIST_POP,
	HK_LIST_REMOVE,
	HK_LIST_REPEAT,
	HK_LIST_SET,
	HK_LIST_SORT,
	HK_LOCAL_ADDR,
	HK_LOCAL_DEF,
	HK_LOCAL_GET,
	HK_LOCAL_SET,
	HK_MAP_CLEAR,
	HK_MAP_CLONE,
	HK_MAP_CONTAINS,
	HK_MAP_ENTRIES,
	HK_MAP_GET,
	HK_MAP_KEYS,
	HK_MAP_LEN,
	HK_MAP_NEW,
	HK_MAP_REMOVE,
	HK_MAP_SET,
	HK_MAP_VALUES,
	HK_MATCH,
	HK_MOD_CHECKED,
	HK_MUL_CHECKED,
	HK_NEG_CHECKED,
	HK_NOT,
	HK_NULL,
	HK_NULLABLE_OR,
	HK_NULLABLE_UNWRAP,
	HK_NULLABLE_WRAP,
	HK_OK_OR,
	HK_OR,
	HK_PRINT,
	HK_PROMISE_WAIT,
	HK_PTR_STORE,
	HK_RANGE_MAP,
	HK_RES_ERR,
	HK_RES_IS_OK,
	HK_RES_OK,
	HK_RES_UNWRAP_ERR,
	HK_RES_UNWRAP_OK,
	HK_RETURN,
	HK_STRUCT_INIT,
	HK_STR_CLONE,
	HK_STR_CONCAT,
	HK_STR_CONTAINS,
	HK_STR_ENDS_WITH,
	HK_STR_EQ,
	HK_STR_FIND_CHAR,
	HK_STR_INDEX_OF,
	HK_STR_IS_EMPTY,
	HK_STR_LAST_INDEX_OF,
	HK_STR_LEN,
	HK_STR_LINES,
	HK_STR_LIT,
	HK_STR_LOWER,
	HK_STR_PARSE_INT,
	HK_STR_REPEAT,
	HK_STR_REPLACE,
	HK_STR_SCALAR_AT,
	HK_STR_SCALAR_LEN,
	HK_STR_SLICE,
	HK_STR_SPLIT,
	HK_STR_STARTS_WITH,
	HK_STR_TRIM,
	HK_STR_VIEW_BYTES,
	HK_SUB_CHECKED,
	HK_TRY,
	HK_WHILE,
	HirEnum,
	HirFunc,
	HirModule,
	HirStruct,
	PAT_BOOL,
	PAT_ENUM,
	PAT_ERR,
	PAT_INT,
	PAT_NULL,
	PAT_OK,
	PAT_WILD,
	PURITY_EFFECTFUL,
	PURITY_PARTIAL,
	PURITY_TOTAL,
	hir_module_new from "./hir.ms",
	TY_ANY,
	TY_BOOL,
	TY_BYTES,
	TY_ENUM_BASE,
	TY_ERROR,
	TY_ERROR_VAL,
	TY_FLOAT32,
	TY_FLOAT64,
	TY_FN_BASE,
	TY_INT,
	TY_INT16,
	TY_INT32,
	TY_INT8,
	TY_LIST_BASE,
	TY_MAP_BASE,
	TY_NULL,
	TY_PROMISE_BASE,
	TY_STRING,
	TY_STRUCT_BASE,
	TY_UINT16,
	TY_UINT32,
	TY_UINT64,
	TY_UINT8,
	TY_VOID,
	enum_idx,
	fn_ty_idx,
	is_enum_ty,
	is_float_type,
	is_fn_ty,
	is_int_type,
	is_list_ty,
	is_map_ty,
	is_nullable_ty,
	is_promise_ty,
	is_result_ty,
	is_struct_ty,
	list_idx,
	make_nullable_ty,
	make_result_ty,
	map_idx,
	nullable_inner,
	promise_idx,
	resolve_primitive_type,
	result_ok,
	struct_idx,
	type_display from "./types.ms",
	AST_NONE,
	Ast,
	BOP_ADD,
	BOP_AND,
	BOP_DIV,
	BOP_EQ,
	BOP_GE,
	BOP_GT,
	BOP_LE,
	BOP_LT,
	BOP_MUL,
	BOP_NE,
	BOP_OR,
	BOP_RANGE,
	BOP_SUB,
	NK_ASSIGN,
	NK_ASSIGN_TARGET,
	NK_BINARY,
	NK_BLOCK,
	NK_BOOL_LIT,
	NK_BREAK,
	NK_CALL,
	NK_CALL_EXPR,
	NK_CONST_DECL,
	NK_CONTINUE,
	NK_ENUM_DECL,
	NK_EXPR_STMT,
	NK_FLOAT_LIT,
	NK_FN_DECL,
	NK_FOR,
	NK_FSTR_LIT,
	NK_IDENT,
	NK_IF,
	NK_INDEX,
	NK_INTERFACE_DECL,
	NK_INT_LIT,
	NK_LAMBDA,
	NK_LET,
	NK_LIST_LIT,
	NK_MAP_LIT,
	NK_MATCH,
	NK_MEMBER,
	NK_NAMED_ARG,
	NK_NULL_LIT,
	NK_RETURN,
	NK_STR_LIT,
	NK_TRY,
	NK_TYPED_BIND,
	NK_TYPE_APPLY,
	NK_TYPE_DECL,
	NK_TYPE_FN,
	NK_TYPE_REF,
	NK_UNARY,
	NK_VAR,
	NK_VOID_STMT,
	NK_WHILE,
	UOP_NEG from "@syntax/ast.ms",
	parse_expr_source from "@syntax/parser.ms",
	Diagnostic, Span from "@syntax/span.ms",
)

export type MethodDeclRef {
	mod_id Int
	decl UInt32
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

fn var Checker.intern_fn_ty(params List[UInt32], ret UInt32) UInt32 {
	for i in 0..self.hir.fn_sig_rets.length() {
		if self.hir.fn_sig_rets[i] != ret { continue }

		ps := self.hir.fn_sig_params[i]
		if ps.length() != params.length() { continue }

		var same = true
		for k in 0..ps.length() {
			if ps[k] != params[k] { same = false }
		}
		if same { return TY_FN_BASE + (i.to_uint32() or 0) }
	}

	idx := self.hir.fn_sig_rets.length().to_uint32() or 0
	self.hir.fn_sig_params.append(params.clone())
	self.hir.fn_sig_rets.append(ret)
	return TY_FN_BASE + idx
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

fn var Checker.emit_equal(lhs, rhs, ty UInt32, move span Span) UInt32 {
	if ty == TY_STRING {
		return self.hir.add_node(HK_STR_EQ, TY_BOOL, lhs, rhs, span)
	}

	if is_list_ty(ty) or ty == TY_BYTES {
		elem_ty := if ty == TY_BYTES {
			TY_UINT8
		} else {
			self.list_elem(ty)
		}
		tag_n := self.hir.tags.length()
		a_id := self.declare_local(f"__eqa_{tag_n}", ty, false)
		b_id := self.declare_local(f"__eqb_{tag_n}", ty, false)
		len_id := self.declare_local(f"__eqn_{tag_n}", TY_INT, false)
		idx_id := self.declare_local(f"__eqi_{tag_n}", TY_INT, true)
		ok_id := self.declare_local(f"__eqr_{tag_n}", TY_BOOL, true)
		d_a := self.hir.add_node(HK_LOCAL_DEF, TY_VOID, a_id, lhs, span.clone())
		d_b := self.hir.add_node(HK_LOCAL_DEF, TY_VOID, b_id, rhs, span.clone())
		ga0 := self.hir.add_node(HK_LOCAL_GET, ty, a_id, 0, span.clone())
		gb0 := self.hir.add_node(HK_LOCAL_GET, ty, b_id, 0, span.clone())
		la := self.hir.add_node(HK_LIST_LEN, TY_INT, ga0, 0, span.clone())
		lb := self.hir.add_node(HK_LIST_LEN, TY_INT, gb0, 0, span.clone())
		d_len := self.hir.add_node(HK_LOCAL_DEF, TY_VOID, len_id, la, span.clone())
		gn0 := self.hir.add_node(HK_LOCAL_GET, TY_INT, len_id, 0, span.clone())
		same_len := self.hir.add_node(HK_CMP_EQ, TY_BOOL, gn0, lb, span.clone())
		d_ok := self.hir.add_node(HK_LOCAL_DEF, TY_VOID, ok_id, same_len, span.clone())
		z0 := self.emit_int_lit(TY_INT, 0, span.clone())
		d_i := self.hir.add_node(HK_LOCAL_DEF, TY_VOID, idx_id, z0, span.clone())
		g_ok0 := self.hir.add_node(HK_LOCAL_GET, TY_BOOL, ok_id, 0, span.clone())
		gi0 := self.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
		gn1 := self.hir.add_node(HK_LOCAL_GET, TY_INT, len_id, 0, span.clone())
		lt_n := self.hir.add_node(HK_CMP_LT, TY_BOOL, gi0, gn1, span.clone())
		wcond := self.hir.add_node(HK_AND, TY_BOOL, g_ok0, lt_n, span.clone())
		ga1 := self.hir.add_node(HK_LOCAL_GET, ty, a_id, 0, span.clone())
		gi1 := self.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
		ea := self.hir.add_node(HK_LIST_GET, elem_ty, ga1, gi1, span.clone())
		gb1 := self.hir.add_node(HK_LOCAL_GET, ty, b_id, 0, span.clone())
		gi2 := self.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
		eb := self.hir.add_node(HK_LIST_GET, elem_ty, gb1, gi2, span.clone())
		eq_el := self.emit_equal(ea, eb, elem_ty, span.clone())
		s_ok := self.hir.add_node(HK_LOCAL_SET, TY_VOID, ok_id, eq_el, span.clone())
		gi3 := self.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
		one := self.emit_int_lit(TY_INT, 1, span.clone())
		inc := self.hir.add_node(HK_ADD_CHECKED, TY_INT, gi3, one, span.clone())
		s_i := self.hir.add_node(HK_LOCAL_SET, TY_VOID, idx_id, inc, span.clone())
		wb := self.emit_block_expr(TY_VOID, [s_ok, s_i], span.clone())
		wloop := self.hir.add_node(HK_WHILE, TY_VOID, wcond, wb, span.clone())
		res_g := self.hir.add_node(HK_LOCAL_GET, TY_BOOL, ok_id, 0, span.clone())
		return self.emit_block_expr(
			TY_BOOL,
			[d_a, d_b, d_len, d_ok, d_i, wloop, res_g],
			span,
		)
	}

	if is_nullable_ty(ty) {
		inner := nullable_inner(ty)
		tag_n := self.hir.tags.length()
		a_id := self.declare_local(f"__eqa_{tag_n}", ty, false)
		b_id := self.declare_local(f"__eqb_{tag_n}", ty, false)
		d_a := self.hir.add_node(HK_LOCAL_DEF, TY_VOID, a_id, lhs, span.clone())
		d_b := self.hir.add_node(HK_LOCAL_DEF, TY_VOID, b_id, rhs, span.clone())
		ga0 := self.hir.add_node(HK_LOCAL_GET, ty, a_id, 0, span.clone())
		gb0 := self.hir.add_node(HK_LOCAL_GET, ty, b_id, 0, span.clone())
		ha := self.hir.add_node(HK_IS_NOT_NULL, TY_BOOL, ga0, 0, span.clone())
		hb := self.hir.add_node(HK_IS_NOT_NULL, TY_BOOL, gb0, 0, span.clone())
		both := self.hir.add_node(HK_AND, TY_BOOL, ha, hb, span.clone())
		ga1 := self.hir.add_node(HK_LOCAL_GET, ty, a_id, 0, span.clone())
		gb1 := self.hir.add_node(HK_LOCAL_GET, ty, b_id, 0, span.clone())
		ua := self.hir.add_node(HK_NULLABLE_UNWRAP, inner, ga1, 0, span.clone())
		ub := self.hir.add_node(HK_NULLABLE_UNWRAP, inner, gb1, 0, span.clone())
		eq_in := self.emit_equal(ua, ub, inner, span.clone())
		ga2 := self.hir.add_node(HK_LOCAL_GET, ty, a_id, 0, span.clone())
		gb2 := self.hir.add_node(HK_LOCAL_GET, ty, b_id, 0, span.clone())
		ha2 := self.hir.add_node(HK_IS_NOT_NULL, TY_BOOL, ga2, 0, span.clone())
		hb2 := self.hir.add_node(HK_IS_NOT_NULL, TY_BOOL, gb2, 0, span.clone())
		na := self.hir.add_node(HK_NOT, TY_BOOL, ha2, 0, span.clone())
		nb := self.hir.add_node(HK_NOT, TY_BOOL, hb2, 0, span.clone())
		neither := self.hir.add_node(HK_AND, TY_BOOL, na, nb, span.clone())
		iex := self.hir.push_extra(eq_in)
		_e := self.hir.push_extra(neither)
		res := self.hir.add_node(HK_IF, TY_BOOL, both, iex, span.clone())
		return self.emit_block_expr(TY_BOOL, [d_a, d_b, res], span)
	}

	if is_struct_ty(ty) {
		st := self.hir.structs[struct_idx(ty)].clone()
		if st.field_names.is_empty() {
			return self.hir.add_node(HK_BOOL_LIT, TY_BOOL, 1, 0, span)
		}

		tag_n := self.hir.tags.length()
		a_id := self.declare_local(f"__eqa_{tag_n}", ty, false)
		b_id := self.declare_local(f"__eqb_{tag_n}", ty, false)
		d_a := self.hir.add_node(HK_LOCAL_DEF, TY_VOID, a_id, lhs, span.clone())
		d_b := self.hir.add_node(HK_LOCAL_DEF, TY_VOID, b_id, rhs, span.clone())
		var acc = HIR_NONE

		for fi in 0..st.field_names.length() {
			fty := st.field_types[fi]
			ga := self.hir.add_node(HK_LOCAL_GET, ty, a_id, 0, span.clone())
			gb := self.hir.add_node(HK_LOCAL_GET, ty, b_id, 0, span.clone())
			fa := self.hir.add_node(
				HK_FIELD_GET,
				fty,
				ga,
				fi.to_uint32() or 0,
				span.clone(),
			)
			fb := self.hir.add_node(
				HK_FIELD_GET,
				fty,
				gb,
				fi.to_uint32() or 0,
				span.clone(),
			)
			feq := self.emit_equal(fa, fb, fty, span.clone())
			acc = if acc == HIR_NONE {
				feq
			} else {
				self.hir.add_node(HK_AND, TY_BOOL, acc, feq, span.clone())
			}
		}

		return self.emit_block_expr(TY_BOOL, [d_a, d_b, acc], span)
	}

	if is_enum_ty(ty) {
		ta := self.hir.add_node(HK_ENUM_TAG, TY_INT32, lhs, 0, span.clone())
		tb := self.hir.add_node(HK_ENUM_TAG, TY_INT32, rhs, 0, span.clone())
		return self.hir.add_node(HK_CMP_EQ, TY_BOOL, ta, tb, span)
	}

	if is_result_ty(ty) {
		ok_ty := result_ok(ty)
		tag_n := self.hir.tags.length()
		a_id := self.declare_local(f"__eqa_{tag_n}", ty, false)
		b_id := self.declare_local(f"__eqb_{tag_n}", ty, false)
		d_a := self.hir.add_node(HK_LOCAL_DEF, TY_VOID, a_id, lhs, span.clone())
		d_b := self.hir.add_node(HK_LOCAL_DEF, TY_VOID, b_id, rhs, span.clone())
		ga0 := self.hir.add_node(HK_LOCAL_GET, ty, a_id, 0, span.clone())
		gb0 := self.hir.add_node(HK_LOCAL_GET, ty, b_id, 0, span.clone())
		oa := self.hir.add_node(HK_RES_IS_OK, TY_BOOL, ga0, 0, span.clone())
		ob := self.hir.add_node(HK_RES_IS_OK, TY_BOOL, gb0, 0, span.clone())
		both := self.hir.add_node(HK_AND, TY_BOOL, oa, ob, span.clone())
		ga1 := self.hir.add_node(HK_LOCAL_GET, ty, a_id, 0, span.clone())
		gb1 := self.hir.add_node(HK_LOCAL_GET, ty, b_id, 0, span.clone())
		ua := self.hir.add_node(HK_RES_UNWRAP_OK, ok_ty, ga1, 0, span.clone())
		ub := self.hir.add_node(HK_RES_UNWRAP_OK, ok_ty, gb1, 0, span.clone())
		eq_ok := if ok_ty == TY_VOID {
			self.hir.add_node(HK_BOOL_LIT, TY_BOOL, 1, 0, span.clone())
		} else {
			self.emit_equal(ua, ub, ok_ty, span.clone())
		}
		f_lit := self.hir.add_node(HK_BOOL_LIT, TY_BOOL, 0, 0, span.clone())
		iex := self.hir.push_extra(eq_ok)
		_e := self.hir.push_extra(f_lit)
		res := self.hir.add_node(HK_IF, TY_BOOL, both, iex, span.clone())
		return self.emit_block_expr(TY_BOOL, [d_a, d_b, res], span)
	}

	return self.hir.add_node(HK_CMP_EQ, TY_BOOL, lhs, rhs, span)
}

fn var Checker.emit_to_string(eh, ety UInt32, move span Span) UInt32 {
	if ety == TY_STRING { return eh }

	if is_int_type(ety) {
		val := if ety == TY_INT {
			eh
		} else {
			self.hir.add_node(HK_CAST, TY_INT, eh, 0, span.clone())
		}
		return self.hir.add_node(HK_INT_TO_STR, TY_STRING, val, 0, span)
	}

	if is_float_type(ety) {
		val := if ety == TY_FLOAT64 {
			eh
		} else {
			self.hir.add_node(HK_CAST, TY_FLOAT64, eh, 0, span.clone())
		}
		return self.hir.add_node(HK_FLOAT_TO_STR, TY_STRING, val, 0, span)
	}

	if ety == TY_BOOL {
		t_node := self.emit_str_lit("true", span.clone())
		f_node := self.emit_str_lit("false", span.clone())
		iex := self.hir.push_extra(t_node)
		_f := self.hir.push_extra(f_node)
		return self.hir.add_node(HK_IF, TY_STRING, eh, iex, span)
	}

	if is_list_ty(ety) {
		elem_ty := self.list_elem(ety)
		tag_n := self.hir.tags.length()
		lst_id := self.declare_local(f"__ls_{tag_n}", ety, false)
		acc_id := self.declare_local(f"__la_{tag_n}", TY_STRING, true)
		idx_id := self.declare_local(f"__li_{tag_n}", TY_INT, true)
		len_id := self.declare_local(f"__ln_{tag_n}", TY_INT, false)
		d_lst := self.hir.add_node(HK_LOCAL_DEF, TY_VOID, lst_id, eh, span.clone())
		open_b := self.emit_str_lit("[", span.clone())
		d_acc := self.hir.add_node(HK_LOCAL_DEF, TY_VOID, acc_id, open_b, span.clone())
		z0 := self.emit_int_lit(TY_INT, 0, span.clone())
		d_idx := self.hir.add_node(HK_LOCAL_DEF, TY_VOID, idx_id, z0, span.clone())
		g_lst0 := self.hir.add_node(HK_LOCAL_GET, ety, lst_id, 0, span.clone())
		ln_e := self.hir.add_node(HK_LIST_LEN, TY_INT, g_lst0, 0, span.clone())
		d_len := self.hir.add_node(HK_LOCAL_DEF, TY_VOID, len_id, ln_e, span.clone())
		g_i0 := self.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
		g_n0 := self.hir.add_node(HK_LOCAL_GET, TY_INT, len_id, 0, span.clone())
		cond := self.hir.add_node(HK_CMP_LT, TY_BOOL, g_i0, g_n0, span.clone())
		g_i1 := self.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
		z1 := self.emit_int_lit(TY_INT, 0, span.clone())
		gt0 := self.hir.add_node(HK_CMP_GT, TY_BOOL, g_i1, z1, span.clone())
		g_acc0 := self.hir.add_node(HK_LOCAL_GET, TY_STRING, acc_id, 0, span.clone())
		comma := self.emit_str_lit(", ", span.clone())
		cat_c := self.hir.add_node(
			HK_STR_CONCAT,
			TY_STRING,
			g_acc0,
			comma,
			span.clone(),
		)
		set_c := self.hir.add_node(HK_LOCAL_SET, TY_VOID, acc_id, cat_c, span.clone())
		then_c := self.emit_block_expr(TY_VOID, [set_c], span.clone())
		ie_c := self.hir.push_extra(then_c)
		_ec := self.hir.push_extra(HIR_NONE)
		if_c := self.hir.add_node(HK_IF, TY_VOID, gt0, ie_c, span.clone())
		g_lst1 := self.hir.add_node(HK_LOCAL_GET, ety, lst_id, 0, span.clone())
		g_i2 := self.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
		el := self.hir.add_node(HK_LIST_GET, elem_ty, g_lst1, g_i2, span.clone())
		el_s := self.emit_to_string(el, elem_ty, span.clone())
		g_acc1 := self.hir.add_node(HK_LOCAL_GET, TY_STRING, acc_id, 0, span.clone())
		cat_e := self.hir.add_node(HK_STR_CONCAT, TY_STRING, g_acc1, el_s, span.clone())
		set_e := self.hir.add_node(HK_LOCAL_SET, TY_VOID, acc_id, cat_e, span.clone())
		g_i3 := self.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
		one := self.emit_int_lit(TY_INT, 1, span.clone())
		inc := self.hir.add_node(HK_ADD_CHECKED, TY_INT, g_i3, one, span.clone())
		set_i := self.hir.add_node(HK_LOCAL_SET, TY_VOID, idx_id, inc, span.clone())
		wbody := self.emit_block_expr(TY_VOID, [if_c, set_e, set_i], span.clone())
		wloop := self.hir.add_node(HK_WHILE, TY_VOID, cond, wbody, span.clone())
		g_acc2 := self.hir.add_node(HK_LOCAL_GET, TY_STRING, acc_id, 0, span.clone())
		close_b := self.emit_str_lit("]", span.clone())
		fin := self.hir.add_node(
			HK_STR_CONCAT,
			TY_STRING,
			g_acc2,
			close_b,
			span.clone(),
		)
		fin_st := self.hir.add_node(HK_EXPR_STMT, TY_STRING, fin, 0, span.clone())
		return self.emit_block_expr(
			TY_STRING,
			[d_lst, d_acc, d_idx, d_len, wloop, fin_st],
			span,
		)
	}

	if is_nullable_ty(ety) {
		inner := nullable_inner(ety)
		tag_n := self.hir.tags.length()
		opt_id := self.declare_local(f"__ns_{tag_n}", ety, false)
		d_opt := self.hir.add_node(HK_LOCAL_DEF, TY_VOID, opt_id, eh, span.clone())
		g_o0 := self.hir.add_node(HK_LOCAL_GET, ety, opt_id, 0, span.clone())
		nlit := self.hir.add_node(HK_NULL, ety, 0, 0, span.clone())
		is_n := self.hir.add_node(HK_CMP_EQ, TY_BOOL, g_o0, nlit, span.clone())
		null_s := self.emit_str_lit("null", span.clone())
		g_o1 := self.hir.add_node(HK_LOCAL_GET, ety, opt_id, 0, span.clone())
		unw := self.hir.add_node(HK_NULLABLE_UNWRAP, inner, g_o1, 0, span.clone())
		in_s := self.emit_to_string(unw, inner, span.clone())
		p0 := self.emit_str_lit("some(", span.clone())
		p1 := self.hir.add_node(HK_STR_CONCAT, TY_STRING, p0, in_s, span.clone())
		p2 := self.emit_str_lit(")", span.clone())
		some_s := self.hir.add_node(HK_STR_CONCAT, TY_STRING, p1, p2, span.clone())
		ie := self.hir.push_extra(null_s)
		_e := self.hir.push_extra(some_s)
		if_n := self.hir.add_node(HK_IF, TY_STRING, is_n, ie, span.clone())
		fin := self.hir.add_node(HK_EXPR_STMT, TY_STRING, if_n, 0, span.clone())
		return self.emit_block_expr(TY_STRING, [d_opt, fin], span)
	}

	if is_struct_ty(ety) {
		st := self.hir.structs[struct_idx(ety).to_int()].clone()
		mkey := f"{st.name}.to_string"
		mfid := self.fn_index.get(mkey)

		if mfid != null {
			self.pending_funcs.append(mfid)

			cex := self.hir.push_extra(1)
			_a := self.hir.push_extra(eh)
			return self.hir.add_node(HK_CALL, TY_STRING, mfid, cex, span)
		}

		// Default structural record formatting: TypeName(f0: v0, f1: v1)
		tag_n := self.hir.tags.length()
		rec_id := self.declare_local(f"__rs_{tag_n}", ety, false)
		d_rec := self.hir.add_node(HK_LOCAL_DEF, TY_VOID, rec_id, eh, span.clone())
		var disp_name = st.name.clone()

		if disp_name.starts_with("m") {
			sep := disp_name.index_of("__")
			if sep != null {
				disp_name = disp_name.slice(sep + 2, disp_name.length())
			}
		}

		var acc = self.emit_str_lit(f"{disp_name}(", span.clone())

		for fi in 0..st.field_names.length() {
			prefix := if fi == 0 {
				f"{st.field_names[fi]}: "
			} else {
				f", {st.field_names[fi]}: "
			}
			p_lit := self.emit_str_lit(prefix, span.clone())
			acc = self.hir.add_node(HK_STR_CONCAT, TY_STRING, acc, p_lit, span.clone())

			g_r := self.hir.add_node(HK_LOCAL_GET, ety, rec_id, 0, span.clone())
			fval := self.hir.add_node(
				HK_FIELD_GET,
				st.field_types[fi],
				g_r,
				fi.to_uint32() or 0,
				span.clone(),
			)
			fstr := self.emit_to_string(fval, st.field_types[fi], span.clone())
			if fstr != HIR_NONE {
				acc = self.hir.add_node(
					HK_STR_CONCAT,
					TY_STRING,
					acc,
					fstr,
					span.clone(),
				)
			}
		}

		close_p := self.emit_str_lit(")", span.clone())
		acc = self.hir.add_node(HK_STR_CONCAT, TY_STRING, acc, close_p, span.clone())

		fin := self.hir.add_node(HK_EXPR_STMT, TY_STRING, acc, 0, span.clone())
		return self.emit_block_expr(TY_STRING, [d_rec, fin], span)
	}

	return HIR_NONE
}

fn collect_ident_names(ast Ast, node UInt32, var out Map[String, Bool]) Void {
	if node == AST_NONE { return }

	tag := ast.tag(node)

	if tag == NK_IDENT {
		out[ast.strings.get(ast.lhs(node)).clone()] = true
		return
	}

	if tag == NK_CALL {
		out[ast.strings.get(ast.lhs(node)).clone()] = true

		ex := ast.rhs(node).to_int()
		argc := ast.extra[ex].to_int()
		for k in 0..argc { collect_ident_names(ast, ast.extra[ex + 1 + k], out) }
		return
	}

	if tag == NK_CALL_EXPR {
		collect_ident_names(ast, ast.lhs(node), out)

		ex := ast.rhs(node).to_int()
		argc := ast.extra[ex].to_int()
		for k in 0..argc { collect_ident_names(ast, ast.extra[ex + 1 + k], out) }
		return
	}

	if tag == NK_BINARY {
		ex := ast.rhs(node).to_int()
		collect_ident_names(ast, ast.extra[ex], out)
		collect_ident_names(ast, ast.extra[ex + 1], out)
		return
	}

	if tag == NK_UNARY or tag == NK_EXPR_STMT or tag == NK_RETURN or tag == NK_TRY {
		collect_ident_names(ast, ast.lhs(node), out)
		return
	}

	if tag == NK_MEMBER {
		collect_ident_names(ast, ast.lhs(node), out)
		return
	}

	if tag == NK_INDEX or tag == NK_ASSIGN_TARGET or tag == NK_WHILE {
		collect_ident_names(ast, ast.lhs(node), out)
		collect_ident_names(ast, ast.rhs(node), out)
		return
	}

	if tag == NK_LET or tag == NK_VAR or tag == NK_ASSIGN or tag == NK_NAMED_ARG {
		collect_ident_names(ast, ast.rhs(node), out)
		return
	}

	if tag == NK_TYPED_BIND {
		collect_ident_names(ast, ast.extra[ast.rhs(node).to_int() + 2], out)
		return
	}

	if tag == NK_BLOCK {
		ex := ast.lhs(node).to_int()
		cnt := ast.rhs(node).to_int()
		for k in 0..cnt { collect_ident_names(ast, ast.extra[ex + k], out) }
		return
	}

	if tag == NK_IF {
		collect_ident_names(ast, ast.lhs(node), out)

		ex := ast.rhs(node).to_int()
		collect_ident_names(ast, ast.extra[ex], out)
		collect_ident_names(ast, ast.extra[ex + 1], out)
		return
	}

	if tag == NK_FOR {
		ex := ast.rhs(node).to_int()
		collect_ident_names(ast, ast.extra[ex], out)
		collect_ident_names(ast, ast.extra[ex + 1], out)
		return
	}

	if tag == NK_LIST_LIT {
		ex := ast.lhs(node).to_int()
		cnt := ast.rhs(node).to_int()
		for k in 0..cnt { collect_ident_names(ast, ast.extra[ex + k], out) }
		return
	}

	if tag == NK_MAP_LIT {
		ex := ast.lhs(node).to_int()
		cnt := ast.rhs(node).to_int()
		for k in 0..(cnt * 2) { collect_ident_names(ast, ast.extra[ex + k], out) }
		return
	}

	if tag == NK_LAMBDA {
		collect_ident_names(ast, ast.rhs(node), out)
		return
	}
}

fn var Checker.check_lambda(
	ast Ast,
	node,
	expected_fn_ty UInt32,
	move span Span,
) UInt32 {
	ex := ast.lhs(node).to_int()
	pcount := ast.extra[ex].to_int()
	body_ast := ast.rhs(node)
	var pnames = List[String]()
	var pname_set = Map[String, Bool]()

	for k in 0..pcount {
		pid := ast.extra[ex + 1 + k]
		pn := if pid != 0 {
			ast.strings.get(pid).clone()
		} else {
			f"_p{k}"
		}
		pnames.append(pn.clone())
		pname_set[pn] = true
	}

	has_types := (
		ex + 1 + pcount < ast.extra.length()
		and ast.extra[ex + 1 + pcount] == 1
	)
	var exp_params = List[UInt32]()
	var exp_ret = TY_ERROR

	if is_fn_ty(expected_fn_ty) {
		fi := fn_ty_idx(expected_fn_ty)
		exp_params = self.hir.fn_sig_params[fi].clone()
		exp_ret = self.hir.fn_sig_rets[fi]
	}

	var ptypes = List[UInt32]()

	for k in 0..pcount {
		var pt = TY_ERROR

		if has_types and ex + 2 + pcount + k < ast.extra.length() {
			tn := ast.extra[ex + 2 + pcount + k]
			if tn != AST_NONE {
				pt = self.resolve_type_node(ast, tn)
			}
		}

		if pt == TY_ERROR and k < exp_params.length() { pt = exp_params[k] }
		if pt == TY_ERROR { pt = TY_INT }
		ptypes.append(pt)
	}

	var ann_ret = exp_ret

	if has_types and ex + 2 + pcount * 2 < ast.extra.length() {
		rn := ast.extra[ex + 2 + pcount * 2]

		if rn != AST_NONE {
			rt := self.resolve_type_node(ast, rn)
			if rt != TY_ERROR { ann_ret = rt }
		}
	}

	var used = Map[String, Bool]()
	collect_ident_names(ast, body_ast, used)

	var cap_names = List[String]()
	var cap_lids = List[UInt32]()
	var cap_types = List[UInt32]()

	for e in used.entries() {
		if pname_set.contains(e.key) { continue }

		lid := self.locals.get(e.key)
		if lid == null { continue }

		cap_names.append(e.key.clone())
		cap_lids.append(lid)
		cap_types.append(self.local_types[lid.to_int()])
	}

	var env_ty = TY_INT
	var env_init = HIR_NONE

	if not cap_names.is_empty() {
		env_sid := self.hir.structs.length().to_uint32() or 0
		env_name := f"__env_{env_sid}"
		self.hir.structs.append(
			HirStruct(
				env_sid,
				env_name,
				cap_names.clone(),
				cap_types.clone(),
			)
		)
		self.struct_decl_nodes.append(AST_NONE)
		self.struct_mod_ids.append(0)
		self.struct_method_decls.append([])
		env_ty = TY_STRUCT_BASE + env_sid

		cap_gets := (0..cap_lids.length()).map(
			k => self.hir.add_node(
				HK_LOCAL_GET,
				cap_types[k],
				cap_lids[k],
				0,
				span.clone(),
			)
		)
		cex := self.hir.push_extra(cap_gets.length().to_uint32() or 0)
		for g in cap_gets { _p := self.hir.push_extra(g) }
		env_init = self.hir.add_node(HK_STRUCT_INIT, env_ty, env_sid, cex, span.clone())
	}

	saved_locals := self.locals
	saved_lnames := self.local_names
	saved_ltypes := self.local_types
	saved_lmut := self.local_mut
	saved_narrowed := self.narrowed
	saved_scope_locals := self.scope_locals
	saved_moved := self.moved_locals
	saved_ret := self.current_ret
	saved_purity := self.current_purity
	saved_loop := self.loop_depth
	self.locals = Map[String, UInt32]()
	self.local_names = []
	self.local_types = []
	self.local_mut = []
	self.narrowed = Map[String, UInt32]()
	self.scope_locals = []
	self.moved_locals = Map[UInt32, Bool]()
	self.current_ret = if ann_ret != TY_ERROR { ann_ret } else { TY_VOID }
	self.current_purity = PURITY_TOTAL
	self.loop_depth = 0

	var lam_pnames = ["__env"]
	var lam_ptypes = [env_ty]
	var lam_pvars = [true]
	var lam_pdefs = [HIR_NONE]
	_eid := self.declare_local("__env", env_ty, true)

	for k in 0..pcount {
		lam_pnames.append(pnames[k].clone())
		lam_ptypes.append(ptypes[k])
		lam_pvars.append(false)
		lam_pdefs.append(HIR_NONE)

		_pid := self.declare_local(pnames[k].clone(), ptypes[k], false)
	}

	var prelude = List[UInt32]()

	for k in 0..cap_names.length() {
		env_get := self.hir.add_node(HK_LOCAL_GET, env_ty, 0, 0, span.clone())
		fget := self.hir.add_node(
			HK_FIELD_GET,
			cap_types[k],
			env_get,
			k.to_uint32() or 0,
			span.clone(),
		)
		clid := self.declare_local(cap_names[k].clone(), cap_types[k], false)
		prelude.append(
			self.hir.add_node(
				HK_LOCAL_DEF,
				TY_VOID,
				clid,
				fget,
				span.clone(),
			)
		)
	}

	var actual_ret = ann_ret
	var body_hir = HIR_NONE

	if ast.tag(body_ast) == NK_BLOCK {
		blk := self.check_block(ast, body_ast)
		if actual_ret == TY_ERROR { actual_ret = TY_VOID }

		if prelude.is_empty() {
			body_hir = blk
		} else {
			prelude.append(blk)

			bex := self.hir.extra.length().to_uint32() or 0
			for st in prelude {
				_p := self.hir.push_extra(st)
			}
			body_hir = self.hir.add_node(
				HK_BLOCK,
				TY_VOID,
				bex,
				prelude.length().to_uint32() or 0,
				span.clone(),
			)
		}
	} else {
		raw_eb := self.check_expr(ast, body_ast)
		eb := if actual_ret != TY_ERROR {
			self.coerce_expr(raw_eb, actual_ret, span.clone())
		} else {
			raw_eb
		}
		if actual_ret == TY_ERROR {
			actual_ret = self.hir.ty(eb)
		}
		if actual_ret == TY_ERROR { actual_ret = TY_VOID }

		ret_h := if actual_ret == TY_VOID {
			self.hir.add_node(HK_EXPR_STMT, TY_VOID, eb, 0, span.clone())
		} else {
			self.hir.add_node(HK_RETURN, TY_VOID, eb, 0, span.clone())
		}
		prelude.append(ret_h)

		bex := self.hir.extra.length().to_uint32() or 0
		for st in prelude {
			_p := self.hir.push_extra(st)
		}
		body_hir = self.hir.add_node(
			HK_BLOCK,
			TY_VOID,
			bex,
			prelude.length().to_uint32() or 0,
			span.clone(),
		)
	}

	lam_fid := self.hir.funcs.length().to_uint32() or 0
	lam_name := f"__lam_{lam_fid}"
	self.body_nodes.append(AST_NONE)
	self.body_mod_ids.append(0)
	self.fn_decl_nodes.append(AST_NONE)
	self.fn_substs.append(Map[String, UInt32]())
	self.hir.funcs.append(
		HirFunc(
			id: lam_fid,
			name: lam_name,
			exported: false,
			is_extern: false,
			purity: self.current_purity,
			param_names: lam_pnames,
			param_types: lam_ptypes,
			ret_type: actual_ret,
			local_names: self.local_names.clone(),
			local_types: self.local_types.clone(),
			local_mut: self.local_mut.clone(),
			body: body_hir,
			span: span.clone(),
			param_is_var: lam_pvars,
			param_defaults: lam_pdefs,
		)
	)
	self.locals = saved_locals
	self.local_names = saved_lnames
	self.local_types = saved_ltypes
	self.local_mut = saved_lmut
	self.narrowed = saved_narrowed
	self.scope_locals = saved_scope_locals
	self.moved_locals = saved_moved
	self.current_ret = saved_ret
	self.current_purity = saved_purity
	self.loop_depth = saved_loop

	fn_ty := self.intern_fn_ty(ptypes, actual_ret)
	return self.hir.add_node(HK_CLOSURE, fn_ty, lam_fid, env_init, span)
}

fn var Checker.emit_indirect_call(
	ast Ast,
	callee_h UInt32,
	ex Int,
	move span Span,
) UInt32 {
	cty := self.hir.ty(callee_h)
	fi := fn_ty_idx(cty)
	ptypes := self.hir.fn_sig_params[fi].clone()
	ret_ty := self.hir.fn_sig_rets[fi]
	argc := ast.extra[ex].to_int()
	var args = List[UInt32]()

	for k in 0..argc {
		raw_a := ast.extra[ex + 1 + k]
		val_a := if ast.tag(raw_a) == NK_NAMED_ARG {
			ast.rhs(raw_a)
		} else {
			raw_a
		}
		pty := if k < ptypes.length() { ptypes[k] } else { TY_ERROR }
		ah := if ast.tag(val_a) == NK_LAMBDA and is_fn_ty(pty) {
			self.check_lambda(ast, val_a, pty, span.clone())
		} else {
			self.coerce_expr(self.check_expr(ast, val_a), pty, span.clone())
		}
		args.append(ah)
	}

	hir_ex := self.hir.push_extra(args.length().to_uint32() or 0)
	for a in args { _p := self.hir.push_extra(a) }
	return self.hir.add_node(HK_INDIRECT_CALL, ret_ty, callee_h, hir_ex, span)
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

	return TY_ERROR
}

fn targs_key(targs List[UInt32]) String => targs.map(t => f"{t.to_int()}").join("_")

fn var Checker.instantiate_struct(base_sid UInt32, targs List[UInt32]) UInt32 {
	bi := base_sid.to_int()
	if bi >= self.struct_decl_nodes.length() { return TY_STRUCT_BASE + base_sid }

	decl := self.struct_decl_nodes[bi]
	mi := self.struct_mod_ids[bi]
	if decl == AST_NONE or mi >= self.mod_asts.length() {
		return (TY_STRUCT_BASE + base_sid)
	}

	ast := self.mod_asts[mi].clone()
	tparams := ast.type_params(decl)
	if tparams.is_empty() or targs.is_empty() { return TY_STRUCT_BASE + base_sid }

	tkey := targs_key(targs)
	cache_key := f"{bi}__{tkey}"
	cached := self.mono_structs.get(cache_key)
	if cached != null { return TY_STRUCT_BASE + cached }

	base_st := self.hir.structs[bi].clone()
	mono_sid := self.hir.structs.length().to_uint32() or 0
	mono_name := f"{base_st.name}__M{tkey}"
	self.mono_structs[cache_key] = mono_sid
	self.hir.structs.append(
		HirStruct(
			mono_sid,
			mono_name.clone(),
			[],
			[],
			is_iface: base_st.is_iface,
		)
	)
	self.struct_decl_nodes.append(AST_NONE)
	self.struct_mod_ids.append(mi)
	self.struct_method_decls.append([])
	if base_st.is_iface { self.iface_types[TY_STRUCT_BASE + mono_sid] = true }

	var new_subst = Map[String, UInt32]()
	var k = 0

	while k < tparams.length() and k < targs.length() {
		new_subst[tparams[k].clone()] = targs[k]
		k += 1
	}

	saved_subst := self.type_subst
	saved_si := self.struct_index
	saved_ei := self.enum_index
	self.type_subst = new_subst.clone()
	if mi < self.mod_struct_scopes.length() {
		self.struct_index = self.mod_struct_scopes[mi].clone()
	}
	if mi < self.mod_enum_scopes.length() {
		self.enum_index = self.mod_enum_scopes[mi].clone()
	}

	if base_st.is_iface and ast.tag(decl) == NK_INTERFACE_DECL {
		iex := ast.rhs(decl).to_int()
		mc := ast.extra[iex + 1].to_int()
		rty := TY_STRUCT_BASE + mono_sid

		for m_i in 0..mc {
			mdecl := ast.extra[iex + 2 + m_i]
			if ast.tag(mdecl) != NK_FN_DECL { continue }

			mname := ast.strings.get(ast.lhs(mdecl)).clone()
			mex := ast.rhs(mdecl).to_int()
			mret_name := ast.strings.get(ast.extra[mex]).clone()
			mpcount := ast.extra[mex + 2].to_int()
			var mpnames = ["self"]
			var mptypes = [rty]
			var mpvars = [false]
			var mpdefs = [HIR_NONE]

			for pi in 0..mpcount {
				pn := ast.strings.get(ast.extra[mex + 3 + pi * 2]).clone()
				pt_name := ast.strings.get(ast.extra[mex + 4 + pi * 2]).clone()
				pt_node := read_fn_param_type_node(ast, mex, mpcount, pi)
				pt := if pt_node != AST_NONE {
					self.resolve_type_node(ast, pt_node)
				} else {
					self.resolve_type(pt_name)
				}
				mpnames.append(pn)
				mptypes.append(pt)
				mpvars.append(read_fn_param_var(ast, mex, mpcount, pi))

				mpd := read_fn_param_default(ast, mex, mpcount, pi)
				mpdefs.append(
					if mpd != AST_NONE {
						self.coerce_expr(
							self.check_expr(ast, mpd),
							pt,
							ast.span(mdecl).clone(),
						)
					} else {
						HIR_NONE
					}
				)
			}

			mret_node := read_fn_ret_node(ast, mex, mpcount)
			mret_ty := if mret_node != AST_NONE {
				self.resolve_type_node(ast, mret_node)
			} else {
				self.resolve_type(mret_name)
			}
			mmangled := f"{mono_name}__{mname}"
			mid_fn := self.hir.funcs.length().to_uint32() or 0
			self.method_fns[mmangled.clone()] = mid_fn
			self.fn_index[mmangled.clone()] = mid_fn
			self.hir.structs[mono_sid.to_int()].iface_methods.append(mid_fn)
			self.body_nodes.append(AST_NONE)
			self.body_mod_ids.append(mi)
			self.fn_decl_nodes.append(mdecl)
			self.fn_substs.append(Map[String, UInt32]())
			self.hir.funcs.append(
				HirFunc(
					id: mid_fn,
					name: mmangled,
					exported: true,
					is_extern: true,
					purity: PURITY_EFFECTFUL,
					param_names: mpnames,
					param_types: mptypes,
					ret_type: mret_ty,
					local_names: [],
					local_types: [],
					local_mut: [],
					body: HIR_NONE,
					span: ast.span(mdecl).clone(),
					param_is_var: mpvars,
					param_defaults: mpdefs,
				)
			)
		}
	} else if ast.tag(decl) == NK_TYPE_DECL {
		ex := ast.rhs(decl).to_int()
		fc := ast.extra[ex + 1].to_int()
		var fnames = List[String]()
		var ftypes = List[UInt32]()
		var fdefs = List[UInt32]()

		for fi in 0..fc {
			fnames.append(ast.strings.get(ast.extra[ex + 2 + fi * 3]).clone())

			ft_node := ast.extra[ex + 2 + fi * 3 + 1]
			fd_node := ast.extra[ex + 2 + fi * 3 + 2]
			ft := if ft_node != AST_NONE {
				self.resolve_type_node(ast, ft_node)
			} else {
				TY_INT
			}
			ftypes.append(ft)
			fdefs.append(
				if fd_node != AST_NONE {
					self.coerce_expr(
						self.check_expr(ast, fd_node),
						ft,
						ast.span(decl).clone(),
					)
				} else {
					HIR_NONE
				}
			)
		}

		self.hir.structs[mono_sid.to_int()].field_names = fnames
		self.hir.structs[mono_sid.to_int()].field_types = ftypes
		self.hir.structs[mono_sid.to_int()].field_defaults = fdefs

		mrefs := self.struct_method_decls[bi].clone()
		rty := TY_STRUCT_BASE + mono_sid

		for mref in mrefs {
			mast := self.mod_asts[mref.mod_id].clone()
			mdecl := mref.decl
			raw_mname := mast.strings.get(mast.lhs(mdecl)).clone()
			mex := mast.rhs(mdecl).to_int()
			mret_name := mast.strings.get(mast.extra[mex]).clone()
			mflags := mast.extra[mex + 1]
			mpcount := mast.extra[mex + 2].to_int()
			mbody := mast.extra[mex + 3 + mpcount * 2]
			is_ext := is_extern_flag(mflags)
			var mpnames = ["self"]
			var mptypes = [rty]
			var mpvars = [is_recv_var_flag(mflags)]
			var mpdefs = [HIR_NONE]

			for pi in 0..mpcount {
				pn := mast.strings.get(mast.extra[mex + 3 + pi * 2]).clone()
				pt_name := mast.strings.get(mast.extra[mex + 4 + pi * 2]).clone()
				pt_node := read_fn_param_type_node(mast, mex, mpcount, pi)
				pt := if pt_node != AST_NONE {
					self.resolve_type_node(mast, pt_node)
				} else {
					self.resolve_type(pt_name)
				}
				mpnames.append(pn)
				mptypes.append(pt)
				mpvars.append(read_fn_param_var(mast, mex, mpcount, pi))

				mpd := read_fn_param_default(mast, mex, mpcount, pi)
				mpdefs.append(
					if mpd != AST_NONE {
						self.coerce_expr(
							self.check_expr(mast, mpd),
							pt,
							mast.span(mdecl).clone(),
						)
					} else {
						HIR_NONE
					}
				)
			}

			mret_node := read_fn_ret_node(mast, mex, mpcount)
			mret_ty := if mret_node != AST_NONE {
				self.resolve_type_node(mast, mret_node)
			} else {
				self.resolve_type(mret_name)
			}
			mmangled := f"{mono_name}__{raw_mname}"
			mid_fn := self.hir.funcs.length().to_uint32() or 0
			self.method_fns[mmangled.clone()] = mid_fn
			self.fn_index[mmangled.clone()] = mid_fn
			self.body_nodes.append(mbody)
			self.body_mod_ids.append(mref.mod_id)
			self.fn_decl_nodes.append(mdecl)
			self.fn_substs.append(new_subst.clone())
			self.hir.funcs.append(
				HirFunc(
					id: mid_fn,
					name: mmangled,
					exported: (mflags % 2) == 1,
					is_extern: is_ext,
					purity: if is_ext { PURITY_EFFECTFUL } else { PURITY_TOTAL },
					param_names: mpnames,
					param_types: mptypes,
					ret_type: mret_ty,
					local_names: [],
					local_types: [],
					local_mut: [],
					body: HIR_NONE,
					span: mast.span(mdecl).clone(),
					param_is_var: mpvars,
					param_defaults: mpdefs,
				)
			)
		}
	}

	self.type_subst = saved_subst
	self.struct_index = saved_si
	self.enum_index = saved_ei
	return TY_STRUCT_BASE + mono_sid
}

fn var Checker.instantiate_func(base_fid UInt32, targs List[UInt32]) UInt32 {
	fi := base_fid.to_int()
	if fi >= self.fn_decl_nodes.length() { return base_fid }

	decl := self.fn_decl_nodes[fi]
	mi := self.body_mod_ids[fi]
	if decl == AST_NONE or mi >= self.mod_asts.length() { return base_fid }

	ast := self.mod_asts[mi].clone()
	tparams := ast.type_params(decl)
	if tparams.is_empty() or targs.is_empty() { return base_fid }

	tkey := targs_key(targs)
	cache_key := f"{fi}__{tkey}"
	cached := self.mono_funcs.get(cache_key)
	if cached != null { return cached }

	var new_subst = Map[String, UInt32]()
	var k = 0

	while k < tparams.length() and k < targs.length() {
		new_subst[tparams[k].clone()] = targs[k]
		k += 1
	}

	saved_subst := self.type_subst
	saved_si := self.struct_index
	saved_ei := self.enum_index
	self.type_subst = new_subst.clone()
	if mi < self.mod_struct_scopes.length() {
		self.struct_index = self.mod_struct_scopes[mi].clone()
	}
	if mi < self.mod_enum_scopes.length() {
		self.enum_index = self.mod_enum_scopes[mi].clone()
	}

	ex := ast.rhs(decl).to_int()
	ret_name := ast.strings.get(ast.extra[ex]).clone()
	flags := ast.extra[ex + 1]
	pcount := ast.extra[ex + 2].to_int()
	body := ast.extra[ex + 3 + pcount * 2]
	is_ext := is_extern_flag(flags)
	var pnames = List[String]()
	var ptypes = List[UInt32]()
	var pvars = List[Bool]()
	var pdefs = List[UInt32]()

	for pi in 0..pcount {
		pn := ast.strings.get(ast.extra[ex + 3 + pi * 2]).clone()
		pt_name := ast.strings.get(ast.extra[ex + 4 + pi * 2]).clone()
		pt_node := read_fn_param_type_node(ast, ex, pcount, pi)
		pt := if pt_node != AST_NONE {
			self.resolve_type_node(ast, pt_node)
		} else {
			self.resolve_type(pt_name)
		}
		pnames.append(pn)
		ptypes.append(pt)
		pvars.append(read_fn_param_var(ast, ex, pcount, pi))

		pd := read_fn_param_default(ast, ex, pcount, pi)
		pdefs.append(
			if pd != AST_NONE {
				self.coerce_expr(self.check_expr(ast, pd), pt, ast.span(decl).clone())
			} else {
				HIR_NONE
			}
		)
	}

	ret_node := read_fn_ret_node(ast, ex, pcount)
	ret_ty := if ret_node != AST_NONE {
		self.resolve_type_node(ast, ret_node)
	} else {
		self.resolve_type(ret_name)
	}
	base_name := self.hir.funcs[fi].name.clone()
	mono_fid := self.hir.funcs.length().to_uint32() or 0
	self.mono_funcs[cache_key] = mono_fid
	self.body_nodes.append(body)
	self.body_mod_ids.append(mi)
	self.fn_decl_nodes.append(decl)
	self.fn_substs.append(new_subst)
	self.hir.funcs.append(
		HirFunc(
			id: mono_fid,
			name: f"{base_name}__M{tkey}",
			exported: (flags % 2) == 1,
			is_extern: is_ext,
			purity: if is_ext { PURITY_EFFECTFUL } else { PURITY_TOTAL },
			param_names: pnames,
			param_types: ptypes,
			ret_type: ret_ty,
			local_names: [],
			local_types: [],
			local_mut: [],
			body: HIR_NONE,
			span: ast.span(decl).clone(),
			param_is_var: pvars,
			param_defaults: pdefs,
		)
	)
	self.type_subst = saved_subst
	self.struct_index = saved_si
	self.enum_index = saved_ei
	return mono_fid
}

fn var Checker.infer_type_bindings(
	pt_ast Ast,
	pt_node,
	actual_ty UInt32,
	tparam_set Map[String, Bool],
	var inferred Map[String, UInt32],
) Void {
	if pt_node == AST_NONE or actual_ty == TY_ERROR { return }
	if pt_ast.tag(pt_node) != NK_TYPE_REF { return }

	name_id := pt_ast.lhs(pt_node)
	ex := pt_ast.rhs(pt_node).to_int()

	if name_id == 0 and ex + 1 < pt_ast.extra.length() {
		if pt_ast.extra[ex] == 2 and is_nullable_ty(actual_ty) {
			self.infer_type_bindings(
				pt_ast,
				pt_ast.extra[ex + 1],
				nullable_inner(actual_ty),
				tparam_set,
				inferred,
			)
			return
		}

		if pt_ast.extra[ex] == 3 and is_result_ty(actual_ty) {
			self.infer_type_bindings(
				pt_ast,
				pt_ast.extra[ex + 1],
				result_ok(actual_ty),
				tparam_set,
				inferred,
			)
			return
		}

		return
	}

	if name_id == 0 { return }

	tname := pt_ast.strings.get(name_id).clone()

	if tparam_set.contains(tname) {
		if not inferred.contains(tname) {
			inferred[tname] = actual_ty
		}
		return
	}

	if tname == "List" and ex + 2 < pt_ast.extra.length() and is_list_ty(actual_ty) {
		self.infer_type_bindings(
			pt_ast,
			pt_ast.extra[ex + 2],
			self.list_elem(actual_ty),
			tparam_set,
			inferred,
		)
		return
	}

	if tname == "Map" and ex + 3 < pt_ast.extra.length() and is_map_ty(actual_ty) {
		self.infer_type_bindings(
			pt_ast,
			pt_ast.extra[ex + 2],
			self.map_key(actual_ty),
			tparam_set,
			inferred,
		)
		self.infer_type_bindings(
			pt_ast,
			pt_ast.extra[ex + 3],
			self.map_val(actual_ty),
			tparam_set,
			inferred,
		)
		return
	}

	if tname == "Result" and ex + 2 < pt_ast.extra.length() and is_result_ty(actual_ty) {
		self.infer_type_bindings(
			pt_ast,
			pt_ast.extra[ex + 2],
			result_ok(actual_ty),
			tparam_set,
			inferred,
		)
	}
}

fn var Checker.infer_generic_fn_call(
	base_fid UInt32,
	call_ast Ast,
	call_ex Int,
) UInt32 {
	fi := base_fid.to_int()
	if fi >= self.fn_decl_nodes.length() { return base_fid }

	decl := self.fn_decl_nodes[fi]
	if decl == AST_NONE { return base_fid }

	mi := self.body_mod_ids[fi]
	if mi >= self.mod_asts.length() { return base_fid }

	callee_ast := self.mod_asts[mi].clone()
	tparams := callee_ast.type_params(decl)
	if tparams.is_empty() { return base_fid }

	var tparam_set = Map[String, Bool]()
	for tp in tparams {
		tparam_set[tp.clone()] = true
	}

	cex := callee_ast.rhs(decl).to_int()
	pcount := callee_ast.extra[cex + 2].to_int()
	argc := call_ast.extra[call_ex].to_int()
	var inferred = Map[String, UInt32]()
	var pos_idx = 0

	for ai in 0..argc {
		raw_a := call_ast.extra[call_ex + 1 + ai]
		var slot = pos_idx
		var val_a = raw_a

		if call_ast.tag(raw_a) == NK_NAMED_ARG {
			lbl := call_ast.strings.get(call_ast.lhs(raw_a)).clone()
			val_a = call_ast.rhs(raw_a)
			slot = -1

			for pi in 0..pcount {
				if callee_ast.strings.get(callee_ast.extra[cex + 3 + pi * 2]) == lbl {
					slot = pi
					break
				}
			}
		} else {
			pos_idx += 1
		}

		if slot < 0 or slot >= pcount { continue }

		pt_node := read_fn_param_type_node(callee_ast, cex, pcount, slot)
		if pt_node == AST_NONE { continue }

		saved_diags := self.hir.diags.length()
		arg_h := self.check_expr(call_ast, val_a)
		aty := self.hir.ty(arg_h)
		while self.hir.diags.length() > saved_diags {
			void self.hir.diags.pop()
		}
		self.infer_type_bindings(callee_ast, pt_node, aty, tparam_set, inferred)
	}

	targs := tparams.map(tp => inferred.get(tp) or TY_INT)
	return self.instantiate_func(base_fid, targs)
}

fn var Checker.resolve_type_node(ast Ast, ty_node UInt32) UInt32 {
	if ty_node == AST_NONE { return TY_ERROR }

	if ast.tag(ty_node) == NK_TYPE_FN {
		ex := ast.lhs(ty_node).to_int()
		pc := ast.extra[ex].to_int()
		pts := (0..pc).map(k => self.resolve_type_node(ast, ast.extra[ex + 1 + k]))
		rt_node := ast.rhs(ty_node)
		rt := if rt_node != AST_NONE {
			self.resolve_type_node(ast, rt_node)
		} else {
			TY_VOID
		}
		return self.intern_fn_ty(pts, rt)
	}

	if ast.tag(ty_node) != NK_TYPE_REF { return TY_ERROR }

	name_id := ast.lhs(ty_node)
	ex := ast.rhs(ty_node).to_int()

	if name_id == 0 and ex + 1 < ast.extra.length() and ast.extra[ex] == 2 {
		inner := self.resolve_type_node(ast, ast.extra[ex + 1])
		return if inner != TY_ERROR { make_nullable_ty(inner) } else { TY_ERROR }
	}

	if name_id == 0 and ex + 1 < ast.extra.length() and ast.extra[ex] == 3 {
		inner := self.resolve_type_node(ast, ast.extra[ex + 1])
		return if inner != TY_ERROR { make_result_ty(inner) } else { TY_ERROR }
	}

	if name_id != 0 {
		name := ast.strings.get(name_id).clone()

		if name == "List" and ex + 2 < ast.extra.length() and ast.extra[ex + 1] == 1 {
			elem := self.resolve_type_node(ast, ast.extra[ex + 2])
			return if elem != TY_ERROR {
				self.intern_list_ty(elem)
			} else {
				TY_ERROR
			}
		}

		if name == "Promise" and ex + 2 < ast.extra.length() and ast.extra[ex + 1] == 1 {
			inner := self.resolve_type_node(ast, ast.extra[ex + 2])
			return if inner != TY_ERROR {
				self.intern_promise_ty(inner)
			} else {
				TY_ERROR
			}
		}

		if name == "Result" and ex + 2 < ast.extra.length() and ast.extra[ex + 1] >= 1 {
			inner := self.resolve_type_node(ast, ast.extra[ex + 2])
			return if inner != TY_ERROR { make_result_ty(inner) } else { TY_ERROR }
		}

		if name == "Map" and ex + 3 < ast.extra.length() and ast.extra[ex + 1] == 2 {
			kt := self.resolve_type_node(ast, ast.extra[ex + 2])
			vt := self.resolve_type_node(ast, ast.extra[ex + 3])
			return if kt != TY_ERROR and vt != TY_ERROR {
				self.intern_map_ty(kt, vt)
			} else {
				TY_ERROR
			}
		}

		if ex + 1 < ast.extra.length() and ast.extra[ex + 1] > 0 {
			tc := ast.extra[ex + 1].to_int()
			var targs = List[UInt32]()
			var all_ok = true

			for k in 0..tc {
				at := self.resolve_type_node(ast, ast.extra[ex + 2 + k])
				if at == TY_ERROR { all_ok = false }
				targs.append(at)
			}

			s_id := self.struct_index.get(name)
			if all_ok and s_id != null {
				return self.instantiate_struct(s_id, targs)
			}
		}

		return self.resolve_type(name)
	}

	return TY_ERROR
}

fn var Checker.coerce_expr(node, expected UInt32, move span Span) UInt32 {
	if node == HIR_NONE or expected == TY_ERROR { return node }

	ety := self.hir.ty(node)
	if ety == expected or ety == TY_ERROR { return node }
	if (
		(ety == TY_STRING and expected == TY_ERROR_VAL)
		or (ety == TY_ERROR_VAL and expected == TY_STRING)
	) {
		return self.hir.add_node(
			self.hir.tag(node),
			expected,
			self.hir.lhs(node),
			self.hir.rhs(node),
			span,
		)
	}
	if (
		ety == TY_FLOAT64
		and expected == TY_FLOAT32
		and self.hir.tag(node) == HK_FLOAT_LIT
	) {
		return self.hir.add_node(HK_CAST, TY_FLOAT32, node, 0, span)
	}

	if self.iface_types.contains(expected) {
		isid := struct_idx(expected)

		if is_struct_ty(ety) {
			cs_name := self.hir.structs[struct_idx(ety)].name.clone()
			imethods := self.hir.structs[isid].iface_methods.clone()

			for mfid in imethods {
				full := self.hir.funcs[mfid.to_int()].name
				sep := full.last_index_of("__")

				if sep != null {
					mname := full.slice(sep + 2, full.length())
					cfid := self.fn_index.get(f"{cs_name}__{mname}")
					if cfid != null {
						self.pending_funcs.append(cfid)
					}
				}
			}
		}

		return self.hir.add_node(
			HK_IFACE_BOX,
			expected,
			node,
			isid.to_uint32() or 0,
			span,
		)
	}

	if is_list_ty(expected) and self.hir.tag(node) == HK_LIST_NEW and ety == TY_ANY {
		return self.hir.add_node(HK_LIST_NEW, expected, 0, 0, span)
	}
	if is_map_ty(expected) and self.hir.tag(node) == HK_MAP_NEW and ety == TY_ANY {
		return self.hir.add_node(HK_MAP_NEW, expected, 0, 0, span)
	}

	if is_result_ty(expected) {
		if self.hir.tag(node) == HK_RES_ERR {
			return self.hir.add_node(HK_RES_ERR, expected, self.hir.lhs(node), 0, span)
		}

		ok_ty := result_ok(expected)

		if self.hir.tag(node) == HK_RES_OK {
			inner := self.coerce_expr(self.hir.lhs(node), ok_ty, span.clone())
			return self.hir.add_node(HK_RES_OK, expected, inner, 0, span)
		}

		coerced := self.coerce_expr(node, ok_ty, span.clone())
		if self.hir.ty(coerced) == ok_ty {
			return self.hir.add_node(HK_RES_OK, expected, coerced, 0, span)
		}

		return node
	}

	if is_nullable_ty(expected) {
		if ety == TY_NULL {
			return self.hir.add_node(HK_NULL, expected, 0, 0, span)
		}

		inner := nullable_inner(expected)
		coerced := self.coerce_expr(node, inner, span.clone())
		if self.hir.ty(coerced) == inner {
			return self.hir.add_node(HK_NULLABLE_WRAP, expected, coerced, 0, span)
		}

		return node
	}

	if self.hir.tag(node) == HK_INT_LIT and is_int_type(expected) {
		return self.hir.add_node(HK_INT_LIT, expected, self.hir.lhs(node), 0, span)
	}
	if self.hir.tag(node) == HK_FLOAT_LIT and is_float_type(expected) {
		return self.hir.add_node(HK_FLOAT_LIT, expected, self.hir.lhs(node), 0, span)
	}
	if (
		(self.hir.tag(node) == HK_IF or self.hir.tag(node) == HK_NEG_CHECKED)
		and (
			(ety == TY_INT and is_int_type(expected))
			or (ety == TY_FLOAT64 and expected == TY_FLOAT32)
		)
	) {
		return self.hir.add_node(HK_CAST, expected, node, 0, span)
	}

	return node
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

fn var Checker.check_block(ast Ast, node UInt32) UInt32 {
	if node == AST_NONE { return HIR_NONE }

	if ast.tag(node) != NK_BLOCK {
		sp := ast.span(node).clone()
		val := self.coerce_expr(
			self.check_expr(ast, node),
			self.current_ret,
			sp.clone(),
		)
		ret_h := self.hir.add_node(HK_RETURN, TY_VOID, val, 0, sp.clone())
		ex := self.hir.push_extra(ret_h)
		return self.hir.add_node(HK_BLOCK, TY_VOID, ex, 1, sp)
	}

	saved_narrowed := self.narrowed.clone()
	self.scope_locals.append([])

	ex := ast.lhs(node).to_int()
	count := ast.rhs(node).to_int()
	var stmts = List[UInt32]()

	for i in 0..count {
		st_ast := ast.extra[ex + i]
		s := self.check_stmt(ast, st_ast)
		if s != HIR_NONE {
			stmts.append(s)
		}

		if ast.tag(st_ast) == NK_EXPR_STMT and ast.tag(ast.lhs(st_ast)) == NK_IF {
			if_n := ast.lhs(st_ast)
			nv := null_check_var(ast, ast.lhs(if_n), false)
			if_ex := ast.rhs(if_n).to_int()

			if not nv.is_empty() and block_always_exits(ast, ast.extra[if_ex]) {
				lid := self.locals.get(nv)

				if lid != null {
					lty := self.local_types[lid.to_int()]
					if is_nullable_ty(lty) { self.narrowed[nv] = nullable_inner(lty) }
				}
			}
		}
	}

	frame := self.scope_locals.pop() or []
	ends_early := (
		not stmts.is_empty()
		and (
			self.hir.tag(stmts[stmts.length() - 1]) == HK_RETURN
			or self.hir.tag(stmts[stmts.length() - 1]) == HK_BREAK
			or self.hir.tag(stmts[stmts.length() - 1]) == HK_CONTINUE
		)
	)

	if not ends_early and not frame.is_empty() {
		var fi = frame.length() - 1

		while fi >= 0 {
			cs := self.emit_close_for_local(frame[fi], ast.span(node).clone())
			if cs != HIR_NONE { stmts.append(cs) }
			fi -= 1
		}
	}

	self.narrowed = saved_narrowed

	hir_ex := self.hir.extra.length().to_uint32() or 0
	for s in stmts {
		_p := self.hir.push_extra(s)
	}
	return self.hir.add_node(
		HK_BLOCK,
		TY_VOID,
		hir_ex,
		stmts.length().to_uint32() or 0,
		ast.span(node).clone(),
	)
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

fn var Checker.check_stmt(ast Ast, node UInt32) UInt32 {
	tag := ast.tag(node)
	span := ast.span(node).clone()
	if tag == NK_BLOCK {
		return self.check_block(ast, node)
	}

	if tag == NK_RETURN {
		expr_node := ast.lhs(node)

		if expr_node == AST_NONE {
			if self.current_ret != TY_VOID and self.current_ret != TY_ERROR {
				self.report(
					span.clone(),
					f"expected return value of type {type_display(self.current_ret)}",
				)
			}
			return self.emit_return_with_closes(HIR_NONE, 0, false, span)
		}

		expr := self.coerce_expr(
			self.check_expr(ast, expr_node),
			self.current_ret,
			span.clone(),
		)
		ety := self.hir.ty(expr)
		if ety != TY_ERROR and self.current_ret != TY_ERROR and ety != self.current_ret {
			self.report(
				span.clone(),
				f"expected {type_display(self.current_ret)}, found {type_display(ety)} in return",
			)
		}

		has_skip := self.hir.tag(expr) == HK_LOCAL_GET
		skip_lid := if has_skip {
			self.hir.lhs(expr)
		} else {
			0
		}
		return self.emit_return_with_closes(expr, skip_lid, has_skip, span)
	}

	if tag == NK_LET or tag == NK_VAR {
		name := ast.strings.get(ast.lhs(node)).clone()
		init := self.check_expr(ast, ast.rhs(node))
		ity := self.hir.ty(init)
		id := self.declare_local(name, ity, tag == NK_VAR)
		return self.hir.add_node(HK_LOCAL_DEF, TY_VOID, id, init, span)
	}

	if tag == NK_TYPED_BIND {
		name := ast.strings.get(ast.lhs(node)).clone()
		ex := ast.rhs(node).to_int()
		is_mut := ast.extra[ex] != 0
		ann_ty := self.resolve_type_node(ast, ast.extra[ex + 1])
		init_ast := ast.extra[ex + 2]
		raw_init := if ast.tag(init_ast) == NK_LAMBDA and is_fn_ty(ann_ty) {
			self.check_lambda(ast, init_ast, ann_ty, span.clone())
		} else {
			self.check_expr(ast, init_ast)
		}
		init := self.coerce_expr(raw_init, ann_ty, span.clone())
		ity := self.hir.ty(init)
		if ann_ty != TY_ERROR and ity != TY_ERROR and ann_ty != ity {
			self.report(
				span.clone(),
				f"expected {type_display(ann_ty)}, found {type_display(ity)} in `{name}`",
			)
		}

		final_ty := if ann_ty != TY_ERROR { ann_ty } else { ity }
		id := self.declare_local(name, final_ty, is_mut)
		return self.hir.add_node(HK_LOCAL_DEF, TY_VOID, id, init, span)
	}

	if tag == NK_ASSIGN {
		name := ast.strings.get(ast.lhs(node)).clone()
		raw_rhs := self.check_expr(ast, ast.rhs(node))
		if name == "_" {
			return self.hir.add_node(HK_EXPR_STMT, TY_VOID, raw_rhs, 0, span)
		}

		found := self.locals.get(name)

		if found == null {
			self.report(span.clone(), f"unknown binding `{name}`")
			return HIR_NONE
		}

		id := found
		if not self.local_mut[id.to_int()] {
			self.report(
				span.clone(),
				f"cannot assign to immutable binding `{name}`; declare it with `var`",
			)
		}

		lty := self.local_types[id.to_int()]
		rhs := self.coerce_expr(raw_rhs, lty, span.clone())
		rty := self.hir.ty(rhs)
		if lty != TY_ERROR and rty != TY_ERROR and lty != rty {
			self.report(
				span.clone(),
				f"cannot assign {type_display(rty)} to `{name}` of type {type_display(lty)}",
			)
		}
		return self.hir.add_node(HK_LOCAL_SET, TY_VOID, id, rhs, span)
	}

	if tag == NK_ASSIGN_TARGET {
		target := ast.lhs(node)
		raw_rhs := self.check_expr(ast, ast.rhs(node))

		if ast.tag(target) == NK_INDEX {
			base_ptr := self.check_lvalue_ptr(ast, ast.lhs(target), span.clone())

			if base_ptr != HIR_NONE {
				lty := self.hir.ty(base_ptr)

				if is_list_ty(lty) {
					idx_h := self.check_expr(ast, ast.rhs(target))
					ety := self.list_elem(lty)
					rhs := self.coerce_expr(raw_rhs, ety, span.clone())
					ex := self.hir.push_extra(idx_h)
					_r := self.hir.push_extra(rhs)
					return self.hir.add_node(HK_LIST_SET, TY_VOID, base_ptr, ex, span)
				}

				if is_map_ty(lty) {
					kt := self.map_key(lty)
					vt := self.map_val(lty)
					kh := self.coerce_expr(
						self.check_expr(ast, ast.rhs(target)),
						kt,
						span.clone(),
					)
					vh := self.coerce_expr(raw_rhs, vt, span.clone())
					ex := self.hir.push_extra(kh)
					_r := self.hir.push_extra(vh)
					return self.hir.add_node(HK_MAP_SET, TY_VOID, base_ptr, ex, span)
				}
			}
		}

		tptr := self.check_lvalue_ptr(ast, target, span.clone())

		if tptr != HIR_NONE {
			tty := self.hir.ty(tptr)
			rhs := self.coerce_expr(raw_rhs, tty, span.clone())
			return self.hir.add_node(HK_PTR_STORE, TY_VOID, tptr, rhs, span)
		}

		return HIR_NONE
	}

	if tag == NK_BREAK {
		if self.loop_depth == 0 {
			self.report(span.clone(), "`break` outside loop")
		}
		return self.hir.add_node(HK_BREAK, TY_VOID, 0, 0, span)
	}

	if tag == NK_CONTINUE {
		if self.loop_depth == 0 {
			self.report(span.clone(), "`continue` outside loop")
		}
		return self.hir.add_node(HK_CONTINUE, TY_VOID, 0, 0, span)
	}

	if tag == NK_WHILE {
		cond := self.check_expr(ast, ast.lhs(node))
		cty := self.hir.ty(cond)
		if cty != TY_ERROR and cty != TY_BOOL {
			self.report(
				span.clone(),
				f"while condition must be Bool, found {type_display(cty)}",
			)
		}
		self.loop_depth += 1

		body := self.check_block(ast, ast.rhs(node))
		self.loop_depth -= 1
		return self.hir.add_node(HK_WHILE, TY_VOID, cond, body, span)
	}

	if tag == NK_FOR {
		ex := ast.rhs(node).to_int()
		iter_ast := ast.extra[ex]
		body_ast := ast.extra[ex + 1]
		vname := if ast.lhs(node) != 0 {
			ast.strings.get(ast.lhs(node)).clone()
		} else {
			"_"
		}

		if ast.tag(iter_ast) == NK_BINARY and ast.lhs(iter_ast) == BOP_RANGE {
			rex := ast.rhs(iter_ast).to_int()
			start_h := self.check_expr(ast, ast.extra[rex])
			end_h := self.check_expr(ast, ast.extra[rex + 1])
			vid := self.declare_local(vname, TY_INT, false)
			self.loop_depth += 1

			body_h := self.check_block(ast, body_ast)
			self.loop_depth -= 1

			fex := self.hir.push_extra(start_h)
			_e1 := self.hir.push_extra(end_h)
			_e2 := self.hir.push_extra(body_h)
			return self.hir.add_node(HK_FOR_RANGE, TY_VOID, vid, fex, span)
		}

		iter_h := self.check_expr(ast, iter_ast)
		ity := self.hir.ty(iter_h)

		if is_list_ty(ity) {
			ety := self.list_elem(ity)
			vid := self.declare_local(vname, ety, false)
			self.loop_depth += 1

			body_h := self.check_block(ast, body_ast)
			self.loop_depth -= 1

			fex := self.hir.push_extra(iter_h)
			_b := self.hir.push_extra(body_h)
			return self.hir.add_node(HK_FOR_LIST, TY_VOID, vid, fex, span)
		}

		if is_map_ty(ity) {
			kt := self.map_key(ity)
			vt := self.map_val(ity)
			ename := f"MapEntry_{map_idx(ity)}"
			var esid UInt32 = 0
			var found_es = false

			for si in 0..self.hir.structs.length() {
				if self.hir.structs[si].name == ename {
					esid = si.to_uint32() or 0
					found_es = true
					break
				}
			}

			if not found_es {
				esid = self.hir.structs.length().to_uint32() or 0
				self.hir.structs.append(
					HirStruct(
						esid,
						ename,
						["key", "value"],
						[kt, vt],
					)
				)
			}

			ety := TY_STRUCT_BASE + esid
			lt := self.intern_list_ty(ety)
			entries_h := self.hir.add_node(
				HK_MAP_ENTRIES,
				lt,
				iter_h,
				esid,
				span.clone(),
			)
			vid := self.declare_local(vname, ety, false)
			self.loop_depth += 1

			body_h := self.check_block(ast, body_ast)
			self.loop_depth -= 1

			fex := self.hir.push_extra(entries_h)
			_b := self.hir.push_extra(body_h)
			return self.hir.add_node(HK_FOR_LIST, TY_VOID, vid, fex, span)
		}

		return HIR_NONE
	}

	if tag == NK_EXPR_STMT or tag == NK_VOID_STMT {
		expr := self.check_expr(ast, ast.lhs(node))
		return self.hir.add_node(HK_EXPR_STMT, TY_VOID, expr, 0, span)
	}

	return HIR_NONE
}

fn var Checker.check_expr(ast Ast, node UInt32) UInt32 {
	if node == AST_NONE { return HIR_NONE }

	tag := ast.tag(node)
	span := ast.span(node).clone()

	if tag == NK_INT_LIT {
		val := ast.ints[ast.lhs(node).to_int()]
		id := self.hir.add_int(val)
		return self.hir.add_node(HK_INT_LIT, TY_INT, id, 0, span)
	}

	if tag == NK_FLOAT_LIT {
		ftxt := ast.strings.get(ast.lhs(node)).clone()
		sid := self.hir.strings.intern(ftxt)
		return self.hir.add_node(HK_FLOAT_LIT, TY_FLOAT64, sid, 0, span)
	}

	if tag == NK_BOOL_LIT {
		return self.hir.add_node(HK_BOOL_LIT, TY_BOOL, ast.lhs(node), 0, span)
	}

	if tag == NK_STR_LIT {
		text := unescape_str(ast.strings.get(ast.lhs(node)))
		sid := self.hir.strings.intern(text)
		return self.hir.add_node(HK_STR_LIT, TY_STRING, sid, 0, span)
	}

	if tag == NK_FSTR_LIT {
		raw := ast.strings.get(ast.lhs(node)).clone()
		return self.check_fstr(raw, span)
	}

	if tag == NK_LIST_LIT {
		ex := ast.lhs(node).to_int()
		cnt := ast.rhs(node).to_int()
		if cnt == 0 {
			return self.hir.add_node(HK_LIST_NEW, TY_ANY, 0, 0, span)
		}

		first := self.check_expr(ast, ast.extra[ex])
		ety := self.hir.ty(first)
		var elems = [first]

		for i in 1..cnt {
			eh := self.coerce_expr(
				self.check_expr(ast, ast.extra[ex + i]),
				ety,
				span.clone(),
			)
			elems.append(eh)
		}

		lty := self.intern_list_ty(ety)
		hir_ex := self.hir.push_extra(elems.length().to_uint32() or 0)
		for e in elems { _p := self.hir.push_extra(e) }
		return self.hir.add_node(HK_LIST_LIT, lty, hir_ex, 0, span)
	}

	if tag == NK_MAP_LIT {
		ex := ast.lhs(node).to_int()
		cnt := ast.rhs(node).to_int()
		if cnt == 0 {
			return self.hir.add_node(HK_MAP_NEW, TY_ANY, 0, 0, span)
		}

		k0 := self.check_expr(ast, ast.extra[ex])
		v0 := self.check_expr(ast, ast.extra[ex + 1])
		kt := self.hir.ty(k0)
		vt := self.hir.ty(v0)
		mty := self.intern_map_ty(kt, vt)
		mlid := self.declare_local(f"__mlit_{self.hir.tags.length()}", mty, true)
		mnew := self.hir.add_node(HK_MAP_NEW, mty, 0, 0, span.clone())
		mdef := self.hir.add_node(HK_LOCAL_DEF, TY_VOID, mlid, mnew, span.clone())
		var stmts = [mdef]

		for i in 0..cnt {
			kh := if i == 0 {
				k0
			} else {
				self.coerce_expr(
					self.check_expr(ast, ast.extra[ex + i * 2]),
					kt,
					span.clone(),
				)
			}
			vh := if i == 0 {
				v0
			} else {
				self.coerce_expr(
					self.check_expr(ast, ast.extra[ex + i * 2 + 1]),
					vt,
					span.clone(),
				)
			}
			mptr := self.hir.add_node(HK_LOCAL_ADDR, mty, mlid, 0, span.clone())
			mex := self.hir.push_extra(kh)
			_mv := self.hir.push_extra(vh)
			stmts.append(
				self.hir.add_node(
					HK_MAP_SET,
					TY_VOID,
					mptr,
					mex,
					span.clone(),
				)
			)
		}

		mget := self.hir.add_node(HK_LOCAL_GET, mty, mlid, 0, span.clone())
		stmts.append(self.hir.add_node(HK_EXPR_STMT, mty, mget, 0, span.clone()))

		bex := self.hir.extra.length().to_uint32() or 0
		for st in stmts { _p := self.hir.push_extra(st) }
		return self.hir.add_node(
			HK_BLOCK,
			mty,
			bex,
			stmts.length().to_uint32() or 0,
			span,
		)
	}

	if tag == NK_INDEX {
		target := self.check_expr(ast, ast.lhs(node))
		idx := self.check_expr(ast, ast.rhs(node))
		tty := self.hir.ty(target)
		if is_list_ty(tty) {
			return self.hir.add_node(
				HK_LIST_GET,
				self.list_elem(tty),
				target,
				idx,
				span,
			)
		}
		if tty == TY_BYTES {
			return self.hir.add_node(HK_LIST_GET, TY_UINT8, target, idx, span)
		}

		if is_map_ty(tty) {
			kt := self.map_key(tty)
			vt := self.map_val(tty)
			kh := self.coerce_expr(idx, kt, span.clone())
			got := self.hir.add_node(
				HK_MAP_GET,
				make_nullable_ty(vt),
				target,
				kh,
				span.clone(),
			)
			return self.hir.add_node(HK_NULLABLE_UNWRAP, vt, got, 0, span)
		}

		return HIR_NONE
	}

	if tag == NK_NULL_LIT {
		return self.hir.add_node(HK_NULL, TY_NULL, 0, 0, span)
	}
	if tag == NK_LAMBDA {
		return self.check_lambda(ast, node, TY_ERROR, span)
	}

	if tag == NK_IDENT {
		name := ast.strings.get(ast.lhs(node)).clone()
		found := self.locals.get(name)

		if found == null {
			if name == "infinity" {
				return self.emit_float_lit(TY_FLOAT64, "0x7FF0000000000000", span)
			}
			if name == "nan" {
				return self.emit_float_lit(TY_FLOAT64, "0x7FF8000000000000", span)
			}

			cval := self.consts.get(name)

			if cval != null {
				id := self.hir.add_int(cval)
				cty := self.const_types.get(name) or TY_INT
				return self.hir.add_node(HK_INT_LIT, cty, id, 0, span)
			}

			fid := self.fn_index.get(name)

			if fid != null {
				self.pending_funcs.append(fid)

				target := self.hir.funcs[fid.to_int()].clone()
				var wpnames = ["__env"]
				var wptypes = [TY_INT]
				var wpvars = [true]
				var wpdefs = [HIR_NONE]
				var wlnames = ["__env"]
				var wltypes = [TY_INT]
				var wlmut = [true]
				var call_args = List[UInt32]()

				for k in 0..target.param_names.length() {
					pn := target.param_names[k].clone()
					pt := target.param_types[k]
					wpnames.append(pn.clone())
					wptypes.append(pt)
					wpvars.append(false)
					wpdefs.append(HIR_NONE)
					wlnames.append(pn)
					wltypes.append(pt)
					wlmut.append(false)
					call_args.append(
						self.hir.add_node(
							HK_LOCAL_GET,
							pt,
							(k + 1).to_uint32() or 0,
							0,
							span.clone(),
						)
					)
				}

				cex := self.hir.push_extra(call_args.length().to_uint32() or 0)
				for ca in call_args {
					_p := self.hir.push_extra(ca)
				}

				call_h := self.hir.add_node(
					HK_CALL,
					target.ret_type,
					fid,
					cex,
					span.clone(),
				)
				stmt_h := if target.ret_type == TY_VOID {
					self.hir.add_node(HK_EXPR_STMT, TY_VOID, call_h, 0, span.clone())
				} else {
					self.hir.add_node(HK_RETURN, TY_VOID, call_h, 0, span.clone())
				}
				bex := self.hir.push_extra(stmt_h)
				blk_h := self.hir.add_node(HK_BLOCK, TY_VOID, bex, 1, span.clone())
				wfid := self.hir.funcs.length().to_uint32() or 0
				self.body_nodes.append(AST_NONE)
				self.body_mod_ids.append(0)
				self.fn_decl_nodes.append(AST_NONE)
				self.fn_substs.append(Map[String, UInt32]())
				self.hir.funcs.append(
					HirFunc(
						id: wfid,
						name: f"__fnref_{wfid}",
						exported: false,
						is_extern: false,
						purity: target.purity,
						param_names: wpnames,
						param_types: wptypes,
						ret_type: target.ret_type,
						local_names: wlnames,
						local_types: wltypes,
						local_mut: wlmut,
						body: blk_h,
						span: span.clone(),
						param_is_var: wpvars,
						param_defaults: wpdefs,
					)
				)

				fn_ty := self.intern_fn_ty(target.param_types, target.ret_type)
				return self.hir.add_node(HK_CLOSURE, fn_ty, wfid, HIR_NONE, span)
			}

			for e in self.enum_index.entries() {
				eid := e.value
				en := self.hir.enums[eid.to_int()]
				cidx := find_enum_case(en, name)

				if cidx >= 0 and en.case_field_types[cidx].is_empty() {
					eex := self.hir.push_extra(cidx.to_uint32() or 0)
					_ac := self.hir.push_extra(0)
					return self.hir.add_node(
						HK_ENUM_INIT,
						TY_ENUM_BASE + eid,
						eid,
						eex,
						span,
					)
				}
			}

			self.report(span.clone(), f"unknown binding `{name}`")
			return self.hir.add_node(HK_LOCAL_GET, TY_ERROR, 0, 0, span)
		}

		ty := self.local_types[found.to_int()]
		get_n := self.hir.add_node(HK_LOCAL_GET, ty, found, 0, span.clone())
		nt := self.narrowed.get(name)
		if nt != null and is_nullable_ty(ty) {
			return self.hir.add_node(HK_NULLABLE_UNWRAP, nt, get_n, 0, span)
		}

		return get_n
	}

	if tag == NK_UNARY {
		op := ast.lhs(node)
		operand := self.check_expr(ast, ast.rhs(node))
		oty := self.hir.ty(operand)

		if op == UOP_NEG {
			if (
				oty != TY_ERROR
				and not is_int_type(oty)
				and oty != TY_FLOAT32
				and oty != TY_FLOAT64
			) {
				self.report(
					span.clone(),
					f"unary `-` requires Int or Float, found {type_display(oty)}",
				)
			}
			self.bump_purity(PURITY_PARTIAL)
			return self.hir.add_node(HK_NEG_CHECKED, oty, operand, 0, span)
		}

		if oty != TY_ERROR and oty != TY_BOOL {
			self.report(span.clone(), f"`not` requires Bool, found {type_display(oty)}")
		}
		return self.hir.add_node(HK_NOT, TY_BOOL, operand, 0, span)
	}

	if tag == NK_BINARY {
		return self.check_binary(ast, node, span)
	}
	if tag == NK_CALL {
		return self.check_call(ast, node, span)
	}

	if tag == NK_MEMBER {
		lhs_ast := ast.lhs(node)
		fname := ast.strings.get(ast.rhs(node)).clone()

		if ast.tag(lhs_ast) == NK_IDENT {
			ename := ast.strings.get(ast.lhs(lhs_ast)).clone()
			eid := self.enum_index.get(ename)

			if eid != null {
				cidx := find_enum_case(self.hir.enums[eid.to_int()], fname)

				if cidx >= 0 {
					ex := self.hir.push_extra(cidx.to_uint32() or 0)
					_ac := self.hir.push_extra(0)
					return self.hir.add_node(
						HK_ENUM_INIT,
						TY_ENUM_BASE + eid,
						eid,
						ex,
						span,
					)
				}

				self.report(span.clone(), f"unknown enum case `{ename}.{fname}`")
				return self.hir.add_node(HK_ENUM_INIT, TY_ERROR, 0, 0, span)
			}
		}

		target := self.check_expr(ast, lhs_ast)
		tty := self.hir.ty(target)

		if tty == TY_STRING or tty == TY_ERROR_VAL {
			if fname == "message" {
				return if tty == TY_STRING {
					target
				} else {
					self.hir.add_node(HK_CAST, TY_STRING, target, 0, span)
				}
			}
			if fname == "kind" {
				return self.emit_str_lit("EIO", span)
			}

			if fname == "details" {
				mty := self.intern_map_ty(TY_STRING, TY_STRING)
				return self.hir.add_node(HK_MAP_NEW, mty, 0, 0, span)
			}
		}

		fidx := self.find_field(self.hir.ty(target), fname)

		if fidx < 0 {
			self.report(span.clone(), f"unknown field `{fname}`")
			return self.hir.add_node(HK_FIELD_GET, TY_ERROR, target, 0, span)
		}

		fty := self.hir.structs[struct_idx(self.hir.ty(target))].field_types[fidx]
		return self.hir.add_node(HK_FIELD_GET, fty, target, fidx.to_uint32() or 0, span)
	}

	if tag == NK_CALL_EXPR {
		callee := ast.lhs(node)

		if ast.tag(callee) == NK_TYPE_APPLY and ast.tag(ast.lhs(callee)) == NK_IDENT {
			tname := ast.strings.get(ast.lhs(ast.lhs(callee))).clone()
			tex := ast.rhs(callee).to_int()

			if tname == "List" and ast.extra[tex] == 1 {
				elem_ty := self.resolve_type_node(ast, ast.extra[tex + 1])

				if elem_ty != TY_ERROR {
					lty := self.intern_list_ty(elem_ty)
					return self.hir.add_node(HK_LIST_NEW, lty, 0, 0, span)
				}
			}

			if tname == "Map" and ast.extra[tex] == 2 {
				kt := self.resolve_type_node(ast, ast.extra[tex + 1])
				vt := self.resolve_type_node(ast, ast.extra[tex + 2])

				if kt != TY_ERROR and vt != TY_ERROR {
					mty := self.intern_map_ty(kt, vt)
					return self.hir.add_node(HK_MAP_NEW, mty, 0, 0, span)
				}
			}

			tc := ast.extra[tex].to_int()
			var targs = List[UInt32]()
			var all_ok = true

			for k in 0..tc {
				at := self.resolve_type_node(ast, ast.extra[tex + 1 + k])
				if at == TY_ERROR { all_ok = false }
				targs.append(at)
			}

			ex := ast.rhs(node).to_int()
			s_id := self.struct_index.get(tname)

			if s_id != null {
				mono_ty := if all_ok {
					self.instantiate_struct(s_id, targs)
				} else {
					TY_STRUCT_BASE + s_id
				}
				mono_sid := struct_idx(mono_ty).to_uint32() or 0
				st := self.hir.structs[mono_sid.to_int()].clone()
				args := self.resolve_call_args(
					ast,
					ex,
					st.field_names,
					st.field_types,
					[],
					st.field_defaults,
					0,
					tname,
					span.clone(),
				)
				hir_ex := self.hir.push_extra(args.length().to_uint32() or 0)
				for a in args { _p := self.hir.push_extra(a) }
				return self.hir.add_node(
					HK_STRUCT_INIT,
					mono_ty,
					mono_sid,
					hir_ex,
					span,
				)
			}

			f_id := self.fn_index.get(tname)

			if f_id != null {
				mono_fid := if all_ok {
					self.instantiate_func(f_id, targs)
				} else {
					f_id
				}
				self.pending_funcs.append(mono_fid)

				fn_info := self.hir.funcs[mono_fid.to_int()].clone()
				args := self.resolve_call_args(
					ast,
					ex,
					fn_info.param_names,
					fn_info.param_types,
					fn_info.param_is_var,
					fn_info.param_defaults,
					0,
					tname,
					span.clone(),
				)
				hir_ex := self.hir.push_extra(args.length().to_uint32() or 0)
				for a in args { _p := self.hir.push_extra(a) }
				return self.hir.add_node(
					HK_CALL,
					fn_info.ret_type,
					mono_fid,
					hir_ex,
					span,
				)
			}
		}

		if ast.tag(callee) == NK_MEMBER {
			recv_ast := ast.lhs(callee)
			mname := ast.strings.get(ast.rhs(callee)).clone()

			if (
				ast.tag(recv_ast) == NK_BINARY
				and ast.lhs(recv_ast) == BOP_RANGE
				and mname == "map"
			) {
				ex := ast.rhs(node).to_int()

				if ast.extra[ex].to_int() == 1 {
					lam := ast.extra[ex + 1]

					if (
						ast.tag(lam) == NK_LAMBDA
						and ast.extra[
							ast.lhs(lam).to_int()
						] == 1
					) {
						rex := ast.rhs(recv_ast).to_int()
						st_h := self.check_expr(ast, ast.extra[rex])
						en_h := self.check_expr(ast, ast.extra[rex + 1])
						pname := ast.strings.get(
							ast.extra[
								ast.lhs(
									lam
								).to_int() + 1
							]
						).clone()
						saved := self.locals.clone()
						item_loc := self.declare_local(pname, TY_INT, false)
						body_h := self.check_expr(ast, ast.rhs(lam))
						self.locals = saved

						out_lty := self.intern_list_ty(self.hir.ty(body_h))
						hex := self.hir.push_extra(st_h)
						_e1 := self.hir.push_extra(en_h)
						_e2 := self.hir.push_extra(body_h)
						return self.hir.add_node(
							HK_RANGE_MAP,
							out_lty,
							item_loc,
							hex,
							span,
						)
					}
				}
			}

			if ast.tag(recv_ast) == NK_IDENT {
				ename := ast.strings.get(ast.lhs(recv_ast)).clone()
				eid := self.enum_index.get(ename)

				if eid != null {
					en := self.hir.enums[eid.to_int()].clone()
					cidx := find_enum_case(en, mname)

					if cidx < 0 {
						self.report(
							span.clone(),
							f"unknown enum case `{ename}.{mname}`",
						)
						return self.hir.add_node(HK_ENUM_INIT, TY_ERROR, 0, 0, span)
					}

					ftys := en.case_field_types[cidx]
					ex := ast.rhs(node).to_int()
					argc := ast.extra[ex].to_int()
					var args = List[UInt32]()

					for ai in 0..argc {
						raw_a := ast.extra[ex + 1 + ai]
						val_a := if ast.tag(raw_a) == NK_NAMED_ARG {
							ast.rhs(raw_a)
						} else {
							raw_a
						}
						var ah = self.check_expr(ast, val_a)
						if ai < ftys.length() {
							ah = self.coerce_expr(ah, ftys[ai], span.clone())
						}
						args.append(ah)
					}

					hir_ex := self.hir.push_extra(cidx.to_uint32() or 0)
					_ac := self.hir.push_extra(args.length().to_uint32() or 0)
					for a in args {
						_p := self.hir.push_extra(a)
					}
					return self.hir.add_node(
						HK_ENUM_INIT,
						TY_ENUM_BASE + eid,
						eid,
						hir_ex,
						span,
					)
				}
			}

			recv_val := self.check_expr(ast, recv_ast)
			rty := self.hir.ty(recv_val)

			if rty == TY_STRING {
				sr := self.check_str_method(ast, recv_val, mname, node, span.clone())
				if sr != HIR_NONE { return sr }
			}

			if rty == TY_BYTES {
				br := self.check_bytes_method(
					ast,
					recv_ast,
					recv_val,
					mname,
					node,
					span.clone(),
				)
				if br != HIR_NONE { return br }
			}

			if is_list_ty(rty) {
				lr := self.check_list_method(
					ast,
					recv_ast,
					recv_val,
					rty,
					mname,
					node,
					span.clone(),
				)
				if lr != HIR_NONE { return lr }
			}

			if is_map_ty(rty) {
				mr := self.check_map_method(
					ast,
					recv_ast,
					recv_val,
					rty,
					mname,
					node,
					span.clone(),
				)
				if mr != HIR_NONE { return mr }
			}

			if is_int_type(rty) {
				if mname == "to_int" or mname == "to_int64" {
					return self.hir.add_node(HK_CAST, TY_INT, recv_val, 0, span)
				}
				if mname == "to_int8" {
					return self.hir.add_node(HK_CAST, TY_INT8, recv_val, 0, span)
				}
				if mname == "to_int16" {
					return self.hir.add_node(HK_CAST, TY_INT16, recv_val, 0, span)
				}
				if mname == "to_int32" {
					return self.hir.add_node(HK_CAST, TY_INT32, recv_val, 0, span)
				}
				if mname == "to_uint8" {
					return self.hir.add_node(HK_CAST, TY_UINT8, recv_val, 0, span)
				}
				if mname == "to_uint16" {
					return self.hir.add_node(HK_CAST, TY_UINT16, recv_val, 0, span)
				}
				if mname == "to_uint64" {
					return self.hir.add_node(HK_CAST, TY_UINT64, recv_val, 0, span)
				}
				if mname == "to_float" {
					return self.hir.add_node(HK_CAST, TY_FLOAT64, recv_val, 0, span)
				}
				if mname == "to_float32" {
					return self.hir.add_node(HK_CAST, TY_FLOAT32, recv_val, 0, span)
				}

				if mname == "to_string" {
					iv := if rty == TY_INT {
						recv_val
					} else {
						self.hir.add_node(HK_CAST, TY_INT, recv_val, 0, span.clone())
					}
					return self.hir.add_node(HK_INT_TO_STR, TY_STRING, iv, 0, span)
				}

				if mname == "to_hex" {
					iv := if rty == TY_INT {
						recv_val
					} else {
						self.hir.add_node(HK_CAST, TY_INT, recv_val, 0, span.clone())
					}
					return self.extern_runtime_call(
						"msrt_int_to_hex",
						[TY_INT],
						TY_STRING,
						[iv],
						span,
					)
				}

				if mname == "to_uint32" {
					if rty == TY_INT or type_display(rty) == "UInt64" {
						return self.hir.add_node(
							HK_INT_TO_U32,
							make_nullable_ty(TY_UINT32),
							recv_val,
							0,
							span,
						)
					}
					return self.hir.add_node(HK_CAST, TY_UINT32, recv_val, 0, span)
				}

				if mname == "abs" {
					z := self.emit_int_lit(rty, 0, span.clone())
					cond := self.hir.add_node(
						HK_CMP_LT,
						TY_BOOL,
						recv_val,
						z,
						span.clone(),
					)
					neg := self.hir.add_node(
						HK_NEG_CHECKED,
						rty,
						recv_val,
						0,
						span.clone(),
					)
					iex := self.hir.push_extra(neg)
					_e := self.hir.push_extra(recv_val)
					return self.hir.add_node(HK_IF, rty, cond, iex, span)
				}

				if mname == "sign" {
					z := self.emit_int_lit(rty, 0, span.clone())
					return self.emit_sign_cmp(recv_val, z, span)
				}

				if mname == "compare" and ast.extra[ast.rhs(node).to_int()] == 1 {
					other := self.coerce_expr(
						self.check_expr(
							ast,
							ast.extra[
								ast.rhs(
									node
								).to_int() + 1
							],
						),
						rty,
						span.clone(),
					)
					return self.emit_sign_cmp(recv_val, other, span)
				}
			}

			if is_float_type(rty) {
				if mname == "to_string" {
					return self.hir.add_node(
						HK_FLOAT_TO_STR,
						TY_STRING,
						recv_val,
						0,
						span,
					)
				}
				if mname == "truncate_to_int" or mname == "to_int" {
					return self.hir.add_node(HK_CAST, TY_INT, recv_val, 0, span)
				}
				if mname == "to_float" {
					return self.hir.add_node(HK_CAST, TY_FLOAT64, recv_val, 0, span)
				}
				if mname == "to_float32" {
					return self.hir.add_node(HK_CAST, TY_FLOAT32, recv_val, 0, span)
				}

				if mname == "abs" {
					z := self.emit_float_lit(rty, "0.0", span.clone())
					cond := self.hir.add_node(
						HK_CMP_LT,
						TY_BOOL,
						recv_val,
						z,
						span.clone(),
					)
					neg := self.hir.add_node(
						HK_NEG_CHECKED,
						rty,
						recv_val,
						0,
						span.clone(),
					)
					iex := self.hir.push_extra(neg)
					_e := self.hir.push_extra(recv_val)
					return self.hir.add_node(HK_IF, rty, cond, iex, span)
				}

				if mname == "sign" {
					z := self.emit_float_lit(rty, "0.0", span.clone())
					return self.emit_sign_cmp(recv_val, z, span)
				}

				if mname == "is_nan" {
					return self.hir.add_node(
						HK_CMP_NE,
						TY_BOOL,
						recv_val,
						recv_val,
						span,
					)
				}

				if mname == "is_finite" {
					diff := self.hir.add_node(
						HK_SUB_CHECKED,
						rty,
						recv_val,
						recv_val,
						span.clone(),
					)
					z := self.emit_float_lit(rty, "0.0", span.clone())
					return self.hir.add_node(HK_CMP_EQ, TY_BOOL, diff, z, span)
				}

				if mname == "is_infinite" {
					not_nan := self.hir.add_node(
						HK_CMP_EQ,
						TY_BOOL,
						recv_val,
						recv_val,
						span.clone(),
					)
					diff := self.hir.add_node(
						HK_SUB_CHECKED,
						rty,
						recv_val,
						recv_val,
						span.clone(),
					)
					z := self.emit_float_lit(rty, "0.0", span.clone())
					fin := self.hir.add_node(HK_CMP_EQ, TY_BOOL, diff, z, span.clone())
					not_fin := self.hir.add_node(HK_NOT, TY_BOOL, fin, 0, span.clone())
					return self.hir.add_node(HK_AND, TY_BOOL, not_nan, not_fin, span)
				}

				if (
					mname == "floor"
					or mname == "ceil"
					or mname == "round"
					or mname == "trunc"
					or mname == "sqrt"
				) {
					fv := if rty == TY_FLOAT64 {
						recv_val
					} else {
						self.hir.add_node(
							HK_CAST,
							TY_FLOAT64,
							recv_val,
							0,
							span.clone(),
						)
					}
					res := self.extern_runtime_call(
						mname,
						[TY_FLOAT64],
						TY_FLOAT64,
						[fv],
						span.clone(),
					)
					return if rty == TY_FLOAT64 {
						res
					} else {
						self.hir.add_node(HK_CAST, rty, res, 0, span)
					}
				}

				if mname == "compare" and ast.extra[ast.rhs(node).to_int()] == 1 {
					other := self.coerce_expr(
						self.check_expr(
							ast,
							ast.extra[
								ast.rhs(
									node
								).to_int() + 1
							],
						),
						rty,
						span.clone(),
					)
					return self.emit_sign_cmp(recv_val, other, span)
				}
			}

			if rty == TY_BOOL and mname == "to_string" {
				t_sid := self.hir.strings.intern("true")
				f_sid := self.hir.strings.intern("false")
				t_node := self.hir.add_node(
					HK_STR_LIT,
					TY_STRING,
					t_sid,
					0,
					span.clone(),
				)
				f_node := self.hir.add_node(
					HK_STR_LIT,
					TY_STRING,
					f_sid,
					0,
					span.clone(),
				)
				iex := self.hir.push_extra(t_node)
				_f := self.hir.push_extra(f_node)
				return self.hir.add_node(HK_IF, TY_STRING, recv_val, iex, span)
			}

			if is_result_ty(rty) {
				if mname == "is_ok" {
					return self.hir.add_node(HK_RES_IS_OK, TY_BOOL, recv_val, 0, span)
				}

				if mname == "is_error" {
					ok_h := self.hir.add_node(
						HK_RES_IS_OK,
						TY_BOOL,
						recv_val,
						0,
						span.clone(),
					)
					return self.hir.add_node(HK_NOT, TY_BOOL, ok_h, 0, span)
				}

				if mname == "get" {
					return self.hir.add_node(
						HK_RES_UNWRAP_OK,
						result_ok(rty),
						recv_val,
						0,
						span,
					)
				}
				if mname == "err" {
					return self.hir.add_node(
						HK_RES_UNWRAP_ERR,
						TY_STRING,
						recv_val,
						0,
						span,
					)
				}

				if mname == "get_or" {
					ex := ast.rhs(node).to_int()

					if ast.extra[ex].to_int() == 1 {
						ok_ty := result_ok(rty)
						fb := self.coerce_expr(
							self.check_expr(
								ast,
								ast.extra[ex + 1],
							),
							ok_ty,
							span.clone(),
						)
						return self.hir.add_node(
							HK_NULLABLE_OR,
							ok_ty,
							recv_val,
							fb,
							span,
						)
					}
				}
			}

			if is_promise_ty(rty) and mname == "wait" {
				inner := self.promise_inner(rty)
				return self.hir.add_node(
					HK_PROMISE_WAIT,
					make_result_ty(inner),
					recv_val,
					0,
					span,
				)
			}

			fid := self.lookup_method_fn(rty, mname)

			if fid != null {
				if self.iface_types.contains(rty) {
					fn_info := self.hir.funcs[fid.to_int()].clone()
					rest := self.resolve_call_args(
						ast,
						ast.rhs(node).to_int(),
						fn_info.param_names,
						fn_info.param_types,
						fn_info.param_is_var,
						fn_info.param_defaults,
						1,
						mname,
						span.clone(),
					)
					var midx UInt32 = 0
					imethods := self.hir.structs[struct_idx(rty)].iface_methods

					for mi_i in 0..imethods.length() {
						if imethods[mi_i] == fid {
							midx = mi_i.to_uint32() or 0
							break
						}
					}

					hir_ex := self.hir.push_extra(midx)
					_f := self.hir.push_extra(fid)
					_ac := self.hir.push_extra(rest.length().to_uint32() or 0)
					for a in rest {
						_p := self.hir.push_extra(a)
					}
					return self.hir.add_node(
						HK_IFACE_CALL,
						fn_info.ret_type,
						recv_val,
						hir_ex,
						span,
					)
				}

				self.pending_funcs.append(fid)

				fn_info := self.hir.funcs[fid.to_int()].clone()
				recv_is_var := (
					not fn_info.param_is_var.is_empty()
					and fn_info.param_is_var[0]
				)
				recv_arg := if recv_is_var {
					self.check_var_expr(ast, recv_ast, rty, "self", span.clone())
				} else {
					recv_val
				}
				rest := self.resolve_call_args(
					ast,
					ast.rhs(node).to_int(),
					fn_info.param_names,
					fn_info.param_types,
					fn_info.param_is_var,
					fn_info.param_defaults,
					1,
					mname,
					span.clone(),
				)
				hir_ex := self.hir.push_extra((1 + rest.length()).to_uint32() or 0)
				_r0 := self.hir.push_extra(recv_arg)
				for a in rest {
					_p := self.hir.push_extra(a)
				}
				return self.hir.add_node(HK_CALL, fn_info.ret_type, fid, hir_ex, span)
			}

			if mname == "clone" {
				return recv_val
			}

			if is_struct_ty(rty) {
				fidx := self.find_field(rty, mname)

				if fidx >= 0 {
					fty := self.hir.structs[struct_idx(rty)].field_types[fidx]

					if is_fn_ty(fty) {
						fget := self.hir.add_node(
							HK_FIELD_GET,
							fty,
							recv_val,
							fidx.to_uint32() or 0,
							span.clone(),
						)
						return self.emit_indirect_call(
							ast,
							fget,
							ast.rhs(node).to_int(),
							span,
						)
					}
				}
			}

			if mname == "to_string" and ast.extra[ast.rhs(node).to_int()].to_int() == 0 {
				return self.emit_to_string(recv_val, rty, span)
			}

			self.report(span.clone(), f"unknown method `{mname}`")
			return HIR_NONE
		}

		callee_h := self.check_expr(ast, callee)
		if is_fn_ty(self.hir.ty(callee_h)) {
			return self.emit_indirect_call(ast, callee_h, ast.rhs(node).to_int(), span)
		}

		return HIR_NONE
	}

	if tag == NK_TRY {
		rv := self.check_expr(ast, ast.lhs(node))
		rty := self.hir.ty(rv)
		ok_ty := if is_result_ty(rty) { result_ok(rty) } else { TY_ERROR }
		if rty != TY_ERROR and not is_result_ty(rty) {
			self.report(
				span.clone(),
				f"`?` requires a Result type, found {type_display(rty)}",
			)
		}
		return self.hir.add_node(HK_TRY, ok_ty, rv, 0, span)
	}

	if tag == NK_MATCH {
		return self.check_match(ast, node, span)
	}

	if tag == NK_IF {
		cond_ast := ast.lhs(node)
		ex := ast.rhs(node).to_int()
		then_ast := ast.extra[ex]
		else_ast := ast.extra[ex + 1]

		if ast.tag(cond_ast) == NK_LET or ast.tag(cond_ast) == NK_VAR {
			bname := ast.strings.get(ast.lhs(cond_ast)).clone()
			bmut := ast.tag(cond_ast) == NK_VAR
			val_h := self.check_expr(ast, ast.rhs(cond_ast))
			vty := self.hir.ty(val_h)
			tmp_loc := self.declare_local("__if_let", vty, false)
			def_tmp := self.hir.add_node(
				HK_LOCAL_DEF,
				vty,
				tmp_loc,
				val_h,
				span.clone(),
			)
			get_tmp := self.hir.add_node(HK_LOCAL_GET, vty, tmp_loc, 0, span.clone())
			var cond_h = HIR_NONE
			var unwrap_h = HIR_NONE
			var inner_ty = vty

			if is_result_ty(vty) {
				inner_ty = result_ok(vty)
				cond_h = self.hir.add_node(
					HK_RES_IS_OK,
					TY_BOOL,
					get_tmp,
					0,
					span.clone(),
				)

				get_u := self.hir.add_node(HK_LOCAL_GET, vty, tmp_loc, 0, span.clone())
				unwrap_h = self.hir.add_node(
					HK_RES_UNWRAP_OK,
					inner_ty,
					get_u,
					0,
					span.clone(),
				)
			} else if is_nullable_ty(vty) {
				inner_ty = nullable_inner(vty)
				cond_h = self.hir.add_node(
					HK_IS_NOT_NULL,
					TY_BOOL,
					get_tmp,
					0,
					span.clone(),
				)

				get_u := self.hir.add_node(HK_LOCAL_GET, vty, tmp_loc, 0, span.clone())
				unwrap_h = self.hir.add_node(
					HK_NULLABLE_UNWRAP,
					inner_ty,
					get_u,
					0,
					span.clone(),
				)
			} else {
				cond_h = get_tmp
				unwrap_h = self.hir.add_node(
					HK_LOCAL_GET,
					vty,
					tmp_loc,
					0,
					span.clone(),
				)
			}

			saved_l := self.locals.clone()
			b_loc := self.declare_local(bname, inner_ty, bmut)
			b_def := self.hir.add_node(
				HK_LOCAL_DEF,
				inner_ty,
				b_loc,
				unwrap_h,
				span.clone(),
			)
			then_body := self.check_block(ast, then_ast)
			self.locals = saved_l

			tex := self.hir.push_extra(b_def)
			_tb := self.hir.push_extra(then_body)
			then_hir := self.hir.add_node(HK_BLOCK, TY_VOID, tex, 2, span.clone())
			var else_hir = HIR_NONE
			if else_ast != AST_NONE {
				else_hir = if ast.tag(else_ast) == NK_IF {
					self.check_expr(ast, else_ast)
				} else {
					self.check_block(ast, else_ast)
				}
			}

			iex := self.hir.push_extra(then_hir)
			_ie := self.hir.push_extra(else_hir)
			if_h := self.hir.add_node(HK_IF, TY_VOID, cond_h, iex, span.clone())
			bex := self.hir.push_extra(def_tmp)
			_bi := self.hir.push_extra(if_h)
			return self.hir.add_node(HK_BLOCK, TY_VOID, bex, 2, span)
		}

		cond := self.check_expr(ast, cond_ast)
		cty := self.hir.ty(cond)
		if cty != TY_ERROR and cty != TY_BOOL {
			self.report(
				span.clone(),
				f"if condition must be Bool, found {type_display(cty)}",
			)
		}

		saved_n := self.narrowed.clone()
		var nvs = List[String]()
		collect_non_null_vars(ast, cond_ast, nvs)

		for nv in nvs {
			lid := self.locals.get(nv)

			if lid != null {
				lty := self.local_types[lid.to_int()]
				if is_nullable_ty(lty) { self.narrowed[nv] = nullable_inner(lty) }
			}
		}

		then_hir := self.check_block(ast, then_ast)
		self.narrowed = saved_n

		var else_hir = HIR_NONE

		if else_ast != AST_NONE {
			saved_en := self.narrowed.clone()
			env := null_check_var(ast, cond_ast, false)

			if not env.is_empty() {
				lid := self.locals.get(env)

				if lid != null {
					lty := self.local_types[lid.to_int()]
					if is_nullable_ty(lty) { self.narrowed[env] = nullable_inner(lty) }
				}
			}

			if ast.tag(else_ast) == NK_IF {
				else_hir = self.check_expr(ast, else_ast)
			} else {
				else_hir = self.check_block(ast, else_ast)
			}

			self.narrowed = saved_en
		}

		hir_ex := self.hir.push_extra(then_hir)
		_e := self.hir.push_extra(else_hir)
		res_ty := infer_if_ty(self.hir, then_hir, else_hir)
		return self.hir.add_node(HK_IF, res_ty, cond, hir_ex, span)
	}

	return HIR_NONE
}

fn var Checker.check_match(ast Ast, node UInt32, move span Span) UInt32 {
	scrut := self.check_expr(ast, ast.lhs(node))
	scrut_ty := self.hir.ty(scrut)
	ex := ast.rhs(node).to_int()
	arm_count := ast.extra[ex].to_int()
	var packed = List[UInt32]()
	var res_ty = TY_VOID

	for ai in 0..arm_count {
		pat_ast := ast.extra[ex + 1 + ai * 2]
		body_ast := ast.extra[ex + 1 + ai * 2 + 1]
		saved_locals := self.locals.clone()
		ptag := ast.tag(pat_ast)
		var pkind = PAT_WILD
		var pval UInt32 = 0
		var bind_lids = List[UInt32]()
		var bind_fidxs = List[UInt32]()

		if ptag == NK_INT_LIT {
			pkind = PAT_INT
			pval = self.hir.add_int(ast.ints[ast.lhs(pat_ast).to_int()])
		} else if ptag == NK_UNARY and ast.lhs(pat_ast) == UOP_NEG {
			inner := ast.rhs(pat_ast)

			if ast.tag(inner) == NK_INT_LIT {
				pkind = PAT_INT
				pval = self.hir.add_int(-ast.ints[ast.lhs(inner).to_int()])
			}
		} else if ptag == NK_BOOL_LIT {
			pkind = PAT_BOOL
			pval = ast.lhs(pat_ast)
		} else if ptag == NK_NULL_LIT {
			pkind = PAT_NULL
		} else if ptag == NK_MEMBER and is_enum_ty(scrut_ty) {
			cname := ast.strings.get(ast.rhs(pat_ast)).clone()
			cidx := find_enum_case(self.hir.enums[enum_idx(scrut_ty)], cname)

			if cidx >= 0 {
				pkind = PAT_ENUM
				pval = cidx.to_uint32() or 0
			}
		} else if ptag == NK_IDENT and ast.lhs(pat_ast) != 0 and is_enum_ty(scrut_ty) {
			cname := ast.strings.get(ast.lhs(pat_ast)).clone()
			cidx := find_enum_case(self.hir.enums[enum_idx(scrut_ty)], cname)

			if cidx >= 0 {
				pkind = PAT_ENUM
				pval = cidx.to_uint32() or 0
			}
		} else if ptag == NK_CALL_EXPR {
			pcallee := ast.lhs(pat_ast)
			pex := ast.rhs(pat_ast).to_int()
			pargc := ast.extra[pex].to_int()
			var cname = ""

			if ast.tag(pcallee) == NK_MEMBER {
				cname = ast.strings.get(ast.rhs(pcallee)).clone()
			} else if ast.tag(pcallee) == NK_IDENT {
				cname = ast.strings.get(ast.lhs(pcallee)).clone()
			}

			if is_result_ty(scrut_ty) and (cname == "ok" or cname == "error") {
				pkind = if cname == "ok" { PAT_OK } else { PAT_ERR }

				bty := if cname == "ok" { result_ok(scrut_ty) } else { TY_STRING }

				if pargc > 0 {
					bp := ast.extra[pex + 1]

					if ast.tag(bp) == NK_IDENT and ast.lhs(bp) != 0 {
						bname := ast.strings.get(ast.lhs(bp)).clone()
						lid := self.declare_local(bname, bty, false)
						bind_lids.append(lid)
						bind_fidxs.append(0)
					}
				}
			} else if is_enum_ty(scrut_ty) {
				en := self.hir.enums[enum_idx(scrut_ty)].clone()
				cidx := find_enum_case(en, cname)

				if cidx >= 0 {
					pkind = PAT_ENUM
					pval = cidx.to_uint32() or 0

					base_off := en.case_flat_offsets[cidx]
					ftys := en.case_field_types[cidx]

					for k in 0..pargc {
						bp := ast.extra[pex + 1 + k]

						if (
							ast.tag(bp) == NK_IDENT
							and ast.lhs(bp) != 0
							and k < ftys.length()
						) {
							bname := ast.strings.get(ast.lhs(bp)).clone()
							lid := self.declare_local(bname, ftys[k], false)
							bind_lids.append(lid)
							bind_fidxs.append(base_off + (k.to_uint32() or 0))
						}
					}
				}
			}
		}

		var body_hir = HIR_NONE

		if ast.tag(body_ast) == NK_BLOCK {
			body_hir = self.check_block(ast, body_ast)
		} else {
			st_h := self.check_stmt(ast, body_ast)
			bex := self.hir.push_extra(st_h)
			body_hir = self.hir.add_node(
				HK_BLOCK,
				TY_VOID,
				bex,
				1,
				ast.span(body_ast).clone(),
			)
		}

		self.locals = saved_locals

		bty := branch_value_ty(self.hir, body_hir)
		if res_ty == TY_VOID and bty != TY_VOID { res_ty = bty }
		packed.append(pkind)
		packed.append(pval)
		packed.append(bind_lids.length().to_uint32() or 0)

		for k in 0..bind_lids.length() {
			packed.append(bind_lids[k])
			packed.append(bind_fidxs[k])
		}

		packed.append(body_hir)
	}

	hir_ex := self.hir.push_extra(arm_count.to_uint32() or 0)
	for v in packed { _p := self.hir.push_extra(v) }
	return self.hir.add_node(HK_MATCH, res_ty, scrut, hir_ex, span)
}

fn var Checker.check_fstr(raw_tok String, move span Span) UInt32 {
	raw := if raw_tok.starts_with(
		"f\""
	) and raw_tok.ends_with("\"") and raw_tok.length() >= 3 {
		raw_tok.slice(2, raw_tok.length() - 1)
	} else {
		raw_tok.clone()
	}
	bytes := raw.view_bytes()
	n := bytes.length()
	var parts = List[UInt32]()
	var i = 0
	var lit_start = 0

	while i < n {
		b := bytes.get(i).to_int()

		if b == 92 and i + 1 < n {
			i += 2
			continue
		}

		if b == 123 {
			if i > lit_start {
				sid := self.hir.strings.intern(unescape_str(raw.slice(lit_start, i)))
				parts.append(
					self.hir.add_node(
						HK_STR_LIT,
						TY_STRING,
						sid,
						0,
						span.clone(),
					)
				)
			}

			var j = i + 1
			var depth = 1

			while j < n and depth > 0 {
				cj := bytes.get(j).to_int()
				if cj == 123 { depth += 1 }
				if cj == 125 { depth -= 1 }
				j += 1
			}

			sub_src := raw.slice(i + 1, j - 1)
			var sub_ast = parse_expr_source(sub_src)
			for si in 0..sub_ast.spans.length() {
				sub_ast.spans[si] = span.clone()
			}

			if not sub_ast.decls.is_empty() {
				eh := self.check_expr(sub_ast, sub_ast.decls[0])
				ety := self.hir.ty(eh)
				sh := self.emit_to_string(eh, ety, span.clone())
				if sh != HIR_NONE { parts.append(sh) }
			}

			i = j
			lit_start = j
			continue
		}

		i += 1
	}

	if lit_start < n {
		sid := self.hir.strings.intern(unescape_str(raw.slice(lit_start, n)))
		parts.append(self.hir.add_node(HK_STR_LIT, TY_STRING, sid, 0, span.clone()))
	}

	if parts.is_empty() {
		sid := self.hir.strings.intern("")
		return self.hir.add_node(HK_STR_LIT, TY_STRING, sid, 0, span)
	}

	var acc = parts[0]
	for k in 1..parts.length() {
		acc = self.hir.add_node(HK_STR_CONCAT, TY_STRING, acc, parts[k], span.clone())
	}
	return acc
}

fn var Checker.check_str_method(
	ast Ast,
	recv_val UInt32,
	mname String,
	call_node UInt32,
	move span Span,
) UInt32 {
	ex := ast.rhs(call_node).to_int()
	argc := ast.extra[ex].to_int()
	if mname == "length" {
		return self.hir.add_node(HK_STR_LEN, TY_INT, recv_val, 0, span)
	}
	if mname == "is_empty" {
		return self.hir.add_node(HK_STR_IS_EMPTY, TY_BOOL, recv_val, 0, span)
	}
	if mname == "clone" {
		return self.hir.add_node(HK_STR_CLONE, TY_STRING, recv_val, 0, span)
	}
	if mname == "upper" {
		return self.extern_runtime_call(
			"msrt_string_upper",
			[TY_STRING],
			TY_STRING,
			[recv_val],
			span,
		)
	}
	if mname == "lower" {
		return self.extern_runtime_call(
			"msrt_string_lower",
			[TY_STRING],
			TY_STRING,
			[recv_val],
			span,
		)
	}
	if mname == "reverse" {
		return self.extern_runtime_call(
			"msrt_string_reverse",
			[TY_STRING],
			TY_STRING,
			[recv_val],
			span,
		)
	}
	if mname == "scalar_length" {
		return self.extern_runtime_call(
			"msrt_string_scalar_length",
			[TY_STRING],
			TY_INT,
			[recv_val],
			span,
		)
	}
	if mname == "trim_start" {
		return self.extern_runtime_call(
			"msrt_string_trim_start",
			[TY_STRING],
			TY_STRING,
			[recv_val],
			span,
		)
	}
	if mname == "trim_end" {
		return self.extern_runtime_call(
			"msrt_string_trim_end",
			[TY_STRING],
			TY_STRING,
			[recv_val],
			span,
		)
	}
	if mname == "quote" {
		return self.extern_runtime_call(
			"msrt_string_quote",
			[TY_STRING],
			TY_STRING,
			[recv_val],
			span,
		)
	}
	if mname == "chars" {
		return self.extern_runtime_call(
			"msrt_string_chars",
			[TY_STRING],
			self.intern_list_ty(TY_STRING),
			[recv_val],
			span,
		)
	}
	if mname == "lines" {
		return self.extern_runtime_call(
			"msrt_string_lines",
			[TY_STRING],
			self.intern_list_ty(TY_STRING),
			[recv_val],
			span,
		)
	}
	if mname == "fields" {
		return self.extern_runtime_call(
			"msrt_string_fields",
			[TY_STRING],
			self.intern_list_ty(TY_STRING),
			[recv_val],
			span,
		)
	}
	if mname == "scalar_values" {
		return self.extern_runtime_call(
			"msrt_string_scalar_values",
			[TY_STRING],
			self.intern_list_ty(TY_INT),
			[recv_val],
			span,
		)
	}

	if mname == "compare" and argc == 1 {
		other := self.check_expr(ast, ast.extra[ex + 1])
		return self.extern_runtime_call(
			"msrt_string_compare",
			[TY_STRING, TY_STRING],
			TY_INT,
			[recv_val, other],
			span,
		)
	}

	if mname == "repeat" and argc == 1 {
		cnt := self.check_expr(ast, ast.extra[ex + 1])
		return self.extern_runtime_call(
			"msrt_string_repeat",
			[TY_STRING, TY_INT],
			TY_STRING,
			[recv_val, cnt],
			span,
		)
	}

	if mname == "replace_first" and argc == 2 {
		a0 := self.check_expr(ast, ast.extra[ex + 1])
		a1 := self.check_expr(ast, ast.extra[ex + 2])
		return self.extern_runtime_call(
			"msrt_string_replace_first",
			[TY_STRING, TY_STRING, TY_STRING],
			TY_STRING,
			[recv_val, a0, a1],
			span,
		)
	}

	if (
		(mname == "contains" or mname == "starts_with" or mname == "ends_with")
		and argc == 1
	) {
		a0 := self.check_expr(ast, ast.extra[ex + 1])
		hk := if mname == "contains" {
			HK_STR_CONTAINS
		} else if mname == "starts_with" {
			HK_STR_STARTS_WITH
		} else {
			HK_STR_ENDS_WITH
		}
		return self.hir.add_node(hk, TY_BOOL, recv_val, a0, span)
	}

	if mname == "slice" and argc == 2 {
		a0 := self.check_expr(ast, ast.extra[ex + 1])
		a1 := self.check_expr(ast, ast.extra[ex + 2])
		hex := self.hir.push_extra(a0)
		_e := self.hir.push_extra(a1)
		return self.hir.add_node(HK_STR_SLICE, TY_STRING, recv_val, hex, span)
	}

	if mname == "view_bytes" or mname == "to_bytes" or mname == "as_bytes" {
		return self.hir.add_node(HK_STR_VIEW_BYTES, TY_BYTES, recv_val, 0, span)
	}

	if mname == "lines" {
		lt := self.intern_list_ty(TY_STRING)
		return self.hir.add_node(HK_STR_LINES, lt, recv_val, 0, span)
	}

	if mname == "scalar_at" and argc >= 1 {
		off_h := self.check_expr(ast, ast.extra[ex + 1])
		var def_h = HIR_NONE

		if argc >= 2 {
			def_h = self.check_expr(ast, ast.extra[ex + 2])
		} else {
			z_idx := self.hir.add_int(-1)
			def_h = self.hir.add_node(HK_INT_LIT, TY_INT, z_idx, 0, span.clone())
		}

		hex := self.hir.push_extra(off_h)
		_d := self.hir.push_extra(def_h)
		return self.hir.add_node(HK_STR_SCALAR_AT, TY_INT, recv_val, hex, span)
	}

	if mname == "parse_int" {
		return self.hir.add_node(
			HK_STR_PARSE_INT,
			make_nullable_ty(TY_INT),
			recv_val,
			0,
			span,
		)
	}
	if mname == "trim" {
		return self.hir.add_node(HK_STR_TRIM, TY_STRING, recv_val, 0, span)
	}

	if mname == "view" {
		if argc == 2 {
			a0 := self.check_expr(ast, ast.extra[ex + 1])
			a1 := self.check_expr(ast, ast.extra[ex + 2])
			hex := self.hir.push_extra(a0)
			_e := self.hir.push_extra(a1)
			return self.hir.add_node(HK_STR_SLICE, TY_STRING, recv_val, hex, span)
		}

		return recv_val
	}

	if mname == "split" and argc == 1 {
		sep_h := self.check_expr(ast, ast.extra[ex + 1])
		lt := self.intern_list_ty(TY_STRING)
		return self.hir.add_node(HK_STR_SPLIT, lt, recv_val, sep_h, span)
	}

	if mname == "replace" and argc == 2 {
		a0 := self.check_expr(ast, ast.extra[ex + 1])
		a1 := self.check_expr(ast, ast.extra[ex + 2])
		hex := self.hir.push_extra(a0)
		_e := self.hir.push_extra(a1)
		return self.hir.add_node(HK_STR_REPLACE, TY_STRING, recv_val, hex, span)
	}

	if mname == "find_char" and argc == 1 {
		lam := ast.extra[ex + 1]

		if ast.tag(lam) == NK_LAMBDA and ast.extra[ast.lhs(lam).to_int()] == 1 {
			pname := ast.strings.get(ast.extra[ast.lhs(lam).to_int() + 1]).clone()
			saved := self.locals.clone()
			item_loc := self.declare_local(pname, TY_STRING, false)
			pred_h := self.check_expr(ast, ast.rhs(lam))
			self.locals = saved

			hex := self.hir.push_extra(recv_val)
			_p := self.hir.push_extra(pred_h)
			return self.hir.add_node(
				HK_STR_FIND_CHAR,
				make_nullable_ty(TY_INT),
				item_loc,
				hex,
				span,
			)
		}
	}

	if mname == "last_index_of" and argc == 1 {
		needle_h := self.check_expr(ast, ast.extra[ex + 1])
		return self.hir.add_node(
			HK_STR_LAST_INDEX_OF,
			make_nullable_ty(TY_INT),
			recv_val,
			needle_h,
			span,
		)
	}

	if mname == "repeated" and argc == 1 {
		cnt_h := self.check_expr(ast, ast.extra[ex + 1])
		return self.hir.add_node(HK_STR_REPEAT, TY_STRING, recv_val, cnt_h, span)
	}

	if mname == "scalar_length" {
		return self.hir.add_node(HK_STR_SCALAR_LEN, TY_INT, recv_val, 0, span)
	}

	if mname == "index_of" and argc == 1 {
		needle_h := self.check_expr(ast, ast.extra[ex + 1])
		return self.hir.add_node(
			HK_STR_INDEX_OF,
			make_nullable_ty(TY_INT),
			recv_val,
			needle_h,
			span,
		)
	}

	if mname == "lower" {
		return self.hir.add_node(HK_STR_LOWER, TY_STRING, recv_val, 0, span)
	}

	if mname == "concat" and argc == 1 {
		other_h := self.check_expr(ast, ast.extra[ex + 1])
		return self.hir.add_node(HK_STR_CONCAT, TY_STRING, recv_val, other_h, span)
	}

	if (mname == "pad_start" or mname == "pad_end") and argc >= 1 {
		tgt_h := self.check_expr(ast, ast.extra[ex + 1])
		fill_h := if argc >= 2 {
			self.check_expr(ast, ast.extra[ex + 2])
		} else {
			self.emit_str_lit(" ", span.clone())
		}
		tag_n := self.hir.tags.length()
		s_id := self.declare_local(f"__ps_{tag_n}", TY_STRING, false)
		n_id := self.declare_local(f"__pn_{tag_n}", TY_INT, false)
		d_s := self.hir.add_node(HK_LOCAL_DEF, TY_VOID, s_id, recv_val, span.clone())
		gs0 := self.hir.add_node(HK_LOCAL_GET, TY_STRING, s_id, 0, span.clone())
		slen := self.hir.add_node(HK_STR_SCALAR_LEN, TY_INT, gs0, 0, span.clone())
		need := self.hir.add_node(HK_SUB_CHECKED, TY_INT, tgt_h, slen, span.clone())
		d_n := self.hir.add_node(HK_LOCAL_DEF, TY_VOID, n_id, need, span.clone())
		gn0 := self.hir.add_node(HK_LOCAL_GET, TY_INT, n_id, 0, span.clone())
		z0 := self.emit_int_lit(TY_INT, 0, span.clone())
		gt0 := self.hir.add_node(HK_CMP_GT, TY_BOOL, gn0, z0, span.clone())
		gn1 := self.hir.add_node(HK_LOCAL_GET, TY_INT, n_id, 0, span.clone())
		pad_s := self.hir.add_node(HK_STR_REPEAT, TY_STRING, fill_h, gn1, span.clone())
		gs1 := self.hir.add_node(HK_LOCAL_GET, TY_STRING, s_id, 0, span.clone())
		padded := if mname == "pad_start" {
			self.hir.add_node(HK_STR_CONCAT, TY_STRING, pad_s, gs1, span.clone())
		} else {
			self.hir.add_node(HK_STR_CONCAT, TY_STRING, gs1, pad_s, span.clone())
		}
		gs2 := self.hir.add_node(HK_LOCAL_GET, TY_STRING, s_id, 0, span.clone())
		iex := self.hir.push_extra(padded)
		_e := self.hir.push_extra(gs2)
		res := self.hir.add_node(HK_IF, TY_STRING, gt0, iex, span.clone())
		return self.emit_block_expr(TY_STRING, [d_s, d_n, res], span)
	}

	return HIR_NONE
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

fn var Checker.check_bytes_method(
	ast Ast,
	recv_ast,
	recv_val UInt32,
	mname String,
	call_node UInt32,
	move span Span,
) UInt32 {
	if mname == "length" {
		return self.hir.add_node(HK_LIST_LEN, TY_INT, recv_val, 0, span)
	}

	if mname == "is_empty" {
		ln := self.hir.add_node(HK_LIST_LEN, TY_INT, recv_val, 0, span.clone())
		z_idx := self.hir.add_int(0)
		z := self.hir.add_node(HK_INT_LIT, TY_INT, z_idx, 0, span.clone())
		return self.hir.add_node(HK_CMP_EQ, TY_BOOL, ln, z, span)
	}

	if mname == "decode_utf8" or mname == "into_string" {
		return self.hir.add_node(
			HK_BYTES_DECODE_UTF8,
			make_nullable_ty(TY_STRING),
			recv_val,
			0,
			span,
		)
	}

	ex := ast.rhs(call_node).to_int()
	argc := ast.extra[ex].to_int()

	if mname == "decode_utf8_range" and argc == 2 {
		st_h := self.check_expr(ast, ast.extra[ex + 1])
		en_h := self.check_expr(ast, ast.extra[ex + 2])
		hex := self.hir.push_extra(st_h)
		_e := self.hir.push_extra(en_h)
		vw := self.hir.add_node(HK_BYTES_VIEW, TY_BYTES, recv_val, hex, span.clone())
		return self.hir.add_node(
			HK_BYTES_DECODE_UTF8,
			make_nullable_ty(TY_STRING),
			vw,
			0,
			span,
		)
	}

	if mname == "get" and argc == 1 {
		idx_h := self.check_expr(ast, ast.extra[ex + 1])
		return self.hir.add_node(HK_LIST_GET, TY_UINT8, recv_val, idx_h, span)
	}

	if mname == "get_or" and argc == 2 {
		idx_h := self.check_expr(ast, ast.extra[ex + 1])
		def_h := self.coerce_expr(
			self.check_expr(ast, ast.extra[ex + 2]),
			TY_UINT8,
			span.clone(),
		)
		opt_h := self.hir.add_node(
			HK_LIST_GET_OPT,
			make_nullable_ty(TY_UINT8),
			recv_val,
			idx_h,
			span.clone(),
		)
		return self.hir.add_node(HK_NULLABLE_OR, TY_UINT8, opt_h, def_h, span)
	}

	if mname == "index_of_byte" and argc >= 1 {
		val_h := self.check_expr(ast, ast.extra[ex + 1])
		var st_h = HIR_NONE

		if argc >= 2 {
			st_h = self.check_expr(ast, ast.extra[ex + 2])
		} else {
			z_idx := self.hir.add_int(0)
			st_h = self.hir.add_node(HK_INT_LIT, TY_INT, z_idx, 0, span.clone())
		}

		hex := self.hir.push_extra(val_h)
		_s := self.hir.push_extra(st_h)
		return self.hir.add_node(
			HK_BYTES_INDEX_OF_BYTE,
			make_nullable_ty(TY_INT),
			recv_val,
			hex,
			span,
		)
	}

	if (mname == "view" or mname == "slice") and argc == 2 {
		st_h := self.check_expr(ast, ast.extra[ex + 1])
		en_h := self.check_expr(ast, ast.extra[ex + 2])
		hex := self.hir.push_extra(st_h)
		_e := self.hir.push_extra(en_h)
		return self.hir.add_node(HK_BYTES_VIEW, TY_BYTES, recv_val, hex, span)
	}

	if (mname == "build" or mname == "drain") and argc == 0 {
		return recv_val
	}
	if mname == "drain_string" and argc == 0 {
		return self.hir.add_node(
			HK_BYTES_DECODE_UTF8,
			make_nullable_ty(TY_STRING),
			recv_val,
			0,
			span,
		)
	}

	if mname == "concat" and argc == 1 {
		other_h := self.check_expr(ast, ast.extra[ex + 1])
		tag_n := self.hir.tags.length()
		out_id := self.declare_local(f"__bc_{tag_n}", TY_BYTES, true)
		cl := self.hir.add_node(HK_LIST_CLONE, TY_BYTES, recv_val, 0, span.clone())
		d_out := self.hir.add_node(HK_LOCAL_DEF, TY_VOID, out_id, cl, span.clone())
		p_out := self.hir.add_node(HK_LOCAL_ADDR, TY_BYTES, out_id, 0, span.clone())
		ext := self.hir.add_node(HK_LIST_EXTEND, TY_VOID, p_out, other_h, span.clone())
		g_out := self.hir.add_node(HK_LOCAL_GET, TY_BYTES, out_id, 0, span.clone())
		return self.emit_block_expr(TY_BYTES, [d_out, ext, g_out], span)
	}

	if mname == "to_list" and argc == 0 {
		lty := self.intern_list_ty(TY_UINT8)
		return self.hir.add_node(HK_LIST_CLONE, lty, recv_val, 0, span)
	}

	if (
		mname == "append"
		or mname == "append_bytes"
		or mname == "append_string"
		or mname == "clear"
	) {
		ptr_h := self.check_lvalue_ptr(ast, recv_ast, span.clone())
		if ptr_h == HIR_NONE { return HIR_NONE }

		if mname == "append" and argc == 1 {
			val_h := self.coerce_expr(
				self.check_expr(ast, ast.extra[ex + 1]),
				TY_UINT8,
				span.clone(),
			)
			return self.hir.add_node(HK_LIST_APPEND, TY_VOID, ptr_h, val_h, span)
		}

		if mname == "append_bytes" and argc == 1 {
			other_h := self.check_expr(ast, ast.extra[ex + 1])
			return self.hir.add_node(HK_LIST_EXTEND, TY_VOID, ptr_h, other_h, span)
		}

		if mname == "append_string" and argc == 1 {
			s_h := self.check_expr(ast, ast.extra[ex + 1])
			vb := self.hir.add_node(HK_STR_VIEW_BYTES, TY_BYTES, s_h, 0, span.clone())
			return self.hir.add_node(HK_LIST_EXTEND, TY_VOID, ptr_h, vb, span)
		}

		if mname == "clear" and argc == 0 {
			return self.hir.add_node(HK_LIST_CLEAR, TY_VOID, ptr_h, 0, span)
		}
	}

	return HIR_NONE
}

fn var Checker.emit_list_slice_copy(
	recv_val,
	rty,
	start_h,
	end_h UInt32,
	move span Span,
) UInt32 {
	ety := self.list_elem(rty)
	tag_n := self.hir.tags.length()
	src_id := self.declare_local(f"__sl_s_{tag_n}", rty, false)
	out_id := self.declare_local(f"__sl_o_{tag_n}", rty, true)
	idx_id := self.declare_local(f"__sl_i_{tag_n}", TY_INT, true)
	end_id := self.declare_local(f"__sl_e_{tag_n}", TY_INT, false)
	d_src := self.hir.add_node(HK_LOCAL_DEF, TY_VOID, src_id, recv_val, span.clone())
	lex := self.hir.push_extra(0)
	empty_l := self.hir.add_node(HK_LIST_LIT, rty, lex, 0, span.clone())
	d_out := self.hir.add_node(HK_LOCAL_DEF, TY_VOID, out_id, empty_l, span.clone())
	d_idx := self.hir.add_node(HK_LOCAL_DEF, TY_VOID, idx_id, start_h, span.clone())
	d_end := self.hir.add_node(HK_LOCAL_DEF, TY_VOID, end_id, end_h, span.clone())
	g_i0 := self.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
	g_e0 := self.hir.add_node(HK_LOCAL_GET, TY_INT, end_id, 0, span.clone())
	cond := self.hir.add_node(HK_CMP_LT, TY_BOOL, g_i0, g_e0, span.clone())
	g_src := self.hir.add_node(HK_LOCAL_GET, rty, src_id, 0, span.clone())
	g_i1 := self.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
	el := self.hir.add_node(HK_LIST_GET, ety, g_src, g_i1, span.clone())
	out_ptr := self.hir.add_node(HK_LOCAL_ADDR, rty, out_id, 0, span.clone())
	app := self.hir.add_node(HK_LIST_APPEND, TY_VOID, out_ptr, el, span.clone())
	g_i2 := self.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
	one := self.emit_int_lit(TY_INT, 1, span.clone())
	inc := self.hir.add_node(HK_ADD_CHECKED, TY_INT, g_i2, one, span.clone())
	set_i := self.hir.add_node(HK_LOCAL_SET, TY_VOID, idx_id, inc, span.clone())
	wbody := self.emit_block_expr(TY_VOID, [app, set_i], span.clone())
	wloop := self.hir.add_node(HK_WHILE, TY_VOID, cond, wbody, span.clone())
	g_out := self.hir.add_node(HK_LOCAL_GET, rty, out_id, 0, span.clone())
	fin := self.hir.add_node(HK_EXPR_STMT, rty, g_out, 0, span.clone())
	return self.emit_block_expr(rty, [d_src, d_out, d_idx, d_end, wloop, fin], span)
}

fn var Checker.emit_clamp_index(n_h, len_h UInt32, move span Span) UInt32 {
	z0 := self.emit_int_lit(TY_INT, 0, span.clone())
	lt0 := self.hir.add_node(HK_CMP_LT, TY_BOOL, n_h, z0, span.clone())
	gtl := self.hir.add_node(HK_CMP_GT, TY_BOOL, n_h, len_h, span.clone())
	ie2 := self.hir.push_extra(len_h)
	_e2 := self.hir.push_extra(n_h)
	inner := self.hir.add_node(HK_IF, TY_INT, gtl, ie2, span.clone())
	ie1 := self.hir.push_extra(z0)
	_e1 := self.hir.push_extra(inner)
	return self.hir.add_node(HK_IF, TY_INT, lt0, ie1, span)
}

fn var Checker.emit_list_sort_body(
	out_id,
	rty,
	cmp_h UInt32,
	move span Span,
) List[UInt32] {
	ety := self.list_elem(rty)
	tag_n := self.hir.tags.length()
	cmp_id := self.declare_local(f"__sc_{tag_n}", self.hir.ty(cmp_h), false)
	len_id := self.declare_local(f"__sn_{tag_n}", TY_INT, false)
	i_id := self.declare_local(f"__si_{tag_n}", TY_INT, true)
	j_id := self.declare_local(f"__sj_{tag_n}", TY_INT, true)
	key_id := self.declare_local(f"__sk_{tag_n}", ety, false)
	d_cmp := self.hir.add_node(HK_LOCAL_DEF, TY_VOID, cmp_id, cmp_h, span.clone())
	g_o0 := self.hir.add_node(HK_LOCAL_GET, rty, out_id, 0, span.clone())
	ln_e := self.hir.add_node(HK_LIST_LEN, TY_INT, g_o0, 0, span.clone())
	d_len := self.hir.add_node(HK_LOCAL_DEF, TY_VOID, len_id, ln_e, span.clone())
	one0 := self.emit_int_lit(TY_INT, 1, span.clone())
	d_i := self.hir.add_node(HK_LOCAL_DEF, TY_VOID, i_id, one0, span.clone())
	g_i0 := self.hir.add_node(HK_LOCAL_GET, TY_INT, i_id, 0, span.clone())
	g_n0 := self.hir.add_node(HK_LOCAL_GET, TY_INT, len_id, 0, span.clone())
	outer_cond := self.hir.add_node(HK_CMP_LT, TY_BOOL, g_i0, g_n0, span.clone())
	g_o1 := self.hir.add_node(HK_LOCAL_GET, rty, out_id, 0, span.clone())
	g_i1 := self.hir.add_node(HK_LOCAL_GET, TY_INT, i_id, 0, span.clone())
	key_e := self.hir.add_node(HK_LIST_GET, ety, g_o1, g_i1, span.clone())
	d_key := self.hir.add_node(HK_LOCAL_DEF, TY_VOID, key_id, key_e, span.clone())
	g_i2 := self.hir.add_node(HK_LOCAL_GET, TY_INT, i_id, 0, span.clone())
	one1 := self.emit_int_lit(TY_INT, 1, span.clone())
	j_init := self.hir.add_node(HK_SUB_CHECKED, TY_INT, g_i2, one1, span.clone())
	d_j := self.hir.add_node(HK_LOCAL_DEF, TY_VOID, j_id, j_init, span.clone())
	g_j0 := self.hir.add_node(HK_LOCAL_GET, TY_INT, j_id, 0, span.clone())
	z0 := self.emit_int_lit(TY_INT, 0, span.clone())
	j_ge0 := self.hir.add_node(HK_CMP_GE, TY_BOOL, g_j0, z0, span.clone())
	g_o2 := self.hir.add_node(HK_LOCAL_GET, rty, out_id, 0, span.clone())
	g_j1 := self.hir.add_node(HK_LOCAL_GET, TY_INT, j_id, 0, span.clone())
	oj := self.hir.add_node(HK_LIST_GET, ety, g_o2, g_j1, span.clone())
	g_key0 := self.hir.add_node(HK_LOCAL_GET, ety, key_id, 0, span.clone())
	g_cmp := self.hir.add_node(
		HK_LOCAL_GET,
		self.hir.ty(cmp_h),
		cmp_id,
		0,
		span.clone(),
	)
	cex := self.hir.push_extra(2)
	_a0 := self.hir.push_extra(oj)
	_a1 := self.hir.push_extra(g_key0)
	cmp_res := self.hir.add_node(HK_INDIRECT_CALL, TY_INT, g_cmp, cex, span.clone())
	z1 := self.emit_int_lit(TY_INT, 0, span.clone())
	cmp_gt0 := self.hir.add_node(HK_CMP_GT, TY_BOOL, cmp_res, z1, span.clone())
	inner_cond := self.hir.add_node(HK_AND, TY_BOOL, j_ge0, cmp_gt0, span.clone())
	g_j2 := self.hir.add_node(HK_LOCAL_GET, TY_INT, j_id, 0, span.clone())
	one2 := self.emit_int_lit(TY_INT, 1, span.clone())
	jp1 := self.hir.add_node(HK_ADD_CHECKED, TY_INT, g_j2, one2, span.clone())
	g_o3 := self.hir.add_node(HK_LOCAL_GET, rty, out_id, 0, span.clone())
	g_j3 := self.hir.add_node(HK_LOCAL_GET, TY_INT, j_id, 0, span.clone())
	oj2 := self.hir.add_node(HK_LIST_GET, ety, g_o3, g_j3, span.clone())
	optr0 := self.hir.add_node(HK_LOCAL_ADDR, rty, out_id, 0, span.clone())
	sex0 := self.hir.push_extra(jp1)
	_sv0 := self.hir.push_extra(oj2)
	set_shift := self.hir.add_node(HK_LIST_SET, TY_VOID, optr0, sex0, span.clone())
	g_j4 := self.hir.add_node(HK_LOCAL_GET, TY_INT, j_id, 0, span.clone())
	one3 := self.emit_int_lit(TY_INT, 1, span.clone())
	jm1 := self.hir.add_node(HK_SUB_CHECKED, TY_INT, g_j4, one3, span.clone())
	set_j := self.hir.add_node(HK_LOCAL_SET, TY_VOID, j_id, jm1, span.clone())
	ibody := self.emit_block_expr(TY_VOID, [set_shift, set_j], span.clone())
	iloop := self.hir.add_node(HK_WHILE, TY_VOID, inner_cond, ibody, span.clone())
	g_j5 := self.hir.add_node(HK_LOCAL_GET, TY_INT, j_id, 0, span.clone())
	one4 := self.emit_int_lit(TY_INT, 1, span.clone())
	jp1_f := self.hir.add_node(HK_ADD_CHECKED, TY_INT, g_j5, one4, span.clone())
	g_key1 := self.hir.add_node(HK_LOCAL_GET, ety, key_id, 0, span.clone())
	optr1 := self.hir.add_node(HK_LOCAL_ADDR, rty, out_id, 0, span.clone())
	sex1 := self.hir.push_extra(jp1_f)
	_sv1 := self.hir.push_extra(g_key1)
	set_key := self.hir.add_node(HK_LIST_SET, TY_VOID, optr1, sex1, span.clone())
	g_i3 := self.hir.add_node(HK_LOCAL_GET, TY_INT, i_id, 0, span.clone())
	one5 := self.emit_int_lit(TY_INT, 1, span.clone())
	ip1 := self.hir.add_node(HK_ADD_CHECKED, TY_INT, g_i3, one5, span.clone())
	set_i := self.hir.add_node(HK_LOCAL_SET, TY_VOID, i_id, ip1, span.clone())
	obody := self.emit_block_expr(
		TY_VOID,
		[d_key, d_j, iloop, set_key, set_i],
		span.clone(),
	)
	oloop := self.hir.add_node(HK_WHILE, TY_VOID, outer_cond, obody, span)
	return [d_cmp, d_len, d_i, oloop]
}

fn var Checker.check_list_method(
	ast Ast,
	recv_ast,
	recv_val,
	rty UInt32,
	mname String,
	call_node UInt32,
	move span Span,
) UInt32 {
	if mname == "length" {
		return self.hir.add_node(HK_LIST_LEN, TY_INT, recv_val, 0, span)
	}

	if mname == "is_empty" {
		ln := self.hir.add_node(HK_LIST_LEN, TY_INT, recv_val, 0, span.clone())
		z := self.emit_int_lit(TY_INT, 0, span.clone())
		return self.hir.add_node(HK_CMP_EQ, TY_BOOL, ln, z, span)
	}

	if mname == "to_string" {
		return self.emit_to_string(recv_val, rty, span)
	}
	if mname == "clone" {
		return self.hir.add_node(HK_LIST_CLONE, rty, recv_val, 0, span)
	}

	if mname == "first" {
		ety := self.list_elem(rty)
		z := self.emit_int_lit(TY_INT, 0, span.clone())
		return self.hir.add_node(
			HK_LIST_GET_OPT,
			make_nullable_ty(ety),
			recv_val,
			z,
			span,
		)
	}

	if mname == "last" {
		ety := self.list_elem(rty)
		ln := self.hir.add_node(HK_LIST_LEN, TY_INT, recv_val, 0, span.clone())
		one := self.emit_int_lit(TY_INT, 1, span.clone())
		idx := self.hir.add_node(HK_SUB_CHECKED, TY_INT, ln, one, span.clone())
		return self.hir.add_node(
			HK_LIST_GET_OPT,
			make_nullable_ty(ety),
			recv_val,
			idx,
			span,
		)
	}

	if mname == "reversed" {
		ety := self.list_elem(rty)
		tag_n := self.hir.tags.length()
		src_id := self.declare_local(f"__rv_s_{tag_n}", rty, false)
		out_id := self.declare_local(f"__rv_o_{tag_n}", rty, true)
		idx_id := self.declare_local(f"__rv_i_{tag_n}", TY_INT, true)
		d_src := self.hir.add_node(
			HK_LOCAL_DEF,
			TY_VOID,
			src_id,
			recv_val,
			span.clone(),
		)
		lex := self.hir.push_extra(0)
		empty_l := self.hir.add_node(HK_LIST_LIT, rty, lex, 0, span.clone())
		d_out := self.hir.add_node(HK_LOCAL_DEF, TY_VOID, out_id, empty_l, span.clone())
		g_s0 := self.hir.add_node(HK_LOCAL_GET, rty, src_id, 0, span.clone())
		ln := self.hir.add_node(HK_LIST_LEN, TY_INT, g_s0, 0, span.clone())
		one0 := self.emit_int_lit(TY_INT, 1, span.clone())
		init_i := self.hir.add_node(HK_SUB_CHECKED, TY_INT, ln, one0, span.clone())
		d_idx := self.hir.add_node(HK_LOCAL_DEF, TY_VOID, idx_id, init_i, span.clone())
		g_i0 := self.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
		z0 := self.emit_int_lit(TY_INT, 0, span.clone())
		cond := self.hir.add_node(HK_CMP_GE, TY_BOOL, g_i0, z0, span.clone())
		g_s1 := self.hir.add_node(HK_LOCAL_GET, rty, src_id, 0, span.clone())
		g_i1 := self.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
		el := self.hir.add_node(HK_LIST_GET, ety, g_s1, g_i1, span.clone())
		optr := self.hir.add_node(HK_LOCAL_ADDR, rty, out_id, 0, span.clone())
		app := self.hir.add_node(HK_LIST_APPEND, TY_VOID, optr, el, span.clone())
		g_i2 := self.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
		one1 := self.emit_int_lit(TY_INT, 1, span.clone())
		dec := self.hir.add_node(HK_SUB_CHECKED, TY_INT, g_i2, one1, span.clone())
		set_i := self.hir.add_node(HK_LOCAL_SET, TY_VOID, idx_id, dec, span.clone())
		wbody := self.emit_block_expr(TY_VOID, [app, set_i], span.clone())
		wloop := self.hir.add_node(HK_WHILE, TY_VOID, cond, wbody, span.clone())
		g_out := self.hir.add_node(HK_LOCAL_GET, rty, out_id, 0, span.clone())
		fin := self.hir.add_node(HK_EXPR_STMT, rty, g_out, 0, span.clone())
		return self.emit_block_expr(rty, [d_src, d_out, d_idx, wloop, fin], span)
	}

	ex := ast.rhs(call_node).to_int()
	argc := ast.extra[ex].to_int()

	if mname == "take" and argc == 1 {
		cnt_h := self.check_expr(ast, ast.extra[ex + 1])
		tag_n := self.hir.tags.length()
		src_id := self.declare_local(f"__tk_s_{tag_n}", rty, false)
		cnt_id := self.declare_local(f"__tk_c_{tag_n}", TY_INT, false)
		d_src := self.hir.add_node(
			HK_LOCAL_DEF,
			TY_VOID,
			src_id,
			recv_val,
			span.clone(),
		)
		d_cnt := self.hir.add_node(HK_LOCAL_DEF, TY_VOID, cnt_id, cnt_h, span.clone())
		g_s0 := self.hir.add_node(HK_LOCAL_GET, rty, src_id, 0, span.clone())
		ln := self.hir.add_node(HK_LIST_LEN, TY_INT, g_s0, 0, span.clone())
		g_c := self.hir.add_node(HK_LOCAL_GET, TY_INT, cnt_id, 0, span.clone())
		end_h := self.emit_clamp_index(g_c, ln, span.clone())
		g_s1 := self.hir.add_node(HK_LOCAL_GET, rty, src_id, 0, span.clone())
		z0 := self.emit_int_lit(TY_INT, 0, span.clone())
		res := self.emit_list_slice_copy(g_s1, rty, z0, end_h, span.clone())
		fin := self.hir.add_node(HK_EXPR_STMT, rty, res, 0, span.clone())
		return self.emit_block_expr(rty, [d_src, d_cnt, fin], span)
	}

	if mname == "drop" and argc == 1 {
		cnt_h := self.check_expr(ast, ast.extra[ex + 1])
		tag_n := self.hir.tags.length()
		src_id := self.declare_local(f"__dr_s_{tag_n}", rty, false)
		cnt_id := self.declare_local(f"__dr_c_{tag_n}", TY_INT, false)
		len_id := self.declare_local(f"__dr_n_{tag_n}", TY_INT, false)
		d_src := self.hir.add_node(
			HK_LOCAL_DEF,
			TY_VOID,
			src_id,
			recv_val,
			span.clone(),
		)
		d_cnt := self.hir.add_node(HK_LOCAL_DEF, TY_VOID, cnt_id, cnt_h, span.clone())
		g_s0 := self.hir.add_node(HK_LOCAL_GET, rty, src_id, 0, span.clone())
		ln := self.hir.add_node(HK_LIST_LEN, TY_INT, g_s0, 0, span.clone())
		d_len := self.hir.add_node(HK_LOCAL_DEF, TY_VOID, len_id, ln, span.clone())
		g_c := self.hir.add_node(HK_LOCAL_GET, TY_INT, cnt_id, 0, span.clone())
		g_n0 := self.hir.add_node(HK_LOCAL_GET, TY_INT, len_id, 0, span.clone())
		start_h := self.emit_clamp_index(g_c, g_n0, span.clone())
		g_s1 := self.hir.add_node(HK_LOCAL_GET, rty, src_id, 0, span.clone())
		g_n1 := self.hir.add_node(HK_LOCAL_GET, TY_INT, len_id, 0, span.clone())
		res := self.emit_list_slice_copy(g_s1, rty, start_h, g_n1, span.clone())
		fin := self.hir.add_node(HK_EXPR_STMT, rty, res, 0, span.clone())
		return self.emit_block_expr(rty, [d_src, d_cnt, d_len, fin], span)
	}

	if mname == "concat" and argc == 1 {
		other_h := self.check_expr(ast, ast.extra[ex + 1])
		tag_n := self.hir.tags.length()
		out_id := self.declare_local(f"__cc_{tag_n}", rty, true)
		cloned := self.hir.add_node(HK_LIST_CLONE, rty, recv_val, 0, span.clone())
		d_out := self.hir.add_node(HK_LOCAL_DEF, TY_VOID, out_id, cloned, span.clone())
		optr := self.hir.add_node(HK_LOCAL_ADDR, rty, out_id, 0, span.clone())
		ext := self.hir.add_node(HK_LIST_EXTEND, TY_VOID, optr, other_h, span.clone())
		g_out := self.hir.add_node(HK_LOCAL_GET, rty, out_id, 0, span.clone())
		fin := self.hir.add_node(HK_EXPR_STMT, rty, g_out, 0, span.clone())
		return self.emit_block_expr(rty, [d_out, ext, fin], span)
	}

	if mname == "sorted" {
		if argc == 0 {
			tag_n := self.hir.tags.length()
			out_id := self.declare_local(f"__sd_{tag_n}", rty, true)
			cloned := self.hir.add_node(HK_LIST_CLONE, rty, recv_val, 0, span.clone())
			d_out := self.hir.add_node(
				HK_LOCAL_DEF,
				TY_VOID,
				out_id,
				cloned,
				span.clone(),
			)
			optr := self.hir.add_node(HK_LOCAL_ADDR, rty, out_id, 0, span.clone())
			srt := self.hir.add_node(HK_LIST_SORT, TY_VOID, optr, 0, span.clone())
			g_out := self.hir.add_node(HK_LOCAL_GET, rty, out_id, 0, span.clone())
			fin := self.hir.add_node(HK_EXPR_STMT, rty, g_out, 0, span.clone())
			return self.emit_block_expr(rty, [d_out, srt, fin], span)
		}

		if argc == 1 {
			ety := self.list_elem(rty)
			cmp_ast := ast.extra[ex + 1]
			cmp_ty := self.intern_fn_ty([ety, ety], TY_INT)
			cmp_h := if ast.tag(cmp_ast) == NK_LAMBDA {
				self.check_lambda(ast, cmp_ast, cmp_ty, span.clone())
			} else {
				self.check_expr(ast, cmp_ast)
			}
			tag_n := self.hir.tags.length()
			out_id := self.declare_local(f"__sd_{tag_n}", rty, true)
			cloned := self.hir.add_node(HK_LIST_CLONE, rty, recv_val, 0, span.clone())
			d_out := self.hir.add_node(
				HK_LOCAL_DEF,
				TY_VOID,
				out_id,
				cloned,
				span.clone(),
			)
			var stmts = [d_out]
			stmts.append_all(self.emit_list_sort_body(out_id, rty, cmp_h, span.clone()))

			g_out := self.hir.add_node(HK_LOCAL_GET, rty, out_id, 0, span.clone())
			stmts.append(self.hir.add_node(HK_EXPR_STMT, rty, g_out, 0, span.clone()))
			return self.emit_block_expr(rty, stmts, span)
		}
	}

	if mname == "contains" and argc == 1 {
		ety := self.list_elem(rty)
		needle_h := self.coerce_expr(
			self.check_expr(ast, ast.extra[ex + 1]),
			ety,
			span.clone(),
		)
		tag_n := self.hir.tags.length()
		src_id := self.declare_local(f"__cn_s_{tag_n}", rty, false)
		ndl_id := self.declare_local(f"__cn_n_{tag_n}", ety, false)
		res_id := self.declare_local(f"__cn_r_{tag_n}", TY_BOOL, true)
		idx_id := self.declare_local(f"__cn_i_{tag_n}", TY_INT, true)
		len_id := self.declare_local(f"__cn_l_{tag_n}", TY_INT, false)
		d_src := self.hir.add_node(
			HK_LOCAL_DEF,
			TY_VOID,
			src_id,
			recv_val,
			span.clone(),
		)
		d_ndl := self.hir.add_node(
			HK_LOCAL_DEF,
			TY_VOID,
			ndl_id,
			needle_h,
			span.clone(),
		)
		bf := self.hir.add_node(HK_BOOL_LIT, TY_BOOL, 0, 0, span.clone())
		d_res := self.hir.add_node(HK_LOCAL_DEF, TY_VOID, res_id, bf, span.clone())
		z0 := self.emit_int_lit(TY_INT, 0, span.clone())
		d_idx := self.hir.add_node(HK_LOCAL_DEF, TY_VOID, idx_id, z0, span.clone())
		g_s0 := self.hir.add_node(HK_LOCAL_GET, rty, src_id, 0, span.clone())
		ln := self.hir.add_node(HK_LIST_LEN, TY_INT, g_s0, 0, span.clone())
		d_len := self.hir.add_node(HK_LOCAL_DEF, TY_VOID, len_id, ln, span.clone())
		g_i0 := self.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
		g_l0 := self.hir.add_node(HK_LOCAL_GET, TY_INT, len_id, 0, span.clone())
		c_lt := self.hir.add_node(HK_CMP_LT, TY_BOOL, g_i0, g_l0, span.clone())
		g_r0 := self.hir.add_node(HK_LOCAL_GET, TY_BOOL, res_id, 0, span.clone())
		c_not := self.hir.add_node(HK_NOT, TY_BOOL, g_r0, 0, span.clone())
		cond := self.hir.add_node(HK_AND, TY_BOOL, c_lt, c_not, span.clone())
		g_s1 := self.hir.add_node(HK_LOCAL_GET, rty, src_id, 0, span.clone())
		g_i1 := self.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
		el := self.hir.add_node(HK_LIST_GET, ety, g_s1, g_i1, span.clone())
		g_n := self.hir.add_node(HK_LOCAL_GET, ety, ndl_id, 0, span.clone())
		eq_op := if ety == TY_STRING { HK_STR_EQ } else { HK_CMP_EQ }
		eq := self.hir.add_node(eq_op, TY_BOOL, el, g_n, span.clone())
		bt := self.hir.add_node(HK_BOOL_LIT, TY_BOOL, 1, 0, span.clone())
		set_r := self.hir.add_node(HK_LOCAL_SET, TY_VOID, res_id, bt, span.clone())
		then_b := self.emit_block_expr(TY_VOID, [set_r], span.clone())
		ie := self.hir.push_extra(then_b)
		_el := self.hir.push_extra(HIR_NONE)
		if_eq := self.hir.add_node(HK_IF, TY_VOID, eq, ie, span.clone())
		g_i2 := self.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
		one := self.emit_int_lit(TY_INT, 1, span.clone())
		inc := self.hir.add_node(HK_ADD_CHECKED, TY_INT, g_i2, one, span.clone())
		set_i := self.hir.add_node(HK_LOCAL_SET, TY_VOID, idx_id, inc, span.clone())
		wbody := self.emit_block_expr(TY_VOID, [if_eq, set_i], span.clone())
		wloop := self.hir.add_node(HK_WHILE, TY_VOID, cond, wbody, span.clone())
		g_r1 := self.hir.add_node(HK_LOCAL_GET, TY_BOOL, res_id, 0, span.clone())
		fin := self.hir.add_node(HK_EXPR_STMT, TY_BOOL, g_r1, 0, span.clone())
		return self.emit_block_expr(
			TY_BOOL,
			[d_src, d_ndl, d_res, d_idx, d_len, wloop, fin],
			span,
		)
	}

	if mname == "repeated" and argc == 1 {
		cnt_h := self.check_expr(ast, ast.extra[ex + 1])
		return self.hir.add_node(HK_LIST_REPEAT, rty, recv_val, cnt_h, span)
	}

	if mname == "join" and argc == 1 {
		sep_h := self.check_expr(ast, ast.extra[ex + 1])
		return self.hir.add_node(HK_LIST_JOIN, TY_STRING, recv_val, sep_h, span)
	}

	if mname == "get" and argc == 1 {
		idx_h := self.check_expr(ast, ast.extra[ex + 1])
		ety := self.list_elem(rty)
		return self.hir.add_node(
			HK_LIST_GET_OPT,
			make_nullable_ty(ety),
			recv_val,
			idx_h,
			span,
		)
	}

	if (mname == "map" or mname == "filter") and argc == 1 {
		lam := ast.extra[ex + 1]

		if ast.tag(lam) == NK_LAMBDA and ast.extra[ast.lhs(lam).to_int()] == 1 {
			pname := ast.strings.get(ast.extra[ast.lhs(lam).to_int() + 1]).clone()
			ety := self.list_elem(rty)
			saved := self.locals.clone()
			item_loc := self.declare_local(pname, ety, false)
			body_h := self.check_expr(ast, ast.rhs(lam))
			self.locals = saved

			hex := self.hir.push_extra(recv_val)
			_b := self.hir.push_extra(body_h)

			if mname == "map" {
				out_lty := self.intern_list_ty(self.hir.ty(body_h))
				return self.hir.add_node(HK_LIST_MAP, out_lty, item_loc, hex, span)
			}

			return self.hir.add_node(HK_LIST_FILTER, rty, item_loc, hex, span)
		}
	}

	ptr_h := self.check_lvalue_ptr(ast, recv_ast, span.clone())
	if ptr_h == HIR_NONE { return HIR_NONE }

	if mname == "append" and argc == 1 {
		ety := self.list_elem(rty)
		val_h := self.coerce_expr(
			self.check_expr(ast, ast.extra[ex + 1]),
			ety,
			span.clone(),
		)
		return self.hir.add_node(HK_LIST_APPEND, TY_VOID, ptr_h, val_h, span)
	}

	if (mname == "append_all" or mname == "extend") and argc == 1 {
		other_h := self.check_expr(ast, ast.extra[ex + 1])
		return self.hir.add_node(HK_LIST_EXTEND, TY_VOID, ptr_h, other_h, span)
	}

	if mname == "clear" {
		return self.hir.add_node(HK_LIST_CLEAR, TY_VOID, ptr_h, 0, span)
	}

	if mname == "pop" {
		ety := self.list_elem(rty)
		return self.hir.add_node(HK_LIST_POP, make_nullable_ty(ety), ptr_h, 0, span)
	}

	if mname == "sort" {
		if argc == 0 {
			return self.hir.add_node(HK_LIST_SORT, TY_VOID, ptr_h, 0, span)
		}

		if argc == 1 and ast.tag(recv_ast) == NK_IDENT {
			rname := ast.strings.get(ast.lhs(recv_ast)).clone()
			rlid := self.locals.get(rname)

			if rlid != null {
				ety := self.list_elem(rty)
				cmp_ast := ast.extra[ex + 1]
				cmp_ty := self.intern_fn_ty([ety, ety], TY_INT)
				cmp_h := if ast.tag(cmp_ast) == NK_LAMBDA {
					self.check_lambda(ast, cmp_ast, cmp_ty, span.clone())
				} else {
					self.check_expr(ast, cmp_ast)
				}
				stmts := self.emit_list_sort_body(rlid, rty, cmp_h, span.clone())
				return self.emit_block_expr(TY_VOID, stmts, span)
			}
		}
	}

	if mname == "remove" and argc == 1 {
		idx_h := self.check_expr(ast, ast.extra[ex + 1])
		return self.hir.add_node(HK_LIST_REMOVE, TY_VOID, ptr_h, idx_h, span)
	}

	if mname == "set" and argc == 2 {
		ety := self.list_elem(rty)
		idx_h := self.check_expr(ast, ast.extra[ex + 1])
		val_h := self.coerce_expr(
			self.check_expr(ast, ast.extra[ex + 2]),
			ety,
			span.clone(),
		)
		hex := self.hir.push_extra(idx_h)
		_v := self.hir.push_extra(val_h)
		return self.hir.add_node(HK_LIST_SET, TY_VOID, ptr_h, hex, span)
	}

	return HIR_NONE
}

fn var Checker.check_map_method(
	ast Ast,
	recv_ast,
	recv_val,
	rty UInt32,
	mname String,
	call_node UInt32,
	move span Span,
) UInt32 {
	kt := self.map_key(rty)
	vt := self.map_val(rty)
	if mname == "length" {
		return self.hir.add_node(HK_MAP_LEN, TY_INT, recv_val, 0, span)
	}

	if mname == "is_empty" {
		ln := self.hir.add_node(HK_MAP_LEN, TY_INT, recv_val, 0, span.clone())
		z_idx := self.hir.add_int(0)
		z := self.hir.add_node(HK_INT_LIT, TY_INT, z_idx, 0, span.clone())
		return self.hir.add_node(HK_CMP_EQ, TY_BOOL, ln, z, span)
	}

	if mname == "clone" {
		return self.hir.add_node(HK_MAP_CLONE, rty, recv_val, 0, span)
	}

	if mname == "keys" {
		lt := self.intern_list_ty(kt)
		return self.hir.add_node(HK_MAP_KEYS, lt, recv_val, 0, span)
	}

	if mname == "values" {
		lt := self.intern_list_ty(vt)
		return self.hir.add_node(HK_MAP_VALUES, lt, recv_val, 0, span)
	}

	if mname == "entries" {
		ename := f"MapEntry_{map_idx(rty)}"
		var esid UInt32 = 0
		var found_es = false

		for si in 0..self.hir.structs.length() {
			if self.hir.structs[si].name == ename {
				esid = si.to_uint32() or 0
				found_es = true
				break
			}
		}

		if not found_es {
			esid = self.hir.structs.length().to_uint32() or 0
			self.hir.structs.append(HirStruct(esid, ename, ["key", "value"], [kt, vt]))
		}

		lt := self.intern_list_ty(TY_STRUCT_BASE + esid)
		return self.hir.add_node(HK_MAP_ENTRIES, lt, recv_val, esid, span)
	}

	ex := ast.rhs(call_node).to_int()
	argc := ast.extra[ex].to_int()

	if mname == "get" and argc == 1 {
		kh := self.coerce_expr(
			self.check_expr(ast, ast.extra[ex + 1]),
			kt,
			span.clone(),
		)
		return self.hir.add_node(HK_MAP_GET, make_nullable_ty(vt), recv_val, kh, span)
	}

	if mname == "get_or" and argc == 2 {
		kh := self.coerce_expr(
			self.check_expr(ast, ast.extra[ex + 1]),
			kt,
			span.clone(),
		)
		fh := self.coerce_expr(
			self.check_expr(ast, ast.extra[ex + 2]),
			vt,
			span.clone(),
		)
		gh := self.hir.add_node(
			HK_MAP_GET,
			make_nullable_ty(vt),
			recv_val,
			kh,
			span.clone(),
		)
		return self.hir.add_node(HK_NULLABLE_OR, vt, gh, fh, span)
	}

	if mname == "contains" and argc == 1 {
		kh := self.coerce_expr(
			self.check_expr(ast, ast.extra[ex + 1]),
			kt,
			span.clone(),
		)
		return self.hir.add_node(HK_MAP_CONTAINS, TY_BOOL, recv_val, kh, span)
	}

	ptr_h := self.check_lvalue_ptr(ast, recv_ast, span.clone())
	if ptr_h == HIR_NONE { return HIR_NONE }

	if (mname == "add" or mname == "set" or mname == "add_default") and argc == 2 {
		kh := self.coerce_expr(
			self.check_expr(ast, ast.extra[ex + 1]),
			kt,
			span.clone(),
		)
		vh := self.coerce_expr(
			self.check_expr(ast, ast.extra[ex + 2]),
			vt,
			span.clone(),
		)
		hex := self.hir.push_extra(kh)
		_v := self.hir.push_extra(vh)
		return self.hir.add_node(HK_MAP_SET, TY_VOID, ptr_h, hex, span)
	}

	if mname == "clear" {
		return self.hir.add_node(HK_MAP_CLEAR, TY_VOID, ptr_h, 0, span)
	}

	if mname == "remove" and argc == 1 {
		kh := self.coerce_expr(
			self.check_expr(ast, ast.extra[ex + 1]),
			kt,
			span.clone(),
		)
		return self.hir.add_node(HK_MAP_REMOVE, TY_VOID, ptr_h, kh, span)
	}

	return HIR_NONE
}

fn var Checker.check_lvalue_ptr(ast Ast, expr UInt32, move span Span) UInt32 {
	t := ast.tag(expr)

	if t == NK_IDENT {
		vname := ast.strings.get(ast.lhs(expr)).clone()
		lid := self.locals.get(vname)
		if lid == null { return HIR_NONE }

		if not self.local_mut[lid.to_int()] {
			self.report(
				span.clone(),
				f"cannot mutate immutable binding `{vname}`; declare it with `var`",
			)
		}
		return self.hir.add_node(
			HK_LOCAL_ADDR,
			self.local_types[lid.to_int()],
			lid,
			0,
			span,
		)
	}

	if t == NK_MEMBER {
		base_ptr := self.check_lvalue_ptr(ast, ast.lhs(expr), span.clone())
		if base_ptr == HIR_NONE { return HIR_NONE }

		sty := self.hir.ty(base_ptr)
		fname := ast.strings.get(ast.rhs(expr)).clone()
		fidx := self.find_field(sty, fname)
		if fidx < 0 { return HIR_NONE }

		fty := self.hir.structs[struct_idx(sty)].field_types[fidx]
		return self.hir.add_node(
			HK_FIELD_ADDR,
			fty,
			base_ptr,
			fidx.to_uint32() or 0,
			span,
		)
	}

	if t == NK_INDEX {
		base_ptr := self.check_lvalue_ptr(ast, ast.lhs(expr), span.clone())
		if base_ptr == HIR_NONE { return HIR_NONE }

		lty := self.hir.ty(base_ptr)
		if not is_list_ty(lty) { return HIR_NONE }

		idx_h := self.check_expr(ast, ast.rhs(expr))
		ety := self.list_elem(lty)
		return self.hir.add_node(HK_LIST_ELEM_ADDR, ety, base_ptr, idx_h, span)
	}

	return HIR_NONE
}

fn var Checker.check_binary(ast Ast, node UInt32, move span Span) UInt32 {
	op := ast.lhs(node)
	ex := ast.rhs(node).to_int()
	lhs_ast := ast.extra[ex]
	rhs_ast := ast.extra[ex + 1]
	lhs_raw := self.check_expr(ast, lhs_ast)
	var rhs_raw = HIR_NONE

	if op == BOP_AND {
		saved_n := self.narrowed.clone()
		var nvs = List[String]()
		collect_non_null_vars(ast, lhs_ast, nvs)

		for nv in nvs {
			lid := self.locals.get(nv)

			if lid != null {
				lty := self.local_types[lid.to_int()]
				if is_nullable_ty(lty) { self.narrowed[nv] = nullable_inner(lty) }
			}
		}

		rhs_raw = self.check_expr(ast, rhs_ast)
		self.narrowed = saved_n
	} else if op == BOP_OR {
		saved_n := self.narrowed.clone()
		nv := null_check_var(ast, lhs_ast, false)

		if not nv.is_empty() {
			lid := self.locals.get(nv)

			if lid != null {
				lty := self.local_types[lid.to_int()]
				if is_nullable_ty(lty) { self.narrowed[nv] = nullable_inner(lty) }
			}
		}

		rhs_raw = self.check_expr(ast, rhs_ast)
		self.narrowed = saved_n
	} else {
		rhs_raw = self.check_expr(ast, rhs_ast)
	}

	lty_raw := self.hir.ty(lhs_raw)
	rty_raw := self.hir.ty(rhs_raw)

	if op == BOP_OR and is_nullable_ty(lty_raw) {
		inner := nullable_inner(lty_raw)
		rhs := self.coerce_expr(rhs_raw, inner, span.clone())
		return self.hir.add_node(HK_NULLABLE_OR, inner, lhs_raw, rhs, span)
	}

	if op == BOP_OR and is_result_ty(lty_raw) {
		inner := result_ok(lty_raw)
		rhs := self.coerce_expr(rhs_raw, inner, span.clone())
		return self.hir.add_node(HK_NULLABLE_OR, inner, lhs_raw, rhs, span)
	}

	if op == BOP_AND or op == BOP_OR {
		if lty_raw != TY_ERROR and lty_raw != TY_BOOL {
			self.report(
				span.clone(),
				f"logical operator requires Bool, found {type_display(lty_raw)}",
			)
		}
		if rty_raw != TY_ERROR and rty_raw != TY_BOOL {
			self.report(
				span.clone(),
				f"logical operator requires Bool, found {type_display(rty_raw)}",
			)
		}

		hk := if op == BOP_AND { HK_AND } else { HK_OR }
		return self.hir.add_node(hk, TY_BOOL, lhs_raw, rhs_raw, span)
	}

	if (op == BOP_EQ or op == BOP_NE) and (lty_raw == TY_NULL or rty_raw == TY_NULL) {
		opt_n := if lty_raw == TY_NULL { rhs_raw } else { lhs_raw }
		is_s := self.hir.add_node(HK_IS_NOT_NULL, TY_BOOL, opt_n, 0, span.clone())
		if op == BOP_NE { return is_s }

		return self.hir.add_node(HK_NOT, TY_BOOL, is_s, 0, span)
	}

	if (op == BOP_EQ or op == BOP_NE) and lty_raw == TY_STRING and rty_raw == TY_STRING {
		eq_n := self.hir.add_node(HK_STR_EQ, TY_BOOL, lhs_raw, rhs_raw, span.clone())
		if op == BOP_EQ { return eq_n }

		return self.hir.add_node(HK_NOT, TY_BOOL, eq_n, 0, span)
	}

	if op == BOP_RANGE {
		lty := self.intern_list_ty(TY_INT)
		tag_n := self.hir.tags.length()
		out_id := self.declare_local(f"__rg_o_{tag_n}", lty, true)
		idx_id := self.declare_local(f"__rg_i_{tag_n}", TY_INT, true)
		end_id := self.declare_local(f"__rg_e_{tag_n}", TY_INT, false)
		lex := self.hir.push_extra(0)
		empty_l := self.hir.add_node(HK_LIST_LIT, lty, lex, 0, span.clone())
		d_out := self.hir.add_node(HK_LOCAL_DEF, TY_VOID, out_id, empty_l, span.clone())
		d_idx := self.hir.add_node(HK_LOCAL_DEF, TY_VOID, idx_id, lhs_raw, span.clone())
		d_end := self.hir.add_node(HK_LOCAL_DEF, TY_VOID, end_id, rhs_raw, span.clone())
		g_i0 := self.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
		g_e0 := self.hir.add_node(HK_LOCAL_GET, TY_INT, end_id, 0, span.clone())
		cond := self.hir.add_node(HK_CMP_LT, TY_BOOL, g_i0, g_e0, span.clone())
		optr := self.hir.add_node(HK_LOCAL_ADDR, lty, out_id, 0, span.clone())
		g_i1 := self.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
		app := self.hir.add_node(HK_LIST_APPEND, TY_VOID, optr, g_i1, span.clone())
		g_i2 := self.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
		one := self.emit_int_lit(TY_INT, 1, span.clone())
		inc := self.hir.add_node(HK_ADD_CHECKED, TY_INT, g_i2, one, span.clone())
		set_i := self.hir.add_node(HK_LOCAL_SET, TY_VOID, idx_id, inc, span.clone())
		wbody := self.emit_block_expr(TY_VOID, [app, set_i], span.clone())
		wloop := self.hir.add_node(HK_WHILE, TY_VOID, cond, wbody, span.clone())
		g_out := self.hir.add_node(HK_LOCAL_GET, lty, out_id, 0, span.clone())
		fin := self.hir.add_node(HK_EXPR_STMT, lty, g_out, 0, span.clone())
		return self.emit_block_expr(lty, [d_out, d_idx, d_end, wloop, fin], span)
	}

	if op == BOP_ADD and lty_raw == TY_STRING and rty_raw == TY_STRING {
		return self.hir.add_node(HK_STR_CONCAT, TY_STRING, lhs_raw, rhs_raw, span)
	}

	var lhs = lhs_raw
	var rhs = rhs_raw

	if is_int_type(lty_raw) and is_int_type(rty_raw) and lty_raw != rty_raw {
		if self.hir.tag(rhs) == HK_INT_LIT {
			rhs = self.coerce_expr(rhs, lty_raw, span.clone())
		} else if self.hir.tag(lhs) == HK_INT_LIT {
			lhs = self.coerce_expr(lhs, rty_raw, span.clone())
		}
	}

	if is_float_type(lty_raw) and is_float_type(rty_raw) and lty_raw != rty_raw {
		if self.hir.tag(rhs) == HK_FLOAT_LIT {
			rhs = self.coerce_expr(rhs, lty_raw, span.clone())
		} else if self.hir.tag(lhs) == HK_FLOAT_LIT {
			lhs = self.coerce_expr(lhs, rty_raw, span.clone())
		}
	}

	lty := self.hir.ty(lhs)
	rty := self.hir.ty(rhs)

	if op == BOP_EQ or op == BOP_NE {
		if lty != TY_ERROR and rty != TY_ERROR and lty != rty {
			self.report(
				span.clone(),
				f"cannot compare {type_display(lty)} and {type_display(rty)}",
			)
		}

		if (
			is_list_ty(lty)
			or lty == TY_BYTES
			or is_nullable_ty(lty)
			or is_struct_ty(lty)
			or is_enum_ty(lty)
			or is_result_ty(lty)
		) {
			eq_h := self.emit_equal(lhs, rhs, lty, span.clone())
			if op == BOP_EQ { return eq_h }

			return self.hir.add_node(HK_NOT, TY_BOOL, eq_h, 0, span)
		}

		hk := if op == BOP_EQ { HK_CMP_EQ } else { HK_CMP_NE }
		return self.hir.add_node(hk, TY_BOOL, lhs, rhs, span)
	}

	if op == BOP_LT or op == BOP_LE or op == BOP_GT or op == BOP_GE {
		ok_ord := (
			(is_int_type(lty) and is_int_type(rty))
			or (is_float_type(lty) and is_float_type(rty))
			or (lty == TY_STRING and rty == TY_STRING)
		)
		if lty != TY_ERROR and rty != TY_ERROR and not ok_ord {
			self.report(
				span.clone(),
				f"ordering comparison requires Int, found {type_display(lty)}",
			)
		}

		hk := if op == BOP_LT {
			HK_CMP_LT
		} else if op == BOP_LE {
			HK_CMP_LE
		} else if op == BOP_GT {
			HK_CMP_GT
		} else {
			HK_CMP_GE
		}
		return self.hir.add_node(hk, TY_BOOL, lhs, rhs, span)
	}

	// Arithmetic ops: explicit checked operations in HIR.
	if lty != TY_ERROR and not is_int_type(lty) and not is_float_type(lty) {
		self.report(span.clone(), f"arithmetic requires Int, found {type_display(lty)}")
	}
	if rty != TY_ERROR and not is_int_type(rty) and not is_float_type(rty) {
		self.report(span.clone(), f"arithmetic requires Int, found {type_display(rty)}")
	}
	self.bump_purity(PURITY_PARTIAL)

	hk := if op == BOP_ADD {
		HK_ADD_CHECKED
	} else if op == BOP_SUB {
		HK_SUB_CHECKED
	} else if op == BOP_MUL {
		HK_MUL_CHECKED
	} else if op == BOP_DIV {
		HK_DIV_CHECKED
	} else {
		HK_MOD_CHECKED
	}
	return self.hir.add_node(hk, lty, lhs, rhs, span)
}

fn var Checker.check_var_expr(
	ast Ast,
	arg_ast,
	expected_ty UInt32,
	label String,
	move span Span,
) UInt32 {
	ptr_h := self.check_lvalue_ptr(ast, arg_ast, span.clone())

	if ptr_h == HIR_NONE {
		if label == "self" {
			rv := self.check_expr(ast, arg_ast)
			rty := self.hir.ty(rv)
			tid := self.declare_local("__tmp_self", rty, true)
			tdef := self.hir.add_node(HK_LOCAL_DEF, rty, tid, rv, span.clone())
			taddr := self.hir.add_node(HK_LOCAL_ADDR, rty, tid, 0, span.clone())
			tes := self.hir.add_node(HK_EXPR_STMT, rty, taddr, 0, span.clone())
			bex := self.hir.push_extra(tdef)
			_b2 := self.hir.push_extra(tes)
			return self.hir.add_node(HK_BLOCK, rty, bex, 2, span)
		}

		self.report(span.clone(), f"`var` argument `{label}` must be a mutable binding")
		return self.check_expr(ast, arg_ast)
	}

	lty := self.hir.ty(ptr_h)
	if lty != TY_ERROR and expected_ty != TY_ERROR and lty != expected_ty {
		self.report(
			span.clone(),
			f"argument `{label}`: expected {type_display(expected_ty)}, found {type_display(lty)}",
		)
	}
	return ptr_h
}

fn var Checker.resolve_call_args(
	ast Ast,
	ex Int,
	param_names List[String],
	param_types List[UInt32],
	param_is_var List[Bool],
	param_defaults List[UInt32],
	skip Int,
	callee_name String,
	move span Span,
) List[UInt32] {
	argc := ast.extra[ex].to_int()
	total := param_names.length() - skip
	var out = List[UInt32]()
	var filled = List[Bool]()

	for _i in 0..total {
		out.append(HIR_NONE)
		filled.append(false)
	}

	var pos_i = 0
	var seen_named = false

	for ai in 0..argc {
		raw_arg := ast.extra[ex + 1 + ai]
		var slot = -1
		var val_ast = raw_arg

		if ast.tag(raw_arg) == NK_NAMED_ARG {
			seen_named = true

			lbl := ast.strings.get(ast.lhs(raw_arg)).clone()
			val_ast = ast.rhs(raw_arg)
			slot = find_param_index(param_names, skip, lbl)

			if slot < 0 {
				self.report(
					span.clone(),
					f"unknown argument `{lbl}` in call to `{callee_name}`",
				)
				continue
			}
		} else {
			if seen_named and ast.tag(raw_arg) == NK_IDENT {
				lbl := ast.strings.get(ast.lhs(raw_arg)).clone()
				pun := find_param_index(param_names, skip, lbl)
				if pun >= 0 and not filled[pun] { slot = pun }
			}

			if slot < 0 {
				while pos_i < total and filled[pos_i] { pos_i += 1 }
				slot = pos_i
				pos_i += 1
			}

			if slot >= total {
				self.report(
					span.clone(),
					f"`{callee_name}` expects at most {total} arguments, got {argc}",
				)
				continue
			}
		}

		p_idx := skip + slot
		pty := param_types[p_idx]
		is_var := p_idx < param_is_var.length() and param_is_var[p_idx]
		arg_h := if is_var {
			self.check_var_expr(ast, val_ast, pty, param_names[p_idx], span.clone())
		} else if ast.tag(val_ast) == NK_LAMBDA and is_fn_ty(pty) {
			self.check_lambda(ast, val_ast, pty, span.clone())
		} else {
			self.coerce_expr(self.check_expr(ast, val_ast), pty, span.clone())
		}

		if not is_var {
			aty := self.hir.ty(arg_h)
			if (
				aty != TY_ERROR
				and pty != TY_ERROR
				and aty != pty
				and not self.iface_types.contains(pty)
			) {
				self.report(
					span.clone(),
					f"argument `{param_names[p_idx]}` to `{callee_name}`: expected {type_display(pty)}, found {type_display(aty)}",
				)
			}
		}

		out[slot] = arg_h
		filled[slot] = true
	}

	for s in 0..total {
		if filled[s] { continue }

		p_idx := skip + s
		def_h := if p_idx < param_defaults.length() {
			param_defaults[p_idx]
		} else {
			HIR_NONE
		}

		if def_h != HIR_NONE {
			out[s] = def_h
		} else {
			self.report(
				span.clone(),
				f"missing required argument `{param_names[p_idx]}` in call to `{callee_name}`",
			)
		}
	}

	return out
}

fn var Checker.check_call(ast Ast, node UInt32, move span Span) UInt32 {
	name := ast.strings.get(ast.lhs(node)).clone()
	ex := ast.rhs(node).to_int()
	argc := ast.extra[ex].to_int()
	if name == "caller_site" and argc == 0 {
		return self.emit_str_lit("", span)
	}

	if name == "msstd_test_repr" and argc == 1 {
		arg0 := self.check_expr(ast, ast.extra[ex + 1])
		aty := self.hir.ty(arg0)
		if aty == TY_STRING {
			return self.extern_runtime_call(
				"msrt_string_quote",
				[TY_STRING],
				TY_STRING,
				[arg0],
				span,
			)
		}

		return self.emit_to_string(arg0, aty, span)
	}

	if name == "print" {
		if argc != 1 {
			self.report(span.clone(), "print expects 1 argument")
			return self.hir.add_node(HK_PRINT, TY_VOID, HIR_NONE, 0, span)
		}

		arg0 := self.check_expr(ast, ast.extra[ex + 1])
		aty := self.hir.ty(arg0)
		var str_arg = arg0

		if aty != TY_STRING {
			s := self.emit_to_string(arg0, aty, span.clone())
			if s != HIR_NONE { str_arg = s }
		}

		self.bump_purity(PURITY_EFFECTFUL)
		return self.hir.add_node(HK_PRINT, TY_VOID, str_arg, 0, span)
	}

	if name == "ok" {
		if argc == 0 {
			rty := if is_result_ty(self.current_ret) {
				self.current_ret
			} else {
				make_result_ty(TY_VOID)
			}
			return self.hir.add_node(HK_RES_OK, rty, HIR_NONE, 0, span)
		}

		arg0 := self.check_expr(ast, ast.extra[ex + 1])
		rty := if is_result_ty(self.current_ret) {
			self.current_ret
		} else {
			make_result_ty(self.hir.ty(arg0))
		}
		coerced := if is_result_ty(rty) {
			self.coerce_expr(arg0, result_ok(rty), span.clone())
		} else {
			arg0
		}
		return self.hir.add_node(HK_RES_OK, rty, coerced, 0, span)
	}

	if name == "error" {
		arg0 := if argc > 0 {
			self.check_expr(ast, ast.extra[ex + 1])
		} else {
			HIR_NONE
		}
		rty := if is_result_ty(self.current_ret) {
			self.current_ret
		} else {
			TY_ERROR_VAL
		}
		return self.hir.add_node(HK_RES_ERR, rty, arg0, 0, span)
	}

	if name == "BytesBuilder" {
		return self.hir.add_node(HK_LIST_NEW, TY_BYTES, 0, 0, span)
	}

	if name == "Bytes" {
		if argc == 0 {
			return self.hir.add_node(HK_LIST_NEW, TY_BYTES, 0, 0, span)
		}

		if argc == 1 {
			arg0 := self.check_expr(ast, ast.extra[ex + 1])
			aty := self.hir.ty(arg0)
			if aty == TY_STRING {
				return self.hir.add_node(HK_STR_VIEW_BYTES, TY_BYTES, arg0, 0, span)
			}

			return self.hir.add_node(HK_LIST_CLONE, TY_BYTES, arg0, 0, span)
		}
	}

	if name == "Error" {
		if argc >= 1 {
			raw_a := ast.extra[ex + 1]
			val_a := if ast.tag(
				raw_a
			) == NK_NAMED_ARG { ast.rhs(raw_a) } else { raw_a }
			return self.check_expr(ast, val_a)
		}

		sid := self.hir.strings.intern("error")
		return self.hir.add_node(HK_STR_LIT, TY_STRING, sid, 0, span)
	}

	if name == "ok_or" and argc == 2 {
		opt_h := self.check_expr(ast, ast.extra[ex + 1])
		err_h := self.check_expr(ast, ast.extra[ex + 2])
		opt_ty := self.hir.ty(opt_h)
		inner := if is_nullable_ty(opt_ty) { nullable_inner(opt_ty) } else { opt_ty }
		return self.hir.add_node(HK_OK_OR, make_result_ty(inner), opt_h, err_h, span)
	}

	if (name == "promise" or name == "promise_when_idle") and argc >= 1 {
		lam := ast.extra[ex + 1]

		if ast.tag(lam) == NK_LAMBDA {
			body_h := self.check_expr(ast, ast.rhs(lam))
			bty := self.hir.ty(body_h)

			if is_result_ty(bty) {
				pty := self.intern_promise_ty(result_ok(bty))
				return self.hir.add_node(HK_PROMISE_WAIT, pty, body_h, 0, span)
			}

			pty := self.intern_promise_ty(bty)
			return self.hir.add_node(HK_RES_OK, pty, body_h, 0, span)
		}
	}

	s_id := self.struct_index.get(name)

	if s_id != null {
		st := self.hir.structs[s_id.to_int()].clone()
		args := self.resolve_call_args(
			ast,
			ex,
			st.field_names,
			st.field_types,
			[],
			st.field_defaults,
			0,
			name,
			span.clone(),
		)
		hir_ex := self.hir.push_extra(args.length().to_uint32() or 0)
		for a in args { _p := self.hir.push_extra(a) }
		return self.hir.add_node(
			HK_STRUCT_INIT,
			TY_STRUCT_BASE + s_id,
			s_id,
			hir_ex,
			span,
		)
	}

	local_fn := self.locals.get(name)

	if local_fn != null and is_fn_ty(self.local_types[local_fn.to_int()]) {
		callee_h := self.hir.add_node(
			HK_LOCAL_GET,
			self.local_types[local_fn.to_int()],
			local_fn,
			0,
			span.clone(),
		)
		return self.emit_indirect_call(ast, callee_h, ex, span)
	}

	found := self.fn_index.get(name)

	if found == null {
		for e in self.enum_index.entries() {
			eid := e.value
			en := self.hir.enums[eid.to_int()].clone()
			cidx := find_enum_case(en, name)

			if cidx >= 0 {
				ftys := en.case_field_types[cidx]
				var args = List[UInt32]()

				for ai in 0..argc {
					raw_a := ast.extra[ex + 1 + ai]
					val_a := if ast.tag(raw_a) == NK_NAMED_ARG {
						ast.rhs(raw_a)
					} else {
						raw_a
					}
					var ah = self.check_expr(ast, val_a)
					if ai < ftys.length() {
						ah = self.coerce_expr(ah, ftys[ai], span.clone())
					}
					args.append(ah)
				}

				hir_ex := self.hir.push_extra(cidx.to_uint32() or 0)
				_ac := self.hir.push_extra(args.length().to_uint32() or 0)
				for a in args { _p := self.hir.push_extra(a) }
				return self.hir.add_node(
					HK_ENUM_INIT,
					TY_ENUM_BASE + eid,
					eid,
					hir_ex,
					span,
				)
			}
		}

		self.report(span.clone(), f"unknown function `{name}`")
		return self.hir.add_node(HK_CALL, TY_ERROR, 0, 0, span)
	}

	fn_id := self.infer_generic_fn_call(found, ast, ex)
	self.pending_funcs.append(fn_id)

	fn_info := self.hir.funcs[fn_id.to_int()].clone()
	args := self.resolve_call_args(
		ast,
		ex,
		fn_info.param_names,
		fn_info.param_types,
		fn_info.param_is_var,
		fn_info.param_defaults,
		0,
		name,
		span.clone(),
	)
	hir_ex := self.hir.push_extra(args.length().to_uint32() or 0)
	for a in args {
		_p := self.hir.push_extra(a)
	}
	return self.hir.add_node(HK_CALL, fn_info.ret_type, fn_id, hir_ex, span)
}

export fn populate_enum_cases(var cx Checker, ast Ast, decl, eid UInt32) Void {
	ex := ast.rhs(decl).to_int()
	cc := ast.extra[ex + 1].to_int()
	var cnames = List[String]()
	var cftypes = List[List[UInt32]]()
	var flat_tys = List[UInt32]()
	var flat_offs = List[UInt32]()
	var cursor = ex + 2

	for _ci in 0..cc {
		cname := ast.strings.get(ast.extra[cursor]).clone()
		cnt := ast.extra[cursor + 1].to_int()
		cursor += 2
		flat_offs.append(flat_tys.length().to_uint32() or 0)

		var ftys = List[UInt32]()

		for _fi in 0..cnt {
			ft_node := ast.extra[cursor + 1]
			cursor += 2

			ft := if ft_node != AST_NONE {
				cx.resolve_type_node(ast, ft_node)
			} else {
				TY_INT
			}
			ftys.append(ft)
			flat_tys.append(ft)
		}

		cnames.append(cname)
		cftypes.append(ftys)
	}

	cx.hir.enums[eid.to_int()].case_names = cnames
	cx.hir.enums[eid.to_int()].case_field_types = cftypes
	cx.hir.enums[eid.to_int()].flat_field_types = flat_tys
	cx.hir.enums[eid.to_int()].case_flat_offsets = flat_offs
}

export fn check_ast(ast Ast) HirModule {
	var cx = Checker(
		hir_module_new(),
		Map[String, UInt32](),
		Map[String, UInt32](),
		Map[String, Int](),
		Map[String, UInt32](),
		[],
		[],
		[],
		TY_VOID,
		PURITY_TOTAL,
		0,
	)
	cx.hir.diags.append_all(ast.diags.clone())

	// Pass 0: register constants, nominal structs, and enums.
	for decl in ast.decls {
		tag := ast.tag(decl)

		if tag == NK_CONST_DECL {
			cname := ast.strings.get(ast.lhs(decl)).clone()
			val := eval_const_int(ast, ast.extra[ast.rhs(decl).to_int() + 2])
			if val != null { cx.consts[cname] = val }
			continue
		}

		if tag == NK_TYPE_DECL or tag == NK_INTERFACE_DECL {
			sname := ast.strings.get(ast.lhs(decl)).clone()
			sid := cx.hir.structs.length().to_uint32() or 0
			cx.struct_index[sname.clone()] = sid
			cx.hir.structs.append(
				HirStruct(
					sid,
					sname,
					[],
					[],
					is_iface: tag == NK_INTERFACE_DECL,
				)
			)
			cx.struct_decl_nodes.append(decl)
			cx.struct_mod_ids.append(0)
			cx.struct_method_decls.append([])
			if tag == NK_INTERFACE_DECL { cx.iface_types[TY_STRUCT_BASE + sid] = true }
			continue
		}

		if tag == NK_ENUM_DECL {
			ename := ast.strings.get(ast.lhs(decl)).clone()
			eid := cx.hir.enums.length().to_uint32() or 0
			cx.enum_index[ename.clone()] = eid
			cx.hir.enums.append(HirEnum(eid, ename, [], [], [], []))
		}
	}

	cx.mod_asts = [ast.clone()]
	cx.mod_struct_scopes = [cx.struct_index.clone()]
	cx.mod_enum_scopes = [cx.enum_index.clone()]

	for decl in ast.decls {
		if ast.tag(decl) != NK_FN_DECL { continue }

		ex := ast.rhs(decl).to_int()
		pcount := ast.extra[ex + 2].to_int()
		recv_idx := ex + 3 + pcount * 2 + 1
		if recv_idx >= ast.extra.length() or ast.extra[recv_idx] == 0 { continue }

		rname := ast.strings.get(ast.extra[recv_idx]).clone()
		rsid := cx.struct_index.get(rname)
		if rsid != null {
			cx.struct_method_decls[rsid.to_int()].append(MethodDeclRef(0, decl))
		}
	}

	for decl in ast.decls {
		tag := ast.tag(decl)

		if tag == NK_ENUM_DECL {
			ename := ast.strings.get(ast.lhs(decl)).clone()
			eid := cx.enum_index.get(ename) or 0
			populate_enum_cases(cx, ast, decl, eid)
			continue
		}

		if tag != NK_TYPE_DECL { continue }

		sname := ast.strings.get(ast.lhs(decl)).clone()
		sid := cx.struct_index.get(sname) or 0
		ex := ast.rhs(decl).to_int()
		fc := ast.extra[ex + 1].to_int()
		var fnames = List[String]()
		var ftypes = List[UInt32]()
		var fdefs = List[UInt32]()
		var fi = 0

		while fi < fc {
			fn_name := ast.strings.get(ast.extra[ex + 2 + fi * 3]).clone()
			ft_node := ast.extra[ex + 2 + fi * 3 + 1]
			fd_node := ast.extra[ex + 2 + fi * 3 + 2]
			ft := if ft_node != AST_NONE {
				cx.resolve_type_node(ast, ft_node)
			} else {
				TY_INT
			}
			fnames.append(fn_name)
			ftypes.append(ft)
			fdefs.append(
				if fd_node != AST_NONE {
					cx.coerce_expr(
						cx.check_expr(ast, fd_node),
						ft,
						ast.span(decl).clone(),
					)
				} else {
					HIR_NONE
				}
			)
			fi += 1
		}

		cx.hir.structs[sid.to_int()].field_names = fnames
		cx.hir.structs[sid.to_int()].field_types = ftypes
		cx.hir.structs[sid.to_int()].field_defaults = fdefs
	}

	// Pass 1: declare all function and method signatures.
	for decl in ast.decls {
		if ast.tag(decl) == NK_INTERFACE_DECL {
			iname := ast.strings.get(ast.lhs(decl)).clone()
			iex := ast.rhs(decl).to_int()
			mc := ast.extra[iex + 1].to_int()
			rty := cx.resolve_type(iname)

			for m_i in 0..mc {
				mdecl := ast.extra[iex + 2 + m_i]
				if ast.tag(mdecl) != NK_FN_DECL { continue }

				mname := ast.strings.get(ast.lhs(mdecl)).clone()
				mex := ast.rhs(mdecl).to_int()
				mret_name := ast.strings.get(ast.extra[mex]).clone()
				mpcount := ast.extra[mex + 2].to_int()
				var mpnames = ["self"]
				var mptypes = [rty]
				var mpvars = [false]
				var mpdefs = [HIR_NONE]

				for pi in 0..mpcount {
					pn := ast.strings.get(ast.extra[mex + 3 + pi * 2]).clone()
					pt_name := ast.strings.get(ast.extra[mex + 4 + pi * 2]).clone()
					pt_node := read_fn_param_type_node(ast, mex, mpcount, pi)
					pt := if pt_node != AST_NONE {
						cx.resolve_type_node(ast, pt_node)
					} else {
						cx.resolve_type(pt_name)
					}
					mpnames.append(pn)
					mptypes.append(pt)
					mpvars.append(read_fn_param_var(ast, mex, mpcount, pi))
					mpdefs.append(HIR_NONE)
				}

				mret_node := read_fn_ret_node(ast, mex, mpcount)
				mret_ty := if mret_node != AST_NONE {
					cx.resolve_type_node(ast, mret_node)
				} else {
					cx.resolve_type(mret_name)
				}
				mmangled := f"{iname}__{mname}"
				mid_fn := cx.hir.funcs.length().to_uint32() or 0
				cx.fn_index[mmangled.clone()] = mid_fn
				cx.method_fns[mmangled.clone()] = mid_fn
				cx.hir.structs[struct_idx(rty)].iface_methods.append(mid_fn)
				cx.body_nodes.append(AST_NONE)
				cx.body_mod_ids.append(0)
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
						local_names: [],
						local_types: [],
						local_mut: [],
						body: HIR_NONE,
						span: ast.span(mdecl).clone(),
						param_is_var: mpvars,
						param_defaults: mpdefs,
					)
				)
			}

			continue
		}

		if ast.tag(
			decl
		) != NK_FN_DECL { continue }

		is_generic := not ast.type_params(decl).is_empty()
		raw_name := ast.strings.get(ast.lhs(decl)).clone()
		ex := ast.rhs(decl).to_int()
		ret_name := ast.strings.get(ast.extra[ex]).clone()
		flags := ast.extra[ex + 1]
		is_ext := is_extern_flag(flags)
		recv_var := is_recv_var_flag(flags)
		pcount := ast.extra[ex + 2].to_int()
		body_node := ast.extra[ex + 3 + pcount * 2]
		recv_idx := ex + 3 + pcount * 2 + 1
		recv_id := if recv_idx < ast.extra.length() { ast.extra[recv_idx] } else { 0 }
		var pnames = List[String]()
		var ptypes = List[UInt32]()
		var pvars = List[Bool]()
		var pdefs = List[UInt32]()
		var name = raw_name

		if recv_id != 0 {
			rname := ast.strings.get(recv_id).clone()
			name = f"{rname}__{name}"
			pnames.append("self")
			ptypes.append(cx.resolve_type(rname))
			pvars.append(recv_var)
			pdefs.append(HIR_NONE)
		}

		for i in 0..pcount {
			pn := ast.strings.get(ast.extra[ex + 3 + i * 2]).clone()
			pt_name := ast.strings.get(ast.extra[ex + 4 + i * 2]).clone()
			pt_node := read_fn_param_type_node(ast, ex, pcount, i)
			pt := if pt_node != AST_NONE {
				cx.resolve_type_node(ast, pt_node)
			} else {
				cx.resolve_type(pt_name)
			}
			if pt == TY_ERROR and not is_generic {
				cx.report(ast.span(decl).clone(), f"unknown type `{pt_name}`")
			}
			pnames.append(pn)
			ptypes.append(pt)
			pvars.append(read_fn_param_var(ast, ex, pcount, i))

			pd := read_fn_param_default(ast, ex, pcount, i)
			pdefs.append(
				if pd != AST_NONE {
					cx.coerce_expr(cx.check_expr(ast, pd), pt, ast.span(decl).clone())
				} else {
					HIR_NONE
				}
			)
		}

		ret_node := read_fn_ret_node(ast, ex, pcount)
		ret_ty := if ret_node != AST_NONE {
			cx.resolve_type_node(ast, ret_node)
		} else {
			cx.resolve_type(ret_name)
		}
		if ret_ty == TY_ERROR and not is_generic {
			cx.report(ast.span(decl).clone(), f"unknown return type `{ret_name}`")
		}
		cx.body_nodes.append(body_node)
		cx.body_mod_ids.append(0)
		cx.fn_decl_nodes.append(decl)
		cx.fn_substs.append(Map[String, UInt32]())

		id := cx.hir.funcs.length().to_uint32() or 0
		cx.fn_index[name.clone()] = id
		cx.hir.funcs.append(
			HirFunc(
				id: id,
				name: name,
				exported: (flags % 2) == 1,
				is_extern: is_ext,
				purity: if is_ext { PURITY_EFFECTFUL } else { PURITY_TOTAL },
				param_names: pnames,
				param_types: ptypes,
				ret_type: ret_ty,
				local_names: [],
				local_types: [],
				local_mut: [],
				body: HIR_NONE,
				span: ast.span(decl).clone(),
				param_is_var: pvars,
				param_defaults: pdefs,
			)
		)
	}

	// Pass 2: type-check each function body and populate ModuleSummary.
	var i = 0

	while i < cx.hir.funcs.length() {
		decl_i := cx.fn_decl_nodes[i]

		if (
			decl_i != AST_NONE
			and not ast.type_params(decl_i).is_empty()
			and cx.fn_substs[i].is_empty()
		) {
			i += 1
			continue
		}

		cx.locals.clear()
		cx.narrowed.clear()
		cx.local_names.clear()
		cx.local_types.clear()
		cx.local_mut.clear()
		cx.scope_locals.clear()
		cx.moved_locals.clear()
		cx.type_subst = cx.fn_substs[i].clone()
		cx.current_ret = cx.hir.funcs[i].ret_type
		cx.current_purity = if cx.hir.funcs[i].is_extern {
			PURITY_EFFECTFUL
		} else {
			PURITY_TOTAL
		}
		cx.loop_depth = 0

		pcount := cx.hir.funcs[i].param_names.length()
		recv_is_move := (
			decl_i != AST_NONE
			and is_recv_move_flag(ast.extra[ast.rhs(decl_i).to_int() + 1])
		)

		for p in 0..pcount {
			pname := cx.hir.funcs[i].param_names[p].clone()
			ptype := cx.hir.funcs[i].param_types[p]
			pmut := (
				(p == 0 and recv_is_move)
				or (
					p < cx.hir.funcs[i].param_is_var.length()
					and cx.hir.funcs[i].param_is_var[p]
				)
			)
			_id := cx.declare_local(pname, ptype, pmut)
		}

		if not cx.hir.funcs[i].is_extern {
			body_hir := cx.check_block(ast, cx.body_nodes[i])
			cx.hir.funcs[i].body = body_hir
		}

		cx.type_subst = Map[String, UInt32]()
		cx.hir.funcs[i].purity = cx.current_purity
		cx.hir.funcs[i].local_names = cx.local_names.clone()
		cx.hir.funcs[i].local_types = cx.local_types.clone()
		cx.hir.funcs[i].local_mut = cx.local_mut.clone()
		if cx.hir.funcs[i].exported {
			cx.hir.summary.exports.append(
				FnSummary(
					cx.hir.funcs[i].name.clone(),
					cx.hir.funcs[i].param_types.clone(),
					cx.hir.funcs[i].ret_type,
					cx.hir.funcs[i].purity,
				)
			)
		}
		i += 1
	}

	return cx.hir
}
