// Core expression, statement, block, call, and generic instantiation checker.
import (
	emit_bitwise_not from "./check_bitwise.ms",
	Os, os from "@std/os/system.ms",

	C_OP_NONE,
	c_fn_signature,
	c_op_of,
	c_ptr_arg_root,
	check_c_fn_call,
	check_c_op_value,
	check_c_signature,
	is_c_array,
	is_c_pointee,
	is_c_pointer,
	is_c_variadic_type,
	report_c_construct,
	report_c_value,
	variadic_literal_type from "./c_ops.ms",
	alias_is_resolving,
	begin_alias,
	finish_alias,
	resolved_alias from "./check_alias.ms",
	bounded_var_bounds,
	hashable,
	is_bounded_type_var,
	missing_member_parameter,
	not_hashable,
	report_unmet_type_bounds,
	satisfies,
	unmet_clone,
	unmet_member_bound from "./check_bounds.ms",
	report_duplicate_argument,
	report_extra_argument,
	report_missing_argument,
	report_missing_positional,
	report_unknown_argument from "./check_call_diag.ms",
	eval_const_int from "./check_const.ms",
	report_constant_arithmetic from "./check_constant.ms",
	check_match_exhaustiveness from "./check_exhaust.ms",
	block_always_exits,
	branch_value_node,
	branch_value_ty,
	collect_non_null_vars,
	collect_null_vars,
	find_enum_case,
	find_param_index,
	iface_param_modes,
	infer_if_ty,
	is_extern_flag,
	is_recv_hold_flag,
	is_recv_move_flag,
	is_recv_var_flag,
	read_fn_param_default,
	read_fn_param_type_node,
	read_fn_param_var,
	read_fn_ret_node,
	ret_is_borrow,
	takes_type_of,
	type_node_is_borrow,
	unescape_str from "./check_helpers.ms",
	builtin_param_names,
	emit_binary_op,
	emit_word_negate,
	is_builtin_method,
	needs_lvalue_ptr from "./check_methods.ms",
	emit_equal, emit_hash, emit_to_string, is_word_ty from "./check_methods_eq.ms",
	emit_list_method from "./check_methods_list.ms",
	emit_map_method, emit_set_method, map_entry_struct_id from "./check_methods_map.ms",
	emit_bool_method,
	emit_float_method,
	emit_int_method,
	ensure_decimal_ty from "./check_methods_num.ms",
	emit_result_method from "./check_methods_result.ms",
	emit_bytes_method, emit_str_method from "./check_methods_text.ms",
	report_mismatch, shape_gap from "./check_mismatch.ms",
	attach_operand_fix, bare_return_message from "./check_operand_diag.ms",
	Checker, MethodDeclRef from "./check_state.ms",
	builtin_type_args,
	check_float32_lit_range,
	check_int_lit_range,
	coerce_expr,
	generic_arg_shape_mismatch,
	infer_type_bindings,
	int_lit_exceeds_i64,
	intern_set_ty,
	raw_literal_text,
	set_elem,
	targs_key from "./check_types.ms",
	HIR_NONE,
	HK_ADD_CHECKED,
	HK_AND,
	HK_BLOCK,
	HK_BOOL_LIT,
	HK_BREAK,
	HK_CALL,
	HK_CLOSURE,
	HK_CMP_GE,
	HK_CMP_LT,
	HK_CONTINUE,
	HK_DIV_CHECKED,
	HK_ENUM_INIT,
	HK_EXPR_STMT,
	HK_FIELD_ADDR,
	HK_FIELD_GET,
	HK_FIELD_SET,
	HK_FLOAT_LIT,
	HK_FN_VALUE,
	HK_FOR_LIST,
	HK_FOR_RANGE,
	HK_IF,
	HK_IFACE_CALL,
	HK_INDIRECT_CALL,
	HK_INLINE_SCOPE,
	HK_INT_LIT,
	HK_IS_NOT_NULL,
	HK_LIST_APPEND,
	HK_LIST_CLONE,
	HK_LIST_ELEM_ADDR,
	HK_LIST_FILTER,
	HK_LIST_GET,
	HK_LIST_GET_OPT,
	HK_LIST_LEN,
	HK_LIST_LIT,
	HK_LIST_MAP,
	HK_LIST_NEW,
	HK_LIST_SET,
	HK_LOCAL_ADDR,
	HK_LOCAL_DEF,
	HK_LOCAL_GET,
	HK_LOCAL_SET,
	HK_MAP_CONTAINS,
	HK_MAP_ELEM_ADDR,
	HK_MAP_ENTRIES,
	HK_MAP_GET,
	HK_MAP_KEYS,
	HK_MAP_NEW,
	HK_MAP_SET,
	HK_MATCH,
	HK_MOD_CHECKED,
	HK_MUL_CHECKED,
	HK_NEG_CHECKED,
	HK_NOT,
	HK_NULL,
	HK_NULLABLE_UNWRAP,
	HK_NULLABLE_WRAP,
	HK_OK_OR,
	HK_OR,
	HK_PRINT,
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
	HK_STR_FIND_CHAR,
	HK_STR_LIT,
	HK_SUB_CHECKED,
	HK_TRY,
	HK_VALUE_CLONE,
	HK_WHILE,
	HK_WRITEBACK,
	HirEnum,
	HirFunc,
	HirStruct,
	PAT_BOOL,
	PAT_ENUM,
	PAT_ERR,
	PAT_IFACE,
	PAT_INT,
	PAT_NULL,
	PAT_OK,
	PAT_STR,
	PAT_WILD,
	PURITY_EFFECTFUL,
	PURITY_PARTIAL,
	PURITY_TOTAL from "./hir.ms",
	report_binding_not_a_case,
	report_optional_literal_arm,
	report_type_member,
	report_unknown_case,
	report_unknown_member,
	report_unknown_optional_case,
	type_named_before_member from "./member_hint.ms",
	check_type_node_unknowns,
	report_ambiguous_case,
	report_unknown_binding from "./resolve_diag.ms",
	is_intrinsic_name, is_prelude_type_name from "./resolve_prelude.ms",
	declared_name, type_show from "./type_show.ms",
	TY_ANY,
	TY_BOOL,
	TY_BYTES,
	TY_BYTES_BUILDER,
	TY_ENUM_BASE,
	TY_ERROR,
	TY_FLOAT32,
	TY_FLOAT64,
	TY_INT,
	TY_INT32,
	TY_NEVER,
	TY_NULL,
	TY_STRING,
	TY_STRUCT_BASE,
	TY_UINT32,
	TY_UINT64,
	TY_UINT8,
	TY_VOID,
	enum_idx,
	fn_ty_idx,
	is_bytes_repr,
	is_enum_ty,
	is_float_type,
	is_fn_ty,
	is_int_type,
	is_list_ty,
	is_map_ty,
	is_nullable_ty,
	is_result_ty,
	is_set_ty,
	is_struct_ty,
	is_unsigned_int,
	make_nullable_ty,
	nullable_inner,
	struct_idx from "./types.ms",
	display_source_file from "@abi/source_path.ms",
	AST_NONE,
	Ast,
	BOP_ADD,
	BOP_AND,
	BOP_DIV,
	BOP_EQ,
	BOP_MOD,
	BOP_BITAND,
	BOP_BITXOR,
	UOP_BITNOT,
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
	NK_CONTINUE,
	NK_EXPR_STMT,
	NK_EXTERN_TYPE,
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
	NK_TYPE_ARRAY,
	NK_TYPE_DECL,
	NK_TYPE_FN,
	NK_TYPE_REF,
	NK_UNARY,
	NK_VAR,
	NK_VOID_LIT,
	NK_VOID_STMT,
	NK_WHILE,
	TypeParamInfo,
	UOP_NEG,
	UOP_POS from "@syntax/ast.ms",
	fstr_body, fstr_expression, fstr_interpolations from "@syntax/fstring.ms",
	parse_expr_source from "@syntax/parser.ms",
	Diagnostic, Span from "@syntax/span.ms",
)

fn collect_fstr_idents(raw_tok &String, var out &Map[String, Bool]) Void {
	raw := fstr_body(raw_tok)

	for found in fstr_interpolations(raw) {
		sub_ast := parse_expr_source(raw.slice(
			(found.open + 1).to_uint64_wrapping(), found.close.to_uint64_wrapping()
		))
		if not sub_ast.decls.is_empty() {
			collect_ident_names(sub_ast, sub_ast.decls[0], out)
		}
	}
}

fn collect_ident_names(ast &Ast, node UInt32, var out &Map[String, Bool]) Void {
	if node == AST_NONE { return }

	tag := ast.tag(node)

	if tag == NK_IDENT {
		out[ast.strings.get(ast.lhs(node)).clone()] = true
		return
	}

	if tag == NK_FSTR_LIT {
		collect_fstr_idents(ast.strings.get(ast.lhs(node)), out)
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

	if tag == NK_UNARY {
		collect_ident_names(ast, ast.rhs(node), out)
		return
	}

	if (tag == NK_EXPR_STMT or tag == NK_RETURN or tag == NK_TRY or tag == NK_VOID_STMT) {
		collect_ident_names(ast, ast.lhs(node), out)
		return
	}

	if tag == NK_MEMBER or tag == NK_TYPE_APPLY {
		collect_ident_names(ast, ast.lhs(node), out)
		return
	}

	if tag == NK_INDEX or tag == NK_ASSIGN_TARGET or tag == NK_WHILE {
		collect_ident_names(ast, ast.lhs(node), out)
		collect_ident_names(ast, ast.rhs(node), out)
		return
	}

	if tag == NK_ASSIGN {
		out[ast.strings.get(ast.lhs(node)).clone()] = true
		collect_ident_names(ast, ast.rhs(node), out)
		return
	}

	if tag == NK_LET or tag == NK_VAR or tag == NK_NAMED_ARG {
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

	if tag == NK_MATCH {
		collect_ident_names(ast, ast.lhs(node), out)

		ex := ast.rhs(node).to_int()
		arm_count := ast.extra[ex].to_int()
		for ai in 0..arm_count {
			collect_ident_names(ast, ast.extra[ex + 1 + ai * 2 + 1], out)
		}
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

// Narrows each named nullable local to its inner type for the code that follows.
fn narrow_non_null(var cx &Checker, names &List[String]) Void {
	for nv in names {
		lid := cx.local_read(nv)

		if lid != null {
			lty := cx.local_types[lid.to_int()]
			if is_nullable_ty(lty) { cx.narrowed[nv.clone()] = nullable_inner(lty) }
		}
	}
}

fn capture_get(var cx &Checker, lid, ty UInt32, narrowed Bool, span Span) UInt32 {
	if not narrowed {
		return cx.hir.add_node(HK_LOCAL_GET, ty, lid, 0, span)
	}

	get_n := cx.hir.add_node(
		HK_LOCAL_GET, cx.local_types[lid.to_int()], lid, 0, span.clone()
	)
	return cx.hir.add_node(HK_NULLABLE_UNWRAP, ty, get_n, 0, span)
}

// True when `ty` is a function type or an optional one: the context a lambda takes
// its parameter types from.
fn is_fn_context(ty UInt32) Bool {
	if is_nullable_ty(ty) { return is_fn_ty(nullable_inner(ty)) }
	return is_fn_ty(ty)
}

// The parser appends each parameter's start offset after the `var` flags.
fn lambda_param_span(ast &Ast, node UInt32, k Int, name &String) Span {
	ex := ast.lhs(node).to_int()
	pcount := ast.extra[ex].to_int()
	has_types := (
		ex + 1 + pcount < ast.extra.length().to_int_wrapping()
		and ast.extra[ex + 1 + pcount] == 1
	)
	at := if has_types { ex + 3 + 3 * pcount + k } else { ex + 2 + 2 * pcount + k }
	if at >= ast.extra.length().to_int_wrapping() { return ast.span(node).clone() }

	start := ast.extra[at]
	return Span(ast.span(node).file, start, start + (name.length().to_uint32() or 0))
}

fn report_uninferred_callback(
	var cx &Checker, ast &Ast, node UInt32, k Int, name &String
) Void {
	ex := ast.lhs(node).to_int()
	pcount := ast.extra[ex].to_int()
	has_types := (
		ex + 1 + pcount < ast.extra.length().to_int_wrapping()
		and ast.extra[ex + 1 + pcount] == 1
	)
	at := if has_types { ex + 3 + 3 * pcount + k } else { ex + 2 + 2 * pcount + k }
	if at >= ast.extra.length().to_int_wrapping() { return }

	cx.report(
		lambda_param_span(ast, node, k, name),
		"MS3080",
		f"cannot infer callback parameter {name}; provide a type or a known function context: a closure bound to a variable has none, so write the parameter types and result, as in `fn(n Int) Int => n * 2`",
	)
}

// Both bounds of `start..end` must be Int.
fn check_range_operands(
	var cx &Checker, ast &Ast, start_ast, end_ast, start_h, end_h UInt32
) Void {
	sty := cx.hir.ty(start_h)
	if sty != TY_INT and not cx.has_error_ty(sty) and sty != TY_NEVER {
		cx.report(
			ast.span(start_ast).clone(), "MS3001",
			f"expected Int, found {type_show(cx.hir, sty)} (in argument 'start' of ..)"
		)
	}

	ety := cx.hir.ty(end_h)
	if ety != TY_INT and not cx.has_error_ty(ety) and ety != TY_NEVER {
		cx.report(
			ast.span(end_ast).clone(), "MS3001",
			f"expected Int, found {type_show(cx.hir, ety)} (in argument 'end' of ..)"
		)
	}
}

// The index of a list or bytes read, which must be an Int.
fn checked_index(var cx &Checker, ast &Ast, node, idx UInt32) UInt32 {
	at := coerce_expr(cx, idx, TY_INT, ast.span(node).clone())
	found := cx.hir.ty(at)
	if found != TY_INT and not cx.has_error_ty(found) {
		cx.report(
			ast.span(node).clone(), "MS3001",
			f"expected Int, found {type_show(cx.hir, found)}"
		)
	}
	return at
}

// Reports the types a function literal writes that do not exist.
fn check_lambda_type_unknowns(var cx &Checker, ast &Ast, node UInt32) Void {
	ex := ast.lhs(node).to_int()
	pcount := ast.extra[ex].to_int()
	if (
		ex + 1 + pcount >= ast.extra.length().to_int_wrapping()
		or ast.extra[ex + 1 + pcount] != 1
	) {
		return
	}

	for k in 0..pcount + 1 {
		at := ex + 2 + pcount + k
		if at >= ast.extra.length().to_int_wrapping() or ast.extra[at] == AST_NONE {
			continue
		}

		if resolve_type_node(cx, ast, ast.extra[at]) == TY_ERROR {
			check_type_node_unknowns(cx, ast, ast.extra[at])
		}
	}
}

fn check_lambda(
	var cx &Checker, ast &Ast, node, expected_fn_ty UInt32, span Span
) UInt32 {
	is_escaping_lam := cx.escaping_lambda
	cx.escaping_lambda = false

	ex := ast.lhs(node).to_int()
	pcount := ast.extra[ex].to_int()
	body_ast := ast.rhs(node)

	// A default is read where the literal is called, so what it names is read.
	if ast.lambda_has_default(node) {
		var in_defaults = Map[String, Bool]()

		for k in 0..pcount {
			default_node := ast.extra[ex + 4 * pcount + 3 + k]
			if default_node != AST_NONE {
				collect_ident_names(ast, default_node, in_defaults)
			}
		}

		for name in in_defaults.keys() { void cx.local_read(name) }
	}

	// A function literal where an optional function is wanted takes its context from
	// the function type inside.
	ctx_fn_ty := if is_nullable_ty(expected_fn_ty) {
		nullable_inner(expected_fn_ty)
	} else {
		expected_fn_ty
	}
	var pnames = List[String]()
	var pname_set = Map[String, Bool]()

	for k in 0..pcount {
		pid := ast.extra[ex + 1 + k]
		pn := if pid != 0 {
			ast.strings.get(pid).clone()
		} else {
			f"_p{k}"
		}
		if pid != 0 and pn != "_" and pname_set.contains(pn) {
			cx.report(
				lambda_param_span(ast, node, k, pn),
				"MS3000",
				f"duplicate parameter or field {pn}; each name may appear once, so rename one",
			)
		}
		pnames.append(pn.clone())
		pname_set[pn] = true
	}

	has_types := (
		ex + 1 + pcount < ast.extra.length().to_int_wrapping()
		and ast.extra[ex + 1 + pcount] == 1
	)
	var exp_params = List[UInt32]()
	var exp_modes = List[UInt32]()
	var exp_ret = TY_ERROR
	var exp_ret_borrow = false
	var miscounted = false

	if is_fn_ty(ctx_fn_ty) {
		fi := fn_ty_idx(ctx_fn_ty)

		if cx.hir.fn_sig_params[fi].length().to_int_wrapping() != pcount {
			want := cx.hir.fn_sig_params[fi].length()
			noun := if want == 1 { "parameter" } else { "parameters" }
			cx.report(
				ast.span(node).clone(),
				"MS3000",
				f"callback parameter count does not match its context; the context expects {want} {noun}, found {pcount}, so write exactly the parameters its context declares",
			)
			miscounted = true
		} else {
			exp_params = cx.hir.fn_sig_params[fi].clone()
			exp_modes = cx.hir.fn_sig_param_modes[fi].clone()
			exp_ret = cx.hir.fn_sig_rets[fi]
			exp_ret_borrow = (
				fi < cx.hir.fn_sig_ret_borrows.length().to_int_wrapping()
				and cx.hir.fn_sig_ret_borrows[fi]
			)
		}
	}

	var ptypes = List[UInt32]()
	var pvars = List[Bool]()
	var pmodes = List[UInt32]()
	var_at := if has_types { ex + 3 + 2 * pcount } else { ex + 2 + pcount }

	for k in 0..pcount {
		pflag := if var_at + k < ast.extra.length().to_int_wrapping() {
			ast.extra[var_at + k]
		} else {
			0
		}
		pvars.append(pflag % 2 == 1)

		pm := pflag / 2
		pmodes.append(
			if pm == 0 and k < exp_modes.length().to_int_wrapping() {
				exp_modes[k]
			} else {
				pm
			}
		)

		var pt = TY_ERROR
		var written_bad = false

		if has_types and ex + 2 + pcount + k < ast.extra.length().to_int_wrapping() {
			tn := ast.extra[ex + 2 + pcount + k]

			if tn != AST_NONE {
				pt = resolve_type_node(cx, ast, tn)

				if pt == TY_ERROR {
					check_type_node_unknowns(cx, ast, tn)
					written_bad = true
				}
			}
		}

		if pt == TY_ERROR and k < exp_params.length().to_int_wrapping() {
			pt = exp_params[k]
		}
		if pt == TY_ERROR {
			// A context whose parameter type is already an error was reported
			// where that type failed, and so was a written type that does not
			// exist; only a missing context is new here.
			if (
				k >= exp_params.length().to_int_wrapping() and not written_bad
				and not miscounted
			) {
				report_uninferred_callback(cx, ast, node, k, pnames[k])
			}
		}

		pid := ast.extra[ex + 1 + k]
		if pid != 0 and pnames[k] != "_" and cx.locals.contains(pnames[k]) {
			cx.report(
				lambda_param_span(ast, node, k, pnames[k]),
				"MS3000",
				f"binding {pnames[k]} shadows an outer binding of the same name; rename one of them, or assign to the outer 'var'",
			)
		}
		ptypes.append(pt)
	}

	var pdefs = List[UInt32]()

	if has_types {
		def_base := ex + 3 + 4 * pcount
		saved_def_locals := cx.locals.clone()
		var param_def_lids = Map[UInt32, Bool]()

		for k in 0..pcount {
			if def_base + k < ast.extra.length().to_int_wrapping() {
				d_ast := ast.extra[def_base + k]

				if (
					d_ast != AST_NONE
					and d_ast.to_int() < ast.tags.length().to_int_wrapping()
				) {
					start_n := cx.hir.tags.length()
					var val = coerce_expr(
						cx, check_expr_expected(cx, ast, d_ast, ptypes[k]), ptypes[k],
						ast.span(d_ast).clone()
					)

					for ni in start_n..cx.hir.tags.length() {
						if (
							cx.hir.tags[ni] == HK_LOCAL_GET
							and param_def_lids.contains(cx.hir.a[ni])
						) {
							val = HIR_NONE
							break
						}
					}

					pdefs.append(val)

					if pnames[k] != "_" {
						tlid := cx.declare_temp(
							f"__lamdef_{pnames[k]}", ptypes[k], false
						)
						cx.locals[pnames[k].clone()] = tlid
						param_def_lids[tlid] = true
					}

					continue
				}
			}

			if pnames[k] != "_" {
				tlid := cx.declare_temp(f"__lamdef_{pnames[k]}", ptypes[k], false)
				cx.locals[pnames[k].clone()] = tlid
				param_def_lids[tlid] = true
			}

			pdefs.append(HIR_NONE)
		}

		cx.locals = saved_def_locals
	}

	var ann_ret = exp_ret
	var lam_ret_borrow = exp_ret_borrow

	if has_types and ex + 2 + pcount * 2 < ast.extra.length().to_int_wrapping() {
		rn := ast.extra[ex + 2 + pcount * 2]

		if rn != AST_NONE {
			lam_ret_borrow = type_node_is_borrow(ast, rn)

			rt := resolve_type_node(cx, ast, rn)

			if rt != TY_ERROR {
				ann_ret = rt
			} else {
				check_type_node_unknowns(cx, ast, rn)
			}
		}
	}

	var used = Map[String, Bool]()
	collect_ident_names(ast, body_ast, used)

	var cap_names = List[String]()
	var cap_lids = List[UInt32]()
	var cap_types = List[UInt32]()
	var cap_muts = List[Bool]()
	var cap_narrowed = List[Bool]()

	for e in used.entries() {
		if pname_set.contains(e.key) { continue }

		lid := cx.local_read(e.key)
		if lid == null { continue }

		// A narrowed immutable capture keeps its narrowed type: the closure's copy
		// is taken inside the branch that proved it present.
		lty := cx.local_types[lid.to_int()]
		nt := cx.narrowed.get(e.key)
		is_narrowed := (
			nt != null and is_nullable_ty(lty)
			and (not cx.local_mut[lid.to_int()] or cx.move_params.contains(lid))
		)
		cap_names.append(e.key.clone())
		cap_lids.append(lid)
		cap_types.append(if is_narrowed { nt or lty } else { lty })
		cap_narrowed.append(is_narrowed)
		cap_muts.append(cx.local_mut[lid.to_int()])
	}

	var env_ty = TY_INT
	var env_init = HIR_NONE
	var env_sid UInt32 = 0
	var cap_extra_start = 0

	if not cap_names.is_empty() {
		env_sid = cx.hir.structs.length().to_uint32() or 0

		env_name := f"__env_{env_sid}"
		cx.hir.structs.append(
			HirStruct(
				env_sid, env_name, cap_names.clone(), cap_types.clone()
			)
		)
		cx.struct_decl_nodes.append(AST_NONE)
		cx.struct_mod_ids.append(0)
		cx.struct_method_decls.append([])
		env_ty = TY_STRUCT_BASE + env_sid

		cap_gets := (0..cap_lids.length().to_int_wrapping()).map(
			k => capture_get(
				cx, cap_lids[k], cap_types[k], cap_narrowed[k], span.clone()
			)
		)
		cex := cx.hir.push_extra(cap_gets.length().to_uint32() or 0)
		cap_extra_start = cx.hir.extra.length().to_int_wrapping()
		for g in cap_gets { void cx.hir.push_extra(g) }
		env_init = cx.hir.add_node(HK_STRUCT_INIT, env_ty, env_sid, cex, span.clone())
	}

	saved_locals := cx.locals
	saved_lnames := cx.local_names
	saved_lsites := cx.local_sites
	saved_ldepths := cx.local_depths
	saved_ltypes := cx.local_types
	saved_lmut := cx.local_mut
	saved_ltemp := cx.local_temp
	saved_lptr := cx.local_is_ptr
	saved_narrowed := cx.narrowed
	saved_scope_locals := cx.scope_locals
	saved_move_params := cx.move_params
	saved_body_block := cx.body_block
	saved_moved := cx.moved_locals
	saved_ret := cx.current_ret
	saved_purity := cx.current_purity
	saved_loop := cx.loop_depth
	saved_infer := cx.inferring_ret
	saved_partial := cx.partial_rets
	cx.partial_rets = []

	saved_in_lambda := cx.in_lambda
	saved_lambda_span := cx.lambda_span.clone()
	saved_lambda_param_reported := cx.lambda_param_reported
	saved_let_fix_spans := cx.let_fix_spans
	cx.in_lambda = true
	cx.lambda_span = ast.span(node).clone()
	cx.lambda_param_reported = Set[Int]()
	cx.let_fix_spans = Map[UInt32, Span]()
	cx.locals = Map[String, UInt32]()
	cx.local_names = []
	cx.local_sites = []
	cx.local_depths = []
	cx.local_types = []
	cx.local_mut = []
	cx.local_temp = []
	cx.local_is_ptr = []
	cx.narrowed = Map[String, UInt32]()
	cx.scope_locals = []
	cx.move_params = []
	cx.body_block = body_ast
	cx.moved_locals = Map[UInt32, Bool]()

	init_ret := if ann_ret != TY_ERROR { ann_ret } else { TY_ERROR }
	cx.current_ret = init_ret
	cx.inferring_ret = ann_ret == TY_ERROR and ast.tag(body_ast) == NK_BLOCK
	cx.current_purity = PURITY_TOTAL
	cx.loop_depth = 0

	var lam_pnames = ["__env"]
	var lam_ptypes = [env_ty]
	var lam_pvars = [true]
	var lam_pmodes List[UInt32] = [0]
	var lam_pdefs = [HIR_NONE]
	void cx.declare_temp("__env", env_ty, true)

	for k in 0..pcount {
		lam_pnames.append(pnames[k].clone())
		lam_ptypes.append(ptypes[k])
		lam_pvars.append(pvars[k])
		lam_pmodes.append(pmodes[k])
		lam_pdefs.append(
			if k < pdefs.length().to_int_wrapping() {
				pdefs[k]
			} else {
				HIR_NONE
			}
		)

		pid := cx.declare_local(pnames[k].clone(), ptypes[k], pvars[k])
		if pmodes[k] == 1 {
			cx.move_params.append(pid)
		}
	}

	saved_closure_funcs := cx.closure_funcs.clone()
	cx.closure_funcs = Map[String, UInt32]()

	var prelude = List[UInt32]()
	var cap_clids = List[UInt32]()

	for k in 0..cap_names.length().to_int_wrapping() {
		env_get := cx.hir.add_node(HK_LOCAL_GET, env_ty, 0, 0, span.clone())
		fget := cx.hir.add_node(
			HK_FIELD_GET, cap_types[k], env_get, k.to_uint32() or 0, span.clone()
		)
		clid := cx.declare_local(cap_names[k].clone(), cap_types[k], cap_muts[k])
		cap_clids.append(clid)

		orig_cfid := saved_closure_funcs.get(f"{cx.current_fn}#{cap_lids[k]}")
		if orig_cfid != null {
			cx.closure_funcs[f"{cx.current_fn}#{clid}"] = orig_cfid
		}
		prelude.append(cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, clid, fget, span.clone()))
	}

	body_node_start := cx.hir.tags.length()
	var actual_ret = ann_ret
	var body_hir = HIR_NONE
	has_err_param := ptypes.any(pt => cx.has_error_ty(pt))

	if ast.tag(body_ast) == NK_BLOCK {
		blk := check_block(cx, ast, body_ast)
		complete_partial_returns(cx)

		if actual_ret == TY_ERROR {
			if cx.current_ret != TY_ERROR {
				actual_ret = cx.current_ret
			} else if not has_err_param {
				actual_ret = TY_VOID
			}
		}

		if prelude.is_empty() {
			body_hir = blk
		} else {
			prelude.append(blk)

			bex := cx.hir.extra.length().to_uint32() or 0
			for st in prelude {
				void cx.hir.push_extra(st)
			}
			body_hir = cx.hir.add_node(
				HK_BLOCK, TY_VOID, bex, prelude.length().to_uint32() or 0, span.clone()
			)
		}
	} else if (
		ast.tag(body_ast) == NK_LET or ast.tag(body_ast) == NK_VAR
		or ast.tag(body_ast) == NK_TYPED_BIND or ast.tag(body_ast) == NK_ASSIGN
		or ast.tag(body_ast) == NK_ASSIGN_TARGET or ast.tag(body_ast) == NK_VOID_STMT
		or ast.tag(body_ast) == NK_RETURN or ast.tag(body_ast) == NK_WHILE
		or ast.tag(body_ast) == NK_FOR
	) {
		if actual_ret == TY_ERROR and not has_err_param { actual_ret = TY_VOID }

		st_h := check_stmt(cx, ast, body_ast)
		if st_h != HIR_NONE {
			prelude.append(st_h)
		}

		var mi = cx.move_params.length().to_int_wrapping() - 1

		while mi >= 0 {
			cs := cx.emit_close_for_local(cx.move_params[mi], span.clone())
			if cs != HIR_NONE { prelude.append(cs) }
			mi -= 1
		}

		bex := cx.hir.extra.length().to_uint32() or 0
		for st in prelude {
			void cx.hir.push_extra(st)
		}
		body_hir = cx.hir.add_node(
			HK_BLOCK, TY_VOID, bex, prelude.length().to_uint32() or 0, span.clone()
		)
	} else {
		raw_eb := if actual_ret != TY_ERROR {
			check_expr_expected(cx, ast, body_ast, actual_ret)
		} else {
			check_expr(cx, ast, body_ast)
		}
		eb := if actual_ret != TY_ERROR and not cx.has_error_ty(actual_ret) {
			coerce_expr(cx, raw_eb, actual_ret, span.clone())
		} else {
			raw_eb
		}
		eb_ty := cx.hir.ty(eb)
		if (
			actual_ret != TY_ERROR and actual_ret != TY_VOID
			and not cx.has_error_ty(actual_ret) and not cx.has_error_ty(eb_ty)
			and eb_ty != actual_ret and eb_ty != TY_NEVER
		) {
			report_mismatch(cx, ast, body_ast, actual_ret, eb_ty, "the return value")
		}
		if (
			actual_ret == TY_ERROR
			or (cx.has_error_ty(actual_ret) and not cx.has_error_ty(eb_ty))
		) {
			actual_ret = eb_ty
		}
		if actual_ret == TY_ERROR and not has_err_param { actual_ret = TY_VOID }

		if actual_ret == TY_VOID or actual_ret == TY_ERROR {
			prelude.append(cx.hir.add_node(HK_EXPR_STMT, TY_VOID, eb, 0, span.clone()))

			var mi = cx.move_params.length().to_int_wrapping() - 1

			while mi >= 0 {
				cs := cx.emit_close_for_local(cx.move_params[mi], span.clone())
				if cs != HIR_NONE { prelude.append(cs) }
				mi -= 1
			}
		} else {
			skip_lid := if cx.hir.tag(eb) == HK_LOCAL_GET {
				cx.hir.lhs(eb)
			} else {
				0
			}
			has_skip := cx.hir.tag(eb) == HK_LOCAL_GET
			prelude.append(
				cx.emit_return_with_closes(
					eb, skip_lid, has_skip, span.clone()
				)
			)
		}

		bex := cx.hir.extra.length().to_uint32() or 0
		for st in prelude {
			void cx.hir.push_extra(st)
		}
		body_hir = cx.hir.add_node(
			HK_BLOCK, TY_VOID, bex, prelude.length().to_uint32() or 0, span.clone()
		)
	}

	check_lambda_pending_tries(cx, body_node_start.to_int_wrapping(), actual_ret)

	// Mark any captured `var` local that the lambda body actually mutates as a
	// borrowed pointer field in the env struct + pointer-backed local in the lambda.
	var ptr_lids = Map[UInt32, Bool]()

	if not cap_names.is_empty() {
		var mutated_clids = Map[UInt32, Bool]()

		for ni in body_node_start..cx.hir.tags.length() {
			nt := cx.hir.tags[ni]
			if nt == HK_LOCAL_SET or nt == HK_FIELD_SET or nt == HK_LOCAL_ADDR {
				mutated_clids[cx.hir.a[ni]] = true
			}
		}

		var cap_borrows = List[Bool]()
		var any_borrow = false

		for k in 0..cap_names.length().to_int_wrapping() {
			bor := (
				cap_muts[k] and not cap_narrowed[k]
				and not (is_escaping_lam and cx.needs_close(cap_types[k]))
				and mutated_clids.contains(cap_clids[k])
			)
			cap_borrows.append(bor)

			if bor {
				any_borrow = true
				ptr_lids[cap_clids[k]] = true

				addr_n := cx.hir.add_node(
					HK_LOCAL_ADDR, cap_types[k], cap_lids[k], 0, span.clone()
				)
				cx.hir.extra[(cap_extra_start + k).to_uint64_wrapping()] = addr_n
			}
		}

		if any_borrow {
			cx.hir.structs[env_sid.to_int()].field_borrows = cap_borrows.clone()
			cx.hir.structs[env_sid.to_int()].field_is_ptr = cap_borrows
		}
	}

	lam_local_is_ptr := if ptr_lids.is_empty() and cx.local_is_ptr.is_empty() {
		List[Bool]()
	} else {
		(0..cx.local_names.length().to_int_wrapping()).map(
			li => (
				ptr_lids.contains(li.to_uint32() or 0)
				or (
					li < cx.local_is_ptr.length().to_int_wrapping()
					and cx.local_is_ptr[li]
				)
			)
		)
	}
	lam_fid := cx.hir.funcs.length().to_uint32() or 0
	lam_name := f"__lam_{lam_fid}"
	cx.record_unwind_closes(lam_fid, span.clone())
	cx.body_nodes.append(AST_NONE)
	cx.body_mod_ids.append(cx.scope_mod)
	cx.fn_decl_nodes.append(node)
	cx.fn_substs.append(Map[String, UInt32]())

	sig_ret := if actual_ret == TY_VOID and ptypes.any(t => t == TY_ERROR) {
		TY_ERROR
	} else {
		actual_ret
	}
	cx.hir.funcs.append(HirFunc(
		id: lam_fid, name: lam_name, exported: false, is_extern: false,
		purity: cx.current_purity, param_names: lam_pnames, param_types: lam_ptypes,
		ret_type: sig_ret, ret_borrow: lam_ret_borrow,
		local_names: cx.local_names.clone(), local_types: cx.local_types.clone(),
		local_mut: cx.local_mut.clone(), local_temp: cx.local_temp.clone(),
		body: body_hir, span: span.clone(), param_is_var: lam_pvars,
		param_modes: lam_pmodes, param_defaults: lam_pdefs,
		local_is_ptr: lam_local_is_ptr
	))
	cx.locals = saved_locals
	cx.local_names = saved_lnames
	cx.local_sites = saved_lsites
	cx.local_depths = saved_ldepths
	cx.local_types = saved_ltypes
	cx.local_mut = saved_lmut
	cx.local_temp = saved_ltemp
	cx.local_is_ptr = saved_lptr
	cx.narrowed = saved_narrowed
	cx.scope_locals = saved_scope_locals
	cx.move_params = saved_move_params
	cx.body_block = saved_body_block
	cx.moved_locals = saved_moved
	cx.current_ret = saved_ret
	cx.inferring_ret = saved_infer
	cx.partial_rets = saved_partial
	cx.in_lambda = saved_in_lambda
	cx.lambda_span = saved_lambda_span
	cx.lambda_param_reported = saved_lambda_param_reported
	cx.let_fix_spans = saved_let_fix_spans
	cx.current_purity = saved_purity
	cx.loop_depth = saved_loop
	cx.closure_funcs = saved_closure_funcs
	if not cap_names.is_empty() {
		cx.ensure_struct_close_fn(env_sid.to_int(), span.clone())
	}

	fn_ty := if miscounted {
		TY_ERROR
	} else {
		cx.intern_fn_ty_full(ptypes, pvars, pmodes, sig_ret, lam_ret_borrow)
	}
	return cx.hir.add_node(HK_CLOSURE, fn_ty, lam_fid, env_init, ast.span(node).clone())
}

fn check_nested_fn_decl(var cx &Checker, ast &Ast, node UInt32, span Span) UInt32 {
	fname := ast.strings.get(ast.lhs(node)).clone()
	ex := ast.rhs(node).to_int()
	pcount := ast.extra[ex + 2].to_int()
	body_ast := ast.extra[ex + 3 + pcount * 2]
	ret_node := read_fn_ret_node(ast, ex, pcount)
	explicit_ret := if ret_node != AST_NONE {
		resolve_type_node(cx, ast, ret_node)
	} else {
		TY_VOID
	}
	lam_ret_borrow := ret_is_borrow(ast, ex, pcount)
	var pnames = List[String]()
	var ptypes = List[UInt32]()
	var pvars = List[Bool]()
	var pmodes = List[UInt32]()
	var pname_set = Map[String, Bool]()

	for k in 0..pcount {
		pn := ast.strings.get(ast.extra[ex + 3 + k * 2]).clone()
		pt_node := read_fn_param_type_node(ast, ex, pcount, k)
		pt := if pt_node != AST_NONE {
			resolve_type_node(cx, ast, pt_node)
		} else {
			TY_ERROR
		}
		pnames.append(pn.clone())
		ptypes.append(pt)
		pvars.append(read_fn_param_var(ast, ex, pcount, k))
		pmodes.append(ast.fn_param_mode(node, k))
		pname_set[pn] = true
	}

	var referenced = Map[String, Bool]()
	collect_ident_names(ast, body_ast, referenced)

	var cap_names = List[String]()
	var cap_types = List[UInt32]()
	var cap_lids = List[UInt32]()
	var cap_muts = List[Bool]()

	for rname in referenced.keys() {
		if pname_set.contains(rname) or rname == fname { continue }

		lid := cx.local_read(rname)
		if lid == null { continue }

		li := lid.to_int()
		if li >= cx.local_types.length().to_int_wrapping() { continue }

		cap_names.append(rname.clone())
		cap_types.append(cx.local_types[li])
		cap_lids.append(lid)
		cap_muts.append(
			li < cx.local_mut.length().to_int_wrapping() and cx.local_mut[
				li
			]
		)
	}

	env_sid := cx.hir.structs.length().to_uint32() or 0
	cx.hir.structs.append(
		HirStruct(
			env_sid, f"__env_{env_sid}", cap_names.clone(), cap_types.clone()
		)
	)
	cx.struct_decl_nodes.append(AST_NONE)
	cx.struct_mod_ids.append(0)
	cx.struct_method_decls.append([])

	env_ty := TY_STRUCT_BASE + env_sid
	eex := cx.hir.push_extra(cap_lids.length().to_uint32() or 0)

	for k in 0..cap_lids.length().to_int_wrapping() {
		gn := cx.hir.add_node(HK_LOCAL_GET, cap_types[k], cap_lids[k], 0, span.clone())
		void cx.hir.push_extra(gn)
	}

	env_init := cx.hir.add_node(HK_STRUCT_INIT, env_ty, env_sid, eex, span.clone())
	saved_locals := cx.locals
	saved_lnames := cx.local_names
	saved_lsites := cx.local_sites
	saved_ldepths := cx.local_depths
	saved_ltypes := cx.local_types
	saved_lmut := cx.local_mut
	saved_ltemp := cx.local_temp
	saved_lptr := cx.local_is_ptr
	saved_narrowed := cx.narrowed
	saved_scope_locals := cx.scope_locals
	saved_moved := cx.moved_locals
	saved_ret := cx.current_ret
	saved_purity := cx.current_purity
	saved_loop := cx.loop_depth
	saved_let_fix_spans := cx.let_fix_spans
	cx.let_fix_spans = Map[UInt32, Span]()
	cx.locals = Map[String, UInt32]()
	cx.local_names = []
	cx.local_sites = []
	cx.local_depths = []
	cx.local_types = []
	cx.local_mut = []
	cx.local_temp = []
	cx.local_is_ptr = []
	cx.narrowed = Map[String, UInt32]()
	cx.scope_locals = []
	cx.moved_locals = Map[UInt32, Bool]()
	cx.current_ret = explicit_ret
	cx.current_purity = PURITY_TOTAL
	cx.loop_depth = 0

	var lam_pnames = ["__env"]
	var lam_ptypes = [env_ty]
	var lam_pvars = [true]
	var lam_pmodes List[UInt32] = [0]
	var lam_pdefs = [HIR_NONE]
	void cx.declare_temp("__env", env_ty, true)

	for k in 0..pcount {
		lam_pnames.append(pnames[k].clone())
		lam_ptypes.append(ptypes[k])
		lam_pvars.append(pvars[k])
		lam_pmodes.append(pmodes[k])
		lam_pdefs.append(HIR_NONE)
		void cx.declare_local(pnames[k].clone(), ptypes[k], pvars[k])
	}

	var pre_stmts = List[UInt32]()

	for k in 0..cap_names.length().to_int_wrapping() {
		clid := cx.declare_local(cap_names[k].clone(), cap_types[k], cap_muts[k])
		eg := cx.hir.add_node(HK_LOCAL_GET, env_ty, 0, 0, span.clone())
		fg := cx.hir.add_node(
			HK_FIELD_GET, cap_types[k], eg, k.to_uint32() or 0, span.clone()
		)
		pre_stmts.append(cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, clid, fg, span.clone()))
	}

	var body_hir = HIR_NONE

	if ast.tag(body_ast) == NK_BLOCK {
		raw_blk := check_block(cx, ast, body_ast)

		if pre_stmts.is_empty() {
			body_hir = raw_blk
		} else {
			pre_stmts.append(raw_blk)

			bex := cx.hir.extra.length().to_uint32() or 0
			for st in pre_stmts {
				void cx.hir.push_extra(st)
			}
			body_hir = cx.hir.add_node(
				HK_BLOCK, TY_VOID, bex, pre_stmts.length().to_uint32() or 0,
				span.clone()
			)
		}
	} else {
		ev := coerce_expr(
			cx, check_expr_expected(cx, ast, body_ast, explicit_ret), explicit_ret,
			span.clone()
		)
		ret_s := if explicit_ret == TY_VOID {
			cx.hir.add_node(HK_EXPR_STMT, TY_VOID, ev, 0, span.clone())
		} else {
			cx.hir.add_node(HK_RETURN, TY_VOID, ev, 0, span.clone())
		}
		pre_stmts.append(ret_s)

		bex := cx.hir.extra.length().to_uint32() or 0
		for st in pre_stmts { void cx.hir.push_extra(st) }
		body_hir = cx.hir.add_node(
			HK_BLOCK, TY_VOID, bex, pre_stmts.length().to_uint32() or 0, span.clone()
		)
	}

	lam_fid := cx.hir.funcs.length().to_uint32() or 0
	cx.record_unwind_closes(lam_fid, span.clone())
	cx.body_nodes.append(AST_NONE)
	cx.body_mod_ids.append(0)
	cx.fn_decl_nodes.append(AST_NONE)
	cx.fn_substs.append(Map[String, UInt32]())
	cx.hir.funcs.append(HirFunc(
		id: lam_fid, name: f"__lam_{lam_fid}", exported: false, is_extern: false,
		purity: cx.current_purity, param_names: lam_pnames, param_types: lam_ptypes,
		ret_type: explicit_ret, ret_borrow: lam_ret_borrow,
		local_names: cx.local_names.clone(), local_types: cx.local_types.clone(),
		local_mut: cx.local_mut.clone(), local_temp: cx.local_temp.clone(),
		body: body_hir, span: span.clone(), param_is_var: lam_pvars,
		param_modes: lam_pmodes, param_defaults: lam_pdefs,
		local_is_ptr: cx.local_is_ptr.clone()
	))
	cx.locals = saved_locals
	cx.local_names = saved_lnames
	cx.local_sites = saved_lsites
	cx.local_depths = saved_ldepths
	cx.local_types = saved_ltypes
	cx.local_mut = saved_lmut
	cx.local_temp = saved_ltemp
	cx.local_is_ptr = saved_lptr
	cx.narrowed = saved_narrowed
	cx.scope_locals = saved_scope_locals
	cx.moved_locals = saved_moved
	cx.current_ret = saved_ret
	cx.current_purity = saved_purity
	cx.loop_depth = saved_loop
	cx.let_fix_spans = saved_let_fix_spans
	if not cap_names.is_empty() {
		cx.ensure_struct_close_fn(env_sid.to_int(), span.clone())
	}

	fn_ty := cx.intern_fn_ty_full(ptypes, pvars, pmodes, explicit_ret, lam_ret_borrow)
	cl_h := cx.hir.add_node(HK_CLOSURE, fn_ty, lam_fid, env_init, span.clone())

	if not fname.is_empty() and fname != "_" {
		id := cx.declare_local(fname, fn_ty, false)
		cx.track_binding(id, ast.name_span(node))
		cx.closure_funcs[f"{cx.current_fn}#{id}"] = lam_fid
		return cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, id, cl_h, span)
	}

	return HIR_NONE
}

// Whether `fid` has a `var` parameter and a parameter default: a function value fills
// defaults in a thunk that cannot also pass a changed parameter.
fn changes_and_defaults(cx &Checker, fid UInt32) Bool {
	at := fid.to_int()
	decl := cx.fn_decl_nodes[at]
	if decl == AST_NONE or not cx.hir.funcs[at].param_is_var.any(v => v) {
		return false
	}

	ast := cx.mod_asts[cx.body_mod_ids[at]]
	ex := ast.rhs(decl).to_int()
	pcount := ast.extra[ex + 2].to_int()
	return (0..pcount).any(i => read_fn_param_default(ast, ex, pcount, i) != AST_NONE)
}

// A value for the plain function `fid`. The checker checks `fid` too. Lowering gives
// the value the closure shape every function value has.
export fn fn_value(var cx &Checker, fid UInt32, span &Span) UInt32 {
	fi := fid.to_int()

	if (
		fi < cx.fn_decl_nodes.length().to_int_wrapping()
		and cx.fn_decl_nodes[fi] != AST_NONE
		and fi < cx.body_mod_ids.length().to_int_wrapping()
		and cx.body_mod_ids[fi] < cx.mod_asts.length().to_int_wrapping()
		and not cx.mod_asts[cx.body_mod_ids[fi]].type_params(
			cx.fn_decl_nodes[fi]
		).is_empty()
		and (
			fi >= cx.fn_substs.length().to_int_wrapping() or cx.fn_substs[fi].is_empty()
		)
	) {
		name := declared_name(cx.hir.funcs[fi].name)
		cx.report(
			span.clone(),
			"MS3000",
			f"a generic function value requires explicit specialization; write {name}[Type] or call it with arguments",
		)
		return cx.hir.add_node(HK_LOCAL_GET, TY_ERROR, 0, 0, span.clone())
	}

	if changes_and_defaults(cx, fid) {
		name := declared_name(cx.hir.funcs[fid.to_int()].name)
		cx.report(
			span.clone(),
			"MS3000",
			f"{name} has both a var parameter and a parameter default, so it cannot be a function value; call {name} from a closure that supplies the default",
		)
		return cx.hir.add_node(HK_LOCAL_GET, TY_ERROR, 0, 0, span.clone())
	}

	cx.pending_funcs.append(fid)
	cx.note_status_call(fid)

	target := cx.hir.funcs[fid.to_int()].clone()

	if target.c_op != C_OP_NONE {
		decl_ast := cx.mod_asts[cx.body_mod_ids[fi]].clone()
		report_c_value(
			cx, decl_ast.strings.get(decl_ast.lhs(cx.fn_decl_nodes[fi])).clone(),
			span.clone()
		)
		return cx.hir.add_node(HK_LOCAL_GET, TY_ERROR, 0, 0, span.clone())
	}

	sig_vars := (0..target.param_types.length().to_int_wrapping()).map(
		k => (
			k < target.param_is_var.length().to_int_wrapping()
			and target.param_is_var[k]
		)
	)
	fn_ty := cx.intern_fn_ty_full(
		target.param_types, sig_vars, target.param_modes, target.ret_type,
		target.ret_borrow
	)
	return cx.hir.add_node(HK_FN_VALUE, fn_ty, fid, 0, span.clone())
}

fn bound_builtin_params(tty UInt32, fname &String) List[UInt32]? {
	if tty == TY_STRING {
		if (
			fname == "cut_prefix" or fname == "cut_suffix" or fname == "starts_with"
			or fname == "ends_with" or fname == "contains" or fname == "split"
			or fname == "concat" or fname == "index_of" or fname == "compare"
		) {
			return [TY_STRING]
		}
		if fname == "replace" or fname == "replace_first" {
			return [TY_STRING, TY_STRING]
		}
		if (
			fname == "length" or fname == "scalar_length" or fname == "is_empty"
			or fname == "trim" or fname == "to_upper" or fname == "to_lower"
			or fname == "upper" or fname == "lower" or fname == "clone"
			or fname == "to_string" or fname == "to_bytes" or fname == "parse_int"
			or fname == "chars" or fname == "lines" or fname == "reverse"
		) {
			return List[UInt32]()
		}
		if fname == "repeat" { return [TY_INT] }
		if fname == "scalar_at" { return [TY_INT, make_nullable_ty(TY_INT)] }
		if fname == "slice" { return [TY_INT, TY_INT] }
	}

	if is_int_type(tty) {
		if (
			fname == "to_int" or fname == "to_int64" or fname == "to_int32"
			or fname == "to_int16" or fname == "to_int8" or fname == "to_uint64"
			or fname == "to_uint32" or fname == "to_uint16" or fname == "to_uint8"
			or fname == "to_float" or fname == "to_float32" or fname == "to_string"
			or fname == "to_decimal" or fname == "to_hex" or fname == "to_binary"
			or fname == "abs" or fname == "sign"
		) {
			return List[UInt32]()
		}
		if fname == "to_string_radix" { return [TY_INT] }
		if fname == "min" or fname == "max" or fname == "compare" {
			return [tty]
		}
		if fname == "clamp" { return [tty, tty] }
	}

	if is_float_type(tty) {
		if (
			fname == "to_int" or fname == "truncate_to_int" or fname == "to_float"
			or fname == "to_float64" or fname == "to_float32" or fname == "to_string"
			or fname == "abs" or fname == "sign" or fname == "is_nan"
			or fname == "is_finite" or fname == "is_infinite" or fname == "floor"
			or fname == "ceil" or fname == "round" or fname == "trunc"
			or fname == "sqrt"
		) {
			return List[UInt32]()
		}
		if fname == "min" or fname == "max" or fname == "compare" {
			return [tty]
		}
		if fname == "clamp" { return [tty, tty] }
	}

	if is_list_ty(tty) {
		if (
			fname == "length" or fname == "is_empty" or fname == "first"
			or fname == "last" or fname == "clone"
		) {
			return List[UInt32]()
		}
	}
	if is_result_ty(tty) {
		if (
			fname == "get" or fname == "err" or fname == "is_ok" or fname == "is_error"
			or fname == "clone"
		) {
			return List[UInt32]()
		}
	}
	if fname == "to_string" or fname == "hash" { return List[UInt32]() }
	if fname == "equals" { return [tty] }

	return null
}

fn lookup_bound_method_fid(cx &Checker, rname, fname &String) UInt32? {
	fid := cx.fn_id(f"{rname}__{fname}")
	if fid != null { return fid }

	return cx.fn_id(f"{rname}.{fname}")
}

// The method `fname` that the standard library declares on a built-in generic
// (`fn List[T].take`), specialised to the receiver's type arguments. A method with
// type parameters of its own is not a value without them.
fn builtin_method_instance(var cx &Checker, tty UInt32, fname &String) UInt32? {
	base := cx.lookup_method_fn(tty, fname)
	if base == null { return null }

	fi := base.to_int()
	if fi >= cx.fn_decl_nodes.length().to_int_wrapping() { return null }

	decl := cx.fn_decl_nodes[fi]
	mi := cx.body_mod_ids[fi]
	if decl == AST_NONE or mi >= cx.mod_asts.length().to_int_wrapping() { return null }

	tparams := cx.mod_asts[mi].type_params(decl)
	if tparams.is_empty() { return base }

	rargs := builtin_type_args(cx, tty)
	if rargs.length() != tparams.length() { return null }

	return instantiate_method(cx, base, rargs, tty)
}

fn bound_builtin_param_names(tty UInt32, fname &String) List[String] {
	if fname == "equals" { return ["other"] }
	if (
		(tty == TY_STRING or is_int_type(tty) or is_float_type(tty))
		and fname == "compare"
	) {
		return ["other"]
	}
	if tty == TY_STRING and (fname == "replace" or fname == "replace_first") {
		return ["old", "new"]
	}
	if (is_int_type(tty) or is_float_type(tty)) and fname == "clamp" {
		return ["low", "high"]
	}

	if is_list_ty(tty) {
		if fname == "insert" or fname == "set" { return ["index", "value"] }
		if fname == "remove" { return ["index"] }
		if fname == "append" { return ["value"] }
	}

	if is_map_ty(tty) {
		if fname == "add" or fname == "add_default" { return ["key", "value"] }
		if fname == "add_default_from" { return ["key", "create"] }
	}

	return List[String]()
}

fn is_generic_method_value(cx &Checker, tty UInt32, fname &String) Bool {
	if (
		is_result_ty(tty)
		and (
			fname == "map" or fname == "and_then" or fname == "map_error"
			or fname == "or_else"
		)
	) {
		return true
	}

	base := cx.lookup_method_fn(tty, fname)
	if base == null { return false }

	fi := base.to_int()
	if fi >= cx.fn_decl_nodes.length().to_int_wrapping() { return false }

	decl := cx.fn_decl_nodes[fi]
	mi := cx.body_mod_ids[fi]
	if decl == AST_NONE or mi >= cx.mod_asts.length().to_int_wrapping() { return false }

	tparams := cx.mod_asts[mi].type_params(decl)
	if tparams.is_empty() { return false }

	rargs := builtin_type_args(cx, tty)
	return rargs.length() < tparams.length()
}

fn bound_member_span(span &Span, fname &String) Span {
	flen := fname.length().to_uint32() or 0
	if span.end >= flen and span.end - flen >= span.start {
		return Span(span.file, span.end - flen, span.end)
	}

	return span.clone()
}

// A built-in collection method that changes its receiver, so its method value works on
// the variable itself. The compiler expands these at each call, even when the standard
// library declares a stub for the method (`BytesBuilder.append`).
fn is_bound_builtin_mutator(tty UInt32, fname &String) Bool {
	return (
		(
			is_list_ty(tty)
			and (
				fname == "pop" or fname == "clear" or fname == "reverse"
				or fname == "sort" or fname == "append" or fname == "insert"
				or fname == "remove" or fname == "set" or fname == "splice"
				or fname == "replace" or fname == "swap"
			)
		)
		or (
			is_map_ty(tty)
			and (
				fname == "add" or fname == "add_default" or fname == "add_default_from"
			)
		)
		or (
			is_bytes_repr(tty)
			and (
				fname == "append" or fname == "append_bytes" or fname == "append_string"
				or fname == "clear"
			)
		)
	)
}

// The method the standard library declares for a method value. A built-in collection
// mutator is expanded at each use instead, so its stub is not the method.
fn declared_bound_fid(
	cx &Checker, tty UInt32, rname, fname &String, fid_override UInt32?
) UInt32? {
	if fid_override != null { return fid_override }
	if is_bytes_repr(tty) and is_bound_builtin_mutator(tty, fname) { return null }

	return lookup_bound_method_fid(cx, rname, fname)
}

fn try_bound_method(
	var cx &Checker, ast &Ast, target_ast, target, tty UInt32, fname &String, span Span,
	fid_override UInt32? = null
) UInt32 {
	var rname = ""

	if is_struct_ty(tty) {
		rname = cx.hir.structs[struct_idx(tty)].name.clone()
	} else if is_enum_ty(tty) {
		rname = cx.hir.enums[enum_idx(tty)].name.clone()
	} else {
		rname = type_show(cx.hir, tty)
	}

	fid := declared_bound_fid(cx, tty, rname, fname, fid_override)

	if fid != null {
		mf := cx.hir.funcs[fid.to_int()].clone()

		if mf.c_op != C_OP_NONE {
			report_c_value(cx, fname, bound_member_span(span.clone(), fname))
			return cx.hir.add_node(HK_LOCAL_GET, TY_ERROR, 0, 0, span)
		}

		if mf.param_types.length() >= 1 {
			consuming := not mf.param_modes.is_empty() and mf.param_modes[0] == 1
			holding := not mf.param_modes.is_empty() and mf.param_modes[0] == 2
			hands_out := (
				(
					consuming and cx.needs_close(tty) and unmet_clone(cx, tty) != null
				)
				or (
					holding and cx.needs_close(mf.ret_type)
					and unmet_clone(cx, mf.ret_type) != null
				)
			)
			if hands_out {
				cx.report(
					bound_member_span(span.clone(), fname),
					"MS3000",
					"a method that consumes a resource or answers a view of it cannot be used as a value, since the value could be called twice; call the method directly",
				)
			}
			cx.pending_funcs.append(fid)

			self_is_var := not mf.param_is_var.is_empty() and mf.param_is_var[0]
			var env_ty UInt32 = 0
			var env_init UInt32 = 0
			var self_v UInt32 = 0
			var ptr_h = HIR_NONE
			if self_is_var {
				ptr_h = check_lvalue_ptr(cx, ast, target_ast, span.clone())
			}

			if self_is_var and ptr_h != HIR_NONE {
				env_ty = tty
				env_init = ptr_h
				self_v = cx.hir.add_node(HK_LOCAL_ADDR, tty, 0, 0, span.clone())
			} else {
				if self_is_var {
					cx.report(
						bound_member_span(span, fname),
						"MS3000",
						"a method value that changes its receiver must come from a variable, like `xs.append`; call the method, or write a closure",
					)
				}

				env_sid := cx.hir.structs.length().to_uint32() or 0
				cx.hir.structs.append(
					HirStruct(
						env_sid, f"__bm_env_{env_sid}", ["__self"], [tty]
					)
				)
				cx.struct_decl_nodes.append(AST_NONE)
				cx.struct_mod_ids.append(0)
				cx.struct_method_decls.append([])
				env_ty = TY_STRUCT_BASE + env_sid

				// A list the method value keeps is its own copy: the variable may
				// change.
				kept := if is_list_ty(tty) {
					cx.hir.add_node(HK_LIST_CLONE, tty, target, 0, span.clone())
				} else {
					target
				}
				eex := cx.hir.push_extra(1)
				void cx.hir.push_extra(kept)
				env_init = cx.hir.add_node(
					HK_STRUCT_INIT, env_ty, env_sid, eex, span.clone()
				)

				if self_is_var {
					env_addr := cx.hir.add_node(
						HK_LOCAL_ADDR, env_ty, 0, 0, span.clone()
					)
					self_v = cx.hir.add_node(
						HK_FIELD_ADDR, tty, env_addr, 0, span.clone()
					)
				} else {
					env_get := cx.hir.add_node(HK_LOCAL_GET, env_ty, 0, 0, span.clone())
					self_v = cx.hir.add_node(
						HK_FIELD_GET, tty, env_get, 0, span.clone()
					)
				}
			}

			var wpnames = ["__env"]
			var wptypes = [env_ty]
			var wpvars = [true]
			var wpmodes List[UInt32] = [0]
			var wpdefs = [HIR_NONE]
			var wlnames = ["__env"]
			var wltypes = [env_ty]
			var wlmut = [true]
			var sig_ptypes = List[UInt32]()
			var sig_pvars = List[Bool]()
			var sig_pmodes = List[UInt32]()
			var call_args = [self_v]

			for k in 1..mf.param_types.length().to_int_wrapping() {
				pt := mf.param_types[k]
				pn := mf.param_names[k].clone()
				pv := (
					k < mf.param_is_var.length().to_int_wrapping()
					and mf.param_is_var[k]
				)
				pm := if k < mf.param_modes.length().to_int_wrapping() {
					mf.param_modes[k]
				} else {
					0
				}
				wpnames.append(pn.clone())
				wptypes.append(pt)
				wpvars.append(pv)
				wpmodes.append(pm)
				wpdefs.append(
					if k < mf.param_defaults.length().to_int_wrapping() {
						mf.param_defaults[k]
					} else {
						HIR_NONE
					}
				)
				wlnames.append(pn)
				wltypes.append(pt)
				wlmut.append(pv)
				sig_ptypes.append(pt)
				sig_pvars.append(pv)
				sig_pmodes.append(pm)

				var hk_arg = HK_LOCAL_GET
				if pv { hk_arg = HK_LOCAL_ADDR }
				call_args.append(
					cx.hir.add_node(
						hk_arg, pt, k.to_uint32() or 0, 0, span.clone()
					)
				)
			}

			var call_h UInt32 = 0

			if cx.iface_types.contains(tty) {
				var midx UInt32 = 0
				imethods := cx.hir.structs[struct_idx(tty)].iface_methods

				for mi_i in 0..imethods.length().to_int_wrapping() {
					if imethods[mi_i] == fid {
						midx = mi_i.to_uint32() or 0
						break
					}
				}

				hir_ex := cx.hir.push_extra(midx)
				void cx.hir.push_extra(fid)
				void cx.hir.push_extra((call_args.length() - 1).to_uint32() or 0)
				for ci in 1..call_args.length().to_int_wrapping() {
					void cx.hir.push_extra(call_args[ci])
				}
				call_h = cx.hir.add_node(
					HK_IFACE_CALL, mf.ret_type, self_v, hir_ex, span.clone()
				)
			} else {
				cex := cx.hir.push_extra(call_args.length().to_uint32() or 0)
				for ca in call_args {
					void cx.hir.push_extra(ca)
				}
				cx.note_status_call(fid)
				cx.pending_funcs.append(fid)
				call_h = cx.hir.add_node(HK_CALL, mf.ret_type, fid, cex, span.clone())
			}

			var stmt_h UInt32 = 0

			if mf.ret_type == TY_VOID {
				stmt_h = cx.hir.add_node(HK_EXPR_STMT, TY_VOID, call_h, 0, span.clone())
			} else {
				stmt_h = cx.hir.add_node(HK_RETURN, TY_VOID, call_h, 0, span.clone())
			}

			bex := cx.hir.push_extra(stmt_h)
			blk_h := cx.hir.add_node(HK_BLOCK, TY_VOID, bex, 1, span.clone())
			wfid := cx.hir.funcs.length().to_uint32() or 0
			src_mod := if fid.to_int() < cx.body_mod_ids.length().to_int_wrapping() {
				cx.body_mod_ids[fid.to_int()]
			} else {
				0
			}
			src_decl := if fid.to_int() < cx.fn_decl_nodes.length().to_int_wrapping() {
				cx.fn_decl_nodes[fid.to_int()]
			} else {
				AST_NONE
			}
			cx.body_nodes.append(AST_NONE)
			cx.body_mod_ids.append(src_mod)
			cx.fn_decl_nodes.append(src_decl)
			cx.fn_substs.append(Map[String, UInt32]())

			ttag_b := cx.hir.tag(target)
			if ttag_b == HK_LOCAL_GET or ttag_b == HK_LOCAL_ADDR {
				cx.bound_self_local[wfid] = cx.hir.lhs(target)
			}
			cx.hir.funcs.append(HirFunc(
				id: wfid, name: f"__bm_{wfid}", exported: false, is_extern: false,
				purity: mf.purity, param_names: wpnames, param_types: wptypes,
				ret_type: mf.ret_type, local_names: wlnames, local_types: wltypes,
				local_mut: wlmut, body: blk_h, span: span.clone(), param_is_var: wpvars,
				param_modes: wpmodes, param_defaults: wpdefs
			))

			fn_ty := cx.intern_fn_ty_full(
				sig_ptypes, sig_pvars, sig_pmodes, mf.ret_type, mf.ret_borrow
			)
			return cx.hir.add_node(HK_CLOSURE, fn_ty, wfid, env_init, span)
		}
	}

	if (
		fname == "for_each" and cx.hir.tag(target) == HK_LOCAL_GET
		and (is_list_ty(tty) or is_map_ty(tty) or is_set_ty(tty))
	) {
		cx.report(
			bound_member_span(span, fname),
			"MS3000",
			"this method takes a callback that can change the receiver's elements, so it cannot be used as a value; call it, or write a closure",
		)
		return cx.hir.add_node(HK_FIELD_GET, TY_ERROR, target, 0, span)
	}

	// A method value that changes a collection works on the variable itself, so its
	// environment is the variable's address.
	mutating := is_bound_builtin_mutator(tty, fname)
	is_coll_for_each := (
		fname == "for_each" and (is_list_ty(tty) or is_map_ty(tty) or is_set_ty(tty))
	)
	known := bound_builtin_params(tty, fname)

	// A method the standard library declares and the table above does not list.
	if not mutating and not is_coll_for_each and known == null and fid_override == null {
		declared := builtin_method_instance(cx, tty, fname)
		if declared == null { return HIR_NONE }

		// A method that changes its receiver needs the variable's address, which only
		// the built-in table above supports.
		dpv := cx.hir.funcs[declared.to_int()].param_is_var

		if not dpv.is_empty() and dpv[0] {
			if check_lvalue_ptr(cx, ast, target_ast, span.clone()) == HIR_NONE {
				cx.report(
					bound_member_span(span, fname),
					"MS3000",
					"a method value that changes its receiver must come from a variable, like `xs.append`; call the method, or write a closure",
				)
				cx.hir.diags[cx.hir.diags.length() - 1].late = true
				return cx.hir.add_node(HK_FIELD_GET, TY_ERROR, target, 0, span)
			}

			return HIR_NONE
		}

		is_res_unsafe := (
			cx.hir.funcs[declared.to_int()].recv_move
			or cx.hir.funcs[declared.to_int()].ret_borrow
		)

		if is_res_unsafe and cx.needs_close(tty) {
			cx.report(
				bound_member_span(span, fname),
				"MS3000",
				"a method that consumes a resource or answers a view of it cannot be used as a value, since the value could be called twice; call the method directly",
			)
			return cx.hir.add_node(HK_FIELD_GET, TY_ERROR, target, 0, span)
		}

		return try_bound_method(cx, ast, target_ast, target, tty, fname, span, declared)
	}

	b_ptypes := if is_coll_for_each {
		if is_list_ty(tty) {
			[cx.intern_fn_ty([cx.list_elem(tty)], TY_VOID)]
		} else if is_map_ty(tty) {
			[cx.intern_fn_ty([cx.map_key(tty), cx.map_val(tty)], TY_VOID)]
		} else {
			[cx.intern_fn_ty([set_elem(cx, tty)], TY_VOID)]
		}
	} else if not mutating {
		known or List[UInt32]()
	} else if is_bytes_repr(tty) and fname == "append" {
		[TY_UINT8]
	} else if is_bytes_repr(tty) and fname == "append_bytes" {
		[TY_BYTES]
	} else if is_bytes_repr(tty) and fname == "append_string" {
		[TY_STRING]
	} else if fname == "append" {
		[cx.list_elem(tty)]
	} else if fname == "insert" or fname == "set" or fname == "replace" {
		[TY_INT, cx.list_elem(tty)]
	} else if fname == "swap" {
		[TY_INT, TY_INT]
	} else if fname == "remove" {
		[TY_INT]
	} else if fname == "splice" {
		[TY_INT, TY_INT, tty]
	} else if is_map_ty(tty) and (fname == "add" or fname == "add_default") {
		[cx.map_key(tty), cx.map_val(tty)]
	} else if is_map_ty(tty) and fname == "add_default_from" {
		[cx.map_key(tty), cx.intern_fn_ty([cx.map_key(tty)], cx.map_val(tty))]
	} else {
		List[UInt32]()
	}
	var b_pmodes List[UInt32] = []

	if mutating {
		if is_bytes_repr(tty) {
			b_pmodes = []
		} else if fname == "append" {
			b_pmodes = [1]
		} else if fname == "insert" or fname == "set" or fname == "replace" {
			b_pmodes = [0, 1]
		} else if fname == "splice" {
			b_pmodes = [0, 0, 1]
		} else if is_map_ty(tty) and (fname == "add" or fname == "add_default") {
			b_pmodes = [1, 1]
		} else if is_map_ty(tty) and fname == "add_default_from" {
			b_pmodes = [1, 0]
		}
	}

	var env_ty UInt32 = tty
	var env_init UInt32 = HIR_NONE

	if mutating {
		env_init = check_lvalue_ptr(cx, ast, target_ast, span.clone())

		if env_init == HIR_NONE {
			cx.report(
				bound_member_span(span, fname),
				"MS3000",
				"a method value that changes its receiver must come from a variable, like `xs.append`; call the method, or write a closure",
			)
			cx.hir.diags[cx.hir.diags.length() - 1].late = true
			return cx.hir.add_node(HK_FIELD_GET, TY_ERROR, target, 0, span)
		}
	} else {
		env_sid := cx.hir.structs.length().to_uint32() or 0
		cx.hir.structs.append(
			HirStruct(env_sid, f"__bm_env_{env_sid}", ["__self"], [tty])
		)
		cx.struct_decl_nodes.append(AST_NONE)
		cx.struct_mod_ids.append(0)
		cx.struct_method_decls.append([])
		env_ty = TY_STRUCT_BASE + env_sid

		var env_val = target
		if is_list_ty(tty) {
			env_val = cx.hir.add_node(HK_LIST_CLONE, tty, target, 0, span.clone())
		}

		eex := cx.hir.push_extra(1)
		void cx.hir.push_extra(env_val)
		env_init = cx.hir.add_node(HK_STRUCT_INIT, env_ty, env_sid, eex, span.clone())
	}

	saved_locals := cx.locals
	saved_lnames := cx.local_names
	saved_lsites := cx.local_sites
	saved_ldepths := cx.local_depths
	saved_ltypes := cx.local_types
	saved_lmut := cx.local_mut
	saved_ltemp := cx.local_temp
	saved_lptr := cx.local_is_ptr
	saved_narrowed := cx.narrowed
	saved_scope_locals := cx.scope_locals
	saved_moved := cx.moved_locals
	saved_ret := cx.current_ret
	saved_purity := cx.current_purity
	saved_loop := cx.loop_depth
	cx.locals = Map[String, UInt32]()
	cx.local_names = []
	cx.local_sites = []
	cx.local_depths = []
	cx.local_types = []
	cx.local_mut = []
	cx.local_temp = []
	cx.local_is_ptr = []
	cx.narrowed = Map[String, UInt32]()
	cx.scope_locals = []
	cx.moved_locals = Map[UInt32, Bool]()
	cx.current_ret = TY_ERROR
	cx.current_purity = PURITY_TOTAL
	cx.loop_depth = 0

	var wpnames = ["__env"]
	var wptypes = [env_ty]
	var wpvars = [true]
	var wpmodes List[UInt32] = [0]
	var wpdefs = [HIR_NONE]
	void cx.declare_temp("__env", env_ty, true)

	var b_args = List[UInt32]()
	b_pnames := bound_builtin_param_names(tty, fname)

	for k in 0..b_ptypes.length().to_int_wrapping() {
		pt := b_ptypes[k]
		pn := if k < b_pnames.length().to_int_wrapping() { b_pnames[k].clone() } else { f"__p{k}" }
		wpnames.append(pn.clone())
		wptypes.append(pt)
		wpvars.append(false)
		wpmodes.append(
			if k < b_pmodes.length().to_int_wrapping() {
				b_pmodes[k]
			} else {
				0
			}
		)
		wpdefs.append(
			if tty == TY_STRING and fname == "scalar_at" and k == 1 {
				cx.hir.add_node(HK_NULL, pt, 0, 0, span.clone())
			} else {
				HIR_NONE
			}
		)

		pid := cx.declare_local(pn, pt, false)
		b_args.append(cx.hir.add_node(HK_LOCAL_GET, pt, pid, 0, span.clone()))
	}

	env_get := cx.hir.add_node(HK_LOCAL_GET, env_ty, 0, 0, span.clone())
	self_v := if mutating {
		env_get
	} else {
		cx.hir.add_node(HK_FIELD_GET, tty, env_get, 0, span.clone())
	}
	var res_h UInt32 = 0

	if mutating {
		env_addr := cx.hir.add_node(HK_LOCAL_ADDR, tty, 0, 0, span.clone())

		if is_map_ty(tty) {
			res_h = emit_map_method(
				cx, self_v, env_addr, tty, fname, b_args, span.clone()
			)
		} else if is_bytes_repr(tty) {
			res_h = emit_bytes_method(cx, self_v, env_addr, fname, b_args, span.clone())
		} else {
			res_h = emit_list_method(
				cx, self_v, env_addr, HIR_NONE, tty, fname, b_args, span.clone()
			)
		}
	} else if fname == "equals" and not b_args.is_empty() {
		res_h = emit_equal(cx, self_v, b_args[0], tty, span.clone())
	} else if fname == "hash" {
		res_h = emit_hash(cx, self_v, tty, span.clone())
	} else if tty == TY_STRING and fname != "to_string" {
		res_h = emit_str_method(cx, self_v, fname, b_args, span.clone())
	} else if is_int_type(tty) {
		res_h = emit_int_method(cx, self_v, tty, fname, b_args, span.clone())
	} else if is_float_type(tty) {
		res_h = emit_float_method(cx, self_v, tty, fname, b_args, span.clone())
	} else if is_list_ty(tty) {
		res_h = emit_list_method(
			cx, self_v, HIR_NONE, HIR_NONE, tty, fname, b_args, span.clone()
		)
	} else if is_map_ty(tty) {
		res_h = emit_map_method(cx, self_v, HIR_NONE, tty, fname, b_args, span.clone())
	} else if is_set_ty(tty) {
		res_h = emit_set_method(cx, self_v, HIR_NONE, tty, fname, b_args, span.clone())
	} else if is_result_ty(tty) {
		res_h = emit_result_method(cx, self_v, tty, fname, b_args, span.clone())
	} else {
		res_h = emit_to_string(cx, self_v, tty, span.clone())
	}

	ret_ty := cx.hir.ty(res_h)
	var stmt_h UInt32 = 0

	if ret_ty == TY_VOID {
		stmt_h = cx.hir.add_node(HK_EXPR_STMT, TY_VOID, res_h, 0, span.clone())
	} else {
		stmt_h = cx.hir.add_node(HK_RETURN, TY_VOID, res_h, 0, span.clone())
	}

	bex := cx.hir.push_extra(stmt_h)
	blk_h := cx.hir.add_node(HK_BLOCK, TY_VOID, bex, 1, span.clone())
	wfid := cx.hir.funcs.length().to_uint32() or 0
	cx.body_nodes.append(AST_NONE)
	cx.body_mod_ids.append(0)
	cx.fn_decl_nodes.append(AST_NONE)
	cx.fn_substs.append(Map[String, UInt32]())
	cx.hir.funcs.append(HirFunc(
		id: wfid, name: f"__bm_{wfid}", exported: false, is_extern: false,
		purity: PURITY_TOTAL, param_names: wpnames, param_types: wptypes,
		ret_type: ret_ty, local_names: cx.local_names.clone(),
		local_types: cx.local_types.clone(), local_mut: cx.local_mut.clone(),
		local_temp: cx.local_temp.clone(), body: blk_h, span: span.clone(),
		param_is_var: wpvars, param_modes: wpmodes, param_defaults: wpdefs,
		local_is_ptr: cx.local_is_ptr.clone()
	))
	cx.locals = saved_locals
	cx.local_names = saved_lnames
	cx.local_sites = saved_lsites
	cx.local_depths = saved_ldepths
	cx.local_types = saved_ltypes
	cx.local_mut = saved_lmut
	cx.local_temp = saved_ltemp
	cx.local_is_ptr = saved_lptr
	cx.narrowed = saved_narrowed
	cx.scope_locals = saved_scope_locals
	cx.moved_locals = saved_moved
	cx.current_ret = saved_ret
	cx.current_purity = saved_purity
	cx.loop_depth = saved_loop

	fn_ty := cx.intern_fn_ty_full(b_ptypes, [], b_pmodes, ret_ty)
	return cx.hir.add_node(HK_CLOSURE, fn_ty, wfid, env_init, span)
}

fn emit_indirect_call(
	var cx &Checker, ast &Ast, callee_h UInt32, ex Int, callee &String, lenient Bool,
	span Span
) UInt32 {
	cty := c_fn_signature(cx, cx.hir.ty(callee_h))
	fi := fn_ty_idx(cty)
	ptypes := cx.hir.fn_sig_params[fi].clone()
	pvars := cx.hir.fn_sig_param_vars[fi].clone()
	ret_ty := cx.hir.fn_sig_rets[fi]

	// A `CFn[F]` is called through the C ABI, so `F` takes and returns C values.
	is_cfn := cty != cx.hir.ty(callee_h)
	if is_cfn {
		check_c_signature(cx, "CFn", ptypes.clone(), ret_ty, span.clone())
	}

	argc := ast.extra[ex].to_int()
	var args = List[UInt32]()
	var pos_count = 0
	var rejected_labels = Set[String]()
	sig_str := ptypes.map(pt => type_show(cx.hir, pt)).join(", ")

	for k in 0..argc {
		raw_a := ast.extra[ex + 1 + k]

		if ast.tag(raw_a) == NK_NAMED_ARG {
			lbl := ast.strings.get(ast.lhs(raw_a)).clone()
			rejected_labels.add(lbl.clone())
			cx.report(
				ast.span(raw_a).clone(),
				"MS3004",
				f"unknown argument {lbl}; function values take positional arguments ({sig_str}), so pass them without labels",
			)
			void check_expr(cx, ast, ast.rhs(raw_a))
			continue
		}

		if pos_count >= ptypes.length().to_int_wrapping() {
			report_extra_argument(cx, ast, raw_a)
			void check_expr(cx, ast, raw_a)
			pos_count += 1
			continue
		}

		pty := ptypes[pos_count]
		is_v := pos_count < pvars.length().to_int_wrapping() and pvars[pos_count]
		var ah UInt32 = 0

		// A call through a `CFn` reads a `.pointer()` argument as an `extern fn` call
		// does.
		c_ptr_before := cx.c_ptr_arg
		cx.c_ptr_arg = if is_cfn {
			c_ptr_arg_root(ast, raw_a)
		} else {
			AST_NONE
		}

		if is_v {
			ah = check_var_expr(cx, ast, raw_a, pty, f"arg{pos_count}", span.clone())
		} else if ast.tag(raw_a) == NK_LAMBDA and is_fn_context(pty) {
			ah = coerce_expr(
				cx, check_lambda(cx, ast, raw_a, pty, span.clone()), pty, span.clone()
			)
		} else {
			ah = coerce_expr(
				cx, check_expr_expected(cx, ast, raw_a, pty), pty, span.clone()
			)
		}

		cx.c_ptr_arg = c_ptr_before
		args.append(ah)
		pos_count += 1
	}

	known_fid := if cx.hir.tag(callee_h) == HK_LOCAL_GET {
		cx.known_callees.get(f"{cx.current_fn}#{cx.hir.lhs(callee_h)}")
	} else {
		null
	}

	for k in pos_count..(if lenient { 0 } else { ptypes.length().to_int_wrapping() }) {
		if (
			known_fid != null
			and known_fid.to_int() < cx.hir.funcs.length().to_int_wrapping()
			and k < cx.hir.funcs[
				known_fid.to_int()
			].param_names.length().to_int_wrapping()
			and rejected_labels.contains(
				cx.hir.funcs[known_fid.to_int()].param_names[k]
			)
		) {
			continue
		}

		report_missing_positional(
			cx, span.clone(), k + 1, type_show(cx.hir, ptypes[k]), callee
		)
	}

	hir_ex := cx.hir.push_extra(args.length().to_uint32() or 0)
	for a in args { void cx.hir.push_extra(a) }
	return cx.hir.add_node(HK_INDIRECT_CALL, ret_ty, callee_h, hir_ex, span)
}

// The arm binding `name` to the value a nullable scrutinee holds, for a bare name.
fn nullable_arm_binding(
	var cx &Checker, name &String, scrut_ty, scrut_lid UInt32, span &Span
) UInt32 {
	if name != "_" {
		cx.check_shadow(name, cx.block_depth() + 1, span.clone(), false)
	}

	bty := nullable_inner(scrut_ty)
	lid := cx.declare_local(name, bty, false)
	sget := cx.hir.add_node(HK_LOCAL_GET, scrut_ty, scrut_lid, 0, span.clone())
	bval := cx.hir.add_node(HK_NULLABLE_UNWRAP, bty, sget, 0, span.clone())
	return cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, lid, bval, span.clone())
}

// A method written over a receiver pattern (`fn Box[fn(Int) T].apply`) serves an
// instance whose type arguments fit the pattern; the names the pattern leaves open are
// what the instance's arguments bind. Answers the substitution, or null when the
// instance is not one the method serves.
fn match_receiver_patterns(
	var cx &Checker, mast &Ast, mod_id Int, patterns &List[UInt32], names &List[String],
	targs &List[UInt32], base_subst &Map[String, UInt32]
) Map[String, UInt32]? {
	cx.type_subst = base_subst.clone()

	var open_names = Map[String, Bool]()
	for name in names {
		if base_subst.contains(name) or cx.resolve_type(name) == TY_ERROR {
			open_names[name.clone()] = true
		}
	}

	var inferred = Map[String, UInt32]()

	for pi in 0..patterns.length().to_int_wrapping() {
		if pi >= targs.length().to_int_wrapping() { return null }

		void infer_type_bindings(
			cx, mast, mod_id, patterns[pi], targs[pi], open_names, inferred
		)
	}

	if open_names.keys().any(n => not inferred.contains(n)) { return null }

	var subst = base_subst.clone()
	for entry in inferred.entries() {
		subst[entry.key.clone()] = entry.value
	}

	// The pattern, read under what it bound, must be the instance's own argument.
	cx.type_subst = subst.clone()

	for pi in 0..patterns.length().to_int_wrapping() {
		if pi >= targs.length().to_int_wrapping() { return null }
		if resolve_type_node(cx, mast, patterns[pi]) != targs[pi] { return null }
	}

	return subst
}

export fn populate_enum_cases(var cx &Checker, ast &Ast, decl, eid UInt32) Void {
	ex := ast.rhs(decl).to_int()
	cc := ast.extra[ex + 1].to_int()
	var cnames = List[String]()
	var cftypes = List[List[UInt32]]()
	var flat_tys = List[UInt32]()
	var flat_offs = List[UInt32]()
	var flat_names = List[String]()
	var cursor = ex + 2

	for _ci in 0..cc {
		cname := ast.strings.get(ast.extra[cursor]).clone()
		cnt := ast.extra[cursor + 1].to_int()
		cursor += 2
		flat_offs.append(flat_tys.length().to_uint32() or 0)

		var ftys = List[UInt32]()

		for _fi in 0..cnt {
			ft_node := ast.extra[cursor + 1]
			flat_names.append(ast.strings.get(ast.extra[cursor]).clone())
			cursor += 2

			ft := if ft_node != AST_NONE {
				resolve_type_node(cx, ast, ft_node)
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
	cx.hir.enums[eid.to_int()].flat_field_names = flat_names
}

// Whether `ty` is a case of a generic enum that fixed none of its arguments: the base
// enum's own type, which an instance of the same enum can replace.
fn is_unfixed_enum(cx &Checker, ty UInt32) Bool {
	if not is_enum_ty(ty) { return false }

	eid := enum_idx(ty).to_uint32() or 0
	if cx.hir.enums[eid.to_int()].generic_base != null { return false }

	decl := cx.enum_decl_nodes.get(eid) or AST_NONE
	mi := cx.enum_mod_ids.get(eid) or 0
	if decl == AST_NONE or mi >= cx.mod_asts.length().to_int_wrapping() { return false }

	return not cx.mod_asts[mi].type_params(decl).is_empty()
}

fn is_instance_of_enum(cx &Checker, inst, base UInt32) Bool {
	if not is_enum_ty(inst) or not is_enum_ty(base) { return false }

	g := cx.hir.enums[enum_idx(inst)].generic_base
	return g != null and g == enum_idx(base).to_uint32()
}

// Among the types of values that share one type, an instance of the enum an unfixed
// case belongs to wins over that case.
fn settle_enum_ty(cx &Checker, tys &List[UInt32]) UInt32 {
	if tys.is_empty() { return TY_VOID }

	first := tys[0]
	if not is_unfixed_enum(cx, first) { return first }

	for t in tys {
		if is_instance_of_enum(cx, t, first) { return t }
	}
	return first
}

// Gives the unfixed case that supplies a branch's value the enum instance its siblings
// settled on.
fn retype_unfixed_case(var cx &Checker, node, ty UInt32) Void {
	v := branch_value_node(cx.hir, node)
	if v == HIR_NONE or cx.hir.tag(v) != HK_ENUM_INIT { return }
	if not is_instance_of_enum(cx, ty, cx.hir.ty(v)) { return }

	cx.hir.tys[v.to_int().to_uint64_wrapping()] = ty
	cx.hir.a[v.to_int().to_uint64_wrapping()] = enum_idx(ty).to_uint32() or 0

	if cx.hir.tag(node) == HK_BLOCK and node != v {
		cnt := cx.hir.b[node.to_int()].to_int()
		last := cx.hir.extra[cx.hir.a[node.to_int()].to_int() + cnt - 1]
		if cx.hir.tag(last) == HK_EXPR_STMT {
			cx.hir.tys[last.to_int().to_uint64_wrapping()] = ty
		}
	}
}

// The node building a case of enum type `ety`; one that is still the base of a generic
// enum waits for a sibling or the context to name its instance.
fn enum_case_node(var cx &Checker, ety, ex UInt32, span Span) UInt32 {
	node := cx.hir.add_node(HK_ENUM_INIT, ety, enum_idx(ety).to_uint32() or 0, ex, span)
	if is_unfixed_enum(cx, ety) { cx.unfixed_cases.append(node) }
	return node
}

// Reports each case written with no type arguments that nothing fixed by the end of
// its function.
export fn report_unfixed_cases(var cx &Checker) Void {
	for node in cx.unfixed_cases.clone() {
		ty := cx.hir.ty(node)
		if not is_unfixed_enum(cx, ty) { continue }

		name := declared_name(cx.hir.enums[enum_idx(ty)].name)
		cases := cx.hir.enums[enum_idx(ty)].case_names
		cidx := cx.hir.extra[cx.hir.b[node.to_int()].to_int()].to_int()
		cx.report(
			cx.hir.spans[node.to_int()].clone(),
			"MS3080",
			f"cannot infer the type arguments of {name} for this case; annotate the binding or write them, e.g. {name}[Int].{cases[cidx]}",
		)
	}

	cx.unfixed_cases = []
}

// The enum instance a written `Choice[String]` names, or an error type when it names no
// generic enum.
fn written_enum_ty(var cx &Checker, ast &Ast, apply UInt32) UInt32 {
	target := ast.lhs(apply)
	if ast.tag(target) != NK_IDENT { return TY_ERROR }

	eid := cx.enum_id(ast.strings.get(ast.lhs(target)).clone())
	ex := ast.rhs(apply).to_int()
	targs := (0..ast.extra[ex].to_int()).map(
		k => resolve_type_node(cx, ast, ast.extra[ex + 1 + k])
	)

	// An argument that names nothing is reported where it is written, whatever the
	// head is.
	for k in 0..targs.length().to_int_wrapping() {
		if targs[k] == TY_ERROR {
			check_type_node_unknowns(cx, ast, ast.extra[ex + 1 + k])
		}
	}
	if eid == null or targs.any(t => t == TY_ERROR) { return TY_ERROR }

	return instantiate_enum(cx, eid, targs)
}

// The declared name of the enum `ty` is, or an instance of.
fn enum_decl_name(cx &Checker, ty UInt32) String {
	en := cx.hir.enums[enum_idx(ty)]
	base := en.generic_base or enum_idx(ty).to_uint32() or 0
	return declared_name(cx.hir.enums[base.to_int()].name)
}

// Whether the arm pattern is written with a qualifier: `Type.case` or `Type.case(...)`.
fn pattern_is_qualified(ast &Ast, pat UInt32) Bool {
	if ast.tag(pat) == NK_MEMBER { return true }
	return ast.tag(pat) == NK_CALL_EXPR and ast.tag(ast.lhs(pat)) == NK_MEMBER
}

// Whether a pattern written `Choice[String].Found(v)` names an instance other than the
// one matched.
fn pattern_names_other_instance(var cx &Checker, ast &Ast, pat, scrut_ty UInt32) Bool {
	var recv = AST_NONE

	if ast.tag(pat) == NK_MEMBER {
		recv = ast.lhs(pat)
	} else if ast.tag(pat) == NK_CALL_EXPR and ast.tag(ast.lhs(pat)) == NK_MEMBER {
		recv = ast.lhs(ast.lhs(pat))
	}

	if recv == AST_NONE or ast.tag(recv) != NK_TYPE_APPLY { return false }

	written := written_enum_ty(cx, ast, recv)
	return written != TY_ERROR and written != scrut_ty
}

// The written payload type of each field of case `cidx`, as nodes of the enum's AST.
fn enum_case_payload_nodes(ast &Ast, decl UInt32, cidx Int) List[UInt32] {
	ex := ast.rhs(decl).to_int()
	var cursor = ex + 2
	var found = List[UInt32]()

	for ci in 0..ast.extra[ex + 1].to_int() {
		cnt := ast.extra[cursor + 1].to_int()
		cursor += 2

		for _fi in 0..cnt {
			if ci == cidx { found.append(ast.extra[cursor + 1]) }
			cursor += 2
		}
	}

	return found
}

// The instance of generic enum `eid` that case `cidx` builds from its checked
// arguments: the one the context expects, else the one its payload types bind. The
// base enum's own type answers a case that fixes nothing.
fn enum_case_instance(
	var cx &Checker, eid UInt32, cidx Int, args &List[UInt32], expected UInt32
) UInt32 {
	base_ty := TY_ENUM_BASE + eid
	decl := cx.enum_decl_nodes.get(eid) or AST_NONE
	mi := cx.enum_mod_ids.get(eid) or 0
	if decl == AST_NONE or mi >= cx.mod_asts.length().to_int_wrapping() {
		return base_ty
	}

	tparams := cx.mod_asts[mi].type_params(decl)
	if tparams.is_empty() { return base_ty }

	if is_enum_ty(expected) {
		g := cx.hir.enums[enum_idx(expected)].generic_base
		if g != null and g == eid { return expected }
	}

	mast := cx.mod_asts[mi].clone()
	var open_names = Map[String, Bool]()
	for tp in tparams {
		open_names[tp.clone()] = true
	}

	var inferred = Map[String, UInt32]()
	payloads := enum_case_payload_nodes(mast, decl, cidx)

	for k in 0..args.length().to_int_wrapping() {
		if k >= payloads.length().to_int_wrapping() { break }

		void infer_type_bindings(
			cx, mast, mi, payloads[k], cx.hir.ty(args[k]), open_names, inferred
		)
	}

	if tparams.any(tp => not inferred.contains(tp)) { return base_ty }

	return instantiate_enum(cx, eid, tparams.map(tp => inferred[tp.clone()]))
}

// The generic enum `expected` names for a case written on `ename`, else no expectation.
fn expected_instance_of(cx &Checker, eid, expected UInt32) UInt32 {
	if not is_enum_ty(expected) { return TY_ERROR }

	g := cx.hir.enums[enum_idx(expected)].generic_base
	if g != null and g == eid { return expected }

	return TY_ERROR
}

// The enum `base_eid` applied to `targs`: its cases read with the parameters bound, one
// entry per distinct argument list, so `Opt[Int]` and `Opt[String]` are different
// types.
export fn instantiate_enum(
	var cx &Checker, base_eid UInt32, targs &List[UInt32]
) UInt32 {
	base_ty := TY_ENUM_BASE + base_eid
	decl := cx.enum_decl_nodes.get(base_eid) or AST_NONE
	mi := cx.enum_mod_ids.get(base_eid) or 0
	if decl == AST_NONE or mi >= cx.mod_asts.length().to_int_wrapping() {
		return base_ty
	}

	tparams := cx.mod_asts[mi].type_params(decl)
	if tparams.is_empty() or targs.is_empty() { return base_ty }

	cache_key := f"{base_eid}__{targs_key(targs)}"
	cached := cx.mono_enums.get(cache_key)
	if cached != null { return TY_ENUM_BASE + cached }

	ast := cx.mod_asts[mi].clone()
	base_en := cx.hir.enums[base_eid.to_int()].clone()
	eid := cx.hir.enums.length().to_uint32() or 0
	mono_name := f"{base_en.name}__M{targs_key(targs)}"
	cx.mono_enums[cache_key] = eid
	cx.hir.enums.append(HirEnum(
		eid, mono_name.clone(), [], [], [], [], is_data: base_en.is_data,
		generic_base: base_eid, type_args: targs.clone()
	))

	var new_subst = Map[String, UInt32]()
	for k in 0..tparams.length().to_int_wrapping() {
		if k < targs.length().to_int_wrapping() {
			new_subst[tparams[k].clone()] = targs[k]
		}
	}

	saved_subst := cx.type_subst
	saved_mod := cx.scope_mod
	cx.type_subst = new_subst.clone()
	if mi < cx.scopes.length().to_int_wrapping() { cx.scope_mod = mi }
	populate_enum_cases(cx, ast, decl, eid)

	emrefs := collect_enum_method_decls(cx, base_eid, base_en.name)
	if not emrefs.is_empty() {
		instantiate_type_methods(
			cx, emrefs, TY_ENUM_BASE + eid, mono_name, targs, new_subst
		)
	}
	cx.type_subst = saved_subst
	cx.scope_mod = saved_mod
	return TY_ENUM_BASE + eid
}

fn collect_enum_method_decls(
	cx &Checker, base_eid UInt32, base_name &String
) List[MethodDeclRef] {
	var out = List[MethodDeclRef]()

	for mi in 0..cx.mod_asts.length().to_int_wrapping() {
		mast := cx.mod_asts[mi]

		for decl in mast.decls {
			if mast.tag(decl) != NK_FN_DECL { continue }

			ex := mast.rhs(decl).to_int()
			pcount := mast.extra[ex + 2].to_int()
			recv_idx := ex + 3 + pcount * 2 + 1
			if (
				recv_idx >= mast.extra.length().to_int_wrapping()
				or mast.extra[recv_idx] == 0
			) {
				continue
			}

			rname := mast.strings.get(mast.extra[recv_idx]).clone()
			reid := if mi < cx.scopes.length().to_int_wrapping() {
				cx.scopes[mi].enums.get(rname)
			} else {
				cx.enum_id(rname)
			}
			if reid == base_eid or (reid == null and rname == declared_name(base_name)) {
				out.append(MethodDeclRef(mi, decl))
			}
		}
	}

	return out
}

fn fill_default_type_args(var cx &Checker, s_id UInt32, var targs &List[UInt32]) Bool {
	bi := s_id.to_int()
	if bi >= cx.struct_decl_nodes.length().to_int_wrapping() { return true }

	decl := cx.struct_decl_nodes[bi]
	s_mi := cx.struct_mod_ids[bi]
	if decl == AST_NONE or s_mi < 0 or s_mi >= cx.mod_asts.length().to_int_wrapping() {
		return true
	}

	s_infos := cx.mod_asts[s_mi].type_param_info(decl)
	if targs.length() >= s_infos.length() { return true }

	s_ast := cx.mod_asts[s_mi].clone()
	prev_mod := cx.scope_mod
	prev_subst := cx.type_subst.clone()
	if s_mi < cx.scopes.length().to_int_wrapping() { cx.scope_mod = s_mi }

	var subst = prev_subst.clone()
	for j in 0..targs.length().to_int_wrapping() {
		subst[s_infos[j].name.clone()] = targs[j]
	}

	var all_ok = true

	for k in targs.length()..s_infos.length() {
		if s_infos[k].default != AST_NONE {
			cx.type_subst = subst.clone()

			dt := resolve_type_node(cx, s_ast, s_infos[k].default)
			if dt == TY_ERROR { all_ok = false }
			targs.append(dt)
			subst[s_infos[k].name.clone()] = dt
		}
	}

	cx.type_subst = prev_subst
	cx.scope_mod = prev_mod
	return all_ok
}

export fn instantiate_struct(
	var cx &Checker, base_sid UInt32, targs &List[UInt32]
) UInt32 {
	bi := base_sid.to_int()
	if bi >= cx.struct_decl_nodes.length().to_int_wrapping() {
		return TY_STRUCT_BASE + base_sid
	}

	decl := cx.struct_decl_nodes[bi]
	mi := cx.struct_mod_ids[bi]
	if decl == AST_NONE or mi >= cx.mod_asts.length().to_int_wrapping() {
		return (TY_STRUCT_BASE + base_sid)
	}

	tparams := cx.mod_asts[mi].type_params(decl)
	if tparams.is_empty() or targs.is_empty() { return TY_STRUCT_BASE + base_sid }
	if cx.unbounded_structs.contains(base_sid) { return TY_STRUCT_BASE + base_sid }

	tkey := targs_key(targs)
	cache_key := f"{bi}__{tkey}"
	cached := cx.mono_structs.get(cache_key)
	if cached != null { return TY_STRUCT_BASE + cached }

	ast := cx.mod_asts[mi].clone()
	base_st := cx.hir.structs[bi].clone()
	mono_sid := cx.hir.structs.length().to_uint32() or 0
	mono_name := f"{base_st.name}__M{tkey}"
	cx.mono_structs[cache_key] = mono_sid
	cx.hir.structs.append(HirStruct(
		mono_sid,
		mono_name.clone(),
		[],
		[],
		is_iface: base_st.is_iface,
		generic_base: base_sid,
		type_args: targs.clone(),
		field_borrows: base_st.field_borrows.clone(),
		// A C pointer (`Ptr[T]`) is one word whatever `T` is.
		is_word: base_st.is_word,
		is_foreign: base_st.is_foreign,
		is_c_ptr: base_st.is_c_ptr,
		is_c_memory: base_st.is_c_memory,
		is_c_fn: base_st.is_c_fn,
		is_c_struct: base_st.is_c_struct,
	))

	if base_st.is_word {
		cx.hir.structs[mono_sid.to_int()].field_names = base_st.field_names.clone()
		cx.hir.structs[mono_sid.to_int()].field_types = base_st.field_types.clone()
	}

	cx.struct_decl_nodes.append(AST_NONE)
	cx.struct_mod_ids.append(mi)
	cx.struct_method_decls.append([])
	if base_st.is_iface { cx.iface_types[TY_STRUCT_BASE + mono_sid] = true }

	var new_subst = Map[String, UInt32]()
	var k = 0

	while (
		k < tparams.length().to_int_wrapping() and k < targs.length().to_int_wrapping()
	) {
		new_subst[tparams[k].clone()] = targs[k]
		k += 1
	}

	saved_subst := cx.type_subst
	saved_mod := cx.scope_mod
	cx.type_subst = new_subst.clone()
	if mi < cx.scopes.length().to_int_wrapping() { cx.scope_mod = mi }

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
					resolve_type_node(cx, ast, pt_node)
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
				resolve_type_node(cx, ast, mret_node)
			} else {
				cx.resolve_type(mret_name)
			}
			mmangled := f"{mono_name}__{mname}"
			mid_fn := cx.hir.funcs.length().to_uint32() or 0
			cx.method_fns[mmangled.clone()] = mid_fn
			cx.hir.structs[mono_sid.to_int()].iface_methods.append(mid_fn)
			cx.body_nodes.append(AST_NONE)
			cx.body_mod_ids.append(mi)
			cx.fn_decl_nodes.append(mdecl)
			cx.fn_substs.append(Map[String, UInt32]())
			cx.hir.funcs.append(HirFunc(
				id: mid_fn, name: mmangled, exported: true, is_extern: true,
				purity: PURITY_EFFECTFUL, param_names: mpnames, param_types: mptypes,
				ret_type: mret_ty, ret_borrow: ret_is_borrow(ast, mex, mpcount),
				local_names: [], local_types: [], local_mut: [], body: HIR_NONE,
				span: ast.span(mdecl).clone(), param_is_var: mpvars,
				param_modes: iface_param_modes(ast, mdecl, mpcount),
				param_defaults: mpdefs
			))
		}
	} else if ast.tag(decl) == NK_TYPE_DECL {
		ex := ast.rhs(decl).to_int()
		fc := ast.extra[ex + 1].to_int()
		var fnames = List[String]()
		var ftypes = List[UInt32]()
		var fdefs = List[UInt32]()

		// A default may name the fields before it, as a declared record's does; it
		// is checked in a scope of its own and left to the call when it reads one.
		saved_locals := cx.locals
		saved_lnames := cx.local_names
		saved_lsites := cx.local_sites
		saved_ldepths := cx.local_depths
		saved_ltypes := cx.local_types
		saved_lmut := cx.local_mut
		saved_ltemp := cx.local_temp
		saved_lptr := cx.local_is_ptr
		saved_narrowed := cx.narrowed
		saved_scope_locals := cx.scope_locals
		saved_moved := cx.moved_locals
		cx.locals = Map[String, UInt32]()
		cx.local_names = []
		cx.local_sites = []
		cx.local_depths = []
		cx.local_types = []
		cx.local_mut = []
		cx.local_temp = []
		cx.local_is_ptr = []
		cx.narrowed = Map[String, UInt32]()
		cx.scope_locals = []
		cx.moved_locals = Map[UInt32, Bool]()

		for fi in 0..fc {
			fname := ast.strings.get(ast.extra[ex + 2 + fi * 3]).clone()
			fnames.append(fname.clone())

			ft_node := ast.extra[ex + 2 + fi * 3 + 1]
			fd_node := ast.extra[ex + 2 + fi * 3 + 2]
			ft := if ft_node != AST_NONE {
				resolve_type_node(cx, ast, ft_node)
			} else {
				TY_INT
			}
			ftypes.append(ft)

			start_n := cx.hir.tags.length()
			var val = HIR_NONE
			if fd_node != AST_NONE {
				val = coerce_expr(
					cx, check_expr(cx, ast, fd_node), ft, ast.span(decl).clone()
				)
			}
			for ni in start_n..cx.hir.tags.length() {
				if cx.hir.tags[ni] == HK_LOCAL_GET { val = HIR_NONE }
			}
			fdefs.append(val)
			void cx.declare_local(fname, ft, true)
		}

		cx.locals = saved_locals
		cx.local_names = saved_lnames
		cx.local_sites = saved_lsites
		cx.local_depths = saved_ldepths
		cx.local_types = saved_ltypes
		cx.local_mut = saved_lmut
		cx.local_temp = saved_ltemp
		cx.local_is_ptr = saved_lptr
		cx.narrowed = saved_narrowed
		cx.scope_locals = saved_scope_locals
		cx.moved_locals = saved_moved
		cx.hir.structs[mono_sid.to_int()].field_names = fnames
		cx.hir.structs[mono_sid.to_int()].field_types = ftypes
		cx.hir.structs[mono_sid.to_int()].field_defaults = fdefs

		mrefs := cx.struct_method_decls[bi].clone()
		instantiate_type_methods(
			cx, mrefs, TY_STRUCT_BASE + mono_sid, mono_name, targs, new_subst
		)
	} else if ast.tag(decl) == NK_EXTERN_TYPE {
		// The operations of a generic extern type (`Ptr[T].read`) serve each instance.
		mrefs := cx.struct_method_decls[bi].clone()
		instantiate_type_methods(
			cx, mrefs, TY_STRUCT_BASE + mono_sid, mono_name, targs, new_subst
		)
	}

	cx.type_subst = saved_subst
	cx.scope_mod = saved_mod
	return TY_STRUCT_BASE + mono_sid
}

fn instantiate_type_methods(
	var cx &Checker, mrefs &List[MethodDeclRef], rty UInt32, mono_name &String,
	targs &List[UInt32], base_subst &Map[String, UInt32]
) Void {
	var new_subst = base_subst.clone()
	new_subst["Self"] = rty
	cx.type_subst["Self"] = rty

	for mref in mrefs {
		mast := cx.mod_asts[mref.mod_id].clone()
		mdecl := mref.decl

		// A method names the receiver's arguments its own way: `fn Box[U].get`
		// reads the first as `U`, and `fn Box[Int].get` serves only a `Box[Int]`.
		var msubst = new_subst.clone()
		var serves = true
		cx.type_subst = new_subst.clone()

		mrecv := mast.type_params(mdecl)
		rpatterns := mast.receiver_args(mdecl)

		if not rpatterns.is_empty() {
			matched := match_receiver_patterns(
				cx, mast, mref.mod_id, rpatterns, mrecv, targs, new_subst
			)
			if matched == null { continue }

			msubst = matched

			for ri in 0..mast.receiver_type_param_count(mdecl) {
				if ri >= mrecv.length().to_int_wrapping() { break }

				rname := mrecv[ri].clone()

				if not msubst.contains(rname) {
					known := cx.resolve_type(rname)
					if known != TY_ERROR { msubst[rname] = known }
				}
			}
		}

		for ri in 0..(
			if rpatterns.is_empty() {
				mast.receiver_type_param_count(mdecl)
			} else {
				0
			}
		) {
			if (
				ri >= mrecv.length().to_int_wrapping()
				or ri >= targs.length().to_int_wrapping()
			) {
				break
			}

			rname := mrecv[ri].clone()
			known := cx.resolve_type(rname)

			if new_subst.contains(rname) or known == TY_ERROR {
				msubst[rname] = targs[ri]
			} else if known != targs[ri] {
				serves = false
			} else {
				msubst[rname] = known
			}
		}

		if serves {
			minfos := mast.type_param_info(mdecl)

			for ri in 0..minfos.length().to_int_wrapping() {
				if (
					ri >= mrecv.length().to_int_wrapping()
					or ri >= targs.length().to_int_wrapping()
				) {
					break
				}

				for bnode in minfos[ri].bounds {
					bname := mast.strings.get(mast.lhs(bnode)).clone()

					if not satisfies(cx, targs[ri], bname) {
						serves = false
						break
					}
				}

				if not serves { break }
			}
		}

		if not serves { continue }

		cx.type_subst = msubst.clone()

		raw_mname := mast.strings.get(mast.lhs(mdecl)).clone()
		mex := mast.rhs(mdecl).to_int()
		mret_name := mast.strings.get(mast.extra[mex]).clone()
		mflags := mast.extra[mex + 1]
		mpcount := mast.extra[mex + 2].to_int()
		mbody := mast.extra[mex + 3 + mpcount * 2]

		// A bodiless operation of a C pointer or CMemory is the compiler's own
		// (`c_ops.ms`).
		is_cmem := is_struct_ty(rty) and cx.hir.structs[struct_idx(rty)].is_c_memory
		c_sym := if is_cmem { f"ms_c_cmemory_{raw_mname}" } else { f"ms_c_ptr_{raw_mname}" }
		c_op := if (
			(is_c_pointer(cx, rty) or is_cmem) and mast.tag(mbody) == NK_BLOCK
			and mast.rhs(mbody) == 0
		) {
			c_op_of(c_sym)
		} else {
			C_OP_NONE
		}
		is_c_op := c_op != C_OP_NONE
		is_ext := is_extern_flag(mflags) or is_c_op
		var mpnames = ["self"]
		var mptypes = [rty]
		var mpvars = [is_recv_var_flag(mflags)]
		var mpdefs = [HIR_NONE]
		var mpmodes = List[UInt32]()
		mpmodes.append(
			if is_recv_move_flag(mflags) {
				1
			} else if is_recv_hold_flag(mflags) {
				2
			} else {
				0
			}
		)

		for pi in 0..mpcount {
			pn := mast.strings.get(mast.extra[mex + 3 + pi * 2]).clone()
			pt_name := mast.strings.get(mast.extra[mex + 4 + pi * 2]).clone()
			pt_node := read_fn_param_type_node(mast, mex, mpcount, pi)
			pt := if pt_node != AST_NONE {
				resolve_type_node(cx, mast, pt_node)
			} else {
				cx.resolve_type(pt_name)
			}
			mpnames.append(pn)
			mptypes.append(pt)
			mpvars.append(read_fn_param_var(mast, mex, mpcount, pi))
			mpmodes.append(mast.fn_param_mode(mdecl, pi))
			mpdefs.append(HIR_NONE)
		}

		mret_node := read_fn_ret_node(mast, mex, mpcount)
		mret_ty := if mret_node != AST_NONE {
			resolve_type_node(cx, mast, mret_node)
		} else {
			cx.resolve_type(mret_name)
		}
		mmangled := f"{mono_name}__{raw_mname}"
		mid_fn := cx.hir.funcs.length().to_uint32() or 0
		cx.method_fns[mmangled.clone()] = mid_fn

		has_unbound := mrecv.any(tp => not msubst.contains(tp))
		cx.body_nodes.append(if has_unbound { AST_NONE } else { mbody })
		cx.body_mod_ids.append(mref.mod_id)
		cx.fn_decl_nodes.append(mdecl)
		cx.fn_substs.append(msubst.clone())
		if raw_mname == "close" {
			cx.pending_funcs.append(mid_fn)
		}
		cx.hir.funcs.append(HirFunc(
			id: mid_fn,
			name: if is_c_op { c_sym } else { mmangled },
			c_op: c_op,
			exported: (mflags % 2) == 1,
			is_extern: is_ext,
			purity: if is_ext {
				PURITY_EFFECTFUL
			} else {
				PURITY_TOTAL
			},
			param_names: mpnames,
			param_types: mptypes,
			ret_type: mret_ty,
			ret_borrow: ret_is_borrow(mast, mex, mpcount),
			local_names: [],
			local_types: [],
			local_mut: [],
			body: HIR_NONE,
			span: mast.span(mdecl).clone(),
			param_is_var: mpvars,
			param_modes: mpmodes,
			param_defaults: mpdefs,
		))
	}
}

// The capacity hint of a collection constructor (`List[Int](reserve: n)`), checked as
// an
// `Int?`; `HIR_NONE` when none is written.
fn reserve_hint(var cx &Checker, ast &Ast, call UInt32) UInt32 {
	ex := ast.rhs(call).to_int()

	// Only `reserve:` is taken; a positional argument has no parameter to fill.
	for k in 0..ast.extra[ex].to_int() {
		extra := ast.extra[ex + 1 + k]

		if ast.tag(extra) != NK_NAMED_ARG {
			void check_expr(cx, ast, extra)
			report_extra_argument(cx, ast, extra)
		}
	}

	if ast.extra[ex] != 1 { return HIR_NONE }

	arg := ast.extra[ex + 1]
	if ast.tag(arg) != NK_NAMED_ARG { return HIR_NONE }

	value := check_expr(cx, ast, ast.rhs(arg))
	wanted := make_nullable_ty(TY_INT)
	hint := coerce_expr(cx, value, wanted, ast.span(arg).clone())
	found := cx.hir.ty(hint)
	if found != wanted and not cx.has_error_ty(found) {
		cx.report(
			ast.span(arg).clone(),
			"MS3001",
			f"expected {type_show(cx.hir, wanted)}, found {type_show(cx.hir, found)} in `reserve`",
		)
	}
	return hint
}

// Whether the checker is currently inside a function body (`cx.active_fn` retains the
// last checked function index after body checking finishes, when
// `specialise_unused_generics` runs; `body` is assigned only once `check_block`
// returns).
fn is_checking_active_fn(cx &Checker) Bool {
	at := cx.active_fn
	if (
		at < 0 or at >= cx.hir.funcs.length().to_int_wrapping()
		or at >= cx.body_nodes.length().to_int_wrapping()
	) {
		return false
	}

	return (
		not cx.hir.funcs[at].is_extern and cx.body_nodes[at] != AST_NONE
		and cx.hir.funcs[at].body == HIR_NONE
	)
}

// Whether instantiating `decl` over `subst` repeats, deeper in a cycle of instances, an
// instance of the same generic that is being checked with other type arguments: its
// instances would never end (`grow[T]` calling `grow[List[T]]`).
fn expands_active_instance(
	cx &Checker, decl UInt32, mi Int, tparams &List[String], subst &Map[String, UInt32]
) Bool {
	if not is_checking_active_fn(cx) { return false }

	var at = cx.active_fn
	var hops = 0

	while at >= 0 and at < cx.fn_decl_nodes.length().to_int_wrapping() and hops < 64 {
		if cx.fn_decl_nodes[at] == decl and cx.body_mod_ids[at] == mi {
			active := cx.fn_substs[at]

			for name in tparams {
				a_ty := active.get(name) or TY_ERROR
				s_ty := subst.get(name) or TY_ERROR
				if cx.has_error_ty(a_ty) or cx.has_error_ty(s_ty) { continue }
				if a_ty != s_ty { return true }
			}

			return false
		}

		parent := cx.mono_parent.get(at.to_uint32() or 0)
		if parent == null { return false }

		at = parent.to_int()
		hops += 1
	}

	return false
}

fn report_expanding_application(var cx &Checker, at Span) Void {
	if at.start == 0 and at.end == 0 { return }

	for d in cx.hir.diags {
		if d.span.file == at.file and d.span.start == at.start and d.code == "MS3040" {
			return
		}
	}
	cx.report(
		at,
		"MS3040",
		"recursive generic applications must preserve their parameters; a type may refer to itself only with the same type arguments (e.g. List[Node[T]] inside Node[T])",
	)
}

fn type_node_has_tvar(ast &Ast, node UInt32, subst &Map[String, UInt32]) Bool {
	if node == AST_NONE { return false }

	tag := ast.tag(node)

	if tag == NK_TYPE_REF {
		name_id := ast.lhs(node)
		ex := ast.rhs(node).to_int()

		if name_id == 0 and ex + 1 < ast.extra.length().to_int_wrapping() {
			if type_node_has_tvar(ast, ast.extra[ex + 1], subst) { return true }
			if ast.extra[ex] == 3 and ex + 2 < ast.extra.length().to_int_wrapping() {
				return type_node_has_tvar(ast, ast.extra[ex + 2], subst)
			}

			return false
		}

		if name_id == 0 { return false }
		if subst.contains(ast.strings.get(name_id)) { return true }

		if ex + 1 < ast.extra.length().to_int_wrapping() and ast.extra[ex + 1] > 0 {
			ac := ast.extra[ex + 1].to_int()
			for i in 0..ac {
				if type_node_has_tvar(ast, ast.extra[ex + 2 + i], subst) { return true }
			}
		}

		return false
	}

	if tag == NK_TYPE_FN {
		ex := ast.lhs(node).to_int()
		pc := ast.extra[ex].to_int()
		for i in 0..pc {
			if type_node_has_tvar(ast, ast.extra[ex + 1 + i], subst) { return true }
		}
		return type_node_has_tvar(ast, ast.rhs(node), subst)
	}

	return false
}

export fn instantiate_func(
	var cx &Checker, base_fid UInt32, targs &List[UInt32]
) UInt32 => instantiate_method(cx, base_fid, targs, null)

// As `instantiate_func`; a method of a built-in generic (`fn List[T].count`) has no
// record to take its receiver type from, so the caller gives it as `recv_ty`.
export fn instantiate_method(
	var cx &Checker, base_fid UInt32, targs &List[UInt32], recv_ty UInt32?
) UInt32 {
	fi := base_fid.to_int()
	if fi >= cx.fn_decl_nodes.length().to_int_wrapping() { return base_fid }

	decl := cx.fn_decl_nodes[fi]
	mi := cx.body_mod_ids[fi]
	if decl == AST_NONE or mi >= cx.mod_asts.length().to_int_wrapping() {
		return base_fid
	}

	tparams := cx.mod_asts[mi].type_params(decl)
	if tparams.is_empty() or targs.is_empty() { return base_fid }

	tkey := targs_key(targs)
	cache_key := f"{fi}__{tkey}"
	cached := cx.mono_funcs.get(cache_key)
	if cached != null { return cached }

	ast := cx.mod_asts[mi].clone()
	var new_subst = if fi < cx.fn_substs.length().to_int_wrapping() {
		cx.fn_substs[fi].clone()
	} else {
		Map[String, UInt32]()
	}
	if recv_ty != null { new_subst["Self"] = recv_ty }

	r_count := ast.receiver_type_param_count(decl)
	var recv_bound = r_count > 0 and r_count <= tparams.length().to_int_wrapping()

	if recv_bound {
		for rk in 0..r_count {
			if not new_subst.contains(tparams[rk]) {
				recv_bound = false
				break
			}
		}
	}

	start_k := if recv_bound and targs.length().to_int_wrapping() <= tparams.length().to_int_wrapping() - r_count {
		r_count
	} else {
		0
	}
	var k = 0

	while (
		start_k + k < tparams.length().to_int_wrapping()
		and k < targs.length().to_int_wrapping()
	) {
		new_subst[tparams[start_k + k].clone()] = targs[k]
		k += 1
	}

	saved_subst := cx.type_subst
	saved_mod := cx.scope_mod
	cx.type_subst = new_subst.clone()
	if mi < cx.scopes.length().to_int_wrapping() { cx.scope_mod = mi }

	infos := ast.type_param_info(decl)

	for di in 0..tparams.length().to_int_wrapping() {
		if new_subst.contains(tparams[di]) { continue }
		if di >= infos.length().to_int_wrapping() or infos[di].default == AST_NONE {
			continue
		}

		cx.type_subst = new_subst.clone()

		dt := resolve_type_node(cx, ast, infos[di].default)

		if dt != TY_ERROR {
			new_subst[tparams[di].clone()] = dt
			cx.type_subst[tparams[di].clone()] = dt
		}
	}

	if expands_active_instance(cx, decl, mi, tparams, new_subst) {
		cx.type_subst = saved_subst
		cx.scope_mod = saved_mod
		report_expanding_application(cx, cx.call_span.clone())
		return base_fid
	}

	ex := ast.rhs(decl).to_int()
	ret_name := ast.strings.get(ast.extra[ex]).clone()
	flags := ast.extra[ex + 1]
	pcount := ast.extra[ex + 2].to_int()
	body := ast.extra[ex + 3 + pcount * 2]

	// A stub bound to a native is that native at each instance.
	is_ext := is_extern_flag(flags) or cx.hir.funcs[fi].is_extern
	var pnames = List[String]()
	var ptypes = List[UInt32]()
	var pvars = List[Bool]()
	var pmodes = List[UInt32]()
	var pdefs = List[UInt32]()
	var eff_recv = recv_ty
	if (
		eff_recv == null and not cx.hir.funcs[fi].param_names.is_empty()
		and cx.hir.funcs[fi].param_names[0] == "self"
	) {
		eff_recv = cx.hir.funcs[fi].param_types[0]
	}

	var p_has_tvar = List[Bool]()

	if eff_recv != null {
		pnames.append("self")
		ptypes.append(eff_recv or 0)
		pvars.append(is_recv_var_flag(flags))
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
		p_has_tvar.append(false)
	}

	for pi in 0..pcount {
		pn := ast.strings.get(ast.extra[ex + 3 + pi * 2]).clone()
		pt_name := ast.strings.get(ast.extra[ex + 4 + pi * 2]).clone()
		pt_node := read_fn_param_type_node(ast, ex, pcount, pi)
		pt := if pt_node != AST_NONE {
			resolve_type_node(cx, ast, pt_node)
		} else {
			cx.resolve_type(pt_name)
		}
		pnames.append(pn)
		ptypes.append(pt)
		pvars.append(read_fn_param_var(ast, ex, pcount, pi))
		pmodes.append(ast.fn_param_mode(decl, pi))
		p_has_tvar.append(
			new_subst.contains(pt_name) or type_node_has_tvar(
				ast, pt_node, new_subst
			)
		)

		// A default is checked at each call, in the scope of the module that declares
		// it.
		pdefs.append(HIR_NONE)
	}

	ret_node := read_fn_ret_node(ast, ex, pcount)
	ret_ty := if ret_node != AST_NONE {
		resolve_type_node(cx, ast, ret_node)
	} else {
		cx.resolve_type(ret_name)
	}
	base_name := cx.hir.funcs[fi].name.clone()
	mono_fid := cx.hir.funcs.length().to_uint32() or 0
	cx.mono_funcs[cache_key] = mono_fid
	if is_checking_active_fn(cx) {
		cx.mono_parent[mono_fid] = cx.active_fn.to_uint32() or 0
	}
	cx.body_nodes.append(body)
	cx.body_mod_ids.append(mi)
	cx.fn_decl_nodes.append(decl)
	cx.fn_substs.append(new_subst)
	cx.hir.funcs.append(HirFunc(
		id: mono_fid,
		name: if is_ext { base_name } else { f"{base_name}__M{tkey}" },
		exported: (flags % 2) == 1,
		is_extern: is_ext,
		c_op: cx.hir.funcs[fi].c_op,
		c_type_arg: if not targs.is_empty() {
			targs[0]
		} else {
			0
		},
		is_c_abi: cx.hir.funcs[fi].is_c_abi,
		purity: if is_ext {
			PURITY_EFFECTFUL
		} else {
			PURITY_TOTAL
		},
		param_names: pnames,
		param_types: ptypes,
		ret_type: ret_ty,
		ret_borrow: ret_is_borrow(ast, ex, pcount),
		local_names: [],
		local_types: [],
		local_mut: [],
		body: HIR_NONE,
		span: ast.span(decl).clone(),
		param_is_var: pvars,
		param_modes: pmodes,
		param_defaults: pdefs,
		is_stdlib: cx.hir.funcs[fi].is_stdlib,
		param_has_typevar: p_has_tvar,
	))
	cx.type_subst = saved_subst
	cx.scope_mod = saved_mod
	return mono_fid
}

// Resolves a type node written in module `mi` (a type parameter's default) with that
// module's names in scope.
fn resolve_in_module(var cx &Checker, mi Int, ast &Ast, node UInt32) UInt32 {
	saved_mod := cx.scope_mod
	if mi < cx.scopes.length().to_int_wrapping() { cx.scope_mod = mi }

	ty := resolve_type_node(cx, ast, node)
	cx.scope_mod = saved_mod
	return ty
}

// Binds the type parameters a lambda argument's result fixes: its parameters take the
// types already bound, and a parameter still unbound stays an error type, reported
// where the lambda is checked for real.
fn bind_from_lambda(
	var cx &Checker, callee_ast &Ast, mi Int, lam, pt_node UInt32, call_ast &Ast,
	tparam_set &Map[String, Bool], var inferred &Map[String, UInt32],
	var holes &List[UInt32]
) Bool {
	var subst = inferred.clone()
	for name in tparam_set.keys() {
		if not subst.contains(name) { subst[name.clone()] = TY_ERROR }
	}

	saved_subst := cx.type_subst
	saved_mod := cx.scope_mod
	cx.type_subst = subst
	if mi < cx.scopes.length().to_int_wrapping() { cx.scope_mod = mi }

	saved_diags := cx.hir.diags.length()
	expected := resolve_type_node(cx, callee_ast, pt_node)
	cx.type_subst = saved_subst
	cx.scope_mod = saved_mod

	// A parameter whose type is a type argument nothing has bound yet; the lambda's
	// result then rests on a guess, so it binds nothing.
	hole_mark := holes.length()
	var lam_expected = expected

	if is_fn_ty(expected) {
		fi := fn_ty_idx(expected)
		fparams := cx.hir.fn_sig_params[fi].clone()

		for k in 0..fparams.length().to_int_wrapping() {
			if fparams[k] == TY_ERROR {
				holes.append(lam)
				holes.append(k.to_uint32() or 0)
			}
		}

		fret := cx.hir.fn_sig_rets[fi]

		if (
			fret != TY_ERROR
			and (cx.has_error_ty(fret) or is_uninstantiated_generic_struct(cx, fret))
		) {
			fvars := cx.hir.fn_sig_param_vars[fi].clone()
			fmodes := cx.hir.fn_sig_param_modes[fi].clone()
			fbor := (
				fi < cx.hir.fn_sig_ret_borrows.length().to_int_wrapping()
				and cx.hir.fn_sig_ret_borrows[fi]
			)
			lam_expected = cx.intern_fn_ty_full(fparams, fvars, fmodes, TY_ERROR, fbor)
		}
	}

	lam_h := check_lambda(cx, call_ast, lam, lam_expected, call_ast.span(lam).clone())
	while cx.hir.diags.length() > saved_diags {
		void cx.hir.diags.pop()
	}
	if holes.length() > hole_mark { return false }

	lam_ty := cx.hir.ty(lam_h)
	if report_callback_result_mismatch(
		cx, call_ast, callee_ast, pt_node, lam, lam_ty, call_ast.span(lam).clone()
	) {
		return true
	}

	void infer_type_bindings(cx, callee_ast, mi, pt_node, lam_ty, tparam_set, inferred)
	return false
}

// `recv.method[T]` written where a value is wanted: the parser reads `[T]` as an index
// when no `(` or `.` follows and the type is a bare name, so a member target whose
// index names a type is the method instantiated with that type argument.
fn expr_as_type(var cx &Checker, ast &Ast, idx UInt32) UInt32 {
	tag := ast.tag(idx)

	if tag == NK_IDENT {
		iname := ast.strings.get(ast.lhs(idx)).clone()
		if cx.locals.contains(iname) or cx.scopes[cx.scope_mod].consts.contains(iname) {
			return TY_ERROR
		}

		return cx.resolve_type(iname)
	}

	if tag == NK_INDEX and ast.tag(ast.lhs(idx)) == NK_IDENT {
		bname := ast.strings.get(ast.lhs(ast.lhs(idx))).clone()
		if cx.locals.contains(bname) or cx.scopes[cx.scope_mod].consts.contains(bname) {
			return TY_ERROR
		}

		arg := expr_as_type(cx, ast, ast.rhs(idx))
		if arg == TY_ERROR { return TY_ERROR }
		if bname == "List" {
			return cx.intern_list_ty(arg)
		}
		if bname == "Set" { return intern_set_ty(cx, arg) }
	}

	return TY_ERROR
}

fn generic_fn_value(
	var cx &Checker, fname &String, targs &List[UInt32], span Span
) UInt32 {
	if cx.locals.contains(fname) { return HIR_NONE }

	f_id := cx.fn_id(fname)
	if f_id == null { return HIR_NONE }

	cx.call_span = span.clone()

	mono_fid := instantiate_func(cx, f_id, targs)
	cx.pending_funcs.append(mono_fid)
	cx.note_status_call(mono_fid)

	target := cx.hir.funcs[mono_fid.to_int()].clone()

	if target.c_op != C_OP_NONE {
		report_c_value(cx, fname, span.clone())
		return cx.hir.add_node(HK_LOCAL_GET, TY_ERROR, 0, 0, span)
	}

	sig_vars := (0..target.param_types.length().to_int_wrapping()).map(
		k => (
			k < target.param_is_var.length().to_int_wrapping()
			and target.param_is_var[k]
		)
	)
	fn_ty := cx.intern_fn_ty_full(
		target.param_types, sig_vars, target.param_modes, target.ret_type,
		target.ret_borrow
	)
	return cx.hir.add_node(HK_FN_VALUE, fn_ty, mono_fid, 0, span)
}

fn generic_method_value(var cx &Checker, ast &Ast, node UInt32, span Span) UInt32 {
	lhs := ast.lhs(node)
	idx := ast.rhs(node)
	targ := expr_as_type(cx, ast, idx)
	if targ == TY_ERROR { return HIR_NONE }

	if ast.tag(lhs) == NK_IDENT {
		fname := ast.strings.get(ast.lhs(lhs)).clone()
		return generic_fn_value(cx, fname, [targ], span)
	}

	if ast.tag(lhs) != NK_MEMBER { return HIR_NONE }

	return method_value_with_targs(cx, ast, lhs, [targ], span)
}

// `recv.method[A, B]` as a value: the method of the receiver's type, specialised to
// the receiver's own type arguments (a built-in collection's) and the written ones.
fn method_value_with_targs(
	var cx &Checker, ast &Ast, member UInt32, targs &List[UInt32], span Span
) UInt32 {
	recv_ast := ast.lhs(member)
	fname := ast.strings.get(ast.rhs(member)).clone()
	target := check_expr(cx, ast, recv_ast)
	tty := cx.hir.ty(target)
	if tty == TY_ERROR { return HIR_NONE }

	var rname = ""

	if is_struct_ty(tty) {
		rname = cx.hir.structs[struct_idx(tty)].name.clone()
	} else if is_enum_ty(tty) {
		rname = cx.hir.enums[enum_idx(tty)].name.clone()
	} else {
		rname = type_show(cx.hir, tty)
	}

	base := lookup_bound_method_fid(cx, rname, fname) or cx.lookup_method_fn(tty, fname)
	if base == null { return HIR_NONE }

	var all_targs = builtin_type_args(cx, tty)
	all_targs.extend(targs)

	inst := instantiate_method(cx, base, all_targs, tty)
	recv_sp := ast.span(recv_ast).clone()
	whole := Span(recv_sp.file, recv_sp.start, span.end)
	return try_bound_method(cx, ast, recv_ast, target, tty, fname, whole, inst)
}

// `Set(items)` and `Set[T](items)`: the set of a list's elements, which the standard
// library declares as `List.to_set`. `elem` is the element type the context fixes, or
// an error type when the list alone decides.
fn set_from_list(var cx &Checker, ast &Ast, arg, elem UInt32, span Span) UInt32 {
	list_ty := if elem != TY_ERROR {
		cx.intern_list_ty(elem)
	} else {
		TY_ERROR
	}
	list_h := if list_ty != TY_ERROR {
		coerce_expr(
			cx, check_expr_expected(cx, ast, arg, list_ty), list_ty, span.clone()
		)
	} else {
		check_expr(cx, ast, arg)
	}
	aty := cx.hir.ty(list_h)

	if not is_list_ty(aty) {
		if not cx.has_error_ty(aty) {
			cx.report(
				ast.span(arg).clone(),
				"MS3001",
				f"expected a List, found {type_show(cx.hir, aty)} (in the argument of Set); a set is built from a list of its elements",
			)
		}
		return cx.hir.add_node(HK_LOCAL_GET, TY_ERROR, 0, 0, span)
	}

	base := cx.lookup_method_fn(aty, "to_set")

	if base == null {
		cx.report(
			span.clone(), "MS2001",
			"Set(items) needs List.to_set from the standard library; it was not loaded"
		)
		return cx.hir.add_node(HK_LOCAL_GET, TY_ERROR, 0, 0, span)
	}

	inst := instantiate_method(cx, base, [cx.list_elem(aty)], aty)
	cx.pending_funcs.append(inst)
	cx.note_status_call(inst)

	cex := cx.hir.push_extra(1)
	void cx.hir.push_extra(list_h)
	return cx.hir.add_node(
		HK_CALL, cx.hir.funcs[inst.to_int()].ret_type, inst, cex, span
	)
}

// A call whose arguments and expected result leave a type parameter unbound: the
// call, then each lambda parameter that waited on one.
fn report_uninferred_type_arguments(
	var cx &Checker, call_ast, callee_ast &Ast, decl UInt32, tparams &List[String],
	targs &List[UInt32], unbound &List[String], holes &List[UInt32], span Span
) Void {
	fname := callee_ast.strings.get(callee_ast.lhs(decl)).clone()
	names := unbound.join(", ")

	// What the call fixed is shown as its type, what it did not as the parameter's
	// name.
	written := (0..tparams.length().to_int_wrapping()).map(
		k => if unbound.contains(tparams[k]) {
			tparams[k].clone()
		} else {
			type_show(cx.hir, targs[k])
		}
	).join(", ")
	noun := if unbound.length() == 1 { "argument" } else { "arguments" }
	each := if unbound.length() == 1 { "an explicit type for" } else { "explicit types for" }
	cx.report(
		span,
		"MS3080",
		f"cannot infer type {noun} {names} for {fname}; write {fname}[{written}](...) with {each} {names}; call arguments and the expected result must determine every type parameter",
	)

	var at = 0

	while at + 1 < holes.length().to_int_wrapping() {
		lam := holes[at]
		k := holes[at + 1].to_int()
		ex := call_ast.lhs(lam).to_int()
		pid := call_ast.extra[ex + 1 + k]
		if pid != 0 {
			report_uninferred_callback(
				cx, call_ast, lam, k, call_ast.strings.get(pid).clone()
			)
		}
		at += 2
	}
}

// A function argument for a callback parameter written as a function type, with another
// parameter count: reported at the argument, and it binds nothing.
fn report_callback_arity(
	var cx &Checker, callee_ast &Ast, pt_node, actual UInt32, at Span
) Bool {
	if callee_ast.tag(pt_node) != NK_TYPE_FN or not is_fn_ty(actual) { return false }

	want := callee_ast.extra[callee_ast.lhs(pt_node).to_int()].to_int()
	have := cx.hir.fn_sig_params[fn_ty_idx(actual)].length()
	if want == have.to_int_wrapping() { return false }

	cx.report(
		at,
		"MS3000",
		f"callback mismatch: the function takes {count_text(have.to_int_wrapping())} but this position expects {want}; pass a function with {count_text(want)}, or wrap it in a closure that supplies the rest",
	)
	return true
}

fn count_text(
	count Int
) String => if count == 1 { "1 parameter" } else { f"{count} parameters" }

// Readable text for a written type node (used in callback shape diagnostics).
fn format_ast_type(ast &Ast, node UInt32) String {
	if node == AST_NONE { return "Void" }

	tag := ast.tag(node)
	if tag != NK_TYPE_REF { return "_" }

	name_id := ast.lhs(node)
	ex := ast.rhs(node).to_int()

	if name_id == 0 and ex + 1 < ast.extra.length().to_int_wrapping() {
		kind := ast.extra[ex]
		if kind == 2 {
			return f"{format_ast_type(ast, ast.extra[ex + 1])}?"
		}

		if kind == 3 {
			ok_t := format_ast_type(ast, ast.extra[ex + 1])

			if (
				ex + 2 < ast.extra.length().to_int_wrapping()
				and ast.extra[ex + 2] != AST_NONE
			) {
				err_t := format_ast_type(ast, ast.extra[ex + 2])
				if err_t != "Error" { return f"Result[{ok_t}, {err_t}]" }
			}

			return f"{ok_t}!"
		}

		return "_"
	}

	if name_id == 0 { return "_" }

	name := ast.strings.get(name_id).clone()

	if ex + 1 < ast.extra.length().to_int_wrapping() and ast.extra[ex + 1] > 0 {
		tc := ast.extra[ex + 1].to_int()
		parts := (0..tc).map(k => format_ast_type(ast, ast.extra[ex + 2 + k]))
		if name == "Result" and parts.length() == 2 and parts[1] == "Error" {
			return f"{parts[0]}!"
		}

		joined := parts.join(", ")
		return f"{name}[{joined}]"
	}

	return name
}

fn ast_type_is_result(ast &Ast, node UInt32) Bool {
	if node == AST_NONE or ast.tag(node) != NK_TYPE_REF { return false }

	name_id := ast.lhs(node)
	ex := ast.rhs(node).to_int()
	if name_id == 0 and ex + 1 < ast.extra.length().to_int_wrapping() {
		return ast.extra[ex] == 3
	}
	if name_id != 0 {
		return ast.strings.get(name_id) == "Result"
	}

	return false
}

fn attach_callback_ok_fix(var cx &Checker, call_ast &Ast, val_a UInt32) Void {
	if call_ast.tag(val_a) != NK_LAMBDA { return }

	body_ast := call_ast.rhs(val_a)
	var expr_ast = AST_NONE

	if call_ast.tag(body_ast) == NK_BLOCK {
		bex := call_ast.lhs(body_ast).to_int()
		bcount := call_ast.rhs(body_ast).to_int()

		if bcount == 1 {
			st := call_ast.extra[bex]
			stag := call_ast.tag(st)
			if stag == NK_EXPR_STMT or stag == NK_RETURN {
				expr_ast = call_ast.lhs(st)
			}
		}
	} else {
		expr_ast = body_ast
	}

	if expr_ast == AST_NONE { return }

	sp := call_ast.span(expr_ast)
	if sp.file.to_int() >= cx.sources.length().to_int_wrapping() { return }

	source := cx.sources[sp.file.to_int()].clone()
	lo := sp.start.to_int()
	var hi = sp.end.to_int()
	if hi <= lo or hi > source.length().to_int_wrapping() { return }

	bytes := source.view_bytes()
	var depth = 0
	var cut = lo

	for i in lo..hi {
		b := bytes.get(i.to_uint64_wrapping())

		if b == 40 or b == 91 or b == 123 {
			depth += 1
		} else if b == 41 or b == 93 or b == 125 {
			if depth == 0 { break }

			depth -= 1
		}

		cut = i + 1
	}

	hi = cut
	if hi <= lo { return }

	last := cx.hir.diags.length().to_int_wrapping() - 1
	if last < 0 { return }

	cx.hir.diags[last].has_fix = true
	cx.hir.diags[last].fix_span = Span(sp.file, sp.start, hi.to_uint32() or sp.end)
	cx.hir.diags[last].fix_replacement = f"ok({source.slice(lo.to_uint64_wrapping(), hi.to_uint64_wrapping())})"
}

// A callback argument returning a plain T when the generic parameter expects a
// Result-returning function: reported at the argument, suppressing MS3080.
fn report_callback_result_mismatch(
	var cx &Checker, call_ast, callee_ast &Ast, pt_node, val_a, actual UInt32, at Span
) Bool {
	if callee_ast.tag(pt_node) != NK_TYPE_FN or not is_fn_ty(actual) { return false }

	want := callee_ast.extra[callee_ast.lhs(pt_node).to_int()].to_int()
	have := cx.hir.fn_sig_params[fn_ty_idx(actual)].length()
	if want != have.to_int_wrapping() { return false }

	ret_node := callee_ast.rhs(pt_node)
	if not ast_type_is_result(callee_ast, ret_node) { return false }

	actual_ret := cx.hir.fn_sig_rets[fn_ty_idx(actual)]
	if actual_ret == TY_ERROR or cx.has_error_ty(
		actual_ret
	) or is_result_ty(actual_ret) {
		return false
	}

	wanted := format_ast_type(callee_ast, ret_node)
	cx.report(
		at,
		"MS3000",
		f"the callback returns {type_show(cx.hir, actual_ret)}, but this parameter needs a function returning {wanted}; a Result-returning callback reports failure as a value, so wrap the value in ok(...), e.g. () => ok(value)",
	)
	attach_callback_ok_fix(cx, call_ast, val_a)
	return true
}

fn is_uninstantiated_generic_struct(cx &Checker, ty UInt32) Bool {
	if not is_struct_ty(ty) { return false }

	si := struct_idx(ty)
	if si >= cx.struct_decl_nodes.length().to_int_wrapping() { return false }

	decl := cx.struct_decl_nodes[si]
	if decl == AST_NONE { return false }

	mi := cx.struct_mod_ids[si]
	if mi >= cx.mod_asts.length().to_int_wrapping() { return false }

	return not cx.mod_asts[mi].type_params(decl).is_empty()
}

// The function a call of a C variadic `extern fn` goes to. Each call has its own
// signature: the declared parameters, then one per argument written after them, typed
// by the argument (an integer literal is C `int`, a fraction `double`). Every such
// instance links to the one C symbol. A call with no extra arguments, or one that does
// not check, keeps the declaration: the ordinary argument reading reports what is
// wrong.
fn variadic_instance(var cx &Checker, base UInt32, ast &Ast, ex Int) UInt32 {
	fi := base.to_int()
	info := cx.hir.funcs[fi].clone()
	if not info.is_variadic { return base }

	fixed := info.param_types.length()
	argc := ast.extra[ex].to_int()
	if argc <= fixed.to_int_wrapping() { return base }

	var ptypes = info.param_types.clone()
	var pnames = info.param_names.clone()
	var pvars = info.param_is_var.clone()
	var pmodes = info.param_modes.clone()
	var pdefs = info.param_defaults.clone()

	for k in fixed..argc.to_uint64_wrapping() {
		arg := ast.extra[ex + 1 + k.to_int_wrapping()]

		if ast.tag(arg) == NK_NAMED_ARG {
			cx.report(
				ast.span(arg).clone(), "MS3000",
				"a variadic argument takes no label; write the value alone"
			)
			return base
		}

		saved_diags := cx.hir.diags.length()
		saved_cases := cx.unfixed_cases.length()
		hint := variadic_literal_type(ast, arg)

		// A `.pointer()` argument is read as the C call reads it.
		c_ptr_before := cx.c_ptr_arg
		cx.c_ptr_arg = c_ptr_arg_root(ast, arg)

		arg_h := if hint != TY_ERROR {
			coerce_expr(
				cx, check_expr_expected(cx, ast, arg, hint), hint, ast.span(arg).clone()
			)
		} else {
			check_expr(cx, ast, arg)
		}
		cx.c_ptr_arg = c_ptr_before

		aty := cx.hir.ty(arg_h)
		failed := cx.hir.diags.length() > saved_diags or cx.has_error_ty(aty)

		// The argument is read again against the instance; this reading only types it.
		while cx.unfixed_cases.length() > saved_cases {
			void cx.unfixed_cases.pop()
		}
		while cx.hir.diags.length() > saved_diags {
			void cx.hir.diags.pop()
		}
		if failed { return base }

		if not is_c_variadic_type(cx, aty) {
			cx.report(
				ast.span(arg).clone(),
				"MS3000",
				f"variadic argument has type {type_show(cx.hir, aty)}, which C does not pass through `...`; use Int32, UInt32, Int, UInt64, Float64, or a Ptr/ConstPtr (C promotes narrower numbers, so widen first)",
			)
			return base
		}

		ptypes.append(aty)
		pnames.append(f"_va{k}")
		pvars.append(false)
		pmodes.append(0)
		pdefs.append(HIR_NONE)
	}

	var key = f"{fi}:variadic"
	for t in ptypes { key += f":{t}" }

	cached := cx.mono_funcs.get(key)
	if cached != null { return cached }

	id := cx.hir.funcs.length().to_uint32() or 0
	cx.mono_funcs[key] = id
	cx.body_nodes.append(cx.body_nodes[fi])
	cx.body_mod_ids.append(cx.body_mod_ids[fi])
	cx.fn_decl_nodes.append(cx.fn_decl_nodes[fi])
	cx.fn_substs.append(cx.fn_substs[fi].clone())

	var inst = info
	inst.id = id
	inst.param_types = ptypes
	inst.param_names = pnames
	inst.param_is_var = pvars
	inst.param_modes = pmodes
	inst.param_defaults = pdefs
	inst.is_variadic = false
	inst.variadic_fixed = fixed.to_int_wrapping()
	cx.hir.funcs.append(inst)
	return id
}

fn infer_generic_fn_call(
	var cx &Checker, base_fid UInt32, call_ast &Ast, call_ex Int,
	expected_ret UInt32 = TY_ERROR, recv_ty UInt32? = null, call_span &Span? = null,
	bounds_only Bool = false
) UInt32? {
	fi := base_fid.to_int()
	if fi >= cx.fn_decl_nodes.length().to_int_wrapping() { return base_fid }

	decl := cx.fn_decl_nodes[fi]
	if decl == AST_NONE { return base_fid }

	mi := cx.body_mod_ids[fi]
	if mi >= cx.mod_asts.length().to_int_wrapping() { return base_fid }

	tparams := cx.mod_asts[mi].type_params(decl)
	if tparams.is_empty() { return base_fid }

	// A method of a generic type is already an instance: its parameters are bound.
	// (A name the receiver pattern mentions that is a known type, like the `Int` of
	// `fn Box[fn(Int) T].apply`, binds nothing.)
	if (
		recv_ty != null
		and tparams.all(
			tp => (
				cx.fn_substs[fi].contains(tp)
				or (
					not cx.mod_asts[mi].receiver_args(decl).is_empty()
					and cx.resolve_type(tp) != TY_ERROR
				)
			)
		)
	) {
		return base_fid
	}

	callee_ast := cx.mod_asts[mi].clone()
	var tparam_set = Map[String, Bool]()
	for tp in tparams {
		tparam_set[tp.clone()] = true
	}

	cex := callee_ast.rhs(decl).to_int()
	pcount := callee_ast.extra[cex + 2].to_int()
	argc := call_ast.extra[call_ex].to_int()
	var provided = (0..pcount).map(_k => false)
	var inferred = Map[String, UInt32]()
	var lambda_args = List[UInt32]()
	var lambda_nodes = List[UInt32]()
	var empty_list_args = List[UInt32]()
	var empty_map_args = List[UInt32]()
	var holes = List[UInt32]()
	var arg_failed = false
	var pos_idx = 0
	if fi < cx.fn_substs.length().to_int_wrapping() {
		for e in cx.fn_substs[fi].entries() {
			inferred[e.key.clone()] = e.value
		}
	}

	// A method of a built-in generic reads the receiver's own parameters from the
	// receiver (`fn List[T].to_set` takes `T` from the list).
	if recv_ty != null {
		rargs := builtin_type_args(cx, recv_ty)
		for k in 0..rargs.length().to_int_wrapping() {
			if (
				k < callee_ast.receiver_type_param_count(decl)
				and k < tparams.length().to_int_wrapping()
			) {
				inferred[tparams[k].clone()] = rargs[k]
			}
		}
	}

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

		provided[slot.to_uint64_wrapping()] = true

		pt_node := read_fn_param_type_node(callee_ast, cex, pcount, slot)
		if pt_node == AST_NONE { continue }

		// A lambda takes its parameter types from the bindings the other arguments
		// and the expected result give, so it is read after them.
		if call_ast.tag(val_a) == NK_LAMBDA {
			lambda_args.append(val_a)
			lambda_nodes.append(pt_node)
			continue
		}

		if call_ast.tag(val_a) == NK_LIST_LIT and call_ast.rhs(val_a) == 0 {
			empty_list_args.append(val_a)
			continue
		}

		if call_ast.tag(val_a) == NK_MAP_LIT and call_ast.rhs(val_a) == 0 {
			empty_map_args.append(val_a)
			continue
		}

		saved_diags := cx.hir.diags.length()
		saved_cases := cx.unfixed_cases.length()
		var exp_arg = TY_ERROR

		if not inferred.is_empty() {
			saved_subst := cx.type_subst.clone()
			saved_mod := cx.scope_mod
			cx.type_subst = inferred.clone()
			cx.scope_mod = mi

			cand := resolve_type_node(cx, callee_ast, pt_node)
			cx.type_subst = saved_subst
			cx.scope_mod = saved_mod
			if cand != TY_ERROR and not cx.has_error_ty(cand) {
				exp_arg = cand
			}
		}

		arg_h := if exp_arg != TY_ERROR {
			coerce_expr(
				cx, check_expr_expected(cx, call_ast, val_a, exp_arg), exp_arg,
				call_ast.span(val_a).clone()
			)
		} else {
			check_expr(cx, call_ast, val_a)
		}
		aty := cx.hir.ty(arg_h)
		if (
			cx.hir.diags.length() > saved_diags
			or cx.unfixed_cases.length() > saved_cases or cx.has_error_ty(aty)
		) {
			arg_failed = true
		}

		// The argument is read again against the instance; this reading only binds.
		while cx.unfixed_cases.length() > saved_cases {
			void cx.unfixed_cases.pop()
		}
		while cx.hir.diags.length() > saved_diags {
			void cx.hir.diags.pop()
		}

		if report_callback_arity(
			cx, callee_ast, pt_node, aty, call_ast.span(val_a).clone()
		) {
			arg_failed = true
			continue
		}

		if report_callback_result_mismatch(
			cx, call_ast, callee_ast, pt_node, val_a, aty, call_ast.span(val_a).clone()
		) {
			arg_failed = true
			continue
		}

		if cx.has_error_ty(aty) {
			if (
				call_span != null
				and not bounds_only
				and is_fn_ty(aty)
				and callee_ast.tag(pt_node) == NK_TYPE_FN
				and infer_type_bindings(
					cx, callee_ast, mi, pt_node, aty, tparam_set, inferred
				)
			) {
				cx.report(
					call_ast.span(raw_a).clone(),
					"MS3080",
					"conflicting generic inference; arguments imply different types for one type parameter, so make them the same type or give type arguments explicitly, e.g. f[Int](...)",
				)
			}
			continue
		}

		if is_uninstantiated_generic_struct(cx, aty) {
			continue
		}

		if (
			call_span != null and not bounds_only
			and generic_arg_shape_mismatch(callee_ast, pt_node, aty, tparam_set)
		) {
			wanted := format_ast_type(callee_ast, pt_node)
			cx.report(
				call_ast.span(val_a).clone(),
				"MS3001",
				f"expected {wanted}, found {type_show(cx.hir, aty)}; the argument must be a {wanted}, and the type variables are inferred from it",
			)
			arg_failed = true
			continue
		}

		if (
			infer_type_bindings(cx, callee_ast, mi, pt_node, aty, tparam_set, inferred)
			and call_span != null and not bounds_only
		) {
			is_bare_num := (
				(
					call_ast.tag(val_a) == NK_INT_LIT
					or call_ast.tag(val_a) == NK_FLOAT_LIT
				)
				and callee_ast.tag(pt_node) == NK_TYPE_REF
				and callee_ast.lhs(pt_node) != 0
				and tparam_set.contains(
					callee_ast.strings.get(callee_ast.lhs(pt_node))
				)
			)
			if not is_bare_num {
				cx.report(
					call_ast.span(raw_a).clone(),
					"MS3080",
					"conflicting generic inference; arguments imply different types for one type parameter, so make them the same type or give type arguments explicitly, e.g. f[Int](...)",
				)
			}
		}
	}

	if expected_ret != TY_ERROR {
		var missing = false
		for tp in tparams {
			if not inferred.contains(tp) { missing = true }
		}

		if missing {
			ret_node := read_fn_ret_node(callee_ast, cex, pcount)
			if ret_node != AST_NONE {
				void infer_type_bindings(
					cx, callee_ast, mi, ret_node, expected_ret, tparam_set, inferred
				)
			}
		}
	}

	for li in 0..lambda_args.length().to_int_wrapping() {
		if bind_from_lambda(
			cx, callee_ast, mi, lambda_args[li], lambda_nodes[li], call_ast, tparam_set,
			inferred, holes
		) {
			arg_failed = true
		}
	}

	infos := callee_ast.type_param_info(decl)
	var targs = List[UInt32]()
	var unbound = List[String]()

	for k in 0..tparams.length().to_int_wrapping() {
		bound := inferred.get(tparams[k])

		if bound != null {
			targs.append(bound)
		} else if k < infos.length().to_int_wrapping() and infos[k].default != AST_NONE {
			saved_ts := cx.type_subst.clone()
			for entry in inferred.entries() {
				cx.type_subst[entry.key.clone()] = entry.value
			}
			if recv_ty != null {
				cx.type_subst["Self"] = recv_ty
			}

			dt := resolve_in_module(cx, mi, callee_ast, infos[k].default)
			cx.type_subst = saved_ts
			inferred[tparams[k].clone()] = dt
			targs.append(dt)
		} else if call_span != null {
			unbound.append(tparams[k].clone())
			targs.append(TY_ERROR)
		} else {
			targs.append(TY_ERROR)
		}
	}

	var missing_required = false

	for pi in 0..pcount {
		if provided[pi] { continue }
		if read_fn_param_default(callee_ast, cex, pcount, pi) != AST_NONE { continue }

		pt_n := read_fn_param_type_node(callee_ast, cex, pcount, pi)
		is_opt := (
			pt_n != AST_NONE
			and callee_ast.tag(pt_n) == NK_TYPE_REF
			and callee_ast.lhs(pt_n) == 0
			and callee_ast.rhs(
				pt_n
			).to_int() + 1 < callee_ast.extra.length().to_int_wrapping()
			and callee_ast.extra[callee_ast.rhs(pt_n).to_int()] == 2
		)

		if not is_opt {
			missing_required = true
			break
		}
	}

	// An argument that already failed explains an unbound type argument.
	// An expected type that is itself in error, or a function whose own result type is
	// unknown, says nothing about the type arguments.
	if (
		call_span != null and not bounds_only and not unbound.is_empty()
		and not arg_failed and (not missing_required or argc == 0)
		and cx.current_ret != TY_ERROR
		and (expected_ret == TY_ERROR or not cx.has_error_ty(expected_ret))
	) {
		if not empty_list_args.is_empty() or not empty_map_args.is_empty() {
			for el in empty_list_args {
				cx.report(
					call_ast.span(el).clone(),
					"MS3080",
					"cannot infer list element type; add an annotation, e.g. xs List[Int] := []",
				)
			}
			for em in empty_map_args {
				cx.report(
					call_ast.span(em).clone(),
					"MS3080",
					"cannot infer map key and value types; add an annotation, e.g. m Map[String, Int] := {}",
				)
			}
		} else {
			report_uninferred_type_arguments(
				cx, call_ast, callee_ast, decl, tparams, targs, unbound, holes,
				call_span.clone()
			)
		}

		if missing_required { return null }
	}

	if call_span != null {
		cx.call_span = call_span.clone()
		if report_unmet_type_bounds(cx, callee_ast, infos, targs, call_span.clone()) {
			return null
		}
	}

	return instantiate_method(cx, base_fid, targs, recv_ty)
}

// The instance of the generic record `base_sid` that `Name(args)` builds when the
// expected type names none: each type parameter is read from the argument for a field
// declared with it. A record without type parameters answers itself.
fn infer_generic_struct(
	var cx &Checker, base_sid UInt32, call_ast &Ast, call_ex Int,
	var prechecked &Map[Int, UInt32], call_span &Span
) UInt32 {
	bi := base_sid.to_int()
	if bi >= cx.struct_decl_nodes.length().to_int_wrapping() { return base_sid }

	decl := cx.struct_decl_nodes[bi]
	mi := cx.struct_mod_ids[bi]
	if decl == AST_NONE or mi >= cx.mod_asts.length().to_int_wrapping() {
		return base_sid
	}

	tparams := cx.mod_asts[mi].type_params(decl)
	if tparams.is_empty() or cx.mod_asts[mi].tag(decl) != NK_TYPE_DECL {
		return base_sid
	}

	decl_ast := cx.mod_asts[mi].clone()
	var tparam_set = Map[String, Bool]()
	for tp in tparams {
		tparam_set[tp.clone()] = true
	}

	sex := decl_ast.rhs(decl).to_int()
	fc := decl_ast.extra[sex + 1].to_int()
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

			for fi in 0..fc {
				if decl_ast.strings.get(decl_ast.extra[sex + 2 + fi * 3]) == lbl {
					slot = fi
					break
				}
			}
		} else {
			pos_idx += 1
		}

		if slot < 0 or slot >= fc { continue }

		ft_node := decl_ast.extra[sex + 2 + slot * 3 + 1]
		if ft_node == AST_NONE { continue }

		val_tag := call_ast.tag(val_a)
		var skip_lambda = false

		if val_tag == NK_LAMBDA {
			lex := call_ast.lhs(val_a).to_int()
			lpcount := call_ast.extra[lex].to_int()
			lhas_types := (
				lex + 1 + lpcount < call_ast.extra.length().to_int_wrapping()
				and call_ast.extra[lex + 1 + lpcount] == 1
			)
			skip_lambda = not lhas_types and lpcount > 0
		}

		if (
			val_tag == NK_NULL_LIT or skip_lambda
			or (val_tag == NK_LIST_LIT and call_ast.rhs(val_a) == 0)
			or (val_tag == NK_MAP_LIT and call_ast.rhs(val_a) == 0)
		) {
			continue
		}

		saved_diags := cx.hir.diags.length()
		arg_h := check_expr(cx, call_ast, val_a)
		aty := cx.hir.ty(arg_h)
		had_err := cx.hir.diags.length() > saved_diags
		while cx.hir.diags.length() > saved_diags {
			void cx.hir.diags.pop()
		}
		if not had_err and arg_h != HIR_NONE and aty != TY_ERROR {
			prechecked[ai] = arg_h
		}
		void infer_type_bindings(cx, decl_ast, mi, ft_node, aty, tparam_set, inferred)
	}

	var targs = List[UInt32]()
	var missing = false

	for tp in tparams {
		bound := inferred.get(tp)

		if bound == null {
			cx.report(
				call_span.clone(),
				"MS3080",
				f"cannot infer constructor type argument {tp}; write the type arguments, e.g. Box[Int](...), or annotate the binding",
			)
			missing = true
		} else {
			targs.append(bound)
		}
	}

	if missing { return base_sid }

	return struct_idx(instantiate_struct(cx, base_sid, targs)).to_uint32() or base_sid
}

// The target of alias `id` over `args`, one for each of its parameters: resolved in the
// alias's own module, where only those parameters are type variables.
fn resolve_alias_target(var cx &Checker, id UInt32, args &List[UInt32]) UInt32 {
	cached := resolved_alias(cx, id)
	if cached != null { return cached }

	info := cx.aliases[id.to_int()].clone()
	decl_ast := cx.mod_asts[info.mod_id].clone()

	if alias_is_resolving(cx, id) {
		cx.report(
			decl_ast.span(info.decl).clone(),
			"MS2002",
			f"type alias {info.name} refers to itself; an alias names another type, so break the cycle with a type or enum",
		)
		return TY_ERROR
	}

	var subst = Map[String, UInt32]()
	for k in 0..args.length().to_int_wrapping() {
		subst[info.params[k].clone()] = args[k]
	}

	saved_subst := cx.type_subst.clone()
	saved_mod := cx.scope_mod
	if info.mod_id < cx.scopes.length().to_int_wrapping() { cx.scope_mod = info.mod_id }
	cx.type_subst = subst
	begin_alias(cx, id)

	var ty = resolve_type_node(cx, decl_ast, decl_ast.rhs(info.decl))

	if info.mod_id == cx.c_mod_id and info.params.is_empty() {
		if os() == Os.Windows {
			if info.name == "CLong" {
				ty = TY_INT32
			} else if info.name == "CULong" {
				ty = TY_UINT32
			}
		} else if cx.c_char_unsigned {
			if info.name == "CChar" { ty = TY_UINT8 }
		}
	}

	finish_alias(cx, id, ty)
	cx.scope_mod = saved_mod
	cx.type_subst = saved_subst
	return ty
}

// `Name` or `Name[Args]` written for an alias.
fn resolve_alias_use(var cx &Checker, ast &Ast, use_node, id UInt32) UInt32 {
	info := cx.aliases[id.to_int()].clone()
	ex := ast.rhs(use_node).to_int()
	written := if ex + 1 < ast.extra.length().to_int_wrapping() {
		ast.extra[ex + 1].to_int()
	} else {
		0
	}

	if written != info.params.length().to_int_wrapping() {
		sketch := if info.params.is_empty() {
			f"{info.name} with no type arguments"
		} else {
			f"{info.name}[{(1..info.params.length() + 1).map(k => f"T{k}").join(", ")}]"
		}
		cx.report(
			ast.span(use_node).clone(),
			"MS3000",
			f"alias {info.name} takes {info.params.length()} type arguments, found {written}; write {sketch}",
		)
		return TY_ERROR
	}

	var args = List[UInt32]()

	for k in 0..written {
		arg := resolve_type_node(cx, ast, ast.extra[ex + 2 + k])
		if arg == TY_ERROR { return TY_ERROR }

		args.append(arg)
	}

	return resolve_alias_target(cx, id, args)
}

// Resolves every alias of the module being registered once, so a cycle or a bad target
// is reported where the alias is declared, used or not. An alias with parameters is
// checked where it is used.
export fn check_alias_decl(var cx &Checker, id UInt32) Void {
	if not cx.aliases[id.to_int()].params.is_empty() { return }

	void resolve_alias_target(cx, id, [])
}

// The expression of a call argument, without the `name:` it may be written with.
fn argument_value(ast &Ast, raw UInt32) UInt32 => if ast.tag(raw) == NK_NAMED_ARG {
	ast.rhs(raw)
} else {
	raw
}

// A generic type written with too few or too many type arguments (none at all
// included); reports it and returns true.
fn wrong_type_arity(var cx &Checker, ast &Ast, ty_node UInt32, name &String) Bool {
	if cx.type_subst.get(name) != null { return false }

	ex := ast.rhs(ty_node).to_int()
	written := if ex + 1 < ast.extra.length().to_int_wrapping() {
		ast.extra[ex + 1].to_int()
	} else {
		0
	}
	e_id := cx.enum_id(name)
	s_id := cx.struct_id(name)
	var decl = AST_NONE
	var mod_id = 0

	if e_id != null and cx.enum_decl_nodes.contains(e_id) {
		decl = cx.enum_decl_nodes[e_id]
		mod_id = cx.enum_mod_ids[e_id]
	} else if (
		s_id != null and s_id.to_int() < cx.struct_decl_nodes.length().to_int_wrapping()
	) {
		decl = cx.struct_decl_nodes[s_id.to_int()]
		mod_id = cx.struct_mod_ids[s_id.to_int()]
	}

	if decl == AST_NONE { return false }

	params := cx.mod_asts[mod_id].type_param_info(decl)
	required := params.filter(p => p.default == AST_NONE).length()
	if (
		params.is_empty()
		or (
			written >= required.to_int_wrapping()
			and written <= params.length().to_int_wrapping()
		)
	) {
		return false
	}

	arity := params.length()
	sketch := f"{name}[{(1..arity + 1).map(k => f"T{k}").join(", ")}]"
	shape := if required < arity {
		f"takes {required} to {arity} type arguments"
	} else {
		f"requires {arity} type arguments"
	}
	cx.report(
		ast.span(ty_node).clone(), "MS3000",
		f"{name} {shape}, found {written}; write {sketch}"
	)
	return true
}

// A set element or map key that is not Hashable (MS3021), reported at its type.
fn report_unhashable(var cx &Checker, ast &Ast, node, ty UInt32) Void {
	if ty == TY_ERROR or cx.has_error_ty(ty) or hashable(cx, ty) { return }

	cx.report(
		ast.span(node).clone(), "MS3021",
		not_hashable(cx, ty, "use a type that implements it")
	)
}

export fn resolve_type_node(var cx &Checker, ast &Ast, ty_node UInt32) UInt32 {
	if ty_node == AST_NONE { return TY_ERROR }

	if ast.tag(ty_node) == NK_TYPE_FN {
		ex := ast.lhs(ty_node).to_int()
		pc := ast.extra[ex].to_int()
		pts := (0..pc).map(k => resolve_type_node(cx, ast, ast.extra[ex + 1 + k]))
		rt_node := ast.rhs(ty_node)
		rt := if rt_node != AST_NONE {
			resolve_type_node(cx, ast, rt_node)
		} else {
			TY_VOID
		}
		pvars := (0..pc).map(k => ast.extra[ex + 1 + pc + k] >= 4)
		pmodes := (0..pc).map(k => ast.extra[ex + 1 + pc + k] % 4)
		ret_b := rt_node != AST_NONE and type_node_is_borrow(ast, rt_node)
		return cx.intern_fn_ty_full(pts, pvars, pmodes, rt, ret_b)
	}

	if ast.tag(ty_node) == NK_TYPE_ARRAY {
		span := ast.span(ty_node).clone()

		if not cx.allow_c_array {
			cx.report(
				span,
				"MS3000",
				"fixed-size array [N]T is only allowed in extern type fields; use List[T] or CMemory[T]",
			)
			return TY_ERROR
		}

		arr_len := ast.lhs(ty_node)

		if arr_len == 0 {
			cx.report(span, "MS3000", "fixed-size array length must be positive")
			return TY_ERROR
		}

		elem := resolve_type_node(cx, ast, ast.rhs(ty_node))
		if elem == TY_ERROR { return TY_ERROR }

		for sid in 0..cx.hir.structs.length().to_int_wrapping() {
			st := cx.hir.structs[sid]
			if st.c_array_len == arr_len and st.c_array_elem == elem {
				return TY_STRUCT_BASE + (sid.to_uint32() or 0)
			}
		}

		sid := cx.hir.structs.length().to_uint32() or 0
		n := arr_len.to_int()
		var fnames = List[String]()
		var ftypes = List[UInt32]()

		for k in 0..n {
			fnames.append(f"_{k}")
			ftypes.append(elem)
		}

		cx.hir.structs.append(HirStruct(
			id: sid, name: f"__c_arr_{arr_len}_{elem}", field_names: fnames,
			field_types: ftypes, is_c_struct: true, c_array_len: arr_len,
			c_array_elem: elem
		))
		return TY_STRUCT_BASE + sid
	}

	if ast.tag(ty_node) != NK_TYPE_REF { return TY_ERROR }

	name_id := ast.lhs(ty_node)
	ex := ast.rhs(ty_node).to_int()

	if (
		name_id == 0 and ex + 1 < ast.extra.length().to_int_wrapping()
		and ast.extra[ex] == 2
	) {
		inner := resolve_type_node(cx, ast, ast.extra[ex + 1])
		return if inner != TY_ERROR { make_nullable_ty(inner) } else { TY_ERROR }
	}

	if (
		name_id == 0 and ex + 1 < ast.extra.length().to_int_wrapping()
		and ast.extra[ex] == 3
	) {
		inner := resolve_type_node(cx, ast, ast.extra[ex + 1])
		if inner == TY_ERROR { return TY_ERROR }

		if (
			ex + 2 < ast.extra.length().to_int_wrapping()
			and ast.extra[ex + 2] != AST_NONE
		) {
			err_t := resolve_type_node(cx, ast, ast.extra[ex + 2])
			return if err_t != TY_ERROR {
				cx.intern_result_ty(inner, err_t)
			} else {
				TY_ERROR
			}
		}

		return cx.make_result_ty(inner)
	}

	if name_id != 0 {
		name := ast.strings.get(name_id).clone()
		if (
			name == "Error"
			and (
				ex + 1 >= ast.extra.length().to_int_wrapping() or ast.extra[ex + 1] == 0
			)
		) {
			return cx.error_ty()
		}

		if (
			name == "List" and ex + 2 < ast.extra.length().to_int_wrapping()
			and ast.extra[ex + 1] == 1
		) {
			elem := resolve_type_node(cx, ast, ast.extra[ex + 2])
			return if elem != TY_ERROR {
				cx.intern_list_ty(elem)
			} else {
				TY_ERROR
			}
		}

		if (
			name == "Result" and ex + 2 < ast.extra.length().to_int_wrapping()
			and ast.extra[ex + 1] >= 1
		) {
			ok_t := resolve_type_node(cx, ast, ast.extra[ex + 2])

			if ast.extra[ex + 1] >= 2 and ex + 3 < ast.extra.length().to_int_wrapping() {
				err_t := resolve_type_node(cx, ast, ast.extra[ex + 3])
				return if ok_t != TY_ERROR and err_t != TY_ERROR {
					cx.intern_result_ty(ok_t, err_t)
				} else {
					TY_ERROR
				}
			}

			return if ok_t != TY_ERROR {
				cx.make_result_ty(ok_t)
			} else {
				TY_ERROR
			}
		}

		if (
			name == "Map" and ex + 3 < ast.extra.length().to_int_wrapping()
			and ast.extra[ex + 1] == 2
		) {
			kt := resolve_type_node(cx, ast, ast.extra[ex + 2])
			vt := resolve_type_node(cx, ast, ast.extra[ex + 3])
			report_unhashable(cx, ast, ty_node, kt)
			return if kt != TY_ERROR and vt != TY_ERROR {
				cx.intern_map_ty(kt, vt)
			} else {
				TY_ERROR
			}
		}

		if (
			name == "Set" and ex + 2 < ast.extra.length().to_int_wrapping()
			and ast.extra[ex + 1] == 1
		) {
			elem := resolve_type_node(cx, ast, ast.extra[ex + 2])
			report_unhashable(cx, ast, ty_node, elem)
			return if elem != TY_ERROR { intern_set_ty(cx, elem) } else { TY_ERROR }
		}

		alias_id := cx.alias_id(name)
		if alias_id != null and cx.type_subst.get(name) == null {
			return resolve_alias_use(cx, ast, ty_node, alias_id)
		}
		if wrong_type_arity(cx, ast, ty_node, name) {
			return cx.resolve_type(name)
		}

		tc := if ex + 1 < ast.extra.length().to_int_wrapping() {
			ast.extra[ex + 1].to_int()
		} else {
			0
		}
		e_id := cx.enum_id(name)

		if e_id != null and cx.type_subst.get(name) == null {
			var e_infos = List[TypeParamInfo]()
			var e_mi = -1
			e_decl := cx.enum_decl_nodes.get(e_id)
			e_mod := cx.enum_mod_ids.get(e_id)

			if (
				e_decl != null and e_decl != AST_NONE and e_mod != null and e_mod >= 0
				and e_mod < cx.mod_asts.length().to_int_wrapping()
			) {
				e_mi = e_mod
				e_infos = cx.mod_asts[e_mi].type_param_info(e_decl)
			}

			if (
				tc > 0
				or (
					not e_infos.is_empty()
					and e_infos.all(info => (info.default != AST_NONE))
				)
			) {
				var targs = List[UInt32]()
				var all_ok = true

				for k in 0..tc {
					at := resolve_type_node(cx, ast, ast.extra[ex + 2 + k])
					if at == TY_ERROR { all_ok = false }
					targs.append(at)
				}

				if tc < e_infos.length().to_int_wrapping() and e_mi >= 0 {
					e_ast := cx.mod_asts[e_mi].clone()
					prev_mod := cx.scope_mod
					if e_mi < cx.scopes.length().to_int_wrapping() {
						cx.scope_mod = e_mi
					}

					for k in tc..e_infos.length().to_int_wrapping() {
						if e_infos[k].default != AST_NONE {
							dt := resolve_type_node(cx, e_ast, e_infos[k].default)
							if dt == TY_ERROR { all_ok = false }
							targs.append(dt)
						}
					}

					cx.scope_mod = prev_mod
				}

				if all_ok and not targs.is_empty() {
					return instantiate_enum(cx, e_id, targs)
				}
			}
		}

		s_id := cx.struct_id(name)

		if s_id != null and cx.type_subst.get(name) == null {
			si := s_id.to_int()
			var s_infos = List[TypeParamInfo]()
			var s_mi = -1

			if (
				si < cx.struct_decl_nodes.length().to_int_wrapping()
				and cx.struct_decl_nodes[si] != AST_NONE
				and si < cx.struct_mod_ids.length().to_int_wrapping()
				and cx.struct_mod_ids[si] < cx.mod_asts.length().to_int_wrapping()
			) {
				s_mi = cx.struct_mod_ids[si]
				s_infos = cx.mod_asts[s_mi].type_param_info(cx.struct_decl_nodes[si])
			}

			if (
				tc > 0
				or (
					not s_infos.is_empty()
					and s_infos.all(info => (info.default != AST_NONE))
				)
			) {
				var targs = List[UInt32]()
				var all_ok = true

				for k in 0..tc {
					at := resolve_type_node(cx, ast, ast.extra[ex + 2 + k])
					if at == TY_ERROR { all_ok = false }
					targs.append(at)
				}

				if tc < s_infos.length().to_int_wrapping() and s_mi >= 0 {
					if not fill_default_type_args(cx, s_id, targs) { all_ok = false }
				}

				if all_ok and not targs.is_empty() {
					if s_mi >= 0 and s_infos.any(info => not info.bounds.is_empty()) {
						s_ast := cx.mod_asts[s_mi].clone()
						void report_unmet_type_bounds(
							cx, s_ast, s_infos, targs, ast.span(ty_node).clone()
						)
					}

					return instantiate_struct(cx, s_id, targs)
				}
			}
		}

		return cx.resolve_type(name)
	}

	return TY_ERROR
}

// `x := ok(1)` or `x := error(...)` with no annotation: the other half of the `Result`
// is fixed by nothing, and C asks for it to be written.
fn report_uninferred_result(var cx &Checker, ast &Ast, init UInt32) Void {
	if ast.tag(init) != NK_CALL { return }

	callee := ast.strings.get(ast.lhs(init)).clone()
	if callee != "ok" and callee != "error" { return }
	if cx.local_read(callee) != null or cx.fn_id(callee) != null { return }

	var_name := if callee == "ok" { "E" } else { "T" }
	cx.report(
		ast.span(init).clone(),
		"MS3080",
		f"cannot infer constructor type argument {var_name}; write the type arguments, e.g. Box[Int](...), or annotate the binding",
	)
}

export fn check_block(
	var cx &Checker, ast &Ast, node UInt32, value_branch Bool = false,
	expected UInt32 = TY_ERROR
) UInt32 {
	if node == AST_NONE { return HIR_NONE }

	if ast.tag(node) != NK_BLOCK {
		sp := ast.span(node).clone()
		ret_ty := cx.current_ret
		val := coerce_expr(
			cx, check_expr_expected(cx, ast, node, ret_ty), ret_ty, sp.clone()
		)
		skip_lid := if cx.hir.tag(val) == HK_LOCAL_GET {
			cx.hir.lhs(val)
		} else {
			0
		}
		has_skip := cx.hir.tag(val) == HK_LOCAL_GET
		ret_h := cx.emit_return_with_closes(val, skip_lid, has_skip, sp.clone())
		ex := cx.hir.push_extra(ret_h)
		return cx.hir.add_node(HK_BLOCK, TY_VOID, ex, 1, sp)
	}

	saved_narrowed := cx.narrowed.clone()
	cx.scope_locals.append([])

	ex := ast.lhs(node).to_int()
	count := ast.rhs(node).to_int()
	var stmts = List[UInt32]()

	for i in 0..count {
		st_ast := ast.extra[ex + i]
		cx.after_void = i > 0 and ast.tag(ast.extra[ex + i - 1]) == NK_VOID_STMT
		cx.value_tail = i == count - 1 and node != cx.body_block
		cx.keep_tail = value_branch and i == count - 1

		if (cx.keep_tail and expected != TY_ERROR and ast.tag(st_ast) == NK_EXPR_STMT) {
			expr_h := check_expr_expected(cx, ast, ast.lhs(st_ast), expected)
			stmts.append(cx.hir.add_node(
				HK_EXPR_STMT, TY_VOID, expr_h, 0, ast.span(st_ast).clone()
			))
		} else {
			s := check_stmt(cx, ast, st_ast)
			if s != HIR_NONE {
				stmts.append(s)
			}
		}

		if ast.tag(st_ast) == NK_EXPR_STMT and ast.tag(ast.lhs(st_ast)) == NK_IF {
			if_n := ast.lhs(st_ast)
			var nvs = List[String]()
			collect_null_vars(ast, ast.lhs(if_n), nvs)

			if_ex := ast.rhs(if_n).to_int()
			if block_always_exits(ast, ast.extra[if_ex]) { narrow_non_null(cx, nvs) }
		}
	}

	frame := cx.scope_locals.pop() or []
	ends_early := stmts.any(s => hir_ends_early(cx, s))
	var closes = List[UInt32]()

	if not ends_early and not frame.is_empty() {
		var fi = frame.length().to_int_wrapping() - 1

		while fi >= 0 {
			cs := cx.emit_close_for_local(frame[fi], ast.span(node).clone())
			if cs != HIR_NONE { closes.append(cs) }
			fi -= 1
		}
	}

	if not ends_early and node == cx.body_block and not cx.move_params.is_empty() {
		var mi = cx.move_params.length().to_int_wrapping() - 1

		while mi >= 0 {
			cs := cx.emit_close_for_local(cx.move_params[mi], ast.span(node).clone())
			if cs != HIR_NONE { closes.append(cs) }
			mi -= 1
		}
	}

	if not closes.is_empty() {
		if value_branch and not stmts.is_empty() {
			last_s := stmts[stmts.length() - 1]
			bty := if cx.hir.tag(last_s) == HK_EXPR_STMT {
				cx.hir.ty(cx.hir.lhs(last_s))
			} else {
				branch_value_ty(cx.hir, last_s)
			}

			if bty != TY_VOID and bty != TY_NEVER and bty != TY_ERROR {
				val_e := if cx.hir.tag(last_s) == HK_EXPR_STMT {
					cx.hir.lhs(last_s)
				} else {
					last_s
				}
				vsp := ast.span(node).clone()
				vloc := cx.declare_temp(f"__bv_{cx.hir.tags.length()}", bty, false)
				vdef := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, vloc, val_e, vsp.clone())
				vget := cx.hir.add_node(HK_LOCAL_GET, bty, vloc, 0, vsp.clone())
				vret := cx.hir.add_node(HK_EXPR_STMT, TY_VOID, vget, 0, vsp)
				stmts[stmts.length() - 1] = vdef
				stmts.extend(closes)
				stmts.append(vret)
			} else {
				stmts.extend(closes)
			}
		} else {
			stmts.extend(closes)
		}
	}

	cx.narrowed = saved_narrowed

	hir_ex := cx.hir.extra.length().to_uint32() or 0
	for s in stmts {
		void cx.hir.push_extra(s)
	}
	return cx.hir.add_node(
		HK_BLOCK, TY_VOID, hir_ex, stmts.length().to_uint32() or 0,
		ast.span(node).clone()
	)
}

fn hir_ends_early(cx &Checker, node UInt32) Bool {
	if node == HIR_NONE { return false }

	tag := cx.hir.tag(node)
	if tag == HK_RETURN or tag == HK_BREAK or tag == HK_CONTINUE { return true }

	if tag == HK_BLOCK {
		ex := cx.hir.lhs(node).to_int()
		count := cx.hir.rhs(node).to_int()
		if count > 0 { return hir_ends_early(cx, cx.hir.extra[ex + count - 1]) }
	}

	return false
}

export fn check_stmt(var cx &Checker, ast &Ast, node UInt32) UInt32 {
	tag := ast.tag(node)
	span := ast.span(node).clone()
	if tag == NK_BLOCK {
		return check_block(cx, ast, node)
	}

	if tag == NK_RETURN {
		expr_node := ast.lhs(node)

		if expr_node == AST_NONE {
			if cx.inferring_ret and cx.current_ret == TY_ERROR {
				cx.current_ret = TY_VOID
			}

			is_void_result := (
				is_result_ty(cx.current_ret) and cx.result_ok(cx.current_ret) == TY_VOID
			)
			if (
				cx.current_ret != TY_VOID and cx.current_ret != TY_ERROR
				and not is_void_result
			) {
				cx.report(
					span.clone(), "MS3000", bare_return_message(cx, cx.current_ret)
				)
			}

			var ret_val = HIR_NONE
			if is_void_result {
				ret_val = cx.hir.add_node(
					HK_RES_OK, cx.current_ret, HIR_NONE, 0, span.clone()
				)
			}
			return cx.emit_return_with_closes(ret_val, 0, false, span)
		}

		var expr = HIR_NONE

		if cx.inferring_ret and cx.current_ret == TY_ERROR {
			expr = check_expr(cx, ast, expr_node)

			inferred := cx.hir.ty(expr)

			// `error(e)` has the value type `Never`: only the error type is known.
			error_only := is_result_ty(inferred) and cx.result_ok(inferred) == TY_NEVER

			if not cx.has_error_ty(inferred) and not error_only {
				cx.current_ret = inferred
			} else if is_result_ty(inferred) {
				cx.partial_rets.append(expr)
			}
		} else {
			ret_ty := cx.current_ret
			expr = coerce_expr(
				cx, check_expr_expected(cx, ast, expr_node, ret_ty), ret_ty,
				span.clone()
			)
		}

		ety := cx.hir.ty(expr)
		if (
			not cx.has_error_ty(ety) and not cx.has_error_ty(cx.current_ret)
			and ety != cx.current_ret and ety != TY_NEVER
		) {
			report_mismatch(cx, ast, expr_node, cx.current_ret, ety, "the return value")
		}

		has_skip := cx.hir.tag(expr) == HK_LOCAL_GET
		skip_lid := if has_skip {
			cx.hir.lhs(expr)
		} else {
			0
		}
		return cx.emit_return_with_closes(expr, skip_lid, has_skip, span)
	}

	if tag == NK_LET or tag == NK_VAR {
		name := ast.strings.get(ast.lhs(node)).clone()

		// `var x = xs[i]`, `var x = m[k]`, and `var x = m.get(k) or <diverging>`
		// borrow non-scalar entries in place.
		if tag == NK_VAR and name != "_" {
			rhs_n := ast.rhs(node)
			var borrow_ptr = HIR_NONE

			if ast.tag(rhs_n) == NK_INDEX {
				elem_ty := mutable_index_elem_ty(cx, ast, rhs_n)
				if (
					elem_ty != TY_ERROR and elem_ty != TY_VOID and elem_ty != TY_BOOL
					and not is_int_type(elem_ty) and not is_float_type(elem_ty)
				) {
					borrow_ptr = check_lvalue_ptr(cx, ast, rhs_n, span.clone())
				}
			} else if (ast.tag(rhs_n) == NK_BINARY and ast.lhs(rhs_n) == BOP_OR) {
				bex := ast.rhs(rhs_n).to_int()
				or_lhs := ast.extra[bex]
				or_rhs := ast.extra[bex + 1]

				if (
					(ast.tag(or_lhs) == NK_CALL or ast.tag(or_lhs) == NK_CALL_EXPR)
					and ast.tag(ast.lhs(or_lhs)) == NK_MEMBER
					and ast.strings.get(ast.rhs(ast.lhs(or_lhs))) == "get"
					and ast.extra[ast.rhs(or_lhs).to_int()] == 1
					and is_diverging_or_rhs(ast, or_rhs)
				) {
					recv_ast := ast.lhs(ast.lhs(or_lhs))
					arg0_ast := ast.extra[ast.rhs(or_lhs).to_int() + 1]
					base_ty := mutable_index_elem_ty(cx, ast, recv_ast)
					elem_ty := if is_map_ty(base_ty) {
						cx.map_val(base_ty)
					} else if is_list_ty(base_ty) {
						cx.list_elem(base_ty)
					} else {
						TY_ERROR
					}

					if (
						elem_ty != TY_ERROR and elem_ty != TY_VOID
						and elem_ty != TY_BOOL and not is_int_type(elem_ty)
						and not is_float_type(elem_ty)
					) {
						base_ptr := check_lvalue_ptr(cx, ast, recv_ast, span.clone())

						if base_ptr != HIR_NONE and is_map_ty(base_ty) {
							kt := cx.map_key(base_ty)
							vt := cx.map_val(base_ty)
							raw_k := check_expr_expected(cx, ast, arg0_ast, kt)
							idx_h := coerce_expr(cx, raw_k, kt, span.clone())
							mp_id := cx.declare_temp("__mp_b", base_ty, true)
							cx.mark_local_ptr(mp_id)

							k_id := cx.declare_temp("__mk_b", kt, false)
							d_mp := cx.hir.add_node(
								HK_LOCAL_DEF, TY_VOID, mp_id, base_ptr, span.clone()
							)
							d_k := cx.hir.add_node(
								HK_LOCAL_DEF, TY_VOID, k_id, idx_h, span.clone()
							)
							g_m0 := cx.hir.add_node(
								HK_LOCAL_GET, base_ty, mp_id, 0, span.clone()
							)
							g_k0 := cx.hir.add_node(
								HK_LOCAL_GET, kt, k_id, 0, span.clone()
							)
							has_k := cx.hir.add_node(
								HK_MAP_CONTAINS, TY_BOOL, g_m0, g_k0, span.clone()
							)
							miss := cx.hir.add_node(
								HK_NOT, TY_BOOL, has_k, 0, span.clone()
							)
							or_rhs_h := check_expr(cx, ast, or_rhs)
							iex := cx.hir.push_extra(or_rhs_h)
							void cx.hir.push_extra(HIR_NONE)

							chk := cx.hir.add_node(
								HK_IF, TY_VOID, miss, iex, span.clone()
							)
							g_mp := cx.hir.add_node(
								HK_LOCAL_ADDR, base_ty, mp_id, 0, span.clone()
							)
							g_k2 := cx.hir.add_node(
								HK_LOCAL_GET, kt, k_id, 0, span.clone()
							)
							elem := cx.hir.add_node(
								HK_MAP_ELEM_ADDR, vt, g_mp, g_k2, span.clone()
							)
							borrow_ptr = cx.emit_block_expr(
								vt, [d_mp, d_k, chk, elem], span.clone()
							)
						} else if base_ptr != HIR_NONE and is_list_ty(base_ty) {
							ety := cx.list_elem(base_ty)
							idx_h := check_expr_expected(cx, ast, arg0_ast, TY_INT)
							lp_id := cx.declare_temp("__lp_b", base_ty, true)
							cx.mark_local_ptr(lp_id)

							i_id := cx.declare_temp("__li_b", TY_INT, false)
							d_lp := cx.hir.add_node(
								HK_LOCAL_DEF, TY_VOID, lp_id, base_ptr, span.clone()
							)
							d_i := cx.hir.add_node(
								HK_LOCAL_DEF, TY_VOID, i_id, idx_h, span.clone()
							)
							g_l0 := cx.hir.add_node(
								HK_LOCAL_GET, base_ty, lp_id, 0, span.clone()
							)
							len_h := cx.hir.add_node(
								HK_LIST_LEN, TY_INT, g_l0, 0, span.clone()
							)
							g_i0 := cx.hir.add_node(
								HK_LOCAL_GET, TY_INT, i_id, 0, span.clone()
							)
							zero_h := cx.emit_int_lit(TY_INT, 0, span.clone())
							lt_z := cx.hir.add_node(
								HK_CMP_LT, TY_BOOL, g_i0, zero_h, span.clone()
							)
							g_i1 := cx.hir.add_node(
								HK_LOCAL_GET, TY_INT, i_id, 0, span.clone()
							)
							ge_l := cx.hir.add_node(
								HK_CMP_GE, TY_BOOL, g_i1, len_h, span.clone()
							)
							oob := cx.hir.add_node(
								HK_OR, TY_BOOL, lt_z, ge_l, span.clone()
							)
							or_rhs_h := check_expr(cx, ast, or_rhs)
							iex := cx.hir.push_extra(or_rhs_h)
							void cx.hir.push_extra(HIR_NONE)

							chk := cx.hir.add_node(
								HK_IF, TY_VOID, oob, iex, span.clone()
							)
							g_lp := cx.hir.add_node(
								HK_LOCAL_ADDR, base_ty, lp_id, 0, span.clone()
							)
							g_i2 := cx.hir.add_node(
								HK_LOCAL_GET, TY_INT, i_id, 0, span.clone()
							)
							elem := cx.hir.add_node(
								HK_LIST_ELEM_ADDR, ety, g_lp, g_i2, span.clone()
							)
							borrow_ptr = cx.emit_block_expr(
								ety, [d_lp, d_i, chk, elem], span.clone()
							)
						}
					}
				}
			}

			if borrow_ptr != HIR_NONE {
				cx.check_shadow(name, cx.block_depth(), span.clone(), true)

				id := cx.declare_local(name, cx.hir.ty(borrow_ptr), true)
				cx.mark_local_ptr(id)
				cx.track_binding(id, span.clone())

				head := ast.let_head_spans.get(node)
				if head != null { cx.let_fix_spans[id] = head.clone() }
				return cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, id, borrow_ptr, span)
			}
		}

		rhs_ast := ast.rhs(node)
		init := check_expr(cx, ast, rhs_ast)
		report_uninferred_result(cx, ast, rhs_ast)

		var ity = cx.hir.ty(init)

		if ast.tag(rhs_ast) == NK_NULL_LIT {
			cx.report(
				ast.span(rhs_ast).clone(),
				"MS3080",
				"cannot infer the type of null; give it a target, e.g. `x Int? := null`, or pass a value",
			)
		} else if ast.tag(rhs_ast) == NK_LIST_LIT and ast.rhs(rhs_ast) == 0 {
			cx.report(
				ast.span(rhs_ast).clone(),
				"MS3080",
				"cannot infer list element type; add an annotation, e.g. xs List[Int] := []",
			)
			ity = TY_ERROR
		} else if ast.tag(rhs_ast) == NK_MAP_LIT and ast.rhs(rhs_ast) == 0 {
			cx.report(
				ast.span(rhs_ast).clone(),
				"MS3080",
				"cannot infer map key and value types; add an annotation, e.g. m Map[String, Int] := {}",
			)
			ity = TY_ERROR
		} else {
			report_empty_literal_results(cx, ast, rhs_ast)
		}

		if cx.hir.tag(init) == HK_LOCAL_GET and cx.needs_close(ity) {
			cx.moved_locals[cx.hir.lhs(init)] = true
		}
		if name == "_" {
			return cx.emit_discard_close(init, span)
		}

		cx.check_shadow(name, cx.block_depth(), span.clone(), tag == NK_VAR)

		id := cx.declare_local(name, ity, tag == NK_VAR)
		cx.track_binding(id, span.clone())

		head := ast.let_head_spans.get(node)
		if head != null { cx.let_fix_spans[id] = head.clone() }
		if ast.tag(ast.rhs(node)) == NK_LAMBDA and ast.lambda_has_default(
			ast.rhs(node)
		) {
			cx.lenient_calls[f"{cx.current_fn}#{id}"] = true
		}
		if tag == NK_LET and cx.hir.tag(init) == HK_FN_VALUE {
			cx.known_callees[f"{cx.current_fn}#{id}"] = cx.hir.lhs(init)
		}
		if tag == NK_LET and cx.hir.tag(init) == HK_CLOSURE {
			cx.closure_funcs[f"{cx.current_fn}#{id}"] = cx.hir.lhs(init)
		}

		if tag == NK_LET and cx.hir.tag(init) == HK_LOCAL_GET {
			src_key := f"{cx.current_fn}#{cx.hir.lhs(init)}"
			dst_key := f"{cx.current_fn}#{id}"
			kc := cx.known_callees.get(src_key)
			if kc != null { cx.known_callees[dst_key.clone()] = kc }

			cf := cx.closure_funcs.get(src_key)
			if cf != null { cx.closure_funcs[dst_key.clone()] = cf }
			if cx.lenient_calls.contains(src_key) {
				cx.lenient_calls[dst_key] = true
			}
		}

		return cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, id, init, span)
	}

	if tag == NK_TYPED_BIND {
		name := ast.strings.get(ast.lhs(node)).clone()
		ex := ast.rhs(node).to_int()
		is_mut := ast.extra[ex] != 0
		ty_ast := ast.extra[ex + 1]
		ann_ty := resolve_type_node(cx, ast, ty_ast)
		if cx.has_error_ty(ann_ty) { check_type_node_unknowns(cx, ast, ty_ast) }

		init_ast := ast.extra[ex + 2]
		null_into_iface := (
			ast.tag(init_ast) == NK_NULL_LIT and cx.iface_types.contains(ann_ty)
		)
		if null_into_iface {
			cx.report(
				ast.span(init_ast).clone(),
				"MS3080",
				"cannot infer the type of null; give it a target, e.g. `x Int? := null`, or pass a value",
			)
		}

		raw_init := if ast.tag(init_ast) == NK_LAMBDA and is_fn_context(ann_ty) {
			check_lambda(cx, ast, init_ast, ann_ty, span.clone())
		} else {
			check_expr_expected(cx, ast, init_ast, ann_ty)
		}
		init := coerce_expr(cx, raw_init, ann_ty, ast.span(init_ast).clone())
		ity := cx.hir.ty(init)

		if (
			not null_into_iface and not cx.has_error_ty(ann_ty)
			and not cx.has_error_ty(ity) and ann_ty != ity and ity != TY_NEVER
		) {
			shown_ity := if ity == TY_ANY and cx.hir.tag(init) == HK_LIST_NEW {
				cx.intern_list_ty(TY_NEVER)
			} else if ity == TY_ANY and cx.hir.tag(init) == HK_MAP_NEW {
				cx.intern_map_ty(TY_NEVER, TY_NEVER)
			} else {
				ity
			}
			report_mismatch(
				cx, ast, init_ast, ann_ty, shown_ity, f"the initializer of '{name}'"
			)
		}

		if cx.hir.tag(raw_init) == HK_LOCAL_GET and cx.needs_close(
			cx.hir.ty(raw_init)
		) {
			cx.moved_locals[cx.hir.lhs(raw_init)] = true
		}

		final_ty := ann_ty
		cx.check_shadow(name, cx.block_depth(), span.clone(), is_mut)

		id := cx.declare_local(name, final_ty, is_mut)
		cx.track_binding(id, span.clone())
		return cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, id, init, span)
	}

	if tag == NK_ASSIGN {
		name := ast.strings.get(ast.lhs(node)).clone()

		// The target is read before the value, so its findings come first.
		target_id := cx.locals.get(name)
		immutable_first := (
			name != "_" and target_id != null and not cx.local_mut[target_id.to_int()]
		)
		if immutable_first {
			report_immutable_assign(cx, name, target_id or 0, span.clone())
		}

		// Reads of the target inside its own new value only feed it.
		if target_id != null {
			cx.feeding.append(cx.local_sites[target_id.to_int()].clone())
		}

		raw_rhs := check_expr(cx, ast, ast.rhs(node))
		if target_id != null { void cx.feeding.pop() }
		if name == "_" {
			return cx.emit_discard_close(raw_rhs, span)
		}

		found := cx.locals.get(name)

		if found == null {
			fn_target := cx.fn_id(name)
			fti := (fn_target or 0).to_int()
			desc := if fn_target != null {
				if (
					fti < cx.body_mod_ids.length().to_int_wrapping()
					and cx.body_mod_ids[fti] != cx.scope_mod
				) {
					"imported function"
				} else {
					"function"
				}
			} else if (
				cx.scopes[cx.scope_mod].consts.contains(name)
				or cx.scopes[cx.scope_mod].const_exprs.contains(name)
			) {
				"constant"
			} else if cx.struct_id(name) != null or cx.enum_id(name) != null {
				"type"
			} else {
				""
			}

			if not desc.is_empty() {
				cx.report(
					span.clone(),
					"MS3000",
					f"cannot assign to {desc} {name}; assignment targets are 'var' bindings and type fields",
				)
				return HIR_NONE
			}

			report_unknown_binding(cx, span.clone(), name)
			return HIR_NONE
		}

		id := found
		if not cx.local_mut[id.to_int()] and not immutable_first {
			report_immutable_assign(cx, name, id, span.clone())
		}

		lty := cx.local_types[id.to_int()]
		rhs := coerce_expr(cx, raw_rhs, lty, span.clone())
		rty := cx.hir.ty(rhs)
		if not cx.has_error_ty(lty) and not cx.has_error_ty(rty) and lty != rty {
			report_mismatch(cx, ast, ast.rhs(node), lty, rty, "")
		}
		if cx.hir.tag(raw_rhs) == HK_LOCAL_GET and cx.needs_close(cx.hir.ty(raw_rhs)) {
			cx.moved_locals[cx.hir.lhs(raw_rhs)] = true
		}
		return cx.hir.add_node(HK_LOCAL_SET, TY_VOID, id, rhs, span)
	}

	if tag == NK_ASSIGN_TARGET and ast.tag(ast.lhs(node)) != NK_INDEX {
		// C reads the written place before the value it receives.
		target := ast.lhs(node)
		diags_before := cx.hir.diags.length()
		tptr := check_lvalue_ptr(cx, ast, target, span.clone())
		if tptr == HIR_NONE and ast.tag(target) == NK_MEMBER {
			report_not_a_field(cx, ast, target)
		}

		raw_rhs := check_expr(cx, ast, ast.rhs(node))
		if tptr != HIR_NONE {
			return store_through_ptr(cx, ast, target, tptr, raw_rhs, span)
		}

		if cx.hir.diags.length() == diags_before {
			cx.report(
				span.clone(), "MS3060",
				"cannot assign to immutable or non-assignable target"
			)
		}
		return HIR_NONE
	}

	if tag == NK_ASSIGN_TARGET {
		target := ast.lhs(node)
		raw_rhs := check_expr(cx, ast, ast.rhs(node))
		diags_before := cx.hir.diags.length()

		if ast.tag(target) == NK_INDEX {
			base_ptr := check_lvalue_ptr(cx, ast, ast.lhs(target), span.clone())

			if base_ptr == HIR_NONE and ast.tag(ast.lhs(target)) == NK_INDEX {
				nested := assign_nested_c_array(cx, ast, target, raw_rhs, span.clone())
				if nested != HIR_NONE { return nested }
			}

			if base_ptr != HIR_NONE {
				lty := cx.hir.ty(base_ptr)

				if is_list_ty(lty) or is_c_array(cx, lty) {
					idx_h := check_expr(cx, ast, ast.rhs(target))
					ety := if is_list_ty(lty) {
						cx.list_elem(lty)
					} else {
						cx.hir.structs[struct_idx(lty)].c_array_elem
					}
					rhs := coerce_expr(cx, raw_rhs, ety, span.clone())
					ex := cx.hir.push_extra(idx_h)
					void cx.hir.push_extra(rhs)
					return cx.hir.add_node(HK_LIST_SET, TY_VOID, base_ptr, ex, span)
				}

				if is_map_ty(lty) and is_compound_assign(ast, node) {
					// `m[k] op= v` read the entry, so it exists: the new value replaces the old one at the
					// entry's address, and the key is borrowed, not stored again.
					eptr := check_lvalue_ptr(cx, ast, target, span.clone())
					if eptr == HIR_NONE { return HIR_NONE }

					return store_through_ptr(cx, ast, target, eptr, raw_rhs, span)
				}

				if is_map_ty(lty) {
					kt := cx.map_key(lty)
					vt := cx.map_val(lty)
					kh := coerce_expr(
						cx, check_expr(cx, ast, ast.rhs(target)), kt, span.clone()
					)
					vh := coerce_expr(cx, raw_rhs, vt, span.clone())
					ex := cx.hir.push_extra(kh)
					void cx.hir.push_extra(vh)
					return cx.hir.add_node(HK_MAP_SET, TY_VOID, base_ptr, ex, span)
				}

				if lty == TY_BYTES or lty == TY_STRING {
					cx.report(
						span.clone(),
						"MS3000",
						"index assignment requires a List[T] or Map[K, V]; Bytes and String are immutable, build a new value instead",
					)
					return HIR_NONE
				}

				if is_struct_ty(lty) {
					set_fid := cx.lookup_method_fn(lty, "set")

					if (
						set_fid != null
						and cx.hir.funcs[set_fid.to_int()].param_types.length() == 3
						and not cx.hir.funcs[set_fid.to_int()].param_is_var.is_empty()
						and cx.hir.funcs[set_fid.to_int()].param_is_var[0]
					) {
						cx.pending_funcs.append(set_fid)

						kt := cx.hir.funcs[set_fid.to_int()].param_types[1]
						vt := cx.hir.funcs[set_fid.to_int()].param_types[2]
						vh := coerce_expr(cx, raw_rhs, vt, span.clone())
						v_tid := cx.declare_temp(
							f"__isv_{cx.hir.tags.length()}", vt, false
						)
						v_def := cx.hir.add_node(
							HK_LOCAL_DEF, TY_VOID, v_tid, vh, span.clone()
						)
						kh := coerce_expr(
							cx, check_expr(cx, ast, ast.rhs(target)), kt, span.clone()
						)
						v_get := cx.hir.add_node(
							HK_LOCAL_GET, vt, v_tid, 0, span.clone()
						)
						cex := cx.hir.push_extra(3)
						void cx.hir.push_extra(base_ptr)
						void cx.hir.push_extra(kh)
						void cx.hir.push_extra(v_get)

						call_n := cx.hir.add_node(
							HK_CALL, cx.hir.funcs[set_fid.to_int()].ret_type, set_fid,
							cex, span.clone()
						)
						call_st := cx.hir.add_node(
							HK_EXPR_STMT, TY_VOID, call_n, 0, span.clone()
						)
						return cx.emit_block_expr(TY_VOID, [v_def, call_st], span)
					}
				}
			}

			if cx.hir.diags.length() == diags_before {
				cx.report(
					span.clone(), "MS3060",
					"cannot assign to immutable or non-assignable target"
				)
			}
			return HIR_NONE
		}

		tptr := check_lvalue_ptr(cx, ast, target, span.clone())

		if tptr != HIR_NONE {
			tty := cx.hir.ty(tptr)
			rhs := coerce_expr(cx, raw_rhs, tty, span.clone())
			return cx.hir.add_node(HK_PTR_STORE, TY_VOID, tptr, rhs, span)
		}

		// A member that is not a field of a type value cannot be assigned: its base
		// is unknown, or its name is not a field.
		if ast.tag(target) == NK_MEMBER {
			report_not_a_field(cx, ast, target)
		}
		if cx.hir.diags.length() == diags_before {
			cx.report(
				span.clone(), "MS3060",
				"cannot assign to immutable or non-assignable target"
			)
		}
		return HIR_NONE
	}

	if tag == NK_BREAK {
		if cx.loop_depth == 0 {
			cx.report(span.clone(), "MS3000", "`break` outside loop")
		}

		brk := cx.hir.add_node(HK_BREAK, TY_VOID, 0, 0, span.clone())
		return cx.exit_with_writebacks(brk, span)
	}

	if tag == NK_CONTINUE {
		if cx.loop_depth == 0 {
			cx.report(span.clone(), "MS3000", "`continue` outside loop")
		}

		cnt := cx.hir.add_node(HK_CONTINUE, TY_VOID, 0, 0, span.clone())
		return cx.exit_with_writebacks(cnt, span)
	}

	if tag == NK_WHILE {
		cond := check_expr(cx, ast, ast.lhs(node))
		cty := cx.hir.ty(cond)
		if cty != TY_ERROR and cty != TY_BOOL and cty != TY_NEVER {
			cx.report(
				ast.span(ast.lhs(node)).clone(), "MS3001",
				f"expected Bool, found {type_show(cx.hir, cty)} (in a while condition)"
			)
		}
		cx.loop_depth += 1

		body := check_block(cx, ast, ast.rhs(node))
		cx.loop_depth -= 1
		return cx.hir.add_node(HK_WHILE, TY_VOID, cond, body, span)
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
		saved_locals := cx.locals.clone()

		if ast.tag(iter_ast) == NK_BINARY and ast.lhs(iter_ast) == BOP_RANGE {
			rex := ast.rhs(iter_ast).to_int()
			start_ast := ast.extra[rex]
			end_ast := ast.extra[rex + 1]
			start_h := check_expr(cx, ast, start_ast)
			end_h := check_expr(cx, ast, end_ast)
			check_range_operands(cx, ast, start_ast, end_ast, start_h, end_h)

			vid := cx.declare_loop_var(vname, TY_INT, span.clone())
			cx.loop_depth += 1

			body_h := check_block(cx, ast, body_ast)
			cx.loop_depth -= 1
			cx.locals = saved_locals

			fex := cx.hir.push_extra(start_h)
			void cx.hir.push_extra(end_h)
			void cx.hir.push_extra(body_h)
			return cx.hir.add_node(HK_FOR_RANGE, TY_VOID, vid, fex, span)
		}

		iter_h := check_expr(cx, ast, iter_ast)
		ity := cx.hir.ty(iter_h)

		if is_list_ty(ity) {
			ety := cx.list_elem(ity)
			vid := cx.declare_loop_var(vname, ety, span.clone())
			cx.loop_depth += 1

			body_h := check_block(cx, ast, body_ast)
			cx.loop_depth -= 1
			cx.locals = saved_locals

			fex := cx.hir.push_extra(iter_h)
			void cx.hir.push_extra(body_h)
			return cx.hir.add_node(HK_FOR_LIST, TY_VOID, vid, fex, span)
		}

		if is_map_ty(ity) {
			esid := map_entry_struct_id(cx, ity)
			ety := TY_STRUCT_BASE + esid
			lt := cx.intern_list_ty(ety)
			entries_h := cx.hir.add_node(HK_MAP_ENTRIES, lt, iter_h, esid, span.clone())
			vid := cx.declare_loop_var(vname, ety, span.clone())
			cx.loop_depth += 1

			body_h := check_block(cx, ast, body_ast)
			cx.loop_depth -= 1
			cx.locals = saved_locals

			fex := cx.hir.push_extra(entries_h)
			void cx.hir.push_extra(body_h)
			return cx.hir.add_node(HK_FOR_LIST, TY_VOID, vid, fex, span)
		}

		if is_set_ty(ity) {
			ety := set_elem(cx, ity)
			lt := cx.intern_list_ty(ety)
			members := cx.hir.add_node(HK_MAP_KEYS, lt, iter_h, 0, span.clone())
			vid := cx.declare_loop_var(vname, ety, span.clone())
			cx.loop_depth += 1

			body_h := check_block(cx, ast, body_ast)
			cx.loop_depth -= 1
			cx.locals = saved_locals

			fex := cx.hir.push_extra(members)
			void cx.hir.push_extra(body_h)
			return cx.hir.add_node(HK_FOR_LIST, TY_VOID, vid, fex, span)
		}

		if ity != TY_ERROR {
			res := check_for_iterator(cx, ast, iter_ast, iter_h, vname, body_ast, span)
			cx.locals = saved_locals
			return res
		}

		// What it iterates is unknown, so the element is: the body is still read for
		// its own names.
		void cx.declare_local(vname, TY_ERROR, false)
		cx.loop_depth += 1
		void check_block(cx, ast, body_ast)
		cx.loop_depth -= 1
		cx.locals = saved_locals
		return HIR_NONE
	}

	if tag == NK_FN_DECL {
		return check_nested_fn_decl(cx, ast, node, span)
	}

	if tag == NK_EXPR_STMT or tag == NK_VOID_STMT {
		keep_tail := cx.keep_tail
		dropped := cx.after_void or cx.value_tail
		cx.after_void = false
		cx.value_tail = false
		cx.keep_tail = false

		shape := ast.tag(ast.lhs(node))
		expr := if not keep_tail and shape == NK_MATCH {
			check_match(cx, ast, ast.lhs(node), ast.span(ast.lhs(node)).clone(), true)
		} else {
			check_expr(cx, ast, ast.lhs(node))
		}
		if node == cx.bench_stmt and cx.bench_stmt != 0 {
			return bench_sink_stmt(cx, expr, span)
		}

		if (
			tag == NK_EXPR_STMT and not keep_tail and not dropped and expr != HIR_NONE
			and (shape == NK_TRY or shape == NK_CALL or shape == NK_CALL_EXPR)
		) {
			check_discarded(cx, shape == NK_TRY, cx.hir.ty(expr), span.clone())
		}
		if keep_tail and tag == NK_EXPR_STMT {
			return cx.hir.add_node(HK_EXPR_STMT, TY_VOID, expr, 0, span)
		}

		return cx.emit_discard_close(expr, span)
	}

	return HIR_NONE
}

// The last statement of a bench body: its value, when it has one, goes to the sink.
fn bench_sink_stmt(var cx &Checker, expr UInt32, span Span) UInt32 {
	if expr == HIR_NONE { return HIR_NONE }

	ty := cx.hir.ty(expr)
	if ty == TY_VOID or ty == TY_ERROR or cx.bench_sink == HIR_NONE {
		return cx.emit_discard_close(expr, span)
	}

	sink := instantiate_func(cx, cx.bench_sink, [ty])
	cx.pending_funcs.append(sink)

	args_ex := cx.hir.push_extra(1)
	void cx.hir.push_extra(expr)

	call := cx.hir.add_node(HK_CALL, TY_VOID, sink, args_ex, span.clone())
	return cx.emit_discard_close(call, span)
}

// An expression statement drops its value: a `?` must leave Void, and a Result may
// not be dropped silently.
fn check_discarded(var cx &Checker, is_try Bool, value UInt32, span Span) Void {
	if value == TY_ERROR or cx.has_error_ty(value) { return }

	if is_try {
		if value == TY_VOID { return }

		cx.report(
			span,
			"MS3000",
			f"a standalone '?' requires a Void success value, found {type_show(cx.hir, value)}; use 'name := call()?' to keep the value or 'return call()?' to return it",
		)
		return
	}

	if not is_result_ty(value) { return }

	cx.report(
		span,
		"MS3000",
		f"this statement discards {type_show(cx.hir, value)}, so a failure would be lost; write a trailing '?' to propagate it, 'if value := x' or 'match' to handle it, or 'void ...' to drop it on purpose",
	)
}

// The function or lambda holding a `?` or `for` over a ReadStream must return a
// Result whose error type matches the operand's.
fn check_result_enclosing(
	var cx &Checker, operand, enclosing UInt32, is_for_stream, in_lambda Bool, span Span
) Void {
	if enclosing == TY_ERROR or operand == TY_ERROR or not is_result_ty(operand) {
		return
	}

	if not is_result_ty(enclosing) {
		msg := if is_for_stream and in_lambda {
			f"iterating a ReadStream inside a lambda propagates errors from the lambda, whose result is {type_show(cx.hir, enclosing)}; write the lambda's result as a Result, or call '.next()' in a loop to handle errors"
		} else if is_for_stream {
			"iterating a ReadStream propagates read errors, so the enclosing function must return Result[T, E]; declare this function to return Result[T, E], or call '.next()' in a loop to handle errors"
		} else if in_lambda {
			f"'?' inside a lambda returns from the lambda, whose result is {type_show(cx.hir, enclosing)}; write the lambda's result as a Result, as in `fn(x T) Result[U, E] => ...`, or handle the failure with 'if value := x', 'match' or a loop"
		} else {
			"'?' requires an enclosing Result; declare this function to return Result[T, E], or use 'if value := x', '.get_or(default)', or '.get()'"
		}
		cx.report(span, "MS3000", msg)
		return
	}

	returned := cx.result_err(enclosing)
	failed := cx.result_err(operand)
	if returned == failed or returned == TY_ERROR or (in_lambda and failed == TY_ERROR) {
		return
	}

	failed_str := if failed == TY_ERROR { "<invalid>" } else { type_show(cx.hir, failed) }
	msg := if is_for_stream {
		f"iterating a ReadStream requires the same error type; this function returns {type_show(cx.hir, enclosing)} but the stream fails with {failed_str}, so change the return error type or call '.next()' in a loop and translate the error with map_error"
	} else {
		f"'?' requires the same error type; this function returns {type_show(cx.hir, enclosing)} but the operand fails with {failed_str}, so change the return error type or translate the error with map_error"
	}
	cx.report(span, "MS3000", msg)
}

// `?` on a nullable in a function that returns neither a nullable nor Void.
fn report_optional_try(var cx &Checker, enclosing UInt32, span Span) Void {
	msg := if is_result_ty(enclosing) {
		"'?' on a nullable leaves the function when the value is absent, but this function returns a Result; turn the absence into an error with 'ok_or(x, Error(\"...\"))?', or use 'if x != null'"
	} else {
		"'?' on a nullable leaves the function when the value is absent, so the function must return a nullable or Void; declare it to return T?, or use 'if x != null', or 'x or default'"
	}
	cx.report(span, "MS3000", msg)
}

// A lambda whose returns are all partly known results (`return error(e)` and
// `return ok(v)`) has the result type the returns give together: the value type of
// one and the error type of another. Each partial return takes that type.
fn complete_partial_returns(var cx &Checker) Void {
	if cx.current_ret != TY_ERROR or cx.partial_rets.is_empty() { return }

	var ok_ty = TY_ERROR
	var err_ty = TY_ERROR

	for r in cx.partial_rets {
		rty := cx.hir.ty(r)
		if ok_ty == TY_ERROR or ok_ty == TY_NEVER {
			ok_ty = cx.result_ok(rty)
		}
		if err_ty == TY_ERROR {
			err_ty = cx.result_err(rty)
		}
	}

	if cx.has_error_ty(ok_ty) or cx.has_error_ty(err_ty) { return }

	whole := cx.intern_result_ty(ok_ty, err_ty)
	cx.current_ret = whole
	for r in cx.partial_rets {
		cx.hir.tys[r.to_int().to_uint64_wrapping()] = whole
	}
}

fn check_lambda_pending_tries(var cx &Checker, start Int, actual_ret UInt32) Void {
	for ni in start..cx.hir.tags.length().to_int_wrapping() {
		nt := cx.hir.tags[ni]

		if nt == HK_TRY and cx.hir.b[ni] != 0 {
			is_stream := cx.hir.b[ni] == 2
			cx.hir.b[ni.to_uint64_wrapping()] = 0

			op_ty := cx.hir.ty(cx.hir.a[ni])
			check_result_enclosing(
				cx, op_ty, actual_ret, is_stream, true, cx.hir.spans[ni].clone()
			)
		} else if nt == HK_NULLABLE_UNWRAP and cx.hir.b[ni] != 0 {
			cx.hir.b[ni.to_uint64_wrapping()] = 0
			if (
				not is_nullable_ty(actual_ret) and actual_ret != TY_VOID
				and not cx.has_error_ty(actual_ret)
			) {
				report_optional_try(cx, actual_ret, cx.hir.spans[ni].clone())
			}
		}
	}
}

fn check_try_expr(var cx &Checker, ast &Ast, node UInt32) UInt32 {
	inner_ast := ast.lhs(node)
	diags_before := cx.hir.diags.length()
	report_uninferred_result(cx, ast, inner_ast)

	uninferred_ok := (
		cx.hir.diags.length() > diags_before and ast.tag(inner_ast) == NK_CALL
		and ast.strings.get(ast.lhs(inner_ast)) == "ok"
	)
	rv := check_expr(cx, ast, inner_ast)
	raw_rty := cx.hir.ty(rv)
	rty := if uninferred_ok and is_result_ty(raw_rty) {
		cx.intern_result_ty(cx.result_ok(raw_rty), TY_ERROR)
	} else {
		raw_rty
	}
	try_span := ast.span(inner_ast).clone()

	if is_nullable_ty(rty) {
		guard := absent_guard(cx, rv, try_span.clone())
		pending_opt UInt32 := if cx.current_ret == TY_ERROR { 1 } else { 0 }
		payload := cx.hir.add_node(
			HK_NULLABLE_UNWRAP, nullable_inner(rty), rv, pending_opt, try_span.clone()
		)
		return guarded_value(cx, guard, payload, try_span)
	}

	if rty != TY_ERROR and not is_result_ty(rty) {
		if ast.tag(inner_ast) == NK_INDEX {
			cx.report(
				try_span.clone(),
				"MS3000",
				"`?` after an index is only written as `if var name = place[key]?`, where it borrows the entry in place",
			)
		} else {
			cx.report(
				try_span.clone(),
				"MS3000",
				f"'?' requires a Result or a nullable, found {type_show(cx.hir, rty)}; apply '?' to a value of type Result[T, E] or T?",
			)
		}

		return cx.hir.add_node(HK_TRY, TY_ERROR, rv, 0, try_span)
	}

	var pending_res UInt32 = 0

	if is_result_ty(rty) {
		if cx.current_ret == TY_ERROR {
			pending_res = 1
		} else {
			check_result_enclosing(
				cx, rty, cx.current_ret, false, cx.in_lambda, try_span.clone()
			)
		}
	}

	ok_ty := if is_result_ty(rty) {
		cx.result_ok(rty)
	} else {
		TY_ERROR
	}
	return cx.hir.add_node(HK_TRY, ok_ty, rv, pending_res, try_span)
}

fn unwrap_expected_result(expected_ret UInt32) UInt32 {
	if is_result_ty(expected_ret) { return expected_ret }
	if is_nullable_ty(expected_ret) and is_result_ty(nullable_inner(expected_ret)) {
		return nullable_inner(expected_ret)
	}

	return TY_ERROR
}

fn check_ok_builtin(
	var cx &Checker, ast &Ast, ex, argc Int, expected_ret UInt32, span Span
) UInt32 {
	expected_res := unwrap_expected_result(expected_ret)

	if argc == 0 {
		rty := if is_result_ty(expected_res) {
			expected_res
		} else if is_result_ty(cx.current_ret) {
			cx.current_ret
		} else {
			cx.make_result_ty(TY_VOID)
		}
		return cx.hir.add_node(HK_RES_OK, rty, HIR_NONE, 0, span)
	}

	exp_ok := if is_result_ty(expected_res) {
		cx.result_ok(expected_res)
	} else if is_result_ty(cx.current_ret) {
		cx.result_ok(cx.current_ret)
	} else {
		TY_VOID
	}
	arg0_ast := argument_value(ast, ast.extra[ex + 1])
	arg0 := if exp_ok != TY_VOID {
		check_expr_expected(cx, ast, arg0_ast, exp_ok)
	} else {
		check_expr(cx, ast, arg0_ast)
	}
	arg_ty := cx.hir.ty(arg0)

	// With no expected type, the function's own result type stands only when the
	// argument is its value; `ok(path)` beside a `String!` in an `if` is a `String!`.
	rty := if is_result_ty(expected_res) {
		if cx.result_ok(expected_res) == TY_ERROR {
			cx.intern_result_ty(arg_ty, cx.result_err(expected_res))
		} else {
			expected_res
		}
	} else if is_result_ty(cx.current_ret) and cx.result_ok(cx.current_ret) == arg_ty {
		cx.current_ret
	} else if arg_ty == TY_NEVER {
		// The value never arrives (`ok(panic(..))`), so nothing says what the success
		// type is. `Never` would read as "unknown" to inference, as `error(..)`'s does;
		// the success type is the one that holds nothing.
		cx.make_result_ty(TY_VOID)
	} else {
		cx.make_result_ty(arg_ty)
	}
	coerced := if is_result_ty(rty) {
		coerce_expr(cx, arg0, cx.result_ok(rty), span.clone())
	} else {
		arg0
	}
	return cx.hir.add_node(HK_RES_OK, rty, coerced, 0, span)
}

fn check_error_builtin(
	var cx &Checker, ast &Ast, ex, argc Int, expected_ret UInt32, span Span
) UInt32 {
	expected_res := unwrap_expected_result(expected_ret)
	arg_ast := if argc > 0 {
		argument_value(ast, ast.extra[ex + 1])
	} else {
		AST_NONE
	}
	arg0 := if arg_ast != AST_NONE {
		check_expr(cx, ast, arg_ast)
	} else {
		HIR_NONE
	}
	arg_ty := if arg0 != HIR_NONE {
		cx.hir.ty(arg0)
	} else {
		cx.error_ty()
	}
	rty := if is_result_ty(expected_res) {
		expected_res
	} else if is_result_ty(cx.current_ret) {
		cx.current_ret
	} else {
		cx.intern_result_ty(TY_NEVER, arg_ty)
	}
	coerced := if arg0 != HIR_NONE and is_result_ty(rty) {
		coerce_expr(cx, arg0, cx.result_err(rty), span.clone())
	} else {
		arg0
	}

	if arg0 != HIR_NONE and is_result_ty(rty) {
		err_ty := cx.result_err(rty)
		aty := cx.hir.ty(coerced)
		if (
			not cx.has_error_ty(aty) and not cx.has_error_ty(err_ty) and aty != err_ty
			and aty != TY_NEVER
		) {
			report_mismatch(cx, ast, arg_ast, err_ty, aty, "argument 'cause' of error")
		}
	}

	return cx.hir.add_node(HK_RES_ERR, rty, coerced, 0, span)
}

// The position of method `fid` among the methods of interface type `ity`.
fn iface_method_index(cx &Checker, ity, fid UInt32) UInt32 {
	imethods := cx.hir.structs[struct_idx(ity)].iface_methods
	for mi_i in 0..imethods.length().to_int_wrapping() {
		if imethods[mi_i] == fid { return mi_i.to_uint32() or 0 }
	}
	return 0
}

// The call of `next` on the iterator `recv_arg`: through the interface when the
// iterator is one, else direct.
fn emit_next_call(
	var cx &Checker, ity, fid, next_ty, recv_arg UInt32, span Span
) UInt32 {
	ptypes := cx.hir.funcs[fid.to_int()].param_types.clone()
	rest := (1..ptypes.length()).map(
		pi => cx.hir.add_node(HK_NULL, ptypes[pi], 0, 0, span.clone())
	)

	if cx.iface_types.contains(ity) {
		iex := cx.hir.push_extra(iface_method_index(cx, ity, fid))
		void cx.hir.push_extra(fid)
		void cx.hir.push_extra(rest.length().to_uint32() or 0)
		for a in rest {
			void cx.hir.push_extra(a)
		}
		return cx.hir.add_node(HK_IFACE_CALL, next_ty, recv_arg, iex, span)
	}

	cex := cx.hir.push_extra((1 + rest.length()).to_uint32() or 0)
	void cx.hir.push_extra(recv_arg)
	for a in rest {
		void cx.hir.push_extra(a)
	}
	cx.pending_funcs.append(fid)
	return cx.hir.add_node(HK_CALL, next_ty, fid, cex, span)
}

// `for x in source`: a type with a `next` method is advanced until `next` answers null,
// as `while true { r := source.next(); if r == null { break }; x := r; ... }`. A `T?!`
// answer propagates its error as `?` does. A variable or field path is advanced in
// place; any other value is held by the loop alone.
fn check_for_iterator(
	var cx &Checker, ast &Ast, iter_ast, iter_h UInt32, vname &String, body_ast UInt32,
	span Span
) UInt32 {
	ity := cx.hir.ty(iter_h)
	next_fid := cx.lookup_method_fn(ity, "next")

	if next_fid == null {
		cx.report(
			span.clone(),
			"MS3000",
			f"for requires List, Set, Map, a ReadStream, or an Iterator, found {type_show(cx.hir, ity)}; iterate a collection, e.g. a list literal [1, 2, 3], or implement ReadStream with 'var fn next() T?!' and 'var fn close() Void!', or Iterator with 'var fn next() T?'",
		)
		return HIR_NONE
	}

	fn_info := cx.hir.funcs[next_fid.to_int()].clone()

	for pi in 1..fn_info.param_types.length().to_int_wrapping() {
		if not is_nullable_ty(fn_info.param_types[pi]) {
			cx.report(
				span.clone(),
				"MS3000",
				"`next` of a `for` source takes only optional parameters besides its receiver",
			)
			return HIR_NONE
		}
	}

	cx.pending_funcs.append(next_fid)

	next_ty := fn_info.ret_type
	opt_ty := if is_result_ty(next_ty) {
		cx.result_ok(next_ty)
	} else {
		next_ty
	}

	if not is_nullable_ty(opt_ty) {
		cx.report(
			span.clone(),
			"MS3000",
			f"`next` must answer a nullable to end the loop, found {type_show(cx.hir, next_ty)}",
		)
		return HIR_NONE
	}

	// The iterator: the place itself, or a local the loop owns.
	var stmts = List[UInt32]()
	var recv_ptr = HIR_NONE
	is_var_recv := not fn_info.param_is_var.is_empty() and fn_info.param_is_var[0]
	if is_var_recv {
		recv_ptr = check_lvalue_ptr(cx, ast, iter_ast, span.clone())
	}

	var it_id UInt32 = 0

	if recv_ptr == HIR_NONE {
		it_id = cx.declare_compiler(f"__for_it_{cx.hir.tags.length()}", ity, true)
		stmts.append(
			cx.hir.add_node(
				HK_LOCAL_DEF, TY_VOID, it_id, iter_h, span.clone()
			)
		)
	}

	vty := nullable_inner(opt_ty)
	vid := cx.declare_loop_var(vname, vty, span.clone())
	r_id := cx.declare_compiler(f"__for_r_{cx.hir.tags.length()}", opt_ty, false)
	recv_arg := if recv_ptr != HIR_NONE {
		recv_ptr
	} else if is_var_recv {
		cx.hir.add_node(HK_LOCAL_ADDR, ity, it_id, 0, span.clone())
	} else {
		cx.hir.add_node(HK_LOCAL_GET, ity, it_id, 0, span.clone())
	}
	call_h := emit_next_call(cx, ity, next_fid, next_ty, recv_arg, span.clone())
	var got = call_h

	if is_result_ty(next_ty) {
		var pending_tag UInt32 = 0

		if cx.current_ret == TY_ERROR {
			pending_tag = 2
		} else {
			check_result_enclosing(
				cx, next_ty, cx.current_ret, true, cx.in_lambda, span.clone()
			)
		}

		got = cx.hir.add_node(HK_TRY, opt_ty, call_h, pending_tag, span.clone())
	}

	r_def := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, r_id, got, span.clone())
	r_get := cx.hir.add_node(HK_LOCAL_GET, opt_ty, r_id, 0, span.clone())
	present := cx.hir.add_node(HK_IS_NOT_NULL, TY_BOOL, r_get, 0, span.clone())
	ended := cx.hir.add_node(HK_NOT, TY_BOOL, present, 0, span.clone())
	brk := cx.hir.add_node(HK_BREAK, TY_VOID, 0, 0, span.clone())
	bex := cx.hir.push_extra(brk)
	void cx.hir.push_extra(HIR_NONE)

	leave := cx.hir.add_node(HK_IF, TY_VOID, ended, bex, span.clone())
	r_get2 := cx.hir.add_node(HK_LOCAL_GET, opt_ty, r_id, 0, span.clone())
	item := cx.hir.add_node(HK_NULLABLE_UNWRAP, vty, r_get2, 0, span.clone())
	v_def := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, vid, item, span.clone())
	cx.loop_depth += 1

	body_h := check_block(cx, ast, body_ast)
	cx.loop_depth -= 1

	loop_body := cx.emit_block_expr(
		TY_VOID, [r_def, leave, v_def, body_h], span.clone()
	)
	yes := cx.hir.add_node(HK_BOOL_LIT, TY_BOOL, 1, 0, span.clone())
	stmts.append(cx.hir.add_node(HK_WHILE, TY_VOID, yes, loop_body, span.clone()))
	return cx.emit_block_expr(TY_VOID, stmts, span)
}

// An interface is a set of operations, not a value to build: the error, and a
// placeholder of the error type for the call.
fn interface_construction(var cx &Checker, shown &String, span Span) UInt32 {
	cx.report(
		span.clone(),
		"MS3000",
		f"{shown} is an interface and cannot be constructed; a type whose methods match {shown} passes wherever {shown} is expected, so pass the value directly",
	)
	return cx.hir.add_node(HK_NULL, TY_ERROR, 0, 0, span)
}

// An `if` expression: its branches take one type.
fn check_if_expr(
	var cx &Checker, ast &Ast, node UInt32, span Span, expected UInt32 = TY_ERROR
) UInt32 {
	cond_ast := ast.lhs(node)
	ex := ast.rhs(node).to_int()
	then_ast := ast.extra[ex]
	else_ast := ast.extra[ex + 1]

	if ast.tag(cond_ast) == NK_LET or ast.tag(cond_ast) == NK_VAR {
		bname := ast.strings.get(ast.lhs(cond_ast)).clone()
		bmut := ast.tag(cond_ast) == NK_VAR
		rhs_ast := ast.rhs(cond_ast)
		entry := check_entry_probe(cx, ast, rhs_ast, bmut, span.clone())

		if (
			bmut and not entry.valid
			and (ast.tag(rhs_ast) == NK_IDENT or ast.tag(rhs_ast) == NK_MEMBER)
		) {
			rhs_sp := ast.span(rhs_ast)
			rhs_text := if (
				rhs_sp.file.to_int() < cx.sources.length().to_int_wrapping()
				and rhs_sp.end.to_int() <= cx.sources[
					rhs_sp.file.to_int()
				].length().to_int_wrapping()
			) {
				cx.sources[rhs_sp.file.to_int()].slice(
					rhs_sp.start.to_int().to_uint64_wrapping(),
					rhs_sp.end.to_int().to_uint64_wrapping()
				).clone()
			} else {
				"value"
			}
			c_sp := ast.span(cond_ast)
			var b_start = c_sp.start

			if c_sp.file.to_int() < cx.sources.length().to_int_wrapping() {
				src := cx.sources[c_sp.file.to_int()]
				var p = c_sp.start.to_int()

				if (
					p + 3 <= src.length().to_int_wrapping()
					and src.slice(
						p.to_uint64_wrapping(), (p + 3).to_uint64_wrapping()
					) == "var"
				) {
					p += 3
					while (
						p < src.length().to_int_wrapping()
						and (src.view_bytes()[p] == 32 or src.view_bytes()[p] == 9)
					) {
						p += 1
					}
					b_start = p.to_uint32() or c_sp.start
				}
			}

			cx.report(
				Span(c_sp.file, b_start, c_sp.end),
				"MS3000",
				f"`if var` borrows an entry written as `place[key]?` or `map.get(key)`, but `{rhs_text}` is not one; read the payload by testing `if value != null \{ ... \}`, then use `var copy = x.clone()` for an independent mutable copy, or write the changed value back",
			)
		}

		val_h := if entry.valid {
			entry.probe
		} else {
			check_expr(cx, ast, rhs_ast)
		}
		vty := cx.hir.ty(val_h)
		tmp_loc := cx.declare_compiler("__if_let", vty, false)
		def_tmp := cx.hir.add_node(HK_LOCAL_DEF, vty, tmp_loc, val_h, span.clone())
		get_tmp := cx.hir.add_node(HK_LOCAL_GET, vty, tmp_loc, 0, span.clone())
		var cond_h = HIR_NONE
		var unwrap_h = HIR_NONE
		var inner_ty = vty

		if is_result_ty(vty) {
			inner_ty = cx.result_ok(vty)
			cond_h = cx.hir.add_node(HK_RES_IS_OK, TY_BOOL, get_tmp, 0, span.clone())

			get_u := cx.hir.add_node(HK_LOCAL_GET, vty, tmp_loc, 0, span.clone())
			unwrap_h = cx.hir.add_node(
				HK_RES_UNWRAP_OK, inner_ty, get_u, 0, span.clone()
			)
		} else if is_nullable_ty(vty) {
			inner_ty = nullable_inner(vty)
			cond_h = cx.hir.add_node(HK_IS_NOT_NULL, TY_BOOL, get_tmp, 0, span.clone())

			get_u := cx.hir.add_node(HK_LOCAL_GET, vty, tmp_loc, 0, span.clone())
			unwrap_h = cx.hir.add_node(
				HK_NULLABLE_UNWRAP, inner_ty, get_u, 0, span.clone()
			)
		} else {
			if not cx.has_error_ty(vty) {
				cx.report(
					ast.span(rhs_ast).clone(),
					"MS3000",
					f"an if binding requires a nullable or Result, found {type_show(cx.hir, vty)}; use 'if' for a Bool condition or 'match' for other alternatives",
				)
			}
			cond_h = get_tmp
			unwrap_h = cx.hir.add_node(HK_LOCAL_GET, vty, tmp_loc, 0, span.clone())
		}

		saved_l := cx.locals.clone()
		cx.scope_locals.append([])

		bdepth := cx.block_depth() + 1
		cx.check_shadow(bname, bdepth, ast.span(cond_ast).clone(), bmut)

		b_loc := cx.declare_local(bname, inner_ty, bmut)
		cx.local_depths[b_loc.to_int().to_uint64_wrapping()] = bdepth

		b_def := cx.hir.add_node(
			HK_LOCAL_DEF, inner_ty, b_loc, unwrap_h, ast.name_span(cond_ast)
		)
		var wb = HIR_NONE

		if entry.valid {
			wb = entry_writeback(cx, ast, entry, b_loc, inner_ty, span.clone())
			cx.writebacks.append(wb)
			cx.writeback_loops.append(cx.loop_depth)
		}

		then_body := check_block(cx, ast, then_ast)
		b_frame := cx.scope_locals.pop() or []
		cx.locals = saved_l

		var then_stmts = [b_def, then_body]

		if entry.valid {
			void cx.writebacks.pop()
			void cx.writeback_loops.pop()
			then_stmts.append(wb)
		} else if not hir_ends_early(cx, then_body) {
			var fi = b_frame.length().to_int_wrapping() - 1

			while fi >= 0 {
				cs := cx.emit_close_for_local(b_frame[fi], span.clone())
				if cs != HIR_NONE { then_stmts.append(cs) }
				fi -= 1
			}
		}

		tex := cx.hir.push_extra(then_stmts[0])
		for ts_i in 1..then_stmts.length().to_int_wrapping() {
			void cx.hir.push_extra(then_stmts[ts_i])
		}

		then_hir := cx.hir.add_node(
			HK_BLOCK, TY_VOID, tex, then_stmts.length().to_uint32() or 0, span.clone()
		)
		var else_hir = HIR_NONE
		if else_ast != AST_NONE {
			else_hir = if ast.tag(else_ast) == NK_IF {
				check_expr(cx, ast, else_ast)
			} else {
				check_block(cx, ast, else_ast)
			}
		}

		iex := cx.hir.push_extra(then_hir)
		void cx.hir.push_extra(else_hir)

		if_h := cx.hir.add_node(HK_IF, TY_VOID, cond_h, iex, span.clone())

		if entry.valid {
			kex := cx.hir.push_extra(entry.key_def)
			void cx.hir.push_extra(def_tmp)
			void cx.hir.push_extra(if_h)
			return cx.hir.add_node(HK_BLOCK, TY_VOID, kex, 3, span)
		}

		bex := cx.hir.push_extra(def_tmp)
		void cx.hir.push_extra(if_h)
		return cx.hir.add_node(HK_BLOCK, TY_VOID, bex, 2, span)
	}

	cond := check_expr(cx, ast, cond_ast)
	cty := cx.hir.ty(cond)
	if cty != TY_ERROR and cty != TY_BOOL and cty != TY_NEVER {
		cx.report(
			ast.span(cond_ast).clone(), "MS3001",
			f"expected Bool, found {type_show(cx.hir, cty)} (in an if condition)"
		)
	}

	saved_n := cx.narrowed.clone()
	var nvs = List[String]()
	collect_non_null_vars(ast, cond_ast, nvs)
	narrow_non_null(cx, nvs)

	then_hir := check_block(cx, ast, then_ast, else_ast != AST_NONE, expected)
	cx.narrowed = saved_n

	var else_hir = HIR_NONE

	if else_ast != AST_NONE {
		saved_en := cx.narrowed.clone()
		var envs = List[String]()
		collect_null_vars(ast, cond_ast, envs)
		narrow_non_null(cx, envs)

		if ast.tag(else_ast) == NK_IF {
			else_hir = if expected != TY_ERROR {
				check_expr_expected(cx, ast, else_ast, expected)
			} else {
				check_expr(cx, ast, else_ast)
			}
		} else {
			else_hir = check_block(cx, ast, else_ast, true, expected)
		}

		cx.narrowed = saved_en
	}

	hir_ex := cx.hir.push_extra(then_hir)
	void cx.hir.push_extra(else_hir)

	var res_ty = infer_if_ty(cx.hir, then_hir, else_hir)

	if res_ty == TY_VOID and else_hir != HIR_NONE {
		// A literal that has no type of its own (an empty list, an `ok(...)` or
		// `error(...)`) takes the type of the other branch.
		then_v := branch_value_node(cx.hir, then_hir)
		else_v := branch_value_node(cx.hir, else_hir)
		then_ty := branch_value_ty(cx.hir, then_hir)
		else_ty := branch_value_ty(cx.hir, else_hir)

		if takes_type_of(cx.hir, else_v, else_ty, then_ty) {
			cx.hir.tys[else_v.to_int().to_uint64_wrapping()] = then_ty
			res_ty = then_ty
		} else if takes_type_of(cx.hir, then_v, then_ty, else_ty) {
			cx.hir.tys[then_v.to_int().to_uint64_wrapping()] = else_ty
			res_ty = else_ty
		} else if (
			is_unfixed_enum(cx, then_ty) and is_instance_of_enum(cx, else_ty, then_ty)
		) {
			retype_unfixed_case(cx, then_hir, else_ty)
			res_ty = else_ty
		} else if (
			is_unfixed_enum(cx, else_ty) and is_instance_of_enum(cx, then_ty, else_ty)
		) {
			retype_unfixed_case(cx, else_hir, then_ty)
			res_ty = then_ty
		}
	}

	return cx.hir.add_node(HK_IF, res_ty, cond, hir_ex, span)
}

// A call of a method the program or the standard library declares.
fn check_declared_method_call(
	var cx &Checker, ast &Ast, node, recv_ast, recv_val, rty UInt32, mname &String,
	ex_m, argc_m Int, found UInt32, span Span
) UInt32 {
	// A method with type parameters of its own (`fn T.m[U]`) is checked
	// once per instance, with `U` inferred from the arguments.
	fid := infer_generic_fn_call(
		cx, found, ast, ast.rhs(node).to_int(), TY_ERROR, rty, span.clone(), true
	)
	if fid == null {
		return cx.hir.add_node(HK_NULL, TY_ERROR, 0, 0, span)
	}

	f_mod := if fid.to_int() < cx.body_mod_ids.length().to_int_wrapping() {
		cx.body_mod_ids[fid.to_int()]
	} else {
		-1
	}
	f_decl := if fid.to_int() < cx.fn_decl_nodes.length().to_int_wrapping() {
		cx.fn_decl_nodes[fid.to_int()]
	} else {
		AST_NONE
	}

	if cx.iface_types.contains(rty) {
		fn_info := cx.hir.funcs[fid.to_int()].clone()
		res := resolve_call_args(
			cx, ast, ast.rhs(node).to_int(), fn_info.param_names, fn_info.param_types,
			fn_info.param_is_var, fn_info.param_defaults, 1,
			written_callee(ast, ast.lhs(node)), span.clone(), f_mod, f_decl, false
		)
		rest := res.args
		var midx UInt32 = 0
		imethods := cx.hir.structs[struct_idx(rty)].iface_methods

		for mi_i in 0..imethods.length().to_int_wrapping() {
			if imethods[mi_i] == fid {
				midx = mi_i.to_uint32() or 0
				break
			}
		}

		hir_ex := cx.hir.push_extra(midx)
		void cx.hir.push_extra(fid)
		void cx.hir.push_extra(rest.length().to_uint32() or 0)
		for a in rest {
			void cx.hir.push_extra(a)
		}

		icall := cx.hir.add_node(
			HK_IFACE_CALL, fn_info.ret_type, recv_val, hir_ex, span.clone()
		)
		return wrap_arg_pre(cx, icall, res.pre, span, res.try_defs)
	}

	cx.pending_funcs.append(fid)

	fn_info := cx.hir.funcs[fid.to_int()].clone()
	check_c_op_value(
		cx, fn_info.c_op, node, rty, fn_info.ret_type, ast.name_span(ast.lhs(node))
	)

	recv_is_var := (not fn_info.param_is_var.is_empty() and fn_info.param_is_var[0])

	// A call result that owns a resource and is only borrowed by the method
	// (`run(...).wait()`) gets a local: its owner closes it at the scope's
	// end, and a cancelled task closes it where it leaves.
	recv_tag := cx.hir.tag(recv_val)
	owned_temp := (
		not recv_is_var
		and fn_info.ret_borrow
		and (fn_info.param_modes.is_empty() or fn_info.param_modes[0] != 1)
		and (
			recv_tag == HK_CALL or recv_tag == HK_IFACE_CALL
			or recv_tag == HK_INDIRECT_CALL or recv_tag == HK_BLOCK
		)
		and cx.needs_close(rty)
	)
	var recv_def = HIR_NONE
	var recv_arg = recv_val

	if owned_temp {
		temp_id := cx.declare_temp(f"__recv_{cx.hir.tags.length()}", rty, false)
		recv_def = cx.hir.add_node(
			HK_LOCAL_DEF, TY_VOID, temp_id, recv_val, span.clone()
		)
		recv_arg = cx.hir.add_node(HK_LOCAL_GET, rty, temp_id, 0, span.clone())
	} else if recv_is_var {
		recv_arg = check_var_expr(cx, ast, recv_ast, rty, "self", span.clone())
	}

	saved_self_locals := cx.locals.clone()

	if (
		recv_arg != HIR_NONE
		and argc_m < (fn_info.param_names.length() - 1).to_int_wrapping()
	) {
		rtag := cx.hir.tag(recv_arg)

		if rtag == HK_LOCAL_GET or rtag == HK_LOCAL_ADDR {
			cx.locals["self"] = cx.hir.lhs(recv_arg)
		} else if recv_def == HIR_NONE and not recv_is_var {
			temp_id := cx.declare_temp(f"__recv_{cx.hir.tags.length()}", rty, false)
			recv_def = cx.hir.add_node(
				HK_LOCAL_DEF, TY_VOID, temp_id, recv_arg, span.clone()
			)
			recv_arg = cx.hir.add_node(HK_LOCAL_GET, rty, temp_id, 0, span.clone())
			cx.locals["self"] = temp_id
		}
	}

	res := resolve_call_args(
		cx, ast, ast.rhs(node).to_int(), fn_info.param_names, fn_info.param_types,
		fn_info.param_is_var, fn_info.param_defaults, 1,
		written_callee(ast, ast.lhs(node)), span.clone(), f_mod, f_decl, false
	)
	cx.locals = saved_self_locals

	rest := res.args
	hir_ex := cx.hir.push_extra((1 + rest.length()).to_uint32() or 0)
	void cx.hir.push_extra(recv_arg)
	for a in rest {
		void cx.hir.push_extra(a)
	}
	cx.note_status_call(fid)

	call_h := wrap_arg_pre(
		cx, cx.hir.add_node(HK_CALL, fn_info.ret_type, fid, hir_ex, span.clone()),
		res.pre, span.clone(), res.try_defs
	)
	if recv_def == HIR_NONE { return call_h }

	return cx.emit_block_expr(fn_info.ret_type, [recv_def, call_h], span)
}

// A call of a method the language provides on a built-in type.
fn check_builtin_method_call(
	var cx &Checker, ast &Ast, node, recv_ast, recv_val, rty UInt32, mname &String,
	ex_m, argc_m Int, span Span
) UInt32? {
	need_ptr := needs_lvalue_ptr(rty, mname)
	var ptr_h = if need_ptr {
		check_lvalue_ptr(cx, ast, recv_ast, span.clone())
	} else {
		HIR_NONE
	}
	var tmp_def = HIR_NONE
	var recv_local = HIR_NONE
	var has_recv_local = false

	if ast.tag(recv_ast) == NK_IDENT or ast.tag(recv_ast) == NK_NULL_LIT {
		rname := if ast.tag(recv_ast) == NK_NULL_LIT {
			"null"
		} else {
			ast.strings.get(ast.lhs(recv_ast)).clone()
		}
		rlid := cx.local_read(rname)

		if rlid != null {
			recv_local = rlid
			has_recv_local = true
		}
	}

	// A sort with a comparator works on a local; a field's list is read
	// into one.
	sort_by := mname == "sort" and argc_m == 1 and not has_recv_local

	if need_ptr and (ptr_h == HIR_NONE or sort_by) {
		tag_n := cx.hir.tags.length()
		tmp_id := cx.declare_temp(f"__tmp_mut_{tag_n}", rty, true)
		tmp_def = cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, tmp_id, recv_val, span.clone())
		ptr_h = cx.hir.add_node(HK_LOCAL_ADDR, rty, tmp_id, 0, span.clone())
		recv_local = tmp_id
	}

	pnames_b := builtin_param_names(rty, mname)

	if not pnames_b.is_empty() and argc_m > pnames_b.length().to_int_wrapping() {
		var extra_pos = 0
		var reported_extra = false

		for ai in 0..argc_m {
			raw_a := ast.extra[ex_m + 1 + ai]

			if ast.tag(raw_a) == NK_NAMED_ARG {
				void check_expr(cx, ast, ast.rhs(raw_a))
			} else {
				if extra_pos >= pnames_b.length().to_int_wrapping() {
					report_extra_argument(cx, ast, raw_a)
					reported_extra = true
				}

				void check_expr(cx, ast, raw_a)
				extra_pos += 1
			}
		}

		if reported_extra {
			return cx.hir.add_node(HK_NULL, TY_ERROR, 0, 0, span)
		}
	}

	var ordered_asts = List[UInt32]()
	var slot_filled = List[Bool]()
	var written_slots = List[Int]()

	for _i in 0..argc_m {
		ordered_asts.append(AST_NONE)
		slot_filled.append(false)
	}

	var b_pos = 0

	for ai in 0..argc_m {
		raw_a := ast.extra[ex_m + 1 + ai]
		var b_slot = -1
		var val_a = raw_a

		if ast.tag(raw_a) == NK_NAMED_ARG {
			lbl := ast.strings.get(ast.lhs(raw_a)).clone()
			val_a = ast.rhs(raw_a)

			for pi in 0..pnames_b.length().to_int_wrapping() {
				if pnames_b[pi] == lbl and pi < argc_m {
					b_slot = pi
					break
				}
			}
		}

		if b_slot < 0 {
			while b_pos < argc_m and slot_filled[b_pos] { b_pos += 1 }
			b_slot = b_pos
			b_pos += 1
		}

		if b_slot >= 0 and b_slot < argc_m {
			ordered_asts[b_slot.to_uint64_wrapping()] = val_a
			slot_filled[b_slot.to_uint64_wrapping()] = true
			written_slots.append(b_slot)
		}
	}

	var margs = List[UInt32]()

	for ai in 0..argc_m {
		a_ast := ordered_asts[ai]
		var exp_fn = TY_ERROR

		if ast.tag(a_ast) == NK_LAMBDA {
			if is_list_ty(rty) {
				ety := cx.list_elem(rty)

				if (mname == "sorted" or mname == "sort") and ai == 0 {
					exp_fn = cx.intern_fn_ty([ety, ety], TY_INT)
				} else if (
					mname == "any" or mname == "all" or mname == "count"
					or mname == "find" or mname == "find_index"
				) {
					exp_fn = cx.intern_fn_ty([ety], TY_BOOL)
				} else if mname == "for_each" {
					exp_fn = cx.intern_fn_ty([ety], TY_VOID)
				} else if mname == "flat_map" or mname == "sorted_by_key" {
					exp_fn = cx.intern_fn_ty([ety], TY_ERROR)
				} else if (mname == "fold" and ai == 1 and not margs.is_empty()) {
					acc_t := cx.hir.ty(margs[0])
					exp_fn = cx.intern_fn_ty([acc_t, ety], acc_t)
				} else if (
					(
						((mname == "append" or mname == "prepend") and ai == 0)
						or ((mname == "insert" or mname == "set") and ai == 1)
					)
					and is_fn_context(ety)
				) {
					exp_fn = ety
				}
			} else if is_result_ty(rty) {
				ok_ty := cx.result_ok(rty)
				err_ty := cx.result_err(rty)

				if mname == "map" {
					exp_fn = cx.intern_fn_ty_full([ok_ty], [false], [1], TY_ERROR)
				} else if mname == "and_then" {
					exp_fn = cx.intern_fn_ty_full(
						[ok_ty], [false], [1], cx.intern_result_ty(TY_ERROR, err_ty)
					)
				} else if mname == "map_error" {
					exp_fn = cx.intern_fn_ty_full([err_ty], [false], [1], TY_ERROR)
				} else if mname == "or_else" {
					exp_fn = cx.intern_fn_ty_full([err_ty], [false], [1], rty)
				} else if mname == "get_or_else" {
					exp_fn = cx.intern_fn_ty_full([err_ty], [false], [1], ok_ty)
				}
			} else if is_map_ty(rty) {
				kt := cx.map_key(rty)
				vt := cx.map_val(rty)

				if mname == "for_each" {
					exp_fn = cx.intern_fn_ty([kt, vt], TY_VOID)
				} else if mname == "all" or mname == "any" {
					exp_fn = cx.intern_fn_ty([kt, vt], TY_BOOL)
				} else if (
					(mname == "add" or mname == "set") and ai == 1 and is_fn_context(vt)
				) {
					exp_fn = vt
				} else if mname == "update" and ai == 2 {
					exp_fn = cx.intern_fn_ty([vt], vt)
				}
			} else if is_set_ty(rty) {
				ety := set_elem(cx, rty)

				if mname == "for_each" {
					exp_fn = cx.intern_fn_ty([ety], TY_VOID)
				} else if (mname == "filter" or mname == "any" or mname == "all") {
					exp_fn = cx.intern_fn_ty([ety], TY_BOOL)
				} else if mname == "map" {
					exp_fn = cx.intern_fn_ty([ety], TY_ERROR)
				}
			}
		}

		var exp_arg = TY_ERROR

		if is_list_ty(rty) {
			ety := cx.list_elem(rty)

			if (
				(mname == "extend" or mname == "append_all" or mname == "concat")
				and ai == 0
			) {
				exp_arg = rty
			} else if mname == "splice" and ai == 2 {
				exp_arg = rty
			} else if (mname == "append" or mname == "prepend") and ai == 0 {
				exp_arg = ety
			} else if (mname == "insert" or mname == "set") and ai == 1 {
				exp_arg = ety
			}
		}

		ah := if exp_fn != TY_ERROR {
			check_lambda(cx, ast, a_ast, exp_fn, span.clone())
		} else if exp_arg != TY_ERROR {
			check_expr_expected(cx, ast, a_ast, exp_arg)
		} else {
			check_expr(cx, ast, a_ast)
		}
		margs.append(ah)
	}

	var arg_pre = List[UInt32]()
	var reordered = false

	if written_slots.length().to_int_wrapping() == argc_m {
		for wi in 0..argc_m {
			if written_slots[wi] != wi {
				reordered = true
				break
			}
		}
	}

	if reordered {
		tag_n := cx.hir.tags.length()

		for slot in written_slots {
			ah := margs[slot]
			aty := cx.hir.ty(ah)
			if (
				ah == HIR_NONE or cx.hir.tag(ah) == HK_CLOSURE or aty == TY_ERROR
				or aty == TY_VOID or aty == TY_NEVER
			) {
				continue
			}

			lid := cx.declare_temp(f"__barg_{slot}_{tag_n}", aty, false)
			arg_pre.append(
				cx.hir.add_node(
					HK_LOCAL_DEF, TY_VOID, lid, ah, span.clone()
				)
			)
			margs[slot.to_uint64_wrapping()] = cx.hir.add_node(
				HK_LOCAL_GET, aty, lid, 0, span.clone()
			)
		}
	}

	var builtin_res = HIR_NONE

	if rty == TY_STRING {
		builtin_res = emit_str_method(cx, recv_val, mname, margs, span.clone())
	} else if is_bytes_repr(rty) {
		builtin_res = emit_bytes_method(cx, recv_val, ptr_h, mname, margs, span.clone())
	} else if (
		is_list_ty(rty)
		and missing_member_parameter(
			cx, rty, mname, margs.length().to_int_wrapping()
		) != null
	) {
		missing := (
			missing_member_parameter(cx, rty, mname, margs.length().to_int_wrapping())
			or ""
		).split("\t")
		report_missing_argument(
			cx, span.clone(), missing[0], missing[1], written_callee(ast, ast.lhs(node))
		)
		return cx.hir.add_node(HK_NULL, TY_ERROR, 0, 0, span)
	} else if (
		is_list_ty(rty)
		and unmet_member_bound(
			cx, rty, mname, margs.length().to_int_wrapping()
		) != null
	) {
		report_unknown_member(
			cx,
			span.clone(),
			rty,
			mname,
			unmet: unmet_member_bound(
				cx, rty, mname, margs.length().to_int_wrapping()
			) or "",
		)
		return cx.hir.add_node(HK_NULL, TY_ERROR, 0, 0, span)
	} else if is_list_ty(rty) {
		if mname == "for_each" and margs.length() == 1 {
			fty := cx.hir.ty(margs[0])

			if is_fn_ty(fty) {
				fi := fn_ty_idx(fty)
				if (
					fi < cx.hir.fn_sig_param_vars.length().to_int_wrapping()
					and not cx.hir.fn_sig_param_vars[fi].is_empty()
					and cx.hir.fn_sig_param_vars[fi][0]
				) {
					ptr_h = check_lvalue_ptr(cx, ast, recv_ast, span.clone())
				}
			}
		}

		builtin_res = emit_list_method(
			cx, recv_val, ptr_h, recv_local, rty, mname, margs, span.clone()
		)
	} else if is_map_ty(rty) {
		if (mname == "add" or mname == "add_default") and margs.length() == 2 {
			kt := cx.map_key(rty)
			vt := cx.map_val(rty)
			kh := coerce_expr(cx, margs[0], kt, span.clone())
			vh := coerce_expr(cx, margs[1], vt, span.clone())
			kty := cx.hir.ty(kh)
			vty := cx.hir.ty(vh)
			callee_s := written_callee(ast, ast.lhs(node))
			if (
				not cx.has_error_ty(kt) and not cx.has_error_ty(kty) and kty != kt
				and kty != TY_NEVER
			) {
				report_mismatch(
					cx, ast, ordered_asts[0], kt, kty, f"argument 'key' of {callee_s}"
				)
			}
			if (
				not cx.has_error_ty(vt) and not cx.has_error_ty(vty) and vty != vt
				and vty != TY_NEVER
			) {
				report_mismatch(
					cx, ast, ordered_asts[1], vt, vty, f"argument 'value' of {callee_s}"
				)
			}
		}

		if mname == "for_each" and margs.length() == 1 {
			fty := cx.hir.ty(margs[0])
			if (
				is_fn_ty(fty)
				and fn_ty_idx(
					fty
				) < cx.hir.fn_sig_param_vars.length().to_int_wrapping()
				and cx.hir.fn_sig_param_vars[
					fn_ty_idx(fty)
				].length() >= 2
				and cx.hir.fn_sig_param_vars[fn_ty_idx(fty)][1]
			) {
				ptr_h = check_lvalue_ptr(cx, ast, recv_ast, span.clone())
			}
		}

		builtin_res = emit_map_method(
			cx, recv_val, ptr_h, rty, mname, margs, span.clone()
		)
	} else if is_set_ty(rty) {
		if mname == "add" and margs.length() == 1 {
			ety := set_elem(cx, rty)
			vh := coerce_expr(cx, margs[0], ety, span.clone())
			vty := cx.hir.ty(vh)
			if (
				not cx.has_error_ty(ety) and not cx.has_error_ty(vty) and vty != ety
				and vty != TY_NEVER
			) {
				report_mismatch(
					cx, ast, ordered_asts[0], ety, vty,
					f"argument 'value' of {written_callee(ast, ast.lhs(node))}"
				)
			}
		}

		builtin_res = emit_set_method(
			cx, recv_val, ptr_h, rty, mname, margs, span.clone()
		)
	} else if is_int_type(rty) {
		builtin_res = emit_int_method(cx, recv_val, rty, mname, margs, span.clone())
	} else if is_float_type(rty) {
		builtin_res = emit_float_method(cx, recv_val, rty, mname, margs, span.clone())
	} else if rty == TY_BOOL {
		builtin_res = emit_bool_method(cx, recv_val, mname, span.clone())
	} else if is_result_ty(rty) {
		builtin_res = emit_result_method(cx, recv_val, rty, mname, margs, span.clone())
	}

	if builtin_res != HIR_NONE {
		cx.hir.operations[builtin_res] = f"{type_show(cx.hir, rty)}.{mname}"

		if tmp_def != HIR_NONE or not arg_pre.is_empty() {
			var stmts = List[UInt32]()
			if tmp_def != HIR_NONE {
				stmts.append(tmp_def)
			}
			stmts.extend(arg_pre)
			stmts.append(builtin_res)
			return cx.emit_block_expr(cx.hir.ty(builtin_res), stmts, span)
		}

		return builtin_res
	}

	return null
}

// A call of `map` or `filter` on a list: the lambda takes its parameter type from the
// element.
// The element type a `map` result must have when its target is a list: the lambda
// body is checked against it, so a generic call in the body takes its type arguments
// from the target.
fn mapped_elem_hint(cx &Checker, mname &String, expected UInt32) UInt32 {
	if mname != "map" or not is_list_ty(expected) { return TY_ERROR }
	return cx.list_elem(expected)
}

fn check_list_map_filter_call(
	var cx &Checker, ast &Ast, node, recv_ast, recv_val, rty UInt32, mname &String,
	ex_m, argc_m Int, span Span, expected UInt32 = TY_ERROR
) UInt32? {
	raw_lam := ast.extra[ex_m + 1]
	lam := if ast.tag(raw_lam) == NK_NAMED_ARG {
		ast.rhs(raw_lam)
	} else {
		raw_lam
	}

	if (
		ast.tag(lam) == NK_LAMBDA and ast.extra[ast.lhs(lam).to_int()] == 1
		and ast.tag(ast.rhs(lam)) != NK_BLOCK
	) {
		pname := ast.strings.get(ast.extra[ast.lhs(lam).to_int() + 1]).clone()
		ety := cx.list_elem(rty)
		want_ret := mapped_elem_hint(cx, mname, expected)
		saved := cx.locals.clone()
		saved_ret := cx.current_ret
		saved_in_lam := cx.in_lambda
		cx.current_ret = TY_ERROR
		cx.in_lambda = true

		body_start := cx.hir.tags.length()
		item_loc := cx.declare_local(pname, ety, false)
		body_h := check_expr_expected(cx, ast, ast.rhs(lam), want_ret)
		check_lambda_pending_tries(cx, body_start.to_int_wrapping(), cx.hir.ty(body_h))
		cx.current_ret = saved_ret
		cx.in_lambda = saved_in_lam
		cx.locals = saved

		hex := cx.hir.push_extra(recv_val)
		void cx.hir.push_extra(body_h)

		if mname == "map" {
			out_lty := cx.intern_list_ty(cx.hir.ty(body_h))
			return cx.hir.add_node(
				HK_LIST_MAP, out_lty, item_loc, hex, ast.span(lam).clone()
			)
		}

		return cx.hir.add_node(HK_LIST_FILTER, rty, item_loc, hex, span)
	}

	var fn_h UInt32 = 0

	if ast.tag(lam) == NK_LAMBDA {
		ety := cx.list_elem(rty)
		var exp_ret = mapped_elem_hint(cx, mname, expected)
		if mname == "filter" { exp_ret = TY_BOOL }

		exp_fn := cx.intern_fn_ty([ety], exp_ret)
		fn_h = check_lambda(cx, ast, lam, exp_fn, span.clone())
	} else {
		fn_h = check_expr(cx, ast, lam)
	}

	fty := cx.hir.ty(fn_h)

	if is_fn_ty(fty) {
		ety := cx.list_elem(rty)
		ret_t := cx.hir.fn_sig_rets[fn_ty_idx(fty)]
		out_lty := if mname == "map" {
			cx.intern_list_ty(ret_t)
		} else {
			rty
		}
		tag_n := cx.hir.tags.length()
		var src_id UInt32 = 0
		var stmts = List[UInt32]()

		if cx.hir.tag(recv_val) == HK_LOCAL_GET {
			src_id = cx.hir.lhs(recv_val)
		} else {
			src_id = cx.declare_compiler(f"__lmf_s_{tag_n}", rty, false)
			stmts.append(
				cx.hir.add_node(
					HK_LOCAL_DEF, TY_VOID, src_id, recv_val, span.clone()
				)
			)
		}

		fn_id := cx.declare_compiler(f"__lmf_f_{tag_n}", fty, false)
		out_id := cx.declare_compiler(f"__lmf_o_{tag_n}", out_lty, true)
		idx_id := cx.declare_compiler(f"__lmf_i_{tag_n}", TY_INT, true)
		len_id := cx.declare_compiler(f"__lmf_l_{tag_n}", TY_INT, false)
		d_fn := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, fn_id, fn_h, span.clone())
		empty_o := cx.hir.add_node(HK_LIST_NEW, out_lty, 0, 0, span.clone())
		d_out := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, out_id, empty_o, span.clone())
		z0 := cx.emit_int_lit(TY_INT, 0, span.clone())
		d_idx := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, idx_id, z0, span.clone())
		g_s0 := cx.hir.add_node(HK_LOCAL_GET, rty, src_id, 0, span.clone())
		ln := cx.hir.add_node(HK_LIST_LEN, TY_INT, g_s0, 0, span.clone())
		d_len := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, len_id, ln, span.clone())
		g_i0 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
		g_l0 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, len_id, 0, span.clone())
		cond := cx.hir.add_node(HK_CMP_LT, TY_BOOL, g_i0, g_l0, span.clone())
		g_s1 := cx.hir.add_node(HK_LOCAL_GET, rty, src_id, 0, span.clone())
		g_i1 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
		el := cx.hir.add_node(HK_LIST_GET, ety, g_s1, g_i1, span.clone())
		el_id := cx.declare_compiler(f"__lmf_e_{tag_n}", ety, false)
		d_el := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, el_id, el, span.clone())
		g_f := cx.hir.add_node(HK_LOCAL_GET, fty, fn_id, 0, span.clone())
		g_e0 := cx.hir.add_node(HK_LOCAL_GET, ety, el_id, 0, span.clone())
		cex := cx.hir.push_extra(1)
		void cx.hir.push_extra(g_e0)

		call_v := cx.hir.add_node(HK_INDIRECT_CALL, ret_t, g_f, cex, span.clone())
		var step_h = HIR_NONE

		if mname == "map" {
			o_addr := cx.hir.add_node(HK_LOCAL_ADDR, out_lty, out_id, 0, span.clone())
			step_h = cx.hir.add_node(
				HK_LIST_APPEND, TY_VOID, o_addr, call_v, span.clone()
			)
		} else {
			o_addr := cx.hir.add_node(HK_LOCAL_ADDR, out_lty, out_id, 0, span.clone())
			g_e1 := cx.hir.add_node(HK_LOCAL_GET, ety, el_id, 0, span.clone())
			app_h := cx.hir.add_node(
				HK_LIST_APPEND, TY_VOID, o_addr, g_e1, span.clone()
			)
			tb := cx.emit_block_expr(TY_VOID, [app_h], span.clone())
			ie := cx.hir.push_extra(tb)
			void cx.hir.push_extra(HIR_NONE)
			step_h = cx.hir.add_node(HK_IF, TY_VOID, call_v, ie, span.clone())
		}

		g_i2 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
		one := cx.emit_int_lit(TY_INT, 1, span.clone())
		inc := cx.hir.add_node(HK_ADD_CHECKED, TY_INT, g_i2, one, span.clone())
		set_i := cx.hir.add_node(HK_LOCAL_SET, TY_VOID, idx_id, inc, span.clone())
		wbody := cx.emit_block_expr(TY_VOID, [d_el, step_h, set_i], span.clone())
		wloop := cx.hir.add_node(HK_WHILE, TY_VOID, cond, wbody, span.clone())
		g_o := cx.hir.add_node(HK_LOCAL_GET, out_lty, out_id, 0, span.clone())
		fin := cx.hir.add_node(HK_EXPR_STMT, out_lty, g_o, 0, span.clone())
		stmts.append(d_fn)
		stmts.append(d_out)
		stmts.append(d_idx)
		stmts.append(d_len)
		stmts.append(wloop)
		stmts.append(fin)
		return cx.emit_block_expr(out_lty, stmts, span)
	}

	return null
}

// A call written `receiver.name(args)`: a built-in method, a declared method, or a
// function-valued field.
fn check_member_call(
	var cx &Checker, ast &Ast, node, callee UInt32, span Span,
	expected UInt32 = TY_ERROR
) UInt32 {
	var recv_ast = ast.lhs(callee)
	mname := ast.strings.get(ast.rhs(callee)).clone()

	if (
		ast.tag(recv_ast) == NK_IDENT and ast.strings.get(ast.lhs(recv_ast)) == "Result"
		and (mname == "ok" or mname == "error")
	) {
		ex_r := ast.rhs(node).to_int()
		argc_r := ast.extra[ex_r].to_int()
		if mname == "ok" {
			return check_ok_builtin(cx, ast, ex_r, argc_r, TY_ERROR, span)
		}

		return check_error_builtin(cx, ast, ex_r, argc_r, TY_ERROR, span)
	}

	if ast.tag(recv_ast) == NK_TYPE_APPLY {
		if (
			ast.tag(ast.lhs(recv_ast)) == NK_IDENT
			and ast.strings.get(ast.lhs(ast.lhs(recv_ast))) == "Result"
			and (mname == "ok" or mname == "error")
		) {
			tex := ast.rhs(recv_ast).to_int()
			tc := ast.extra[tex].to_int()

			if tc >= 1 {
				ok_t := resolve_type_node(cx, ast, ast.extra[tex + 1])
				if cx.has_error_ty(ok_t) {
					check_type_node_unknowns(cx, ast, ast.extra[tex + 1])
				}

				var err_t = TY_ERROR

				if tc >= 2 {
					err_t = resolve_type_node(cx, ast, ast.extra[tex + 2])
					if cx.has_error_ty(err_t) {
						check_type_node_unknowns(cx, ast, ast.extra[tex + 2])
					}
				}

				res_ty := if tc >= 2 {
					if not cx.has_error_ty(ok_t) and not cx.has_error_ty(err_t) {
						cx.intern_result_ty(ok_t, err_t)
					} else {
						TY_ERROR
					}
				} else if not cx.has_error_ty(ok_t) {
					cx.make_result_ty(ok_t)
				} else {
					TY_ERROR
				}
				ex_r := ast.rhs(node).to_int()
				argc_r := ast.extra[ex_r].to_int()

				if res_ty == TY_ERROR {
					for ai in 0..argc_r {
						void check_expr(
							cx, ast, argument_value(ast, ast.extra[ex_r + 1 + ai])
						)
					}
					return cx.hir.add_node(HK_NULL, TY_ERROR, 0, 0, span)
				}

				if mname == "ok" {
					return check_ok_builtin(cx, ast, ex_r, argc_r, res_ty, span)
				}

				return check_error_builtin(cx, ast, ex_r, argc_r, res_ty, span)
			}
		}

		written := written_enum_ty(cx, ast, recv_ast)

		if written != TY_ERROR {
			cx.expected_enum = written
			recv_ast = ast.lhs(recv_ast)
		}
	}

	if (
		ast.tag(recv_ast) == NK_BINARY and ast.lhs(recv_ast) == BOP_RANGE
		and mname == "map"
	) {
		ex := ast.rhs(node).to_int()

		if ast.extra[ex].to_int() == 1 {
			lam := ast.extra[ex + 1]

			if (ast.tag(lam) == NK_LAMBDA and ast.extra[ast.lhs(lam).to_int()] == 1) {
				rex := ast.rhs(recv_ast).to_int()
				st_ast := ast.extra[rex]
				en_ast := ast.extra[rex + 1]
				st_h := check_expr(cx, ast, st_ast)
				en_h := check_expr(cx, ast, en_ast)
				check_range_operands(cx, ast, st_ast, en_ast, st_h, en_h)

				pname := ast.strings.get(ast.extra[ast.lhs(lam).to_int() + 1]).clone()
				saved := cx.locals.clone()
				saved_ret := cx.current_ret
				saved_in_lam := cx.in_lambda
				cx.current_ret = TY_ERROR
				cx.in_lambda = true

				body_start := cx.hir.tags.length()
				item_loc := cx.declare_local(pname, TY_INT, false)
				body_h := check_expr(cx, ast, ast.rhs(lam))
				check_lambda_pending_tries(
					cx, body_start.to_int_wrapping(), cx.hir.ty(body_h)
				)
				cx.current_ret = saved_ret
				cx.in_lambda = saved_in_lam
				cx.locals = saved

				out_lty := cx.intern_list_ty(cx.hir.ty(body_h))
				hex := cx.hir.push_extra(st_h)
				void cx.hir.push_extra(en_h)
				void cx.hir.push_extra(body_h)
				return cx.hir.add_node(HK_RANGE_MAP, out_lty, item_loc, hex, span)
			}
		}
	}

	if ast.tag(recv_ast) == NK_IDENT {
		ename := ast.strings.get(ast.lhs(recv_ast)).clone()
		eid := cx.enum_id(ename)
		named := if eid == null { type_named_before_member(cx, ename) } else { null }

		if named != null {
			report_type_member(cx, span.clone(), named, ename, mname, true)
			return cx.hir.add_node(HK_ENUM_INIT, TY_ERROR, 0, 0, span)
		}

		if eid != null {
			en := cx.hir.enums[eid.to_int()].clone()
			cidx := find_enum_case(en, mname)

			if cidx < 0 {
				report_unknown_case(
					cx, span.clone(), ename, mname, en.case_names.clone(), true
				)
				return cx.hir.add_node(HK_ENUM_INIT, TY_ERROR, 0, 0, span)
			}

			ex := ast.rhs(node).to_int()
			argc := ast.extra[ex].to_int()
			known := enum_case_instance(
				cx, eid, cidx, [], expected_instance_of(cx, eid, cx.expected_enum)
			)
			cx.expected_enum = TY_ERROR

			en_k := cx.hir.enums[enum_idx(known)]
			var ftys = en_k.case_field_types[cidx].clone()
			flat_off := if cidx < en_k.case_flat_offsets.length().to_int_wrapping() {
				en_k.case_flat_offsets[cidx].to_int()
			} else {
				0
			}
			fnames := (0..ftys.length().to_int_wrapping()).map(
				fi => if flat_off + fi < en_k.flat_field_names.length().to_int_wrapping() {
					en_k.flat_field_names[flat_off + fi].clone()
				} else {
					""
				}
			)
			var ordered_ast = List[UInt32]()
			var has_named = false

			for ai in 0..argc {
				if ast.tag(ast.extra[ex + 1 + ai]) == NK_NAMED_ARG {
					has_named = true
					break
				}
			}

			if (
				has_named and not fnames.is_empty()
				and argc <= fnames.length().to_int_wrapping()
			) {
				var used = List[Bool]()

				for _fi in 0..fnames.length().to_int_wrapping() {
					ordered_ast.append(AST_NONE)
					used.append(false)
				}

				var pos_args = List[UInt32]()

				for ai in 0..argc {
					raw_a := ast.extra[ex + 1 + ai]

					if ast.tag(raw_a) == NK_NAMED_ARG {
						aname := ast.strings.get(ast.lhs(raw_a))
						var matched = -1

						for fi in 0..fnames.length().to_int_wrapping() {
							if fnames[fi] == aname {
								matched = fi
								break
							}
						}

						if matched >= 0 and not used[matched] {
							ordered_ast[matched.to_uint64_wrapping()] = ast.rhs(raw_a)
							used[matched.to_uint64_wrapping()] = true
						}
					} else {
						pos_args.append(raw_a)
					}
				}

				var pi = 0

				for fi in 0..fnames.length().to_int_wrapping() {
					if not used[fi] and pi < pos_args.length().to_int_wrapping() {
						ordered_ast[fi.to_uint64_wrapping()] = pos_args[pi]
						used[fi.to_uint64_wrapping()] = true
						pi += 1
					}
				}
			}

			var args = List[UInt32]()

			for ai in 0..argc {
				raw_a := ast.extra[ex + 1 + ai]
				val_a := if ai < ordered_ast.length().to_int_wrapping() and ordered_ast[
					ai
				] != AST_NONE {
					ordered_ast[ai]
				} else if ast.tag(raw_a) == NK_NAMED_ARG {
					ast.rhs(raw_a)
				} else {
					raw_a
				}
				args.append(
					if ai < ftys.length().to_int_wrapping() and not is_unfixed_enum(
						cx, known
					) {
						check_expr_expected(cx, ast, val_a, ftys[ai])
					} else {
						check_expr(cx, ast, val_a)
					}
				)
			}

			ety := if known != TY_ENUM_BASE + eid {
				known
			} else {
				enum_case_instance(cx, eid, cidx, args, TY_ERROR)
			}
			ftys = cx.hir.enums[enum_idx(ety)].case_field_types[cidx].clone()

			for ai in 0..args.length().to_int_wrapping() {
				if ai >= ftys.length().to_int_wrapping() { continue }

				args[ai.to_uint64_wrapping()] = coerce_expr(
					cx, args[ai], ftys[ai], span.clone()
				)

				got := cx.hir.ty(args[ai])

				if (
					got != ftys[ai] and not cx.has_error_ty(got)
					and not cx.has_error_ty(ftys[ai])
					and not cx.iface_types.contains(ftys[ai])
				) {
					raw_a := ast.extra[ex + 1 + ai]
					report_mismatch(
						cx,
						ast,
						if ast.tag(
							raw_a
						) == NK_NAMED_ARG { ast.rhs(raw_a) } else { raw_a },
						ftys[ai],
						got,
						f"the payload of {ename}.{mname}",
					)
				}
			}

			hir_ex := cx.hir.push_extra(cidx.to_uint32() or 0)
			void cx.hir.push_extra(args.length().to_uint32() or 0)
			for a in args {
				void cx.hir.push_extra(a)
			}
			return enum_case_node(cx, ety, hir_ex, span)
		}
	}

	recv_val := check_expr(cx, ast, recv_ast)
	rty := cx.hir.ty(recv_val)

	if rty == TY_ERROR {
		ex_err := ast.rhs(node).to_int()
		argc_err := ast.extra[ex_err].to_int()

		for ai in 0..argc_err {
			raw_a := ast.extra[ex_err + 1 + ai]
			var val_a = raw_a
			if ast.tag(raw_a) == NK_NAMED_ARG { val_a = ast.rhs(raw_a) }
			void check_expr(cx, ast, val_a)
		}

		return HIR_NONE
	}

	ex_m := ast.rhs(node).to_int()
	argc_m := ast.extra[ex_m].to_int()

	if is_c_array(cx, rty) and mname == "length" {
		if argc_m != 0 {
			cx.report(span.clone(), "MS3000", "length() takes no arguments")
		}

		arr_len := cx.hir.structs[struct_idx(rty)].c_array_len.to_int()
		lit_idx := cx.hir.add_int(arr_len)
		return cx.hir.add_node(HK_INT_LIT, TY_INT, lit_idx, 0, span)
	}

	if (
		rty == TY_STRING and mname == "find_char" and argc_m == 1
		and cx.lookup_method_fn(rty, mname) == null
	) {
		lam := ast.extra[ex_m + 1]

		if ast.tag(lam) == NK_LAMBDA and ast.extra[ast.lhs(lam).to_int()] == 1 {
			pname := ast.strings.get(ast.extra[ast.lhs(lam).to_int() + 1]).clone()
			saved := cx.locals.clone()
			item_loc := cx.declare_local(pname, TY_STRING, false)
			pred_h := check_expr(cx, ast, ast.rhs(lam))
			cx.locals = saved

			hex := cx.hir.push_extra(recv_val)
			void cx.hir.push_extra(pred_h)
			return cx.hir.add_node(
				HK_STR_FIND_CHAR, make_nullable_ty(TY_INT), item_loc, hex, span
			)
		}
	}

	if is_list_ty(rty) and (mname == "map" or mname == "filter") and argc_m == 1 {
		handled_check_list_map_filter_call := check_list_map_filter_call(
			cx, ast, node, recv_ast, recv_val, rty, mname, ex_m, argc_m, span.clone(),
			expected
		)
		if handled_check_list_map_filter_call != null {
			return handled_check_list_map_filter_call
		}
	}

	pnames_check := builtin_param_names(rty, mname)

	if (
		is_builtin_method(rty, mname, argc_m)
		or (
			not pnames_check.is_empty()
			and argc_m > pnames_check.length().to_int_wrapping()
			and is_builtin_method(rty, mname, pnames_check.length().to_int_wrapping())
		)
	) {
		handled_check_builtin_method_call := check_builtin_method_call(
			cx, ast, node, recv_ast, recv_val, rty, mname, ex_m, argc_m, span.clone()
		)
		if handled_check_builtin_method_call != null {
			return handled_check_builtin_method_call
		}
	}

	if is_struct_ty(rty) or is_enum_ty(rty) {
		rname := type_show(cx.hir, rty)

		if cx.ambiguous_methods.contains(f"{rname}.{mname}") {
			cx.report(
				ast.span(callee).clone(),
				"MS2001",
				f"ambiguous member {mname} on {rname}; more than one method provides it",
			)
			return cx.hir.add_node(HK_LOCAL_GET, TY_ERROR, 0, 0, span)
		}
	}

	found := cx.lookup_method_fn(rty, mname)

	if found != null {
		var fallback_builtin_to_string = false

		if mname == "to_string" and argc_m == 0 and not cx.iface_types.contains(rty) {
			fi := found.to_int()
			f_info := cx.hir.funcs[fi]

			if f_info.param_names.length() > 1 {
				has_def := (
					f_info.param_defaults.length() > 1
					and f_info.param_defaults[1] != HIR_NONE
				)
				var has_ast_def = false

				if (
					not has_def and fi < cx.fn_decl_nodes.length().to_int_wrapping()
					and cx.fn_decl_nodes[fi] != AST_NONE
					and cx.body_mod_ids[fi] < cx.mod_asts.length().to_int_wrapping()
				) {
					d_ast := cx.mod_asts[cx.body_mod_ids[fi]]
					dn := cx.fn_decl_nodes[fi]

					if d_ast.tag(dn) == NK_FN_DECL {
						dex := d_ast.rhs(dn).to_int()
						pc := d_ast.extra[dex + 2].to_int()
						if pc > 0 {
							has_ast_def = (
								read_fn_param_default(
									d_ast, dex, pc, 0
								) != AST_NONE
							)
						}
					}
				}

				if not has_def and not has_ast_def {
					fallback_builtin_to_string = true
				}
			}
		}

		if not fallback_builtin_to_string {
			return check_declared_method_call(
				cx, ast, node, recv_ast, recv_val, rty, mname, ex_m, argc_m, found, span
			)
		}
	}

	if mname == "clone" and not cx.is_free_type_variable(rty) {
		unmet := unmet_clone(cx, rty)

		if unmet == null {
			cx.hir.cloned_nodes.append(recv_val)
			return cx.hir.add_node(HK_VALUE_CLONE, rty, recv_val, 0, span)
		}

		report_unknown_member(cx, span.clone(), rty, mname, unmet: unmet.clone())
		return cx.hir.add_node(HK_NULL, TY_ERROR, 0, 0, span)
	}

	if is_bounded_type_var(cx, rty) {
		bnds := bounded_var_bounds(cx, rty)
		has_eq := bnds.any(
			b => b == "Equal" or b == "Comparable" or b == "Hashable" or b == "Data"
		)
		has_cmp := bnds.any(b => b == "Comparable")
		has_hash := bnds.any(b => b == "Hashable")
		has_str := bnds.any(b => b == "Stringable")
		has_close := bnds.any(b => b == "Closeable")
		if mname == "equals" and has_eq {
			return cx.hir.add_node(HK_BOOL_LIT, TY_BOOL, 0, 0, span)
		}
		if mname == "compare" and has_cmp {
			return cx.hir.add_node(HK_INT_LIT, TY_INT, 0, 0, span)
		}
		if mname == "hash" and has_hash {
			return cx.hir.add_node(HK_INT_LIT, TY_INT, 0, 0, span)
		}
		if mname == "to_string" and has_str {
			return cx.hir.add_node(HK_NULL, TY_STRING, 0, 0, span)
		}
		if mname == "close" and has_close {
			return cx.hir.add_node(HK_NULL, TY_VOID, 0, 0, span)
		}

		for b in bnds {
			iface := cx.resolve_type(b)

			if iface != TY_ERROR and cx.iface_types.contains(iface) {
				for fid in cx.hir.structs[struct_idx(iface)].iface_methods {
					full := cx.hir.funcs[fid.to_int()].name
					at := full.last_index_of("__") or 0
					if full.slice(at + 2, full.length()) == mname {
						return cx.hir.add_node(
							HK_NULL, cx.hir.funcs[fid.to_int()].ret_type, 0, 0, span
						)
					}
				}
			}
		}
	}

	if is_struct_ty(rty) {
		fidx := cx.find_field(rty, mname)

		if fidx >= 0 {
			fty := cx.hir.structs[struct_idx(rty)].field_types[fidx]

			// A field whose type is still unresolved (a generic's own body) is
			// no unknown member.
			if fty == TY_ERROR {
				return cx.hir.add_node(HK_NULL, TY_ERROR, 0, 0, span)
			}

			if is_fn_ty(fty) {
				fget := cx.hir.add_node(
					HK_FIELD_GET, fty, recv_val, fidx.to_uint32() or 0, span.clone()
				)
				return emit_indirect_call(
					cx, ast, fget, ast.rhs(node).to_int(), mname, false, span
				)
			}

			for ai in 0..argc_m {
				raw_a := ast.extra[ex_m + 1 + ai]
				val_a := if ast.tag(raw_a) == NK_NAMED_ARG {
					ast.rhs(raw_a)
				} else {
					raw_a
				}
				void check_expr(cx, ast, val_a)
			}

			disp := if ast.tag(recv_ast) == NK_IDENT {
				f"{ast.strings.get(ast.lhs(recv_ast))}.{mname}"
			} else {
				mname.clone()
			}
			cx.report(
				span.clone(),
				"MS3000",
				f"{disp} is not a function (it has type {type_show(cx.hir, fty)}); only functions and methods can be called, so remove the (...) or call a function instead",
			)
			return cx.hir.add_node(HK_NULL, TY_ERROR, 0, 0, span)
		}
	}

	if mname == "to_string" and ast.extra[ast.rhs(node).to_int()].to_int() == 0 {
		return emit_to_string(cx, recv_val, rty, span)
	}
	if (
		mname == "hash" and ast.extra[ast.rhs(node).to_int()].to_int() == 0
		and hashable(cx, rty)
	) {
		return emit_hash(cx, recv_val, rty, span)
	}

	if (
		mname == "equals" and ast.extra[ast.rhs(node).to_int()].to_int() == 1
		and satisfies(cx, rty, "Equal")
	) {
		ex_eq := ast.rhs(node).to_int()
		other_h := coerce_expr(
			cx,
			check_expr_expected(
				cx, ast, argument_value(ast, ast.extra[ex_eq + 1]), rty
			),
			rty,
			span.clone(),
		)
		return emit_equal(cx, recv_val, other_h, rty, span)
	}

	unmet := (
		unmet_member_bound(cx, rty, mname, ast.extra[ast.rhs(node).to_int()].to_int())
		or ""
	)
	report_unknown_member(cx, span.clone(), rty, mname, unmet: unmet)
	if is_nullable_ty(rty) and mname == "ok_or" {
		attach_ok_or_fix(
			cx, span.file, written_start(ast, recv_ast), span.start, ast.span(node).end
		)
	}
	return HIR_NONE
}

// A call of a generic function written with type arguments; null when the callee names
// no generic function this handles.
fn check_type_apply_call(
	var cx &Checker, ast &Ast, node, callee UInt32, span Span
) UInt32? {
	tname := ast.strings.get(ast.lhs(ast.lhs(callee))).clone()
	tex := ast.rhs(callee).to_int()

	if tname == "List" and ast.extra[tex] == 1 {
		elem_ty := resolve_type_node(cx, ast, ast.extra[tex + 1])

		if elem_ty != TY_ERROR {
			lty := cx.intern_list_ty(elem_ty)
			hint := reserve_hint(cx, ast, node)
			return cx.hir.add_node(HK_LIST_NEW, lty, hint, 0, span)
		}
	}

	if tname == "Map" and ast.extra[tex] == 2 {
		kt := resolve_type_node(cx, ast, ast.extra[tex + 1])
		vt := resolve_type_node(cx, ast, ast.extra[tex + 2])
		report_unhashable(cx, ast, callee, kt)

		if kt != TY_ERROR and vt != TY_ERROR {
			mty := cx.intern_map_ty(kt, vt)
			hint := reserve_hint(cx, ast, node)
			return cx.hir.add_node(HK_MAP_NEW, mty, hint, 0, span)
		}
	}

	if tname == "Set" and ast.extra[tex] == 1 {
		elem_ty := resolve_type_node(cx, ast, ast.extra[tex + 1])
		report_unhashable(cx, ast, callee, elem_ty)

		call_ex := ast.rhs(node).to_int()
		if (
			elem_ty != TY_ERROR and ast.extra[call_ex] == 1
			and ast.tag(ast.extra[call_ex + 1]) != NK_NAMED_ARG
		) {
			return set_from_list(cx, ast, ast.extra[call_ex + 1], elem_ty, span)
		}

		if elem_ty != TY_ERROR {
			sty := intern_set_ty(cx, elem_ty)
			hint := reserve_hint(cx, ast, node)
			return cx.hir.add_node(HK_MAP_NEW, sty, hint, 0, span)
		}
	}

	tc := ast.extra[tex].to_int()
	var targs = List[UInt32]()
	var all_ok = true

	for k in 0..tc {
		at := resolve_type_node(cx, ast, ast.extra[tex + 1 + k])
		if at == TY_ERROR { all_ok = false }
		targs.append(at)
	}

	ex := ast.rhs(node).to_int()
	s_id := cx.struct_id(tname)

	if s_id != null {
		if all_ok and not fill_default_type_args(cx, s_id, targs) {
			all_ok = false
		}

		mono_ty := if all_ok {
			instantiate_struct(cx, s_id, targs)
		} else {
			TY_STRUCT_BASE + s_id
		}
		mono_sid := struct_idx(mono_ty).to_uint32() or 0
		st := cx.hir.structs[mono_sid.to_int()].clone()

		if st.is_iface {
			written := if targs.is_empty() {
				tname.clone()
			} else {
				f"{tname}[{targs.map(t => type_show(cx.hir, t)).join(", ")}]"
			}
			return interface_construction(cx, written, span)
		}

		if st.is_foreign {
			report_c_construct(cx, tname, span.clone())
			return cx.hir.add_node(HK_NULL, TY_ERROR, 0, 0, span)
		}

		s_mod := if s_id.to_int() < cx.struct_mod_ids.length().to_int_wrapping() {
			cx.struct_mod_ids[s_id.to_int()]
		} else {
			-1
		}
		s_decl := if s_id.to_int() < cx.struct_decl_nodes.length().to_int_wrapping() {
			cx.struct_decl_nodes[s_id.to_int()]
		} else {
			AST_NONE
		}
		res := resolve_call_args(
			cx, ast, ex, st.field_names, st.field_types, [], st.field_defaults, 0,
			tname, span.clone(), s_mod, s_decl, true
		)
		args := res.args
		hir_ex := cx.hir.push_extra(args.length().to_uint32() or 0)

		for a in args {
			if cx.hir.tag(a) == HK_LOCAL_GET and cx.needs_close(cx.hir.ty(a)) {
				cx.moved_locals[cx.hir.lhs(a)] = true
			}
			void cx.hir.push_extra(a)
		}

		init_h := cx.hir.add_node(
			HK_STRUCT_INIT, mono_ty, mono_sid, hir_ex, span.clone()
		)
		return wrap_arg_pre(cx, init_h, res.pre, span)
	}

	f_id := cx.fn_id(tname)

	if f_id != null {
		cx.call_span = span.clone()

		if (
			all_ok and f_id.to_int() < cx.fn_decl_nodes.length().to_int_wrapping()
			and f_id.to_int() < cx.body_mod_ids.length().to_int_wrapping()
		) {
			decl := cx.fn_decl_nodes[f_id.to_int()]
			mi := cx.body_mod_ids[f_id.to_int()]

			if decl != AST_NONE and mi < cx.mod_asts.length().to_int_wrapping() {
				infos := cx.mod_asts[mi].type_param_info(decl)

				if infos.any(info => not info.bounds.is_empty()) {
					callee_ast := cx.mod_asts[mi].clone()
					void report_unmet_type_bounds(
						cx, callee_ast, infos, targs, span.clone()
					)
				}
			}
		}

		f_mod := if f_id.to_int() < cx.body_mod_ids.length().to_int_wrapping() {
			cx.body_mod_ids[f_id.to_int()]
		} else {
			-1
		}
		var bad_c_mem = false

		if (
			all_ok and f_mod == cx.c_mod_id
			and cx.hir.funcs[f_id.to_int()].name == "c_memory" and not targs.is_empty()
			and targs[0] != TY_ERROR and not is_c_pointee(cx, targs[0])
		) {
			cx.report(
				span.clone(),
				"MS3000",
				f"`c_memory` needs a C value or C struct, not {type_show(cx.hir, targs[0])}",
			)
			bad_c_mem = true
		}

		mono_fid := if all_ok {
			instantiate_func(cx, f_id, targs)
		} else {
			f_id
		}
		if not bad_c_mem {
			cx.pending_funcs.append(mono_fid)
		}

		fn_info := cx.hir.funcs[mono_fid.to_int()].clone()
		f_decl := if f_id.to_int() < cx.fn_decl_nodes.length().to_int_wrapping() {
			cx.fn_decl_nodes[f_id.to_int()]
		} else {
			AST_NONE
		}
		res := resolve_call_args(
			cx, ast, ex, fn_info.param_names, fn_info.param_types, fn_info.param_is_var,
			fn_info.param_defaults, 0, tname, span.clone(), f_mod, f_decl, false
		)
		args := res.args
		if fn_info.c_op != C_OP_NONE {
			check_c_fn_call(
				cx, fn_info.c_op, node, fn_info.c_type_arg, args, span.clone()
			)
		}

		hir_ex := cx.hir.push_extra(args.length().to_uint32() or 0)
		for a in args {
			void cx.hir.push_extra(a)
		}
		cx.note_status_call(mono_fid)

		call_h := cx.hir.add_node(
			HK_CALL, fn_info.ret_type, mono_fid, hir_ex, span.clone()
		)
		return wrap_arg_pre(cx, call_h, res.pre, span, res.try_defs)
	}

	// `name[Type](..)` where nothing is called `name`.
	if (
		cx.local_read(tname) == null and cx.enum_id(tname) == null
		and cx.alias_id(tname) == null and not is_prelude_type_name(tname)
		and cx.resolve_type(tname) == TY_ERROR
	) {
		report_unknown_binding(cx, ast.span(ast.lhs(callee)).clone(), tname)
		return cx.hir.add_node(HK_LOCAL_GET, TY_ERROR, 0, 0, span)
	}

	return null
}

// A call of a written callee: a type application, a method, or a function value.
fn check_call_expr(
	var cx &Checker, ast &Ast, node UInt32, span Span, expected UInt32 = TY_ERROR
) UInt32 {
	callee := ast.lhs(node)

	if ast.tag(callee) == NK_TYPE_APPLY and ast.tag(ast.lhs(callee)) == NK_IDENT {
		handled := check_type_apply_call(cx, ast, node, callee, span.clone())
		if handled != null { return handled }
	}

	if ast.tag(callee) == NK_TYPE_APPLY and ast.tag(ast.lhs(callee)) == NK_MEMBER {
		tex := ast.rhs(callee).to_int()
		tcount := ast.extra[tex].to_int()
		written := (0..tcount).map(
			k => resolve_type_node(cx, ast, ast.extra[tex + 1 + k])
		)

		if not written.any(t => t == TY_ERROR) {
			member := ast.lhs(callee)
			recv_ast := ast.lhs(member)
			mname := ast.strings.get(ast.rhs(member)).clone()
			recv_val := check_expr(cx, ast, recv_ast)
			rty := cx.hir.ty(recv_val)

			if rty != TY_ERROR {
				rname := if is_struct_ty(rty) {
					cx.hir.structs[struct_idx(rty)].name.clone()
				} else if is_enum_ty(rty) {
					cx.hir.enums[enum_idx(rty)].name.clone()
				} else {
					type_show(cx.hir, rty)
				}
				base := (
					lookup_bound_method_fid(cx, rname, mname)
					or cx.lookup_method_fn(rty, mname)
				)

				if base != null {
					var all_targs = builtin_type_args(cx, rty)
					all_targs.extend(written)

					inst := instantiate_method(cx, base, all_targs, rty)
					ex_m := ast.rhs(node).to_int()
					argc_m := ast.extra[ex_m].to_int()
					return check_declared_method_call(
						cx, ast, node, recv_ast, recv_val, rty, mname, ex_m, argc_m,
						inst, span
					)
				}

				if (
					is_result_ty(rty) or is_list_ty(rty) or is_map_ty(rty)
					or is_set_ty(rty)
				) {
					return check_member_call(cx, ast, node, member, span, expected)
				}
			}
		}
	}

	if ast.tag(callee) == NK_MEMBER {
		return check_member_call(cx, ast, node, callee, span, expected)
	}

	callee_h := check_expr(cx, ast, callee)
	sig_ty := c_fn_signature(cx, cx.hir.ty(callee_h))
	if is_fn_ty(sig_ty) {
		return emit_indirect_call(
			cx,
			ast,
			callee_h,
			ast.rhs(node).to_int(),
			if ast.tag(callee) == NK_IDENT {
				ast.strings.get(ast.lhs(callee)).clone()
			} else {
				""
			},
			false,
			span,
		)
	}

	return HIR_NONE
}

// A member read: a field, an enum case, a module name, or a method value.
fn check_member_expr(var cx &Checker, ast &Ast, node UInt32, span Span) UInt32 {
	var lhs_ast = ast.lhs(node)
	fname := ast.strings.get(ast.rhs(node)).clone()

	// `Nullable[Int].null`: a Nullable has no qualified cases.
	if (
		ast.tag(lhs_ast) == NK_TYPE_APPLY and ast.tag(ast.lhs(lhs_ast)) == NK_IDENT
		and ast.strings.get(ast.lhs(ast.lhs(lhs_ast))) == "Nullable"
	) {
		report_type_member(
			cx, span.clone(), make_nullable_ty(TY_INT), "Nullable", fname, false
		)
		return cx.hir.add_node(HK_FIELD_GET, TY_ERROR, 0, 0, span)
	}

	// `Opt[Int].None` names the instance the case belongs to.
	if ast.tag(lhs_ast) == NK_TYPE_APPLY {
		written := written_enum_ty(cx, ast, lhs_ast)

		if written != TY_ERROR {
			cx.expected_enum = written
			lhs_ast = ast.lhs(lhs_ast)
		}
	}

	if ast.tag(lhs_ast) == NK_IDENT {
		ename := ast.strings.get(ast.lhs(lhs_ast)).clone()
		eid := cx.enum_id(ename)

		if eid != null {
			cidx := find_enum_case(cx.hir.enums[eid.to_int()], fname)

			if cidx >= 0 {
				ex := cx.hir.push_extra(cidx.to_uint32() or 0)
				void cx.hir.push_extra(0)

				ety := enum_case_instance(
					cx, eid, cidx, [], expected_instance_of(cx, eid, cx.expected_enum)
				)
				cx.expected_enum = TY_ERROR
				void cx.opaque_denied(
					span.clone(), ety, f"case {fname} cannot be built here"
				)
				return enum_case_node(cx, ety, ex, span)
			}

			report_unknown_case(
				cx, span.clone(), ename, fname,
				cx.hir.enums[eid.to_int()].case_names.clone(), false
			)
			return cx.hir.add_node(HK_ENUM_INIT, TY_ERROR, 0, 0, span)
		}

		named := type_named_before_member(cx, ename)

		if named != null {
			report_type_member(cx, span.clone(), named, ename, fname, false)
			return cx.hir.add_node(HK_FIELD_GET, TY_ERROR, 0, 0, span)
		}
	}

	target := check_expr(cx, ast, lhs_ast)
	tty := cx.hir.ty(target)
	if tty == TY_ERROR {
		return cx.hir.add_node(HK_FIELD_GET, TY_ERROR, target, 0, span)
	}

	fidx := cx.find_field(tty, fname)

	if fidx < 0 {
		recv_sp := ast.span(lhs_ast).clone()
		whole := Span(recv_sp.file, recv_sp.start, span.end)
		bm := try_bound_method(cx, ast, lhs_ast, target, tty, fname, whole)
		if bm != HIR_NONE { return bm }

		if is_generic_method_value(cx, tty, fname) {
			cx.report(
				span.clone(),
				"MS3000",
				"a generic method value requires explicit specialization; write it with its type arguments, such as `result.map[Type]`, or call it with arguments",
			)
			return cx.hir.add_node(HK_FIELD_GET, TY_ERROR, target, 0, span)
		}

		report_unknown_member(
			cx, span.clone(), tty, fname, ast.tag(lhs_ast) == NK_MEMBER
		)
		return cx.hir.add_node(HK_FIELD_GET, TY_ERROR, target, 0, span)
	}

	void cx.opaque_denied(span.clone(), tty, f"field {fname} is hidden")

	fty := cx.hir.structs[struct_idx(tty)].field_types[fidx]
	return cx.hir.add_node(HK_FIELD_GET, fty, target, fidx.to_uint32() or 0, span)
}

// A unary operator on an operand.
fn check_unary_expr(var cx &Checker, ast &Ast, node UInt32, span Span) UInt32 {
	op := ast.lhs(node)

	if op == UOP_NEG and ast.tag(ast.rhs(node)) == NK_INT_LIT {
		v := ast.ints[ast.lhs(ast.rhs(node)).to_int()]
		lit_span := ast.span(ast.rhs(node)).clone()
		if v == -9223372036854775807 - 1 {
			return cx.emit_int_lit(TY_INT, v, lit_span)
		}

		return cx.emit_int_lit(TY_INT, -v, lit_span)
	}

	operand := check_expr(cx, ast, ast.rhs(node))
	oty := cx.hir.ty(operand)
	is_dec := (
		is_struct_ty(oty)
		and declared_name(cx.hir.structs[struct_idx(oty)].name) == "Decimal"
	)

	if op == UOP_POS {
		if (
			oty != TY_ERROR and not is_int_type(oty) and oty != TY_FLOAT32
			and oty != TY_FLOAT64 and not is_dec and not is_word_ty(cx, oty)
		) {
			cx.report(
				span.clone(), "MS3000",
				f"unary + requires a numeric operand, found {type_show(cx.hir, oty)}"
			)
		}
		return operand
	}

	if op == UOP_BITNOT { return emit_bitwise_not(cx, operand, span) }

	if op == UOP_NEG and is_word_ty(cx, oty) {
		negated := emit_word_negate(cx, operand, oty, span.clone())
		if negated != HIR_NONE { return negated }
	}

	if op == UOP_NEG and is_dec {
		return cx.extern_runtime_call(
			"msstd_decimal_negate", [oty], oty, [operand], span
		)
	}

	if op == UOP_NEG {
		if is_unsigned_int(oty) {
			cx.report(
				span.clone(),
				"MS3000",
				f"unary - is not defined for {type_show(cx.hir, oty)}; subtract from zero with a wider signed type, e.g. 0 - x.to_int()",
			)
		} else if (
			oty != TY_ERROR and not is_int_type(oty) and oty != TY_FLOAT32
			and oty != TY_FLOAT64
		) {
			cx.report(
				span.clone(), "MS3000",
				f"unary - requires a numeric operand, found {type_show(cx.hir, oty)}"
			)
		}

		cx.bump_purity(PURITY_PARTIAL)
		return cx.hir.add_node(HK_NEG_CHECKED, oty, operand, 0, span)
	}

	if oty != TY_ERROR and oty != TY_BOOL {
		cx.report(
			span.clone(),
			"MS3000",
			f"not requires Bool, found {type_show(cx.hir, oty)}; compare explicitly, e.g. not (x == 0)",
		)
	}
	return cx.hir.add_node(HK_NOT, TY_BOOL, operand, 0, span)
}

// A name: a local, a constant, a function value, or an enum case.
fn check_ident_expr(var cx &Checker, ast &Ast, node UInt32, span Span) UInt32 {
	name := ast.strings.get(ast.lhs(node)).clone()

	if name == "__LINE__" {
		file := span.file.to_int()
		var line = 1

		if file < cx.hir.source_line_starts.length().to_int_wrapping() {
			starts := cx.hir.source_line_starts[file]

			for i in 0..starts.length().to_int_wrapping() {
				if starts[i] > span.start { break }

				line = (i + 1)
			}
		}

		return cx.emit_int_lit(TY_INT, line, span)
	}

	if name == "__FILE__" {
		file := span.file.to_int()
		path := if file < cx.hir.source_files.length().to_int_wrapping() {
			cx.hir.source_files[file].clone()
		} else {
			""
		}
		return cx.emit_str_lit(path, span)
	}

	found := cx.local_read(name)

	if found == null {
		cval := cx.scopes[cx.scope_mod].consts.get(name)

		if cval != null {
			id := cx.hir.add_int(cval)
			cty := cx.scopes[cx.scope_mod].const_types.get(name) or TY_INT
			return cx.hir.add_node(HK_INT_LIT, cty, id, 0, span)
		}

		cref := cx.scopes[cx.scope_mod].const_exprs.get(name)

		if cref != null and cref.mod_id < cx.mod_asts.length().to_int_wrapping() {
			c_mod := cref.mod_id
			c_expr := cref.expr_node
			c_ty := cref.ty_node
			cast_ast := cx.mod_asts[c_mod].clone()

			// The value's names resolve in the module that declares the constant.
			saved_mod := cx.scope_mod
			cx.scope_mod = c_mod

			cty := if c_ty != AST_NONE {
				resolve_type_node(cx, cast_ast, c_ty)
			} else {
				TY_ERROR
			}

			// A constant that depends on itself is reported where it is declared.
			key := f"{c_mod}:{c_expr}"

			if cx.const_active.contains(key) {
				cx.scope_mod = saved_mod
				return cx.hir.add_node(HK_LOCAL_GET, TY_ERROR, 0, 0, span)
			}

			cx.const_active[key.clone()] = true

			// The constant's own errors are reported where it is declared.
			kept := cx.hir.diags.length()
			var val_h = HIR_NONE

			if cty != TY_ERROR {
				val_h = coerce_expr(
					cx, check_expr_expected(cx, cast_ast, c_expr, cty), cty, span
				)
			} else {
				val_h = check_expr(cx, cast_ast, c_expr)
			}

			while cx.hir.diags.length() > kept {
				void cx.hir.diags.pop()
			}
			cx.const_active.remove(key)
			cx.scope_mod = saved_mod
			return val_h
		}

		fid := cx.fn_id(name)
		if fid != null {
			return fn_value(cx, fid, span.clone())
		}

		var owners = 0
		for e in cx.scopes[cx.scope_mod].enums.entries() {
			if find_enum_case(cx.hir.enums[e.value.to_int()], name) >= 0 { owners += 1 }
		}

		if owners > 1 {
			report_ambiguous_case(cx, span.clone(), name)
			return cx.hir.add_node(HK_LOCAL_GET, TY_ERROR, 0, 0, span)
		}

		for e in cx.scopes[cx.scope_mod].enums.entries() {
			eid := e.value
			en := cx.hir.enums[eid.to_int()]
			cidx := find_enum_case(en, name)

			if cidx >= 0 and en.case_field_types[cidx].is_empty() {
				eex := cx.hir.push_extra(cidx.to_uint32() or 0)
				void cx.hir.push_extra(0)
				return cx.hir.add_node(HK_ENUM_INIT, TY_ENUM_BASE + eid, eid, eex, span)
			}
		}

		if cx.resolve_type(name) != TY_ERROR {
			cx.report(
				span.clone(),
				"MS3000",
				f"{name} is a type name, not a value; write a value of the type instead",
			)
			return cx.hir.add_node(HK_LOCAL_GET, TY_ERROR, 0, 0, span)
		}

		report_unknown_binding(cx, span.clone(), name)
		return cx.hir.add_node(HK_LOCAL_GET, TY_ERROR, 0, 0, span)
	}

	ty := cx.local_types[found.to_int()]
	get_n := cx.hir.add_node(HK_LOCAL_GET, ty, found, 0, span.clone())
	nt := cx.narrowed.get(name)
	if nt != null and is_nullable_ty(ty) {
		return cx.hir.add_node(HK_NULLABLE_UNWRAP, nt, get_n, 0, span)
	}

	return get_n
}

// A list literal: its elements share one type.
fn check_list_lit(var cx &Checker, ast &Ast, node UInt32, span Span) UInt32 {
	ex := ast.lhs(node).to_int()
	cnt := ast.rhs(node).to_int()
	if cnt == 0 {
		return cx.hir.add_node(HK_LIST_NEW, TY_ANY, 0, 0, span)
	}

	checked := (0..cnt).map(i => check_expr(cx, ast, ast.extra[ex + i]))
	ety := settle_enum_ty(cx, checked.map(h => cx.hir.ty(h)))
	var elems = [coerce_expr(cx, checked[0], ety, span.clone())]

	for i in 1..cnt {
		entry_ast := ast.extra[ex + i]
		eh := coerce_expr(cx, checked[i], ety, span.clone())
		elems.append(eh)

		entry_ty := cx.hir.ty(eh)
		if (
			not cx.has_error_ty(ety) and not cx.has_error_ty(entry_ty)
			and entry_ty != ety
		) {
			report_mismatch(
				cx, ast, entry_ast, ety, entry_ty,
				f"entry {i + 1} of the literal, whose entries share one type"
			)
		}
	}

	lty := cx.intern_list_ty(ety)
	hir_ex := cx.hir.push_extra(elems.length().to_uint32() or 0)
	for e in elems { void cx.hir.push_extra(e) }
	return cx.hir.add_node(HK_LIST_LIT, lty, hir_ex, 0, span)
}

export fn check_expr(var cx &Checker, ast &Ast, node UInt32) UInt32 {
	hid := check_expr_inner(cx, ast, node)
	if hid != HIR_NONE and node != AST_NONE and not cx.in_interpolation {
		cx.hir.record_ast_node(ast.span(node).file, node, hid)
	}
	return hid
}

fn check_expr_inner(var cx &Checker, ast &Ast, node UInt32) UInt32 {
	if node == AST_NONE { return HIR_NONE }

	tag := ast.tag(node)
	span := ast.span(node).clone()

	if tag == NK_INT_LIT {
		raw := raw_literal_text(cx, span)
		if (
			not raw.is_empty() and raw.view_bytes().get(0) >= 48
			and raw.view_bytes().get(0) <= 57 and int_lit_exceeds_i64(raw)
		) {
			cx.report(
				span.clone(),
				"MS3070",
				"Int literal is outside signed 64-bit range; use a value between -9223372036854775808 and 9223372036854775807, or BigInt",
			)
		}

		val := ast.ints[ast.lhs(node).to_int()]
		id := cx.hir.add_int(val)
		return cx.hir.add_node(HK_INT_LIT, TY_INT, id, 0, span)
	}

	if tag == NK_FLOAT_LIT {
		ftxt := ast.strings.get(ast.lhs(node)).clone()

		if ftxt.ends_with("d") or ftxt.ends_with("D") {
			clean := ftxt.slice(0, ftxt.length() - 1).replace("_", "")
			dty := ensure_decimal_ty(cx)
			rty := cx.make_result_ty(dty)
			sid := cx.hir.strings.intern(clean)
			str_node := cx.hir.add_node(HK_STR_LIT, TY_STRING, sid, 0, span.clone())
			call := cx.extern_runtime_call(
				"msstd_decimal_parse", [TY_STRING], rty, [str_node], span.clone()
			)
			return cx.hir.add_node(HK_RES_UNWRAP_OK, dty, call, 0, span)
		}

		sid := cx.hir.strings.intern(ftxt)
		return cx.hir.add_node(HK_FLOAT_LIT, TY_FLOAT64, sid, 0, span)
	}

	if tag == NK_BOOL_LIT {
		return cx.hir.add_node(HK_BOOL_LIT, TY_BOOL, ast.lhs(node), 0, span)
	}
	if tag == NK_VOID_LIT {
		return cx.emit_block_expr(TY_VOID, [], span)
	}

	if tag == NK_STR_LIT {
		raw_s := ast.strings.get(ast.lhs(node))
		text := if ast.rhs(node) == 1 { raw_s.clone() } else { unescape_str(raw_s) }
		sid := cx.hir.strings.intern(text)
		return cx.hir.add_node(HK_STR_LIT, TY_STRING, sid, 0, span)
	}

	if tag == NK_FSTR_LIT {
		raw := ast.strings.get(ast.lhs(node)).clone()
		return check_fstr(cx, raw, span)
	}

	if tag == NK_LIST_LIT {
		return check_list_lit(cx, ast, node, span)
	}
	if tag == NK_MAP_LIT {
		return check_map_lit(cx, ast, node, TY_ERROR, span)
	}

	if tag == NK_TYPE_APPLY {
		tex := ast.rhs(node).to_int()
		tcount := ast.extra[tex].to_int()

		if ast.tag(ast.lhs(node)) == NK_IDENT {
			written := (0..tcount).map(
				k => resolve_type_node(cx, ast, ast.extra[tex + 1 + k])
			)

			if not written.any(t => t == TY_ERROR) {
				fname := ast.strings.get(ast.lhs(ast.lhs(node))).clone()
				value := generic_fn_value(cx, fname, written, span.clone())
				if value != HIR_NONE { return value }
			}
		}

		if ast.tag(ast.lhs(node)) == NK_MEMBER {
			written := (0..tcount).map(
				k => resolve_type_node(cx, ast, ast.extra[tex + 1 + k])
			)

			if not written.any(t => t == TY_ERROR) {
				value := method_value_with_targs(
					cx, ast, ast.lhs(node), written, span.clone()
				)
				if value != HIR_NONE { return value }
			}
		}

		if tcount == 1 {
			ta := ast.extra[tex + 1]

			if (
				ast.tag(ta) == NK_TYPE_REF and ast.extra[ast.rhs(ta).to_int()] == 0
				and ast.extra[ast.rhs(ta).to_int() + 1] == 0
			) {
				target := check_expr(cx, ast, ast.lhs(node))
				idx := check_ident_expr(cx, ast, ta, ast.span(ta).clone())
				return check_index_value(cx, ast, ast.lhs(node), ta, target, idx, span)
			}
		}
	}

	if tag == NK_INDEX {
		method_value := generic_method_value(cx, ast, node, span.clone())
		if method_value != HIR_NONE { return method_value }

		target := check_expr(cx, ast, ast.lhs(node))
		idx := check_expr(cx, ast, ast.rhs(node))
		return check_index_value(
			cx, ast, ast.lhs(node), ast.rhs(node), target, idx, span
		)
	}

	if tag == NK_NULL_LIT {
		lid := cx.local_read("null")
		if lid != null {
			return cx.hir.add_node(
				HK_LOCAL_GET, cx.local_types[lid.to_int()], lid, 0, span
			)
		}

		return cx.hir.add_node(HK_NULL, TY_NULL, 0, 0, span)
	}

	if tag == NK_LAMBDA {
		return check_lambda(cx, ast, node, TY_ERROR, span)
	}
	if tag == NK_IDENT {
		return check_ident_expr(cx, ast, node, span)
	}
	if tag == NK_UNARY {
		return check_unary_expr(cx, ast, node, span)
	}
	if tag == NK_BINARY {
		return check_binary(cx, ast, node, span)
	}
	if tag == NK_CALL {
		return check_call(cx, ast, node, span)
	}
	if tag == NK_MEMBER {
		return check_member_expr(cx, ast, node, span)
	}
	if tag == NK_CALL_EXPR {
		return check_call_expr(cx, ast, node, span)
	}
	if tag == NK_TRY {
		return check_try_expr(cx, ast, node)
	}
	if tag == NK_MATCH {
		return check_match(cx, ast, node, span)
	}
	if tag == NK_IF {
		return check_if_expr(cx, ast, node, span)
	}

	return HIR_NONE
}

// Whether a known type cannot be matched: only an enum, an interface value, an
// nullable, a Result, Int, String or Bool can.
fn unmatchable(cx &Checker, ty UInt32) Bool {
	if ty == TY_ERROR or cx.has_error_ty(ty) { return false }
	if is_enum_ty(ty) or is_nullable_ty(ty) or is_result_ty(ty) { return false }
	if ty == TY_INT or ty == TY_STRING or ty == TY_BOOL or ty == TY_VOID {
		return false
	}

	return not cx.iface_types.contains(ty)
}

// Whether two arms of a match give values of kinds that cannot be one type: text,
// a number, a Bool. Anything that converts (nullable, Result, widths, interfaces)
// is left to the conversion.
fn arms_disagree(first, other UInt32) Bool {
	if first == other { return false }
	return (
		value_kind(first) != 0 and value_kind(other) != 0
		and value_kind(first) != value_kind(other)
	)
}

fn value_kind(ty UInt32) Int {
	if ty == TY_STRING { return 1 }
	if ty == TY_BOOL { return 2 }
	if is_int_type(ty) { return 3 }
	if ty == TY_FLOAT64 or ty == TY_FLOAT32 { return 4 }

	return 0
}

// `x = value` where `x` is not `var`.
fn report_immutable_assign(var cx &Checker, name &String, id UInt32, span Span) Void {
	message := f"cannot assign immutable binding {name}; declare it with 'var {name} = ...' instead of '{name} := ...'"
	head := cx.let_fix_spans.get(id)

	if head != null {
		cx.report_with_fix(span, "MS3060", message, head.clone(), f"var {name} =")
		return
	}

	cx.report(span, "MS3060", message)
}

fn check_match(
	var cx &Checker, ast &Ast, node UInt32, span Span, discard_value Bool = false
) UInt32 {
	before := cx.hir.diags.length()
	scrut := check_expr(cx, ast, ast.lhs(node))
	scrut_ty := cx.hir.ty(scrut)
	if is_enum_ty(scrut_ty) {
		void cx.opaque_denied(
			span.clone(), scrut_ty, "its cases cannot be matched here"
		)
	}

	// A match on a name nothing declares has arms that cannot be understood: C walks
	// them for their types but reads no names in them.
	scrut_tag := ast.tag(ast.lhs(node))

	// A name whose type is unknown (a parameter declared with an unknown type) has arms
	// no better understood.
	unknown_scrutinee := (
		(scrut_tag == NK_CALL or scrut_tag == NK_IDENT)
		and (
			scrut_ty == TY_ERROR
			or (
				cx.hir.diags.length() > before
				and cx.hir.diags[before].message.starts_with("unknown binding ")
			)
		)
	)

	if unknown_scrutinee {
		mark := cx.hir.diags.length()
		arms := check_match_arms(cx, ast, node, scrut, span.clone(), discard_value)
		kept := (0..cx.hir.diags.length().to_int_wrapping()).filter(
			k => (
				k < mark.to_int_wrapping()
				or not cx.hir.diags[k].message.starts_with("unknown binding ")
			)
		).map(k => cx.hir.diags[k].clone())
		cx.hir.diags = kept
		return arms
	}

	if unmatchable(cx, scrut_ty) {
		// The arms are checked for their flow only: C leaves their own errors
		// unreported.
		mark := cx.hir.diags.length()
		arms := check_match_arms(cx, ast, node, scrut, span.clone(), discard_value)
		while cx.hir.diags.length() > mark {
			void cx.hir.diags.pop()
		}
		cx.report(
			span,
			"MS3000",
			f"match requires an alternative, contract view, Int, String or Bool, found {type_show(cx.hir, scrut_ty)}; match on a type with cases, or use if/else",
		)
		return arms
	}

	return check_match_arms(cx, ast, node, scrut, span, discard_value)
}

fn check_match_arms(
	var cx &Checker, ast &Ast, node, scrut UInt32, span Span, discard_value Bool = false
) UInt32 {
	scrut_ty := cx.hir.ty(scrut)
	scrut_lid := cx.declare_temp("__match_scrut", scrut_ty, false)
	scrut_def := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, scrut_lid, scrut, span.clone())
	scrut_ref := cx.hir.add_node(HK_LOCAL_GET, scrut_ty, scrut_lid, 0, span.clone())
	ex := ast.rhs(node).to_int()
	arm_count := ast.extra[ex].to_int()
	var null_packed = List[UInt32]()
	var other_packed = List[UInt32]()
	var res_ty = TY_VOID
	var has_res = false
	var arm_bodies = List[UInt32]()
	var bad_arm = false
	var deferred_arm_body_diags = List[Diagnostic]()

	for ai in 0..arm_count {
		pat_ast := ast.extra[ex + 1 + ai * 2]
		body_ast := ast.extra[ex + 1 + ai * 2 + 1]
		saved_locals := cx.locals.clone()
		cx.scope_locals.append([])

		var ptag = ast.tag(pat_ast)
		var arm_mark = -1

		// An arm over a nullable that names no case of it is reported once; its
		// body reads no names, as C walks it for its types only.
		if is_nullable_ty(scrut_ty) {
			written := optional_arm_name(ast, pat_ast)

			if ptag == NK_INT_LIT or ptag == NK_STR_LIT or ptag == NK_BOOL_LIT {
				report_optional_literal_arm(cx, ast.span(pat_ast).clone())
				bad_arm = true
				arm_mark = cx.hir.diags.length().to_int_wrapping()
				ptag = 0
			} else if (
				not written.is_empty() and written != "null" and written != "some"
				and starts_uppercase(written)
			) {
				report_unknown_optional_case(cx, ast.span(pat_ast).clone(), written)
				bad_arm = true
				arm_mark = cx.hir.diags.length().to_int_wrapping()
				ptag = 0
			}
		}

		if scrut_ty == TY_INT or scrut_ty == TY_STRING or scrut_ty == TY_BOOL {
			is_wild := (
				ptag == NK_IDENT
				and (ast.lhs(pat_ast) == 0 or ast.strings.get(ast.lhs(pat_ast)) == "_")
			)
			is_neg_int := (
				ptag == NK_UNARY and ast.lhs(pat_ast) == UOP_NEG
				and ast.tag(ast.rhs(pat_ast)) == NK_INT_LIT
			)
			is_ok_lit := (
				is_wild or (scrut_ty == TY_INT and (ptag == NK_INT_LIT or is_neg_int))
				or (scrut_ty == TY_STRING and ptag == NK_STR_LIT)
				or (scrut_ty == TY_BOOL and ptag == NK_BOOL_LIT)
			)

			if not is_ok_lit {
				cx.report(
					ast.span(pat_ast).clone(),
					"MS3070",
					f"a match on {type_show(cx.hir, scrut_ty)} takes literal arms such as 1, \"text\" or true, and a final '_ => ...' arm; to bind or compare computed values use if/else",
				)
				if ptag == NK_IDENT {
					cx.report(
						ast.span(pat_ast).clone(), "MS3070",
						"a literal arm has no payload to bind"
					)
				}
				ptag = 0
			}
		}

		qualified_nullable_arm := (
			is_nullable_ty(scrut_ty) and pattern_is_qualified(ast, pat_ast)
		)

		if qualified_nullable_arm {
			cx.report(
				ast.span(pat_ast).clone(),
				"MS3000",
				"a nullable has no qualified cases; match its value with a bare name and its absence with null",
			)
			ptag = 0
		} else if (
			is_enum_ty(scrut_ty)
			and pattern_names_other_instance(cx, ast, pat_ast, scrut_ty)
		) {
			cx.report(
				ast.span(pat_ast).clone(),
				"MS3000",
				f"pattern belongs to a different alternative; qualify arms with the matched type, {enum_decl_name(cx, scrut_ty)}.<case>",
			)
			ptag = 0
		}

		var pkind = PAT_WILD
		var pval UInt32 = 0
		var bind_lids = List[UInt32]()
		var bind_fidxs = List[UInt32]()
		var bare_bind_def = HIR_NONE

		// The arm is rejected, but its payload name still binds so the body does not
		// report it again.
		if qualified_nullable_arm and ast.tag(pat_ast) == NK_CALL_EXPR {
			qex := ast.rhs(pat_ast).to_int()
			if (
				ast.extra[qex].to_int() == 1 and ast.tag(ast.extra[qex + 1]) == NK_IDENT
				and ast.lhs(ast.extra[qex + 1]) != 0
			) {
				bare_bind_def = nullable_arm_binding(
					cx, ast.strings.get(ast.lhs(ast.extra[qex + 1])).clone(), scrut_ty,
					scrut_lid, ast.span(ast.extra[qex + 1]).clone()
				)
			}
		}

		if ptag == NK_INT_LIT {
			pkind = PAT_INT
			pval = cx.hir.add_int(ast.ints[ast.lhs(pat_ast).to_int()])
		} else if ptag == NK_UNARY and ast.lhs(pat_ast) == UOP_NEG {
			inner := ast.rhs(pat_ast)

			if ast.tag(inner) == NK_INT_LIT {
				pkind = PAT_INT
				pval = cx.hir.add_int(-ast.ints[ast.lhs(inner).to_int()])
			}
		} else if ptag == NK_BOOL_LIT {
			pkind = PAT_BOOL
			pval = ast.lhs(pat_ast)
		} else if ptag == NK_STR_LIT {
			pkind = PAT_STR

			raw_s := ast.strings.get(ast.lhs(pat_ast))
			text := if ast.rhs(
				pat_ast
			) == 1 { raw_s.clone() } else { unescape_str(raw_s) }
			pval = cx.hir.strings.intern(text)
		} else if ptag == NK_NULL_LIT {
			pkind = PAT_NULL
		} else if ptag == NK_MEMBER and is_enum_ty(scrut_ty) {
			cname := ast.strings.get(ast.rhs(pat_ast)).clone()
			cidx := find_enum_case(cx.hir.enums[enum_idx(scrut_ty)], cname)

			if cidx >= 0 {
				pkind = PAT_ENUM
				pval = cidx.to_uint32() or 0
			}
		} else if ptag == NK_IDENT and ast.lhs(pat_ast) != 0 {
			cname := ast.strings.get(ast.lhs(pat_ast)).clone()
			var matched_enum = false

			if is_enum_ty(scrut_ty) {
				en := cx.hir.enums[enum_idx(scrut_ty)].clone()
				cidx := find_enum_case(en, cname)

				if cidx >= 0 {
					pkind = PAT_ENUM
					pval = cidx.to_uint32() or 0
					matched_enum = true
					if not en.case_field_types[cidx].is_empty() {
						cx.report(
							ast.span(pat_ast).clone(),
							"MS3000",
							f"case payload arity mismatch; case has {en.case_field_types[cidx].length()} payload fields, found 0 bindings (use _ to ignore one)",
						)
					}
				}
			}

			if not matched_enum and cname != "_" {
				if is_nullable_ty(scrut_ty) {
					bare_bind_def = nullable_arm_binding(
						cx, cname, scrut_ty, scrut_lid, ast.span(pat_ast).clone()
					)
				} else if (
					cx.iface_types.contains(scrut_ty) and cx.struct_id(cname) != null
				) {
					cx.report(
						ast.span(pat_ast).clone(),
						"MS3000",
						"concrete type pattern requires exactly one receiver binding; write 'Type(name) => ...' or 'Type(_) => ...'",
					)
				} else {
					if is_enum_ty(scrut_ty) and starts_lowercase(cname) {
						en := cx.hir.enums[enum_idx(scrut_ty)].clone()
						report_binding_not_a_case(
							cx, ast.span(pat_ast).clone(), cname,
							type_show(cx.hir, scrut_ty), en.case_names.clone()
						)
					}

					lid := cx.declare_local(cname, scrut_ty, false)
					sget := cx.hir.add_node(
						HK_LOCAL_GET, scrut_ty, scrut_lid, 0, span.clone()
					)
					bare_bind_def = cx.hir.add_node(
						HK_LOCAL_DEF, TY_VOID, lid, sget, span.clone()
					)
				}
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

				bty := if cname == "ok" {
					cx.result_ok(scrut_ty)
				} else {
					cx.result_err(scrut_ty)
				}

				if pargc > 0 {
					bp := ast.extra[pex + 1]

					if ast.tag(bp) == NK_IDENT and ast.lhs(bp) != 0 {
						bname := ast.strings.get(ast.lhs(bp)).clone()
						lid := cx.declare_local(bname, bty, false)
						cx.track_binding(lid, ast.span(bp).clone())
						cx.local_spans[lid] = ast.span(bp).clone()
						bind_lids.append(lid)
						bind_fidxs.append(0)
					}
				}
			} else if cx.has_error_ty(scrut_ty) {
				for k in 0..pargc {
					bp := ast.extra[pex + 1 + k]

					if ast.tag(bp) == NK_IDENT and ast.lhs(bp) != 0 {
						bname := ast.strings.get(ast.lhs(bp)).clone()
						lid := cx.declare_local(bname, TY_ERROR, false)
						cx.track_binding(lid, ast.span(bp).clone())
						bind_lids.append(lid)
						bind_fidxs.append(0)
					}
				}
			} else if is_enum_ty(scrut_ty) {
				en := cx.hir.enums[enum_idx(scrut_ty)].clone()
				cidx := find_enum_case(en, cname)

				if cidx >= 0 {
					pkind = PAT_ENUM
					pval = cidx.to_uint32() or 0

					base_off := en.case_flat_offsets[cidx]
					ftys := en.case_field_types[cidx]

					for k in 0..pargc {
						bp := ast.extra[pex + 1 + k]

						if (
							ast.tag(bp) == NK_IDENT and ast.lhs(bp) != 0
							and k < ftys.length().to_int_wrapping()
						) {
							bname := ast.strings.get(ast.lhs(bp)).clone()
							is_nested_case := (
								is_enum_ty(ftys[k])
								and find_enum_case(
									cx.hir.enums[enum_idx(ftys[k])], bname
								) >= 0
							)
							lid := cx.declare_local(bname, ftys[k], false)
							if not is_nested_case {
								cx.track_binding(lid, ast.span(bp).clone())
							}
							cx.local_spans[lid] = ast.span(pat_ast).clone()
							bind_lids.append(lid)
							bind_fidxs.append(base_off + (k.to_uint32() or 0))
						}
					}
				}
			} else if cx.iface_types.contains(
				scrut_ty
			) and ast.tag(pcallee) == NK_IDENT {
				sid := cx.struct_id(cname)

				if sid != null {
					si := sid.to_int()
					is_gen := (
						si < cx.struct_decl_nodes.length().to_int_wrapping()
						and cx.struct_decl_nodes[si] != AST_NONE
						and cx.struct_mod_ids[
							si
						] < cx.mod_asts.length().to_int_wrapping()
						and not cx.mod_asts[
							cx.struct_mod_ids[si]
						].type_params(cx.struct_decl_nodes[si]).is_empty()
					)

					if is_gen {
						cx.report(
							ast.span(pat_ast).clone(),
							"MS3000",
							f"concrete type pattern requires explicit type arguments; write e.g. {cname}[Int]",
						)

						if pargc == 1 {
							bp := ast.extra[pex + 1]

							if ast.tag(bp) == NK_IDENT and ast.lhs(bp) != 0 {
								bname := ast.strings.get(ast.lhs(bp)).clone()
								if bname != "_" {
									void cx.declare_local(bname, TY_ERROR, false)
								}
							}
						}
					} else if pargc == 1 {
						cty := TY_STRUCT_BASE + sid
						pkind = PAT_IFACE
						pval = cty

						bp := ast.extra[pex + 1]

						if ast.tag(bp) == NK_IDENT and ast.lhs(bp) != 0 {
							bname := ast.strings.get(ast.lhs(bp)).clone()

							if bname != "_" {
								lid := cx.declare_local(bname, cty, false)
								cx.track_binding(lid, ast.span(bp).clone())
								bind_lids.append(lid)
								bind_fidxs.append(0)
							}
						}
					}
				}
			} else if cx.iface_types.contains(scrut_ty) {
				cx.report(
					ast.span(pat_ast).clone(),
					"MS3000",
					"contract pattern requires a concrete type or enum; name an implementing type like Circle, or use '_'",
				)
			}
		}

		body_diag_mark := cx.hir.diags.length()
		var body_hir = HIR_NONE

		if ast.tag(body_ast) == NK_BLOCK {
			body_hir = check_block(cx, ast, body_ast, not discard_value)
		} else {
			cx.keep_tail = not discard_value

			st_h := check_stmt(cx, ast, body_ast)
			cx.keep_tail = false

			bex := cx.hir.push_extra(st_h)
			arm_blk_ty := if discard_value {
				TY_VOID
			} else {
				branch_value_ty(cx.hir, st_h)
			}
			body_hir = cx.hir.add_node(
				HK_BLOCK, arm_blk_ty, bex, 1, ast.span(body_ast).clone()
			)
		}

		arm_frame := cx.scope_locals.pop() or []
		cx.locals = saved_locals
		if arm_mark >= 0 {
			cx.hir.diags = (0..cx.hir.diags.length().to_int_wrapping()).filter(
				k => (
					k < arm_mark
					or not cx.hir.diags[k].message.starts_with("unknown binding ")
				)
			).map(k => cx.hir.diags[k].clone())
		}

		bty := branch_value_ty(cx.hir, body_hir)

		if not discard_value {
			if not has_res or res_ty == TY_NEVER or res_ty == TY_ANY {
				if bty != TY_NEVER {
					res_ty = bty
					has_res = true
				}
			} else if (
				res_ty == TY_NULL and bty != TY_NULL and bty != TY_NEVER
				and bty != TY_ANY
			) {
				res_ty = if is_nullable_ty(bty) { bty } else { make_nullable_ty(bty) }
			} else if (
				is_unfixed_enum(cx, res_ty) and is_instance_of_enum(cx, bty, res_ty)
			) {
				res_ty = bty
			} else if (
				bty != TY_ANY
				and (
					(
						res_ty == TY_VOID and bty != TY_VOID and bty != TY_NEVER
						and not cx.has_error_ty(bty)
					)
					or (
						res_ty != TY_VOID and bty == TY_VOID
						and not cx.has_error_ty(res_ty)
					)
					or arms_disagree(res_ty, bty)
				)
			) {
				var arm_span = ast.span(body_ast).clone()

				if ast.tag(body_ast) == NK_BLOCK and ast.rhs(body_ast) > 0 {
					bex := ast.lhs(body_ast).to_int()
					bc := ast.rhs(body_ast).to_int()
					last_st := ast.extra[bex + bc - 1]
					arm_span = if ast.tag(last_st) == NK_EXPR_STMT {
						ast.span(ast.lhs(last_st)).clone()
					} else {
						ast.span(last_st).clone()
					}
				}

				cx.report(
					arm_span,
					"MS3001",
					f"expected {type_show(cx.hir, res_ty)}, found {type_show(cx.hir, bty)}",
				)
			}
		}

		if (
			ast.tag(body_ast) != NK_BLOCK and ast.tag(body_ast) != NK_RETURN
			and cx.hir.diags.length() > body_diag_mark
		) {
			for di in body_diag_mark..cx.hir.diags.length() {
				deferred_arm_body_diags.append(cx.hir.diags[di].clone())
			}
			cx.hir.diags.truncate(body_diag_mark)
		}

		if not arm_frame.is_empty() and not hir_ends_early(cx, body_hir) {
			var arm_closes = List[UInt32]()
			var fi = arm_frame.length().to_int_wrapping() - 1

			while fi >= 0 {
				cs := cx.emit_close_for_local(arm_frame[fi], ast.span(body_ast).clone())
				if cs != HIR_NONE { arm_closes.append(cs) }
				fi -= 1
			}

			if not arm_closes.is_empty() {
				if discard_value or bty == TY_VOID or bty == TY_NEVER {
					cex := cx.hir.push_extra(body_hir)
					for cs in arm_closes {
						void cx.hir.push_extra(cs)
					}
					body_hir = cx.hir.add_node(
						HK_BLOCK, TY_VOID, cex,
						(1 + arm_closes.length()).to_uint32() or 0,
						ast.span(body_ast).clone()
					)
				} else {
					vloc := cx.declare_temp(
						f"__mv_{cx.local_names.length()}", bty, false
					)
					vdef := cx.hir.add_node(
						HK_LOCAL_DEF, bty, vloc, body_hir, ast.span(body_ast).clone()
					)
					vget := cx.hir.add_node(
						HK_LOCAL_GET, bty, vloc, 0, ast.span(body_ast).clone()
					)
					vst := cx.hir.add_node(
						HK_EXPR_STMT, TY_VOID, vget, 0, ast.span(body_ast).clone()
					)
					cex := cx.hir.push_extra(vdef)
					for cs in arm_closes {
						void cx.hir.push_extra(cs)
					}
					void cx.hir.push_extra(vst)
					body_hir = cx.hir.add_node(
						HK_BLOCK, bty, cex, (2 + arm_closes.length()).to_uint32() or 0,
						ast.span(body_ast).clone()
					)
				}
			}
		}

		if bare_bind_def != HIR_NONE {
			wex := cx.hir.push_extra(bare_bind_def)
			void cx.hir.push_extra(body_hir)
			body_hir = cx.hir.add_node(
				HK_BLOCK, bty, wex, 2, ast.span(body_ast).clone()
			)
		}

		arm_bodies.append(body_hir)

		if is_nullable_ty(scrut_ty) and pkind == PAT_NULL {
			null_packed.append(pkind)
			null_packed.append(pval)
			null_packed.append(bind_lids.length().to_uint32() or 0)

			for k in 0..bind_lids.length().to_int_wrapping() {
				null_packed.append(bind_lids[k])
				null_packed.append(bind_fidxs[k])
			}

			null_packed.append(body_hir)
		} else {
			other_packed.append(pkind)
			other_packed.append(pval)
			other_packed.append(bind_lids.length().to_uint32() or 0)

			for k in 0..bind_lids.length().to_int_wrapping() {
				other_packed.append(bind_lids[k])
				other_packed.append(bind_fidxs[k])
			}

			other_packed.append(body_hir)
		}
	}

	if is_enum_ty(res_ty) {
		for body in arm_bodies {
			retype_unfixed_case(cx, body, res_ty)
		}
	}

	if is_list_ty(res_ty) or is_map_ty(res_ty) {
		for body in arm_bodies {
			var cur = body

			if cx.hir.tag(cur) == HK_BLOCK and cx.hir.rhs(cur) > 0 {
				last := (
					cx
					.hir
					.extra[
						cx.hir.lhs(cur).to_int() + cx.hir.rhs(
							cur
						).to_int() - 1
					]
				)
				if cx.hir.ty(cur) == TY_ANY {
					cx.hir.tys[cur.to_int().to_uint64_wrapping()] = res_ty
				}
				cur = last
			}

			if cx.hir.tag(cur) == HK_EXPR_STMT {
				if cx.hir.ty(cur) == TY_ANY {
					cx.hir.tys[cur.to_int().to_uint64_wrapping()] = res_ty
				}
				cur = cx.hir.lhs(cur)
			}

			if (
				(cx.hir.tag(cur) == HK_LIST_NEW or cx.hir.tag(cur) == HK_MAP_NEW)
				and cx.hir.ty(cur) == TY_ANY
			) {
				cx.hir.tys[cur.to_int().to_uint64_wrapping()] = res_ty
			}
		}
	}

	if is_nullable_ty(res_ty) {
		inner_ty := nullable_inner(res_ty)

		for body in arm_bodies {
			bty := branch_value_ty(cx.hir, body)

			if bty == TY_NULL {
				var cur = body

				if cx.hir.tag(cur) == HK_BLOCK and cx.hir.rhs(cur) > 0 {
					cx.hir.tys[cur.to_int().to_uint64_wrapping()] = res_ty
					cur = (
						cx
						.hir
						.extra[
							cx.hir.lhs(
								cur
							).to_int() + cx.hir.rhs(cur).to_int() - 1
						]
					)
				}

				if cx.hir.tag(cur) == HK_NULL {
					cx.hir.tys[cur.to_int().to_uint64_wrapping()] = res_ty
				} else if (
					cx.hir.tag(cur) == HK_EXPR_STMT
					and cx.hir.tag(cx.hir.lhs(cur)) == HK_NULL
				) {
					cx.hir.tys[cur.to_int().to_uint64_wrapping()] = res_ty
					cx.hir.tys[cx.hir.lhs(cur).to_int().to_uint64_wrapping()] = res_ty
				}
			} else if bty == inner_ty {
				sp := cx.hir.spans[body.to_int()].clone()
				var wrapped = HIR_NONE

				if cx.hir.tag(body) == HK_EXPR_STMT {
					w := cx.hir.add_node(
						HK_NULLABLE_WRAP, res_ty, cx.hir.lhs(body), 0, sp.clone()
					)
					wrapped = cx.hir.add_node(HK_EXPR_STMT, res_ty, w, 0, sp)
				} else {
					wrapped = cx.hir.add_node(HK_NULLABLE_WRAP, res_ty, body, 0, sp)
				}

				var np_i = 0

				while np_i + 3 < null_packed.length().to_int_wrapping() {
					bc := null_packed[np_i + 2].to_int()
					body_pos := np_i + 3 + bc * 2
					if (
						body_pos < null_packed.length().to_int_wrapping()
						and null_packed[body_pos] == body
					) {
						null_packed[body_pos.to_uint64_wrapping()] = wrapped
					}
					np_i = body_pos + 1
				}

				var op_i = 0

				while op_i + 3 < other_packed.length().to_int_wrapping() {
					bc := other_packed[op_i + 2].to_int()
					body_pos := op_i + 3 + bc * 2
					if (
						body_pos < other_packed.length().to_int_wrapping()
						and other_packed[body_pos] == body
					) {
						other_packed[body_pos.to_uint64_wrapping()] = wrapped
					}
					op_i = body_pos + 1
				}
			}
		}
	}

	hir_ex := cx.hir.push_extra(arm_count.to_uint32() or 0)
	for v in null_packed {
		void cx.hir.push_extra(v)
	}
	for v in other_packed {
		void cx.hir.push_extra(v)
	}
	if not bad_arm {
		check_match_exhaustiveness(cx, ast, scrut_ty, node, span.clone())
	}
	cx.hir.diags.append_all(deferred_arm_body_diags)

	match_h := cx.hir.add_node(HK_MATCH, res_ty, scrut_ref, hir_ex, span.clone())
	bex := cx.hir.push_extra(scrut_def)
	void cx.hir.push_extra(match_h)
	return cx.hir.add_node(HK_BLOCK, res_ty, bex, 2, span)
}

fn check_fstr(var cx &Checker, raw_tok &String, span Span) UInt32 {
	raw := fstr_body(raw_tok)
	n := raw.length()
	var parts = List[UInt32]()
	var lit_start = 0

	for found in fstr_interpolations(raw) {
		if found.open > lit_start {
			sid := cx.hir.strings.intern(unescape_str(raw.slice(
				lit_start.to_uint64_wrapping(), found.open.to_uint64_wrapping()
			)))
			parts.append(cx.hir.add_node(HK_STR_LIT, TY_STRING, sid, 0, span.clone()))
		}

		sub_ast := fstr_expression(raw, found, span.file, span.start)
		base := span.start + ((found.open + 3).to_uint32() or 0)

		if not sub_ast.diags.is_empty() {
			var first = sub_ast.diags[0].clone()
			first.span = Span(span.file, base + first.span.start, base + first.span.end)

			open_col := column_at(cx, span.file, base - 1)
			first.message = (
				first.message.replace("found end of file", "found end of line")
				+ " ('{' at column " + open_col.to_string() + " " + INTERPOLATION_ADVICE
			)
			cx.hir.diags.append(first)
		} else if not sub_ast.decls.is_empty() {
			outer := cx.in_interpolation
			cx.in_interpolation = true

			eh := check_expr(cx, sub_ast, sub_ast.decls[0])
			cx.in_interpolation = outer

			ety := cx.hir.ty(eh)
			sh := emit_to_string(cx, eh, ety, span.clone())
			if sh != HIR_NONE { parts.append(sh) }
		}

		lit_start = found.close + 1
	}

	if lit_start < n.to_int_wrapping() {
		sid := cx.hir.strings.intern(
			unescape_str(raw.slice(lit_start.to_uint64_wrapping(), n))
		)
		parts.append(cx.hir.add_node(HK_STR_LIT, TY_STRING, sid, 0, span.clone()))
	}

	if parts.is_empty() {
		sid := cx.hir.strings.intern("")
		return cx.hir.add_node(HK_STR_LIT, TY_STRING, sid, 0, span)
	}

	// Text interpolated alone is a new value, not the place it came from.
	if parts.length() == 1 {
		pt := cx.hir.tag(parts[0])
		if (
			pt == HK_LOCAL_GET or pt == HK_FIELD_GET or pt == HK_LIST_GET
			or pt == HK_NULLABLE_UNWRAP
		) {
			return cx.hir.add_node(HK_STR_CLONE, TY_STRING, parts[0], 0, span)
		}
	}

	var acc = parts[0]
	for k in 1..parts.length().to_int_wrapping() {
		acc = cx.hir.add_node(HK_STR_CONCAT, TY_STRING, acc, parts[k], span.clone())
	}
	return acc
}

// `if var v = place[key]? {` binds the entry itself: the probe's key is kept in
// a hidden local so the entry can be put back when the body exits.
type EntryProbe {
	valid Bool
	probe, key_def, key_loc, key_ty, base_ast UInt32
	is_map Bool
}

fn check_entry_probe(
	var cx &Checker, ast &Ast, rhs_ast UInt32, bmut Bool, span Span
) EntryProbe {
	none := EntryProbe(
		valid: false, probe: HIR_NONE, key_def: HIR_NONE, key_loc: 0, key_ty: 0,
		base_ast: AST_NONE, is_map: false
	)
	if not bmut { return none }

	var base_ast = AST_NONE
	var key_ast = AST_NONE

	if ast.tag(rhs_ast) == NK_TRY and ast.tag(ast.lhs(rhs_ast)) == NK_INDEX {
		ix := ast.lhs(rhs_ast)
		base_ast = ast.lhs(ix)
		key_ast = ast.rhs(ix)
	} else if ast.tag(rhs_ast) == NK_CALL_EXPR {
		callee := ast.lhs(rhs_ast)
		cex := ast.rhs(rhs_ast).to_int()
		is_get := (
			ast.tag(callee) == NK_MEMBER and ast.strings.get(ast.rhs(callee)) == "get"
			and ast.extra[cex] == 1
		)
		if not is_get { return none }

		base_ast = ast.lhs(callee)
		key_ast = ast.extra[cex + 1]
	} else {
		return none
	}

	base_h := check_expr(cx, ast, base_ast)
	bty := cx.hir.ty(base_h)
	var kt = TY_INT

	if is_map_ty(bty) {
		kt = cx.map_key(bty)
	} else if not is_list_ty(bty) {
		return none
	}

	is_map := is_map_ty(bty)
	var key_h = coerce_expr(cx, check_expr(cx, ast, key_ast), kt, span.clone())

	if not is_map {
		raw_loc := cx.declare_temp("__if_idx", kt, false)
		raw_def := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, raw_loc, key_h, span.clone())
		g0 := cx.hir.add_node(HK_LOCAL_GET, kt, raw_loc, 0, span.clone())
		g1 := cx.hir.add_node(HK_LOCAL_GET, kt, raw_loc, 0, span.clone())
		zero := cx.emit_int_lit(TY_INT, 0, span.clone())
		oob := cx.emit_int_lit(TY_INT, 9223372036854775807, span.clone())
		is_neg := cx.hir.add_node(HK_CMP_LT, TY_BOOL, g0, zero, span.clone())
		iex := cx.hir.push_extra(oob)
		void cx.hir.push_extra(g1)

		clamped := cx.hir.add_node(HK_IF, kt, is_neg, iex, span.clone())
		key_h = cx.emit_block_expr(kt, [raw_def, clamped], span.clone())
	}

	key_loc := cx.declare_temp("__if_key", kt, false)
	key_def := cx.hir.add_node(HK_LOCAL_DEF, kt, key_loc, key_h, span.clone())
	key_get := cx.hir.add_node(HK_LOCAL_GET, kt, key_loc, 0, span.clone())
	vty := if is_map {
		cx.map_val(bty)
	} else {
		cx.list_elem(bty)
	}
	probe := cx.hir.add_node(
		if is_map { HK_MAP_GET } else { HK_LIST_GET_OPT }, make_nullable_ty(vty),
		base_h, key_get, span.clone()
	)
	return EntryProbe(
		valid: true, probe: probe, key_def: key_def, key_loc: key_loc, key_ty: kt,
		base_ast: base_ast, is_map: is_map
	)
}

fn entry_writeback(
	var cx &Checker, ast &Ast, entry &EntryProbe, b_loc, inner_ty UInt32, span Span
) UInt32 {
	base_ptr := check_lvalue_ptr(cx, ast, entry.base_ast, span.clone())
	if base_ptr == HIR_NONE { return HIR_NONE }

	key_get := cx.hir.add_node(
		HK_LOCAL_GET, entry.key_ty, entry.key_loc, 0, span.clone()
	)
	val_get := cx.hir.add_node(HK_LOCAL_GET, inner_ty, b_loc, 0, span.clone())
	addr_op := if entry.is_map { HK_MAP_ELEM_ADDR } else { HK_LIST_ELEM_ADDR }
	elem := cx.hir.add_node(addr_op, inner_ty, base_ptr, key_get, span.clone())
	return cx.hir.add_node(HK_WRITEBACK, TY_VOID, elem, val_get, span)
}

// `if opt == null { return }`: what postfix `?` does when the optional is absent. The
// function leaves with `null`, or with nothing when it returns `Void`.
fn absent_guard(var cx &Checker, opt_h UInt32, span Span) UInt32 {
	var ret_val = HIR_NONE

	if is_nullable_ty(cx.current_ret) {
		ret_val = cx.hir.add_node(HK_NULL, cx.current_ret, 0, 0, span.clone())
	} else if cx.current_ret != TY_VOID and not cx.has_error_ty(cx.current_ret) {
		report_optional_try(cx, cx.current_ret, span.clone())
	}

	leave := cx.emit_return_with_closes(ret_val, 0, false, span.clone())
	present := cx.hir.add_node(HK_IS_NOT_NULL, TY_BOOL, opt_h, 0, span.clone())
	absent := cx.hir.add_node(HK_NOT, TY_BOOL, present, 0, span.clone())
	then_ex := cx.hir.push_extra(leave)
	then_h := cx.hir.add_node(HK_BLOCK, TY_VOID, then_ex, 1, span.clone())
	iex := cx.hir.push_extra(then_h)
	void cx.hir.push_extra(HIR_NONE)
	return cx.hir.add_node(HK_IF, TY_VOID, absent, iex, span)
}

// A block that runs `guard` and then yields `value`.
fn guarded_value(var cx &Checker, guard, value UInt32, span Span) UInt32 {
	vty := cx.hir.ty(value)
	stmt := cx.hir.add_node(HK_EXPR_STMT, vty, value, 0, span.clone())
	ex := cx.hir.push_extra(guard)
	void cx.hir.push_extra(stmt)
	return cx.hir.add_node(HK_BLOCK, vty, ex, 2, span)
}

fn report_not_a_field(var cx &Checker, ast &Ast, member UInt32) Void {
	cx.report(
		ast.span(member).clone(),
		"MS3000",
		"assignment requires a type field; only fields of a type value can be assigned with 'x.field = ...'",
	)
}

// Whether the assignment `node` is `target op= value`, which the parser writes as
// `target = target op value` with one shared target node.
fn is_compound_assign(ast &Ast, node UInt32) Bool {
	value := ast.rhs(node)
	if ast.tag(value) != NK_BINARY { return false }

	return ast.extra[ast.rhs(value).to_int()] == ast.lhs(node)
}

// Stores `raw_rhs` through `tptr`, the address of the place `target`: the value the
// place held is closed first.
fn store_through_ptr(
	var cx &Checker, ast &Ast, target, tptr, raw_rhs UInt32, span Span
) UInt32 {
	tty := cx.hir.ty(tptr)
	rhs := coerce_expr(cx, raw_rhs, tty, span.clone())

	if cx.needs_close(tty) and not is_tracked_field_ptr(cx, tptr) {
		tag_n := cx.hir.tags.length()
		tmp_id := cx.declare_temp(f"__re_{tag_n}", tty, false)
		cx.moved_locals[tmp_id] = true

		d_tmp := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, tmp_id, rhs, span.clone())
		old_val := check_expr(cx, ast, target)
		close_old := cx.emit_close_for_val(old_val, tty, 0, false, span.clone(), 0)
		g_tmp := cx.hir.add_node(HK_LOCAL_GET, tty, tmp_id, 0, span.clone())
		store_n := cx.hir.add_node(HK_PTR_STORE, TY_VOID, tptr, g_tmp, span.clone())
		return cx.emit_block_expr(
			TY_VOID,
			if close_old != HIR_NONE {
				[d_tmp, close_old, store_n]
			} else {
				[d_tmp, store_n]
			},
			span,
		)
	}

	return cx.hir.add_node(HK_PTR_STORE, TY_VOID, tptr, rhs, span)
}

fn check_lvalue_ptr(var cx &Checker, ast &Ast, expr UInt32, span Span) UInt32 {
	return lvalue_ptr_in(cx, ast, expr, expr, span)
}

fn is_tracked_field_ptr(cx &Checker, id UInt32) Bool {
	if id == HIR_NONE { return false }

	tag := cx.hir.tag(id)
	if tag == HK_LOCAL_GET or tag == HK_LOCAL_ADDR { return true }
	if (
		tag == HK_FIELD_GET or tag == HK_FIELD_ADDR or tag == HK_NULLABLE_UNWRAP
		or tag == HK_RES_UNWRAP_OK
	) {
		return is_tracked_field_ptr(cx, cx.hir.lhs(id))
	}

	return false
}

// The written place, as the source has it, for a message about changing it.
fn place_text(cx &Checker, ast &Ast, place, root UInt32) String {
	at := ast.span(place)
	root_at := ast.span(root)
	start := if root_at.file == at.file and root_at.start < at.start {
		root_at.start
	} else {
		at.start
	}
	file := at.file.to_int()
	if (
		file < cx.sources.length().to_int_wrapping()
		and at.end.to_int() <= cx.sources[file].length().to_int_wrapping()
	) {
		return cx.sources[file].slice(
			start.to_int().to_uint64_wrapping(), at.end.to_int().to_uint64_wrapping()
		)
	}

	return ast.strings.get(ast.lhs(root)).clone()
}

// A change through a binding that is not `var`: a parameter, a receiver, or an
// immutable local (`place` is the whole place written, `root` its binding).
fn report_immutable_change(var cx &Checker, ast &Ast, place, root, lid UInt32) Void {
	first := cx.hir.diags.length()
	report_immutable_change_text(cx, ast, place, root, lid)
	for k in first..cx.hir.diags.length() {
		cx.hir.diags[k].late = true
	}
}

fn report_immutable_change_text(
	var cx &Checker, ast &Ast, place, root, lid UInt32
) Void {
	vname := ast.strings.get(ast.lhs(root)).clone()
	shown := place_text(cx, ast, place, root)
	at := if ast.tag(place) == NK_MEMBER {
		ast.span(place).clone()
	} else {
		ast.span(root).clone()
	}
	var param_idx = -1

	if cx.active_fn >= 0 {
		pnames := cx.hir.funcs[cx.active_fn].param_names

		if (
			lid.to_int() < pnames.length().to_int_wrapping()
			and pnames[lid.to_int()] == vname
		) {
			param_idx = lid.to_int()
		} else if cx.let_fix_spans.get(lid) == null {
			for pi in 0..pnames.length().to_int_wrapping() {
				if pnames[pi] == vname {
					param_idx = pi
					break
				}
			}
		}
	}

	if param_idx >= 0 {
		decl := cx.fn_decl_nodes[cx.active_fn]
		decl_at := cx.mod_asts[cx.body_mod_ids[cx.active_fn]].span(decl).clone()
		is_recv := vname == "self" and param_idx == 0
		var message = f"cannot change `{shown}`: parameter `{vname}` is not declared var; write `var {vname} <Type>` in the signature"

		// `var ` goes before the parameter's name, or after `fn ` for a receiver.
		var offset = decl_at.start + 3

		if is_recv {
			message = f"cannot change `{shown}`: this method does not change its receiver; write `fn var` in its declaration to allow that"
		} else {
			recv := if cx.hir.funcs[cx.active_fn].param_names[0] == "self" { 1 } else { 0 }
			offset = cx.mod_asts[cx.body_mod_ids[cx.active_fn]].fn_param_start(
				decl, param_idx - recv
			)
		}

		cx.report_with_fix(
			at, "MS3000", message, Span(decl_at.file, offset, offset), "var "
		)

		if (
			cx.in_lambda and not is_recv
			and not cx.lambda_param_reported.contains(param_idx)
		) {
			cx.lambda_param_reported.add(param_idx)

			cap_msg := f"cannot change `{vname}`: parameter `{vname}` is not declared var; write `var {vname} <Type>` in the signature"
			cx.report_with_fix(
				cx.lambda_span.clone(), "MS3000", cap_msg,
				Span(decl_at.file, offset, offset), "var "
			)
		}

		return
	}

	message := f"cannot change `{shown}`: `{vname}` is an immutable binding, immutable including its contents; declare it `var {vname}` to change it"
	head := cx.let_fix_spans.get(lid)

	if head != null {
		cx.report_with_fix(at, "MS3060", message, head.clone(), f"var {vname} =")
		return
	}

	cx.report(at, "MS3060", message)
}

fn lvalue_ptr_in(var cx &Checker, ast &Ast, expr, place UInt32, span Span) UInt32 {
	t := ast.tag(expr)

	if t == NK_TRY {
		inner_ptr := lvalue_ptr_in(cx, ast, ast.lhs(expr), place, span.clone())
		if inner_ptr == HIR_NONE { return HIR_NONE }

		oty := cx.hir.ty(inner_ptr)
		if not is_nullable_ty(oty) { return HIR_NONE }

		read := check_expr(cx, ast, ast.lhs(expr))
		guard := absent_guard(cx, read, span.clone())
		payload_ptr := cx.hir.add_node(
			HK_FIELD_ADDR, nullable_inner(oty), inner_ptr, 1, span.clone()
		)
		return guarded_value(cx, guard, payload_ptr, span)
	}

	if t == NK_IDENT or t == NK_NULL_LIT {
		vname := if t == NK_NULL_LIT {
			"null"
		} else {
			ast.strings.get(ast.lhs(expr)).clone()
		}
		lid := cx.local_read(vname)

		if lid == null {
			if (
				not cx.scopes[cx.scope_mod].consts.contains(vname)
				and not cx.scopes[cx.scope_mod].const_exprs.contains(vname)
				and cx.enum_id(vname) == null and cx.fn_id(vname) == null
			) {
				report_unknown_binding(cx, ast.span(expr).clone(), vname)
			}
			return HIR_NONE
		}

		if (
			not cx.local_mut[lid.to_int()]
			and not cx.has_error_ty(cx.local_types[lid.to_int()])
		) {
			report_immutable_change(cx, ast, place, expr, lid)
		}
		return cx.hir.add_node(
			HK_LOCAL_ADDR, cx.local_types[lid.to_int()], lid, 0, span
		)
	}

	if t == NK_MEMBER {
		base_ptr := lvalue_ptr_in(cx, ast, ast.lhs(expr), place, span.clone())
		if base_ptr == HIR_NONE { return HIR_NONE }

		sty := cx.hir.ty(base_ptr)
		if sty == TY_ERROR { return HIR_NONE }

		fname := ast.strings.get(ast.rhs(expr)).clone()
		fidx := cx.find_field(sty, fname)

		if fidx < 0 {
			report_unknown_member(cx, ast.span(expr).clone(), sty, fname)
			return HIR_NONE
		}

		void cx.opaque_denied(ast.span(expr).clone(), sty, f"field {fname} is hidden")

		fty := cx.hir.structs[struct_idx(sty)].field_types[fidx]
		return cx.hir.add_node(
			HK_FIELD_ADDR, fty, base_ptr, fidx.to_uint32() or 0, span
		)
	}

	if t == NK_INDEX {
		base_ptr := lvalue_ptr_in(cx, ast, ast.lhs(expr), place, span.clone())
		if base_ptr == HIR_NONE { return HIR_NONE }

		lty := cx.hir.ty(base_ptr)

		if is_list_ty(lty) {
			idx_h := check_expr(cx, ast, ast.rhs(expr))
			ety := cx.list_elem(lty)
			return cx.hir.add_node(HK_LIST_ELEM_ADDR, ety, base_ptr, idx_h, span)
		}

		if is_c_array(cx, lty) {
			idx_h := coerce_expr(
				cx, check_expr(cx, ast, ast.rhs(expr)), TY_INT, span.clone()
			)
			ety := cx.hir.structs[struct_idx(lty)].c_array_elem
			return cx.hir.add_node(HK_LIST_ELEM_ADDR, ety, base_ptr, idx_h, span)
		}

		if is_map_ty(lty) {
			kt := cx.map_key(lty)
			vt := cx.map_val(lty)
			raw_k := check_expr_expected(cx, ast, ast.rhs(expr), kt)
			idx_h := coerce_expr(cx, raw_k, kt, span.clone())
			mp_id := cx.declare_temp("__mp_b", lty, true)
			cx.mark_local_ptr(mp_id)

			k_id := cx.declare_temp("__mk_b", kt, false)
			d_mp := cx.hir.add_node(
				HK_LOCAL_DEF, TY_VOID, mp_id, base_ptr, span.clone()
			)
			d_k := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, k_id, idx_h, span.clone())
			g_m0 := cx.hir.add_node(HK_LOCAL_GET, lty, mp_id, 0, span.clone())
			g_k0 := cx.hir.add_node(HK_LOCAL_GET, kt, k_id, 0, span.clone())
			has_k := cx.hir.add_node(HK_MAP_CONTAINS, TY_BOOL, g_m0, g_k0, span.clone())
			miss := cx.hir.add_node(HK_NOT, TY_BOOL, has_k, 0, span.clone())
			g_k1 := cx.hir.add_node(HK_LOCAL_GET, kt, k_id, 0, span.clone())
			k_str := if kt == TY_STRING {
				cx.extern_runtime_call(
					"msrt_string_quote", [TY_STRING], TY_STRING, [g_k1], span.clone()
				)
			} else {
				emit_to_string(cx, g_k1, kt, span.clone())
			}
			pref := cx.emit_str_lit("map key not found: ", span.clone())
			msg := cx.hir.add_node(HK_STR_CONCAT, TY_STRING, pref, k_str, span.clone())
			panic_h := cx.panic_call(msg, span.clone())
			iex := cx.hir.push_extra(panic_h)
			void cx.hir.push_extra(HIR_NONE)

			chk := cx.hir.add_node(HK_IF, TY_VOID, miss, iex, span.clone())
			g_mp := cx.hir.add_node(HK_LOCAL_ADDR, lty, mp_id, 0, span.clone())
			g_k2 := cx.hir.add_node(HK_LOCAL_GET, kt, k_id, 0, span.clone())
			elem := cx.hir.add_node(HK_MAP_ELEM_ADDR, vt, g_mp, g_k2, span.clone())
			return cx.emit_block_expr(vt, [d_mp, d_k, chk, elem], span)
		}

		return HIR_NONE
	}

	// Not a place: it is read as a value, so its own names are still checked.
	void check_expr(cx, ast, expr)
	return HIR_NONE
}

// Purely resolves the element type of a mutable place (`xs[i]`, `m[k]`, `m[k1][k2]`,
// `obj.m[k]`) without emitting diagnostics or HIR nodes, or returns `TY_ERROR` if the
// root binding is not mutable or the path is not a list/map index place.
fn mutable_index_elem_ty(cx &Checker, ast &Ast, expr UInt32) UInt32 {
	t := ast.tag(expr)

	if t == NK_IDENT {
		vname := ast.strings.get(ast.lhs(expr)).clone()
		lid := cx.locals.get(vname)
		if lid == null or not cx.local_mut[lid.to_int()] { return TY_ERROR }

		return cx.local_types[lid.to_int()]
	}

	if t == NK_MEMBER {
		sty := mutable_index_elem_ty(cx, ast, ast.lhs(expr))
		if sty == TY_ERROR { return TY_ERROR }

		fname := ast.strings.get(ast.rhs(expr)).clone()
		fidx := cx.find_field(sty, fname)
		if fidx < 0 { return TY_ERROR }

		return cx.hir.structs[struct_idx(sty)].field_types[fidx]
	}

	if t == NK_INDEX {
		base := mutable_index_elem_ty(cx, ast, ast.lhs(expr))
		if is_list_ty(base) {
			return cx.list_elem(base)
		}
		if is_map_ty(base) { return cx.map_val(base) }

		return TY_ERROR
	}

	return TY_ERROR
}

// An empty list or map that is a result of the `match` or `if` an unannotated binding
// starts from has no type of its own: `xs := match n { 0 => [] ... }` needs an
// annotation as much as `xs := []` does. The first result fixes the type, so only an
// empty first result is reported; a later empty one takes the type the first has.
fn report_empty_literal_results(var cx &Checker, ast &Ast, expr UInt32) Void {
	tag := ast.tag(expr)

	if tag == NK_LIST_LIT and ast.rhs(expr) == 0 {
		cx.report(
			ast.span(expr).clone(),
			"MS3080",
			"cannot infer list element type; add an annotation, e.g. xs List[Int] := []",
		)
		return
	}

	if tag == NK_MAP_LIT and ast.rhs(expr) == 0 {
		cx.report(
			ast.span(expr).clone(),
			"MS3080",
			"cannot infer map key and value types; add an annotation, e.g. m Map[String, Int] := {}",
		)
		return
	}

	if tag == NK_EXPR_STMT {
		report_empty_literal_results(cx, ast, ast.lhs(expr))
		return
	}

	if tag == NK_IF {
		report_empty_literal_results(cx, ast, ast.extra[ast.rhs(expr).to_int()])
		return
	}

	if tag == NK_BLOCK {
		cnt := ast.rhs(expr).to_int()
		if cnt > 0 {
			report_empty_literal_results(
				cx, ast, ast.extra[ast.lhs(expr).to_int() + cnt - 1]
			)
		}
		return
	}

	if tag != NK_MATCH { return }

	ex := ast.rhs(expr).to_int()
	if ast.extra[ex] > 0 {
		report_empty_literal_results(cx, ast, ast.extra[ex + 2])
	}
}

fn is_diverging_or_rhs(ast &Ast, expr UInt32) Bool {
	t := ast.tag(expr)
	if t == NK_RETURN or t == NK_BREAK or t == NK_CONTINUE { return true }

	if t == NK_CALL {
		cname := ast.strings.get(ast.lhs(expr))
		if cname == "panic" or cname == "abort" or cname == "unreachable" {
			return true
		}
	}

	if t == NK_CALL_EXPR and ast.tag(ast.lhs(expr)) == NK_IDENT {
		cname := ast.strings.get(ast.lhs(ast.lhs(expr)))
		if cname == "panic" or cname == "abort" or cname == "unreachable" {
			return true
		}
	}

	if t == NK_BLOCK {
		cnt := ast.rhs(expr).to_int()

		if cnt > 0 {
			last := ast.extra[ast.lhs(expr).to_int() + cnt - 1]
			return is_diverging_or_rhs(ast, last)
		}
	}

	return false
}

fn is_untyped_num_expr(ast &Ast, node UInt32) Bool {
	if node == AST_NONE { return false }

	t := ast.tag(node)
	if t == NK_INT_LIT or t == NK_FLOAT_LIT { return true }
	if t == NK_UNARY { return is_untyped_num_expr(ast, ast.rhs(node)) }

	if t == NK_BINARY {
		bop := ast.lhs(node)

		if bop >= BOP_ADD and bop <= BOP_MOD {
			bex := ast.rhs(node).to_int()
			return (
				is_untyped_num_expr(ast, ast.extra[bex])
				and is_untyped_num_expr(ast, ast.extra[bex + 1])
			)
		}
	}

	return false
}

fn check_binary(var cx &Checker, ast &Ast, node UInt32, span Span) UInt32 {
	op := ast.lhs(node)
	ex := ast.rhs(node).to_int()
	lhs_ast := ast.extra[ex]
	rhs_ast := ast.extra[ex + 1]
	var lhs_raw = HIR_NONE
	var rhs_raw = HIR_NONE
	is_num_op := (
		(op >= BOP_ADD and op <= BOP_MOD) or op == BOP_EQ or op == BOP_NE
		or (op >= BOP_BITAND and op <= BOP_BITXOR)
	)

	if (
		(
			((op == BOP_EQ or op == BOP_NE) and ast.tag(rhs_ast) == NK_NULL_LIT)
			or op == BOP_OR
		)
		and ast.tag(lhs_ast) == NK_IDENT
	) {
		saved_n := cx.narrowed.clone()
		lname := ast.strings.get(ast.lhs(lhs_ast)).clone()
		if cx.narrowed.contains(lname) { cx.narrowed.remove(lname) }
		lhs_raw = check_expr(cx, ast, lhs_ast)
		cx.narrowed = saved_n
	} else {
		lhs_raw = check_expr(cx, ast, lhs_ast)
	}

	lty0 := cx.hir.ty(lhs_raw)
	lhs_sized := (is_int_type(lty0) and lty0 != TY_INT) or lty0 == TY_FLOAT32

	if op == BOP_AND {
		saved_n := cx.narrowed.clone()
		var nvs = List[String]()
		collect_non_null_vars(ast, lhs_ast, nvs)
		narrow_non_null(cx, nvs)
		rhs_raw = check_expr(cx, ast, rhs_ast)
		cx.narrowed = saved_n
	} else if op == BOP_OR {
		saved_n := cx.narrowed.clone()
		var nvs = List[String]()
		collect_null_vars(ast, lhs_ast, nvs)
		narrow_non_null(cx, nvs)
		rhs_raw = check_expr(cx, ast, rhs_ast)
		cx.narrowed = saved_n
	} else if (
		(op == BOP_EQ or op == BOP_NE) and ast.tag(lhs_ast) == NK_NULL_LIT
		and ast.tag(rhs_ast) == NK_IDENT
	) {
		saved_n := cx.narrowed.clone()
		rname := ast.strings.get(ast.lhs(rhs_ast)).clone()
		if cx.narrowed.contains(rname) { cx.narrowed.remove(rname) }
		rhs_raw = check_expr(cx, ast, rhs_ast)
		cx.narrowed = saved_n
	} else if (
		(op == BOP_EQ or op == BOP_NE) and is_list_ty(lty0)
		and ast.tag(rhs_ast) == NK_LIST_LIT
	) {
		rhs_raw = check_expr_expected(cx, ast, rhs_ast, lty0)
	} else if is_num_op and lhs_sized and is_untyped_num_expr(ast, rhs_ast) {
		rhs_raw = coerce_expr(
			cx, check_expr_expected(cx, ast, rhs_ast, lty0), lty0,
			ast.span(rhs_ast).clone()
		)
	} else {
		rhs_raw = check_expr(cx, ast, rhs_ast)
	}

	rty0 := cx.hir.ty(rhs_raw)
	rhs_sized := (is_int_type(rty0) and rty0 != TY_INT) or rty0 == TY_FLOAT32
	if is_num_op and rhs_sized and lty0 != rty0 and is_untyped_num_expr(ast, lhs_ast) {
		lhs_raw = coerce_expr(
			cx, check_expr_expected(cx, ast, lhs_ast, rty0), rty0,
			ast.span(lhs_ast).clone()
		)
	}
	if op == BOP_RANGE {
		check_range_operands(cx, ast, lhs_ast, rhs_ast, lhs_raw, rhs_raw)
	}
	if (cx.has_error_ty(cx.hir.ty(lhs_raw)) or cx.has_error_ty(cx.hir.ty(rhs_raw))) {
		return cx.hir.add_node(HK_NULL, TY_ERROR, 0, 0, span)
	}

	reported := cx.hir.diags.length()
	result := emit_binary_op(cx, op, lhs_raw, rhs_raw, span.clone())
	if (
		cx.hir.diags.length() > reported
		and cx.hir.diags[reported].message.starts_with("operator operands require")
	) {
		attach_operand_fix(
			cx, ast, node, reported.to_int_wrapping(), cx.hir.ty(lhs_raw),
			cx.hir.ty(rhs_raw)
		)
	}
	if cx.hir.tag(result) != HK_BLOCK and is_int_type(cx.hir.ty(result)) {
		report_constant_arithmetic(cx, ast, node, cx.hir.ty(result), span)
	}
	return result
}

fn check_var_expr(
	var cx &Checker, ast &Ast, arg_ast, expected_ty UInt32, label &String, span Span
) UInt32 {
	ptr_h := check_lvalue_ptr(cx, ast, arg_ast, ast.span(arg_ast).clone())

	if ptr_h == HIR_NONE {
		atag := ast.tag(arg_ast)
		is_place := atag == NK_IDENT or atag == NK_MEMBER or atag == NK_INDEX

		if label == "self" or not is_place {
			// A literal such as `[]` takes the type the parameter declares.
			rv := if expected_ty != TY_ERROR {
				coerce_expr(
					cx, check_expr_expected(cx, ast, arg_ast, expected_ty), expected_ty,
					span.clone()
				)
			} else {
				check_expr(cx, ast, arg_ast)
			}
			rty := cx.hir.ty(rv)
			tid := cx.declare_temp("__tmp_var", rty, true)
			tdef := cx.hir.add_node(HK_LOCAL_DEF, rty, tid, rv, span.clone())
			taddr := cx.hir.add_node(HK_LOCAL_ADDR, rty, tid, 0, span.clone())
			tes := cx.hir.add_node(HK_EXPR_STMT, rty, taddr, 0, span.clone())
			bex := cx.hir.push_extra(tdef)
			void cx.hir.push_extra(tes)
			return cx.hir.add_node(HK_BLOCK, rty, bex, 2, span)
		}

		if ast.tag(arg_ast) == NK_IDENT {
			vname := ast.strings.get(ast.lhs(arg_ast)).clone()
			if (
				cx.local_read(vname) == null
				and not cx.scopes[cx.scope_mod].consts.contains(vname)
				and not cx.scopes[cx.scope_mod].const_exprs.contains(vname)
				and cx.enum_id(vname) == null and cx.fn_id(vname) == null
			) {
				return HIR_NONE
			}
		}

		fallback := check_expr(cx, ast, arg_ast)
		if cx.hir.ty(fallback) != TY_ERROR {
			cx.report(
				span.clone(), "MS3000",
				f"`var` argument `{label}` must be a mutable binding"
			)
		}
		return fallback
	}

	lty := cx.hir.ty(ptr_h)
	if (
		not cx.has_error_ty(lty) and not cx.has_error_ty(expected_ty)
		and lty != expected_ty
	) {
		cx.report(
			span.clone(),
			"MS3001",
			f"argument `{label}`: expected {type_show(cx.hir, expected_ty)}, found {type_show(cx.hir, lty)}",
		)
	}
	return ptr_h
}

// Whether `Bytes(x)` takes an argument of this type: a list of bytes or of Ints.
fn bytes_argument_ok(cx &Checker, ty UInt32) Bool {
	if ty == TY_ERROR or cx.has_error_ty(ty) or ty == TY_BYTES { return true }
	if not is_list_ty(ty) { return false }

	elem := cx.list_elem(ty)
	return elem == TY_INT or elem == TY_UINT8 or elem == TY_ERROR
}

// A map literal; `expected` is the map type it is written for, or TY_ERROR.
fn check_map_lit(var cx &Checker, ast &Ast, node, expected UInt32, span Span) UInt32 {
	ex := ast.lhs(node).to_int()
	cnt := ast.rhs(node).to_int()
	if cnt == 0 {
		return cx.hir.add_node(
			HK_MAP_NEW, if is_map_ty(expected) { expected } else { TY_ANY }, 0, 0, span
		)
	}

	exp_k := if is_map_ty(expected) {
		cx.map_key(expected)
	} else {
		TY_ERROR
	}
	exp_v := if is_map_ty(expected) {
		cx.map_val(expected)
	} else {
		TY_ERROR
	}
	k0 := coerce_expr(
		cx, check_expr_expected(cx, ast, ast.extra[ex], exp_k), exp_k, span.clone()
	)
	v0 := coerce_expr(
		cx, check_expr_expected(cx, ast, ast.extra[ex + 1], exp_v), exp_v, span.clone()
	)
	kt := if exp_k != TY_ERROR {
		exp_k
	} else {
		cx.hir.ty(k0)
	}
	vt := if exp_v != TY_ERROR { exp_v } else { cx.hir.ty(v0) }
	mty := cx.intern_map_ty(kt, vt)
	mlid := cx.declare_temp(f"__mlit_{cx.hir.tags.length()}", mty, true)
	mnew := cx.hir.add_node(HK_MAP_NEW, mty, 0, 0, span.clone())
	mdef := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, mlid, mnew, span.clone())
	var stmts = [mdef]

	for i in 0..cnt {
		k_ast := ast.extra[ex + i * 2]
		v_ast := ast.extra[ex + i * 2 + 1]
		kh := if i == 0 {
			k0
		} else {
			coerce_expr(cx, check_expr_expected(cx, ast, k_ast, kt), kt, span.clone())
		}
		vh := if i == 0 {
			v0
		} else {
			coerce_expr(cx, check_expr_expected(cx, ast, v_ast, vt), vt, span.clone())
		}
		kty := cx.hir.ty(kh)
		if (
			not cx.has_error_ty(kt) and not cx.has_error_ty(kty) and kty != kt
			and kty != TY_NEVER
		) {
			report_mismatch(
				cx, ast, k_ast, kt, kty,
				f"entry {i * 2 + 1} of the literal, whose entries share one type"
			)
		}

		vty := cx.hir.ty(vh)
		if (
			not cx.has_error_ty(vt) and not cx.has_error_ty(vty) and vty != vt
			and vty != TY_NEVER
		) {
			report_mismatch(
				cx, ast, v_ast, vt, vty,
				f"entry {i * 2 + 2} of the literal, whose entries share one type"
			)
		}

		mptr := cx.hir.add_node(HK_LOCAL_ADDR, mty, mlid, 0, span.clone())
		mex := cx.hir.push_extra(kh)
		void cx.hir.push_extra(vh)
		stmts.append(cx.hir.add_node(HK_MAP_SET, TY_VOID, mptr, mex, span.clone()))
	}

	mget := cx.hir.add_node(HK_LOCAL_GET, mty, mlid, 0, span.clone())
	stmts.append(cx.hir.add_node(HK_EXPR_STMT, mty, mget, 0, span.clone()))

	bex := cx.hir.extra.length().to_uint32() or 0
	for st in stmts { void cx.hir.push_extra(st) }
	return cx.hir.add_node(HK_BLOCK, mty, bex, stmts.length().to_uint32() or 0, span)
}

// `check_expr` with the type the context expects. Most shapes end in `check_expr`, which
// records the node; the ones that return early (a call, a lambda, a map literal, an
// `if`) are recorded here, so the typed lint rules find the node of every expression.
export fn check_expr_expected(var cx &Checker, ast &Ast, node, expected UInt32) UInt32 {
	hid := check_expr_expected_inner(cx, ast, node, expected)
	if (
		hid != HIR_NONE and node != AST_NONE and not cx.in_interpolation
		and cx.hir.node_for_ast(ast.span(node).file, node) == HIR_NONE
	) {
		cx.hir.record_ast_node(ast.span(node).file, node, hid)
	}
	return hid
}

fn check_expr_expected_inner(var cx &Checker, ast &Ast, node, expected UInt32) UInt32 {
	if node == AST_NONE { return check_expr(cx, ast, node) }
	if ast.tag(node) == NK_CALL {
		return check_call(cx, ast, node, ast.span(node).clone(), expected)
	}
	if ast.tag(node) == NK_LAMBDA and is_fn_context(expected) {
		return check_lambda(cx, ast, node, expected, ast.span(node).clone())
	}
	if ast.tag(node) == NK_CALL_EXPR and is_list_ty(expected) {
		return check_call_expr(cx, ast, node, ast.span(node).clone(), expected)
	}
	if ast.tag(node) == NK_MAP_LIT and is_map_ty(expected) {
		return check_map_lit(cx, ast, node, expected, ast.span(node).clone())
	}
	if ast.tag(node) == NK_IF and expected != TY_ERROR and expected != TY_VOID {
		return check_if_expr(cx, ast, node, ast.span(node).clone(), expected)
	}

	if is_nullable_ty(expected) and ast.tag(node) != NK_NULL_LIT {
		inner := nullable_inner(expected)

		if is_int_type(inner) or is_float_type(inner) {
			ntag := ast.tag(node)
			if (
				ntag == NK_INT_LIT or ntag == NK_FLOAT_LIT or ntag == NK_UNARY
				or ntag == NK_BINARY
			) {
				return check_expr_expected(cx, ast, node, inner)
			}
		}
	}

	if (is_int_type(expected) or is_float_type(expected)) and ast.tag(
		node
	) == NK_UNARY {
		uop := ast.lhs(node)

		if uop == UOP_POS {
			inner_h := check_expr_expected(cx, ast, ast.rhs(node), expected)
			return coerce_expr(cx, inner_h, expected, ast.span(node).clone())
		}

		if uop == UOP_NEG and ast.tag(ast.rhs(node)) != NK_INT_LIT {
			inner_h := check_expr_expected(cx, ast, ast.rhs(node), expected)
			coerced := coerce_expr(cx, inner_h, expected, ast.span(node).clone())
			return cx.hir.add_node(
				HK_NEG_CHECKED, expected, coerced, 0, ast.span(node).clone()
			)
		}
	}

	if expected == TY_FLOAT32 and ast.tag(node) == NK_BINARY {
		bop := ast.lhs(node)

		if bop >= BOP_ADD and bop <= BOP_DIV {
			bex := ast.rhs(node).to_int()
			lh := coerce_expr(
				cx, check_expr_expected(cx, ast, ast.extra[bex], TY_FLOAT32),
				TY_FLOAT32, ast.span(ast.extra[bex]).clone()
			)
			rh := coerce_expr(
				cx, check_expr_expected(cx, ast, ast.extra[bex + 1], TY_FLOAT32),
				TY_FLOAT32, ast.span(ast.extra[bex + 1]).clone()
			)
			hk := if bop == BOP_ADD {
				HK_ADD_CHECKED
			} else if bop == BOP_SUB {
				HK_SUB_CHECKED
			} else if bop == BOP_MUL {
				HK_MUL_CHECKED
			} else {
				HK_DIV_CHECKED
			}
			return cx.hir.add_node(hk, TY_FLOAT32, lh, rh, ast.span(node).clone())
		}
	}

	if expected == TY_FLOAT32 and ast.tag(node) == NK_FLOAT_LIT {
		ftxt := ast.strings.get(ast.lhs(node)).clone()

		if not ftxt.ends_with("d") and not ftxt.ends_with("D") {
			check_float32_lit_range(cx, ftxt, ast.span(node))

			sid := cx.hir.strings.intern(ftxt)
			return cx.hir.add_node(
				HK_FLOAT_LIT, TY_FLOAT32, sid, 0, ast.span(node).clone()
			)
		}
	}

	if expected == TY_UINT64 and ast.tag(node) == NK_INT_LIT {
		val := ast.ints[ast.lhs(node).to_int()]
		check_int_lit_range(cx, val, TY_UINT64, ast.span(node))

		id := cx.hir.add_int(val)
		return cx.hir.add_node(HK_INT_LIT, TY_UINT64, id, 0, ast.span(node).clone())
	}

	if (is_int_type(expected) and expected != TY_INT and ast.tag(node) == NK_BINARY) {
		cval := eval_const_int(ast, node)

		if cval != null {
			report_constant_arithmetic(cx, ast, node, expected, ast.span(node).clone())

			idx := cx.hir.add_int(cval)
			return cx.hir.add_node(HK_INT_LIT, expected, idx, 0, ast.span(node).clone())
		}

		if expected == TY_UINT64 {
			bop := ast.lhs(node)

			if bop >= BOP_ADD and bop <= BOP_MOD {
				bex := ast.rhs(node).to_int()
				lh := coerce_expr(
					cx, check_expr_expected(cx, ast, ast.extra[bex], TY_UINT64),
					TY_UINT64, ast.span(ast.extra[bex]).clone()
				)
				rh := coerce_expr(
					cx, check_expr_expected(cx, ast, ast.extra[bex + 1], TY_UINT64),
					TY_UINT64, ast.span(ast.extra[bex + 1]).clone()
				)
				hk := if bop == BOP_ADD {
					HK_ADD_CHECKED
				} else if bop == BOP_SUB {
					HK_SUB_CHECKED
				} else if bop == BOP_MUL {
					HK_MUL_CHECKED
				} else if bop == BOP_DIV {
					HK_DIV_CHECKED
				} else {
					HK_MOD_CHECKED
				}
				return cx.hir.add_node(hk, TY_UINT64, lh, rh, ast.span(node).clone())
			}
		}
	}

	if is_enum_ty(expected) and cx.hir.enums[enum_idx(expected)].generic_base != null {
		cx.expected_enum = expected

		result := check_expr(cx, ast, node)
		cx.expected_enum = TY_ERROR
		return result
	}

	if ast.tag(node) == NK_LIST_LIT and is_c_array(cx, expected) {
		arr_len := cx.hir.structs[struct_idx(expected)].c_array_len
		arr_elem := cx.hir.structs[struct_idx(expected)].c_array_elem
		ex := ast.lhs(node).to_int()
		cnt := ast.rhs(node).to_int()
		span := ast.span(node).clone()
		if cnt != arr_len.to_int() {
			cx.report(
				span.clone(),
				"MS3000",
				f"fixed-size array [{arr_len}]{type_show(cx.hir, arr_elem)} expects {arr_len} elements, found {cnt}",
			)
		}

		var elems = List[UInt32]()

		for i in 0..cnt {
			elem_ast := ast.extra[ex + i]
			raw_e := check_expr_expected(cx, ast, elem_ast, arr_elem)
			elems.append(coerce_expr(cx, raw_e, arr_elem, ast.span(elem_ast).clone()))
		}

		hir_ex := cx.hir.push_extra(elems.length().to_uint32() or 0)
		for e in elems { void cx.hir.push_extra(e) }
		return cx.hir.add_node(HK_LIST_LIT, expected, hir_ex, 0, span)
	}

	if ast.tag(node) == NK_LIST_LIT and is_list_ty(expected) {
		ex := ast.lhs(node).to_int()
		cnt := ast.rhs(node).to_int()
		span := ast.span(node).clone()
		if cnt == 0 {
			return cx.hir.add_node(HK_LIST_NEW, expected, 0, 0, span)
		}

		exp_elem := cx.list_elem(expected)
		var elems = List[UInt32]()

		for i in 0..cnt {
			elem_ast := ast.extra[ex + i]
			elem_span := ast.span(elem_ast).clone()
			raw_e := check_expr_expected(cx, ast, elem_ast, exp_elem)
			coerced := coerce_expr(cx, raw_e, exp_elem, elem_span.clone())
			ety := cx.hir.ty(coerced)
			if (
				not cx.has_error_ty(ety) and not cx.has_error_ty(exp_elem)
				and ety != exp_elem and not cx.iface_types.contains(exp_elem)
			) {
				report_mismatch(
					cx, ast, elem_ast, exp_elem, ety,
					f"entry {i + 1} of the literal, whose entries share one type"
				)
			}
			elems.append(coerced)
		}

		hir_ex := cx.hir.push_extra(elems.length().to_uint32() or 0)
		for e in elems { void cx.hir.push_extra(e) }
		return cx.hir.add_node(HK_LIST_LIT, expected, hir_ex, 0, span)
	}

	return check_expr(cx, ast, node)
}

// `caller_frame()` (`@std/concurrency/promise.ms`, `file:line in function`) and
// `caller_site()` (`@std/test/test.ms`, `file:line:col`) as a parameter default stand
// for the position of the call that omitted the argument.
export fn caller_default_text(
	cx &Checker, d_ast &Ast, node UInt32, decl_mod_id Int, span &Span
) String? {
	if d_ast.tag(node) != NK_CALL { return null }
	if d_ast.extra[d_ast.rhs(node).to_int()] != 0 { return null }
	if decl_mod_id < 0 or decl_mod_id >= cx.scopes.length().to_int_wrapping() {
		return null
	}

	name := d_ast.strings.get(d_ast.lhs(node))
	fid := cx.scopes[decl_mod_id].fns.get(name)
	if fid == null { return null }

	fi := fid.to_int()
	if (
		fi >= cx.body_mod_ids.length().to_int_wrapping()
		or fi >= cx.hir.funcs.length().to_int_wrapping()
	) {
		return null
	}

	callee_mod := cx.body_mod_ids[fi]
	if callee_mod < 0 or callee_mod >= cx.hir.source_files.length().to_int_wrapping() {
		return null
	}

	callee_file := cx.hir.source_files[callee_mod]
	callee_name := cx.hir.funcs[fi].name
	is_frame := (
		callee_file.ends_with("concurrency/promise.ms")
		and (
			callee_name == "caller_frame"
			or callee_name == f"m{callee_mod}__caller_frame"
		)
	)
	is_site := (
		callee_file.ends_with("test/test.ms")
		and (
			callee_name == "caller_site" or callee_name == f"m{callee_mod}__caller_site"
		)
	)
	if not is_frame and not is_site { return null }

	file := span.file.to_int()
	if file >= cx.hir.source_files.length().to_int_wrapping() { return null }

	starts := cx.hir.source_line_starts[file]
	var line = 0

	for i in 0..starts.length().to_int_wrapping() {
		if starts[i] > span.start { break }

		line = (i + 1)
	}

	full := cx.hir.source_files[file]
	root_prefix := if cx.source_root.ends_with("/") {
		cx.source_root.clone()
	} else {
		f"{cx.source_root}/"
	}
	path := if is_site and not cx.source_root.is_empty() and full.starts_with(
		root_prefix
	) {
		full.slice(root_prefix.length(), full.length())
	} else {
		display_source_file(full)
	}
	if is_frame { return f"{path}:{line} in {caller_display_fn(cx.current_fn)}" }

	col := column_at(cx, span.file, span.start)
	return f"{path}:{line}:{col}"
}

fn caller_display_fn(name &String) String {
	bs := name.view_bytes()

	if bs.length() > 3 and bs[0] == 109 {
		var i = 1
		while i < bs.length().to_int_wrapping() and bs[i] >= 48 and bs[i] <= 57 {
			i += 1
		}
		if (
			i > 1 and i + 2 <= bs.length().to_int_wrapping() and bs[i] == 95
			and bs[i + 1] == 95
		) {
			return name.slice((i + 2).to_uint64_wrapping(), bs.length()).clone()
		}
	}

	return name.clone()
}

fn eval_lazy_default(
	var cx &Checker, decl_mod_id Int, decl_node UInt32, is_struct Bool, slot_idx Int,
	pty UInt32, span Span
) UInt32 {
	if (
		decl_node == AST_NONE or decl_mod_id < 0
		or decl_mod_id >= cx.mod_asts.length().to_int_wrapping()
	) {
		return HIR_NONE
	}

	var fd_node = AST_NONE

	if is_struct {
		if cx.mod_asts[decl_mod_id].tag(decl_node) != NK_TYPE_DECL { return HIR_NONE }

		dex := cx.mod_asts[decl_mod_id].rhs(decl_node).to_int()
		fc := cx.mod_asts[decl_mod_id].extra[dex + 1].to_int()
		if slot_idx < 0 or slot_idx >= fc { return HIR_NONE }

		fd_node = cx.mod_asts[decl_mod_id].extra[dex + 2 + slot_idx * 3 + 2]
	} else if cx.mod_asts[decl_mod_id].tag(decl_node) == NK_LAMBDA {
		dex := cx.mod_asts[decl_mod_id].lhs(decl_node).to_int()
		pcount := cx.mod_asts[decl_mod_id].extra[dex].to_int()
		has_types := (
			dex + 1 + pcount < cx.mod_asts[
				decl_mod_id
			].extra.length().to_int_wrapping()
			and cx.mod_asts[decl_mod_id].extra[dex + 1 + pcount] == 1
		)
		if not has_types or slot_idx < 0 or slot_idx >= pcount { return HIR_NONE }

		def_idx := dex + 3 + 4 * pcount + slot_idx
		if def_idx >= cx.mod_asts[decl_mod_id].extra.length().to_int_wrapping() {
			return HIR_NONE
		}

		fd_node = cx.mod_asts[decl_mod_id].extra[def_idx]
	} else {
		if cx.mod_asts[decl_mod_id].tag(decl_node) != NK_FN_DECL { return HIR_NONE }

		dex := cx.mod_asts[decl_mod_id].rhs(decl_node).to_int()
		pcount := cx.mod_asts[decl_mod_id].extra[dex + 2].to_int()
		if slot_idx < 0 or slot_idx >= pcount { return HIR_NONE }

		fd_node = read_fn_param_default(cx.mod_asts[decl_mod_id], dex, pcount, slot_idx)
	}

	if fd_node == AST_NONE { return HIR_NONE }

	d_ast := cx.mod_asts[decl_mod_id].clone()
	def_key := f"{decl_mod_id}:{decl_node}:{slot_idx}"
	if cx.active_defaults.contains(def_key) {
		return cx.hir.add_node(HK_NULL, TY_ERROR, 0, 0, span)
	}

	cx.active_defaults.add(def_key.clone())

	// The default names things as its own module does, not as the caller's.
	saved_mod := cx.scope_mod
	if decl_mod_id < cx.scopes.length().to_int_wrapping() { cx.scope_mod = decl_mod_id }

	caller_text := caller_default_text(cx, d_ast, fd_node, decl_mod_id, span)
	var val_h = HIR_NONE

	if caller_text != null {
		sid := cx.hir.strings.intern(caller_text)
		val_h = cx.hir.add_node(HK_STR_LIT, TY_STRING, sid, 0, span.clone())
	} else {
		val_h = coerce_expr(cx, check_expr_expected(cx, d_ast, fd_node, pty), pty, span)
	}

	cx.scope_mod = saved_mod
	void cx.active_defaults.remove(def_key)
	return val_h
}

// The callee as written, `f` or `values.map`; empty for any other expression.
fn written_callee(ast &Ast, callee UInt32) String {
	tag := ast.tag(callee)
	if tag == NK_IDENT {
		return ast.strings.get(ast.lhs(callee)).clone()
	}
	if tag == NK_TYPE_APPLY { return written_callee(ast, ast.lhs(callee)) }
	if tag != NK_MEMBER { return "" }

	left := written_callee(ast, ast.lhs(callee))
	name := ast.strings.get(ast.rhs(callee)).clone()
	return if left.is_empty() { name } else { f"{left}.{name}" }
}

type ResolvedCallArgs {
	args List[UInt32]
	pre List[UInt32]
	try_defs List[UInt32] = []
}

fn wrap_arg_pre(
	var cx &Checker, expr UInt32, pre &List[UInt32], span Span,
	try_defs &List[UInt32] = []
) UInt32 {
	if pre.is_empty() and try_defs.is_empty() { return expr }

	ety := cx.hir.ty(expr)
	var body = expr

	if not try_defs.is_empty() and is_result_ty(ety) {
		var ti = try_defs.length().to_int_wrapping() - 1

		while ti >= 0 {
			r_id := try_defs[ti]
			rty := cx.local_types[r_id.to_int()]
			g0 := cx.hir.add_node(HK_LOCAL_GET, rty, r_id, 0, span.clone())
			ok_c := cx.hir.add_node(HK_RES_IS_OK, TY_BOOL, g0, 0, span.clone())
			g1 := cx.hir.add_node(HK_LOCAL_GET, rty, r_id, 0, span.clone())
			ev := cx.hir.add_node(
				HK_RES_UNWRAP_ERR, cx.result_err(rty), g1, 0, span.clone()
			)
			eh := cx.hir.add_node(HK_RES_ERR, ety, ev, 0, span.clone())
			iex := cx.hir.push_extra(body)
			void cx.hir.push_extra(eh)
			body = cx.hir.add_node(HK_IF, ety, ok_c, iex, span.clone())
			ti -= 1
		}
	}

	var stmts = pre.clone()
	stmts.append(cx.hir.add_node(HK_EXPR_STMT, ety, body, 0, span.clone()))
	return cx.emit_block_expr(ety, stmts, span)
}

fn check_call_lambda_arg(
	var cx &Checker, ast &Ast, val_ast, pty UInt32, escaping Bool, span Span
) UInt32 {
	prev_esc := cx.escaping_lambda
	if escaping { cx.escaping_lambda = true }

	lh := check_lambda(cx, ast, val_ast, pty, span.clone())
	cx.escaping_lambda = prev_esc
	return coerce_expr(cx, lh, pty, span)
}

fn resolve_call_args(
	var cx &Checker, ast &Ast, ex Int, param_names &List[String],
	param_types &List[UInt32], param_is_var &List[Bool], param_defaults &List[UInt32],
	skip Int, callee_name &String, span Span, decl_mod_id Int = -1,
	decl_node UInt32 = AST_NONE, is_struct Bool = false,
	prechecked &Map[Int, UInt32] = Map[Int, UInt32](), param_modes &List[UInt32] = [],
	ret_escapes, is_extern_c, c_struct_ctor, c_union_ctor Bool = false
) ResolvedCallArgs {
	argc := ast.extra[ex].to_int()
	total := param_names.length().to_int_wrapping() - skip
	var out = List[UInt32]()
	var filled = List[Bool]()

	for _i in 0..total {
		out.append(HIR_NONE)
		filled.append(false)
	}

	var pos_i = 0
	var seen_named = false
	var written_slots = List[Int]()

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
				report_unknown_argument(
					cx,
					ast.span(raw_arg).clone(),
					lbl,
					callee_name,
					(
						skip..param_names.length().to_int_wrapping()
					).map(k => param_names[k].clone()),
				)
				void check_expr(cx, ast, val_ast)
				continue
			}

			if filled[slot] {
				report_duplicate_argument(cx, ast.span(raw_arg).clone(), lbl)
				void check_expr(cx, ast, val_ast)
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
				report_extra_argument(cx, ast, raw_arg)
				void check_expr(cx, ast, val_ast)
				continue
			}
		}

		p_idx := skip + slot
		pty := param_types[p_idx]
		is_var := (
			p_idx < param_is_var.length().to_int_wrapping() and param_is_var[p_idx]
		)
		cached := prechecked.get(ai)
		c_ptr_before := cx.c_ptr_arg
		cx.c_ptr_arg = if is_extern_c { c_ptr_arg_root(ast, val_ast) } else { AST_NONE }

		arg_h := if is_var {
			check_var_expr(cx, ast, val_ast, pty, param_names[p_idx], span.clone())
		} else if cached != null {
			coerce_expr(cx, cached or HIR_NONE, pty, span.clone())
		} else if ast.tag(val_ast) == NK_LAMBDA and is_fn_context(pty) {
			check_call_lambda_arg(
				cx,
				ast,
				val_ast,
				pty,
				is_struct or ret_escapes or (
					p_idx < param_modes.length().to_int_wrapping()
					and param_modes[p_idx] == 1
				),
				span.clone(),
			)
		} else {
			coerce_expr(
				cx, check_expr_expected(cx, ast, val_ast, pty), pty, span.clone()
			)
		}
		cx.c_ptr_arg = c_ptr_before

		if not is_var {
			aty := cx.hir.ty(arg_h)
			if (
				not cx.has_error_ty(aty)
				and not cx.has_error_ty(pty)
				and aty != pty
				and aty != TY_NEVER
				and (
					not cx.iface_types.contains(pty) or shape_gap(cx, aty, pty) != null
				)
			) {
				report_mismatch(
					cx, ast, val_ast, pty, aty,
					f"argument '{param_names[p_idx]}' of {callee_name}"
				)
			}
		}

		out[slot.to_uint64_wrapping()] = arg_h
		filled[slot.to_uint64_wrapping()] = true
		written_slots.append(slot)
	}

	for s in 0..total {
		if filled[s] { continue }

		p_idx := skip + s
		var def_h = if p_idx < param_defaults.length().to_int_wrapping() {
			param_defaults[p_idx]
		} else {
			HIR_NONE
		}
		var def_first = HIR_NONE

		if def_h == HIR_NONE {
			saved_loc := cx.locals.clone()
			var bound_slots = List[Int]()
			var bound_lids = List[UInt32]()
			var bound_is_var = List[Bool]()

			for k in 0..s {
				pk := skip + k
				var existing_lid UInt32? = null

				if out[k] != HIR_NONE {
					otag := cx.hir.tag(out[k])

					if otag == HK_LOCAL_GET or otag == HK_LOCAL_ADDR {
						existing_lid = cx.hir.lhs(out[k])
					} else if otag == HK_BLOCK and cx.hir.rhs(out[k]) == 2 {
						var tail = cx.hir.extra[cx.hir.lhs(out[k]).to_int() + 1]
						if cx.hir.tag(tail) == HK_EXPR_STMT {
							tail = cx.hir.lhs(tail)
						}

						ttag := cx.hir.tag(tail)
						if ttag == HK_LOCAL_GET or ttag == HK_LOCAL_ADDR {
							existing_lid = cx.hir.lhs(tail)
						}
					}
				}

				if existing_lid != null {
					cx.locals[param_names[pk].clone()] = existing_lid or 0
				} else {
					k_is_var := (
						pk < param_is_var.length().to_int_wrapping()
						and param_is_var[pk]
					)

					// A temporary for the argument: it borrows what the caller passed
					// and is not a scope local that closes.
					pl := cx.declare_temp(
						f"__{param_names[pk]}", param_types[pk],
						if k_is_var { true } else { is_struct }
					)
					if k_is_var { cx.mark_local_ptr(pl) }
					cx.locals[param_names[pk].clone()] = pl
					bound_slots.append(k)
					bound_lids.append(pl)
					bound_is_var.append(k_is_var)
				}
			}

			def_first = cx.hir.tags.length().to_uint32() or 0
			def_h = eval_lazy_default(
				cx, decl_mod_id, decl_node, is_struct, s, param_types[p_idx],
				span.clone()
			)
			cx.locals = saved_loc

			if def_h != HIR_NONE {
				var bi = 0

				while bi < bound_slots.length().to_int_wrapping() {
					k := bound_slots[bi]
					pl := bound_lids[bi]

					if out[k] != HIR_NONE {
						kty := param_types[skip + k]
						ldef := cx.hir.add_node(
							HK_LOCAL_DEF, TY_VOID, pl, out[k], span.clone()
						)
						ref_tag := if bound_is_var[bi] {
							HK_LOCAL_ADDR
						} else {
							HK_LOCAL_GET
						}
						lget := cx.hir.add_node(ref_tag, kty, pl, 0, span.clone())
						bex := cx.hir.push_extra(ldef)
						void cx.hir.push_extra(lget)
						out[k.to_uint64_wrapping()] = cx.hir.add_node(
							HK_BLOCK, kty, bex, 2, span.clone()
						)
					}

					bi += 1
				}
			}
		}

		if def_h != HIR_NONE {
			if def_first != HIR_NONE { cx.hir.default_first[def_h] = def_first }
			out[s.to_uint64_wrapping()] = if not is_struct and not callee_name.is_empty() {
				cx.wrap_inline_scope(
					callee_name.clone(), cx.hir.span(def_h).file, span.clone(), def_h
				)
			} else {
				def_h
			}
		} else if c_union_ctor {
			out[s.to_uint64_wrapping()] = HIR_NONE
		} else if is_nullable_ty(param_types[p_idx]) {
			out[s.to_uint64_wrapping()] = cx.hir.add_node(
				HK_NULL, param_types[p_idx], 0, 0, span.clone()
			)
		} else if (
			is_c_array(cx, param_types[p_idx])
			or (
				c_struct_ctor and is_struct_ty(param_types[p_idx])
				and cx.hir.structs[struct_idx(param_types[p_idx])].is_c_struct
			)
		) {
			out[s.to_uint64_wrapping()] = cx.hir.add_node(
				HK_LIST_NEW, param_types[p_idx], HIR_NONE, 0, span.clone()
			)
		} else if c_struct_ctor {
			fty := param_types[p_idx]
			out[s.to_uint64_wrapping()] = if fty == TY_BOOL {
				cx.hir.add_node(HK_BOOL_LIT, TY_BOOL, 0, 0, span.clone())
			} else if fty == TY_FLOAT64 or fty == TY_FLOAT32 {
				cx.hir.add_node(HK_FLOAT_LIT, fty, 0, 0, span.clone())
			} else {
				cx.hir.add_node(HK_INT_LIT, fty, 0, 0, span.clone())
			}
		} else if not cx.has_error_ty(param_types[p_idx]) {
			report_missing_argument(
				cx, span.clone(), param_names[p_idx],
				type_show(cx.hir, param_types[p_idx]), callee_name
			)
		} else if param_types[p_idx] != TY_ERROR {
			report_missing_argument(
				cx, span.clone(), param_names[p_idx],
				type_show(cx.hir, param_types[p_idx]).replace("<error>", "_"),
				callee_name
			)
		}
	}

	var pre = List[UInt32]()
	var out_of_order = false

	for wi in 1..written_slots.length().to_int_wrapping() {
		if written_slots[wi] < written_slots[wi - 1] {
			out_of_order = true
			break
		}
	}

	if out_of_order and not out.is_empty() {
		for s in written_slots {
			p_idx := skip + s
			is_v := (
				p_idx < param_is_var.length().to_int_wrapping() and param_is_var[p_idx]
			)
			if is_v or out[s] == HIR_NONE { continue }

			aty := cx.hir.ty(out[s])
			if aty == TY_ERROR or aty == TY_VOID { continue }
			if cx.hir.tag(out[s]) == HK_LOCAL_GET { continue }

			pl := cx.declare_temp(f"__ao_{cx.hir.tags.length()}", aty, false)
			pre.append(cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, pl, out[s], span.clone()))
			out[s.to_uint64_wrapping()] = cx.hir.add_node(
				HK_LOCAL_GET, aty, pl, 0, span.clone()
			)
		}
	}

	var try_defs = List[UInt32]()

	if not is_struct and not out.is_empty() {
		var max_try_slot = -1

		for s in 0..total {
			if filled[s] or out[s] == HIR_NONE { continue }

			var cur = out[s]
			if cx.hir.tag(cur) == HK_INLINE_SCOPE { cur = cx.hir.rhs(cur) }
			if (
				cur != HIR_NONE and cx.hir.tag(cur) == HK_TRY
				and is_result_ty(cx.hir.ty(cx.hir.lhs(cur)))
			) {
				max_try_slot = s
			}
		}

		if max_try_slot >= 0 {
			for k in 0..max_try_slot {
				pk := skip + k
				is_v := (
					pk < param_is_var.length().to_int_wrapping() and param_is_var[pk]
				)
				if is_v or out[k] == HIR_NONE { continue }

				ktag := cx.hir.tag(out[k])
				if ktag == HK_LOCAL_GET or ktag == HK_LOCAL_ADDR { continue }

				if ktag == HK_BLOCK and cx.hir.rhs(out[k]) == 2 {
					bex := cx.hir.lhs(out[k]).to_int()
					s0 := cx.hir.extra[bex]
					s1 := cx.hir.extra[bex + 1]

					if (
						cx.hir.tag(s0) == HK_LOCAL_DEF
						and (
							cx.hir.tag(s1) == HK_LOCAL_GET
							or cx.hir.tag(s1) == HK_LOCAL_ADDR
						)
					) {
						pre.append(s0)
						out[k.to_uint64_wrapping()] = s1
						continue
					}
				}

				aty := cx.hir.ty(out[k])
				if aty == TY_ERROR or aty == TY_VOID { continue }

				pl := cx.declare_temp(f"__td_{cx.hir.tags.length()}", aty, false)
				pre.append(
					cx.hir.add_node(
						HK_LOCAL_DEF, TY_VOID, pl, out[k], span.clone()
					)
				)
				out[k.to_uint64_wrapping()] = cx.hir.add_node(
					HK_LOCAL_GET, aty, pl, 0, span.clone()
				)
			}

			for s in 0..total {
				if filled[s] or out[s] == HIR_NONE { continue }

				var cur = out[s]
				is_inlined := cx.hir.tag(cur) == HK_INLINE_SCOPE
				if is_inlined {
					cur = cx.hir.rhs(cur)
				}
				if cur == HIR_NONE or cx.hir.tag(cur) != HK_TRY { continue }

				inner := cx.hir.lhs(cur)
				rty := cx.hir.ty(inner)
				if not is_result_ty(rty) { continue }

				r_id := cx.declare_compiler(
					f"__def_r_{cx.hir.tags.length()}", rty, false
				)
				init_h := if is_inlined {
					cx.wrap_inline_scope(
						callee_name.clone(), cx.hir.span(inner).file, span.clone(),
						inner
					)
				} else {
					inner
				}
				pre.append(
					cx.hir.add_node(
						HK_LOCAL_DEF, TY_VOID, r_id, init_h, span.clone()
					)
				)
				try_defs.append(r_id)

				gr := cx.hir.add_node(HK_LOCAL_GET, rty, r_id, 0, span.clone())
				out[s.to_uint64_wrapping()] = cx.hir.add_node(
					HK_RES_UNWRAP_OK, cx.hir.ty(cur), gr, 0, span.clone()
				)
			}
		}
	}

	return ResolvedCallArgs(out, pre, try_defs)
}

fn check_call(
	var cx &Checker, ast &Ast, node UInt32, span Span, expected_ret UInt32 = TY_ERROR
) UInt32 {
	name := ast.strings.get(ast.lhs(node)).clone()
	ex := ast.rhs(node).to_int()
	argc := ast.extra[ex].to_int()

	if name == "print" {
		if argc == 0 {
			cx.report(span.clone(), "MS3000", "print expects 1 argument")
			return cx.hir.add_node(HK_PRINT, TY_VOID, HIR_NONE, 0, span)
		}

		arg0_ast := ast.extra[ex + 1]
		arg0_val := if ast.tag(arg0_ast) == NK_NAMED_ARG {
			ast.rhs(arg0_ast)
		} else {
			arg0_ast
		}
		arg0 := check_expr(cx, ast, arg0_val)
		aty := cx.hir.ty(arg0)
		var str_arg = arg0

		if aty != TY_STRING {
			s := emit_to_string(cx, arg0, aty, span.clone())
			if s != HIR_NONE { str_arg = s }
		}

		var end_arg UInt32 = 0

		if argc == 2 {
			arg1_ast := ast.extra[ex + 2]
			arg1_val := if ast.tag(arg1_ast) == NK_NAMED_ARG {
				ast.rhs(arg1_ast)
			} else {
				arg1_ast
			}
			end_arg = coerce_expr(
				cx, check_expr(cx, ast, arg1_val), TY_STRING, span.clone()
			)
		}

		// Arguments past the optional `end` have no parameter; each is still checked.
		for k in 2..argc {
			extra := ast.extra[ex + 1 + k]
			report_extra_argument(cx, ast, extra)
			void check_expr(
				cx,
				ast,
				if ast.tag(extra) == NK_NAMED_ARG {
					ast.rhs(extra)
				} else {
					extra
				}
			)
		}

		cx.bump_purity(PURITY_EFFECTFUL)
		return cx.hir.add_node(HK_PRINT, TY_VOID, str_arg, end_arg, span)
	}

	if (
		argc == 0 and (name == "List" or name == "Set" or name == "Map")
		and cx.local_read(name) == null and cx.fn_id(name) == null
		and cx.struct_id(name) == null
	) {
		// A collection written without type arguments takes them from the context.
		if name == "List" and is_list_ty(expected_ret) {
			return cx.hir.add_node(HK_LIST_NEW, expected_ret, HIR_NONE, 0, span)
		}
		if (
			(name == "Set" and is_set_ty(expected_ret))
			or (name == "Map" and is_map_ty(expected_ret))
		) {
			return cx.hir.add_node(HK_MAP_NEW, expected_ret, HIR_NONE, 0, span)
		}

		for var_name in (if name == "Map" { ["T", "U"] } else { ["T"] }) {
			cx.report(
				span.clone(),
				"MS3080",
				f"cannot infer constructor type argument {var_name}; write the type arguments, e.g. Box[Int](...), or annotate the binding",
			)
		}
		return cx.hir.add_node(HK_LOCAL_GET, TY_ERROR, 0, 0, span)
	}

	if (
		argc == 1 and name == "Set" and cx.local_read(name) == null
		and cx.fn_id(name) == null and cx.struct_id(name) == null
		and ast.tag(ast.extra[ex + 1]) != NK_NAMED_ARG
	) {
		elem := if is_set_ty(expected_ret) {
			set_elem(cx, expected_ret)
		} else {
			TY_ERROR
		}
		return set_from_list(cx, ast, ast.extra[ex + 1], elem, span)
	}

	if name == "some" and cx.local_read("some") == null and cx.fn_id("some") == null {
		for ai in 0..argc {
			void check_expr(cx, ast, argument_value(ast, ast.extra[ex + 1 + ai]))
		}
		cx.report(
			span.clone(),
			"MS3000",
			"there is no some(...); a plain value converts where a T? is expected, so pass it directly, or annotate the binding, e.g. x Int? := 5",
		)
		return cx.hir.add_node(HK_LOCAL_GET, TY_ERROR, 0, 0, span)
	}

	if name == "ok" and cx.local_read("ok") == null and cx.fn_id("ok") == null {
		return check_ok_builtin(cx, ast, ex, argc, expected_ret, span)
	}
	if (
		name == "error" and cx.local_read("error") == null and cx.fn_id("error") == null
	) {
		return check_error_builtin(cx, ast, ex, argc, expected_ret, span)
	}
	if name == "BytesBuilder" {
		return cx.hir.add_node(HK_LIST_NEW, TY_BYTES_BUILDER, 0, 0, span)
	}

	if name == "Bytes" and cx.resolve_type("Bytes") != TY_ERROR {
		if argc == 0 {
			return cx.hir.add_node(HK_LIST_NEW, TY_BYTES, 0, 0, span)
		}

		if argc >= 1 {
			raw0 := ast.extra[ex + 1]
			val0 := argument_value(ast, raw0)
			arg0 := check_expr_expected(cx, ast, val0, cx.intern_list_ty(TY_UINT8))
			aty := cx.hir.ty(arg0)

			for k in 1..argc {
				void check_expr(cx, ast, argument_value(ast, ast.extra[ex + 1 + k]))
				report_extra_argument(cx, ast, ast.extra[ex + 1 + k])
			}

			if not bytes_argument_ok(cx, aty) {
				note := if aty == TY_STRING {
					"; to encode a String as UTF-8 bytes, call `.to_bytes()`"
				} else {
					""
				}
				cx.report(
					ast.span(raw0).clone(),
					"MS3001",
					f"expected List[UInt8] or List[Int], found {type_show(cx.hir, aty)} (in argument of Bytes){note}",
				)
				return cx.hir.add_node(HK_LIST_NEW, TY_BYTES, 0, 0, span)
			}

			if arg0 == HIR_NONE or aty == TY_ERROR {
				return cx.hir.add_node(HK_LIST_NEW, TY_BYTES, 0, 0, span)
			}

			coerced := coerce_expr(cx, arg0, TY_BYTES, span.clone())

			if cx.hir.ty(coerced) == TY_BYTES {
				ctag := cx.hir.tag(coerced)
				if ctag == HK_LIST_LIT or ctag == HK_LIST_NEW {
					return coerced
				}

				return cx.hir.add_node(HK_LIST_CLONE, TY_BYTES, coerced, 0, span)
			}

			return cx.hir.add_node(HK_LIST_CLONE, TY_BYTES, arg0, 0, span)
		}
	}

	if name == "ok_or" and argc == 2 {
		opt_h := check_expr(cx, ast, argument_value(ast, ast.extra[ex + 1]))
		err_h := check_expr(cx, ast, argument_value(ast, ast.extra[ex + 2]))
		opt_ty := cx.hir.ty(opt_h)
		inner := if is_nullable_ty(opt_ty) { nullable_inner(opt_ty) } else { opt_ty }
		err_c := if is_result_ty(expected_ret) {
			coerce_expr(cx, err_h, cx.result_err(expected_ret), span.clone())
		} else {
			err_h
		}
		res_ty := cx.intern_result_ty(inner, cx.hir.ty(err_c))
		return cx.hir.add_node(HK_OK_OR, res_ty, opt_h, err_c, span)
	}

	sub_self := if name == "Self" {
		cx.type_subst.get("Self")
	} else {
		null
	}
	s_id := if cx.struct_id(name) != null {
		cx.struct_id(name)
	} else if sub_self != null and is_struct_ty(sub_self) {
		(sub_self or 0) - TY_STRUCT_BASE
	} else if name == "Error" {
		cx.error_ty() - TY_STRUCT_BASE
	} else {
		null
	}

	if s_id != null {
		var target_sid = s_id
		var exp_s = expected_ret
		if is_result_ty(exp_s) {
			exp_s = cx.result_ok(exp_s)
		}
		if is_nullable_ty(exp_s) { exp_s = nullable_inner(exp_s) }

		if is_struct_ty(exp_s) {
			exp_idx := struct_idx(exp_s)
			if (
				exp_idx >= 0 and exp_idx < cx.hir.structs.length().to_int_wrapping()
				and cx.hir.structs[exp_idx].generic_base == s_id
			) {
				target_sid = exp_idx.to_uint32() or 0
			}
		}

		var prechecked = Map[Int, UInt32]()
		if target_sid == s_id {
			target_sid = infer_generic_struct(
				cx, s_id, ast, ex, prechecked, span.clone()
			)
		}

		st := cx.hir.structs[target_sid.to_int()].clone()

		if st.is_iface {
			// The abstract `Self` of a type-set method: each member's copy of the
			// method is checked with the member itself, which can be constructed.
			set_bound := cx.bounded_var_declared_bounds.get(TY_STRUCT_BASE + target_sid)
			if set_bound != null and cx.type_sets.contains(set_bound[0]) {
				return cx.hir.add_node(HK_NULL, TY_ERROR, 0, 0, span)
			}

			return interface_construction(
				cx, type_show(cx.hir, TY_STRUCT_BASE + target_sid), span
			)
		}

		if st.is_foreign {
			report_c_construct(cx, name, span.clone())
			return cx.hir.add_node(HK_NULL, TY_ERROR, 0, 0, span)
		}

		var s_mod = -1
		if s_id.to_int() < cx.struct_mod_ids.length().to_int_wrapping() {
			s_mod = cx.struct_mod_ids[s_id.to_int()]
		}

		var s_decl = AST_NONE
		if s_id.to_int() < cx.struct_decl_nodes.length().to_int_wrapping() {
			s_decl = cx.struct_decl_nodes[s_id.to_int()]
		}

		if st.is_c_union {
			if argc > 1 {
				cx.report(
					span.clone(),
					"MS3000",
					f"extern union {name} constructor takes at most one field; pass 0 arguments or one named field",
				)
			} else if argc == 1 and ast.tag(ast.extra[ex + 1]) != NK_NAMED_ARG {
				cx.report(
					ast.span(ast.extra[ex + 1]).clone(),
					"MS3000",
					f"extern union {name} constructor requires a named field, e.g. {name}(field: value)",
				)
			}
		}

		res := resolve_call_args(
			cx, ast, ex, st.field_names, st.field_types, [], st.field_defaults, 0, name,
			span.clone(), s_mod, s_decl, true, prechecked,
			c_struct_ctor: st.is_c_struct, c_union_ctor: st.is_c_union
		)
		args := res.args
		hir_ex := cx.hir.push_extra(args.length().to_uint32() or 0)

		for a in args {
			if (
				a != HIR_NONE and cx.hir.tag(a) == HK_LOCAL_GET
				and cx.needs_close(cx.hir.ty(a))
			) {
				cx.moved_locals[cx.hir.lhs(a)] = true
			}
			void cx.hir.push_extra(a)
		}

		void cx.opaque_denied(
			span.clone(), TY_STRUCT_BASE + target_sid, "it cannot be constructed here"
		)

		init_h := cx.hir.add_node(
			HK_STRUCT_INIT, TY_STRUCT_BASE + target_sid, target_sid, hir_ex,
			span.clone()
		)
		return wrap_arg_pre(cx, init_h, res.pre, span)
	}

	has_named_arg := (0..argc).any(
		ai => ast.tag(ast.extra[ex + 1 + ai]) == NK_NAMED_ARG
	)
	local_fn := cx.local_read(name)
	known := if local_fn != null and not has_named_arg {
		cx.known_callees.get(f"{cx.current_fn}#{local_fn or 0}")
	} else {
		null
	}
	local_fn_ty := if local_fn != null {
		cx.narrowed.get(name) or cx.local_types[(local_fn or 0).to_int()]
	} else {
		TY_ERROR
	}

	if (
		local_fn != null and known == null and is_fn_ty(c_fn_signature(cx, local_fn_ty))
	) {
		raw_lty := cx.local_types[local_fn.to_int()]
		var callee_h = cx.hir.add_node(HK_LOCAL_GET, raw_lty, local_fn, 0, span.clone())
		if is_nullable_ty(raw_lty) and local_fn_ty != raw_lty {
			callee_h = cx.hir.add_node(
				HK_NULLABLE_UNWRAP, local_fn_ty, callee_h, 0, span.clone()
			)
		}

		cfid := cx.closure_funcs.get(f"{cx.current_fn}#{local_fn}")

		if cfid != null and cfid.to_int() < cx.hir.funcs.length().to_int_wrapping() {
			fn_info := cx.hir.funcs[cfid.to_int()].clone()
			f_mod := if cfid.to_int() < cx.body_mod_ids.length().to_int_wrapping() {
				cx.body_mod_ids[cfid.to_int()]
			} else {
				-1
			}
			f_decl := if cfid.to_int() < cx.fn_decl_nodes.length().to_int_wrapping() {
				cx.fn_decl_nodes[cfid.to_int()]
			} else {
				AST_NONE
			}
			has_defs := (
				f_decl != AST_NONE
				or fn_info.param_defaults.any(d => d != HIR_NONE)
				or (
					fn_info.param_names.length() >= 2
					and not fn_info.param_names[1].starts_with("__p")
				)
			)

			if (
				has_defs and fn_info.param_names.length() >= 1
				and fn_info.param_names[0] == "__env"
			) {
				saved_bm_locals := cx.locals.clone()
				bself := cx.bound_self_local.get(cfid)
				if bself != null { cx.locals["self"] = bself }

				res := resolve_call_args(
					cx, ast, ex, fn_info.param_names, fn_info.param_types,
					fn_info.param_is_var, fn_info.param_defaults, 1, name, span.clone(),
					f_mod, f_decl, false
				)
				cx.locals = saved_bm_locals

				resolved := res.args
				hir_ex := cx.hir.push_extra(resolved.length().to_uint32() or 0)
				for a in resolved {
					void cx.hir.push_extra(a)
				}

				icall := cx.hir.add_node(
					HK_INDIRECT_CALL, fn_info.ret_type, callee_h, hir_ex, span.clone()
				)
				return wrap_arg_pre(cx, icall, res.pre, span, res.try_defs)
			}
		}

		return emit_indirect_call(
			cx, ast, callee_h, ex, name,
			cx.lenient_calls.contains(f"{cx.current_fn}#{local_fn}"), span
		)
	}

	// A local whose type failed to check was reported where it was bound: calling it
	// adds nothing, but its arguments are still checked.
	if local_fn != null and cx.local_types[local_fn.to_int()] == TY_ERROR {
		for ai in 0..ast.extra[ex].to_int() {
			raw_a := ast.extra[ex + 1 + ai]
			val_a := if ast.tag(raw_a) == NK_NAMED_ARG {
				ast.rhs(raw_a)
			} else {
				raw_a
			}

			if ast.tag(val_a) == NK_LAMBDA {
				check_lambda_type_unknowns(cx, ast, val_a)
			} else {
				void check_expr(cx, ast, val_a)
			}
		}

		return cx.hir.add_node(HK_NULL, TY_ERROR, 0, 0, span)
	}

	if local_fn != null and known == null and cx.fn_id(name) == null {
		lty := cx.local_types[local_fn.to_int()]

		if lty != TY_ANY and not cx.has_error_ty(lty) {
			cx.report(
				span.clone(),
				"MS3000",
				f"{name} is not a function (it has type {type_show(cx.hir, lty)}); only functions and methods can be called, so remove the (...) or call a function instead",
			)

			for ai in 0..ast.extra[ex].to_int() {
				raw_a := ast.extra[ex + 1 + ai]
				val_a := if ast.tag(raw_a) == NK_NAMED_ARG {
					ast.rhs(raw_a)
				} else {
					raw_a
				}
				void check_expr(cx, ast, val_a)
			}

			return cx.hir.add_node(HK_NULL, TY_ERROR, 0, 0, span)
		}
	}

	found := if known != null { known } else { cx.fn_id(name) }

	if found == null {
		var owners = 0
		for e in cx.scopes[cx.scope_mod].enums.entries() {
			if find_enum_case(cx.hir.enums[e.value.to_int()], name) >= 0 { owners += 1 }
		}

		if owners > 1 {
			report_ambiguous_case(cx, span.clone(), name)
			return cx.hir.add_node(HK_ENUM_INIT, TY_ERROR, 0, 0, span)
		}

		for e in cx.scopes[cx.scope_mod].enums.entries() {
			eid := e.value
			en := cx.hir.enums[eid.to_int()].clone()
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
					var ah = check_expr(cx, ast, val_a)
					if ai < ftys.length().to_int_wrapping() {
						ah = coerce_expr(cx, ah, ftys[ai], span.clone())
					}
					args.append(ah)
				}

				hir_ex := cx.hir.push_extra(cidx.to_uint32() or 0)
				void cx.hir.push_extra(args.length().to_uint32() or 0)
				for a in args { void cx.hir.push_extra(a) }
				return cx.hir.add_node(
					HK_ENUM_INIT, TY_ENUM_BASE + eid, eid, hir_ex, span
				)
			}
		}

		if (
			cx.scopes[cx.scope_mod].consts.contains(name)
			or cx.scopes[cx.scope_mod].const_exprs.contains(name)
		) {
			for ai in 0..argc {
				raw_a := ast.extra[ex + 1 + ai]
				val_a := if ast.tag(raw_a) == NK_NAMED_ARG {
					ast.rhs(raw_a)
				} else {
					raw_a
				}
				void check_expr(cx, ast, val_a)
			}

			cx.report(
				span.clone(),
				"MS3000",
				f"{name} is a constant, not a function; remove the parentheses and write {name}",
			)
			return cx.hir.add_node(HK_LOCAL_GET, TY_ERROR, 0, 0, span)
		}

		if is_intrinsic_name(name) {
			var redeclared = false

			if (
				cx.scope_mod >= 0
				and cx.scope_mod < cx.mod_asts.length().to_int_wrapping()
			) {
				mast := cx.mod_asts[cx.scope_mod]

				for d in mast.decls {
					dtag := mast.tag(d)

					if (
						(dtag == NK_TYPE_DECL or dtag == NK_INTERFACE_DECL)
						and mast.strings.get(mast.lhs(d)) == name
					) {
						redeclared = true
						break
					}
				}
			}

			if not redeclared {
				extra := if name == "Int" {
					"; parse text with text.parse_int() (Int?); Float has truncate_to_int()"
				} else if name == "String" {
					"; make text with interpolation f\"{value}\" or value.to_string()"
				} else {
					""
				}
				cx.report(
					span.clone(),
					"MS3000",
					f"this type has no source constructor: {name} is built in; write a literal or call a standard function that returns it{extra}",
				)
			}

			return cx.hir.add_node(HK_LOCAL_GET, TY_ERROR, 0, 0, span)
		}

		// An unknown name is no call: control returns from it as far as the checker can
		// tell, where a call it could not type may never return.
		report_unknown_binding(cx, span.clone(), name)

		// A function literal among the arguments still has its written types looked up.
		for k in 0..ast.extra[ex].to_int() {
			arg := ast.extra[ex + 1 + k]
			value := if ast.tag(arg) == NK_NAMED_ARG {
				ast.rhs(arg)
			} else {
				arg
			}
			if ast.tag(value) == NK_LAMBDA {
				check_lambda_type_unknowns(cx, ast, value)
			}
		}

		return cx.hir.add_node(HK_LOCAL_GET, TY_ERROR, 0, 0, span)
	}

	fn_base := infer_generic_fn_call(
		cx, found, ast, ex, expected_ret, null, span.clone()
	)
	if fn_base == null {
		return cx.hir.add_node(HK_NULL, TY_ERROR, 0, 0, span)
	}

	fn_id := variadic_instance(cx, fn_base, ast, ex)
	cx.pending_funcs.append(fn_id)

	fn_info := cx.hir.funcs[fn_id.to_int()].clone()
	f_mod := if found.to_int() < cx.body_mod_ids.length().to_int_wrapping() {
		cx.body_mod_ids[found.to_int()]
	} else {
		-1
	}
	f_decl := if found.to_int() < cx.fn_decl_nodes.length().to_int_wrapping() {
		cx.fn_decl_nodes[found.to_int()]
	} else {
		AST_NONE
	}
	ret_escapes := (
		is_struct_ty(fn_info.ret_type)
		and declared_name(
			cx.hir.structs[struct_idx(fn_info.ret_type)].name
		).starts_with("Promise")
	)
	res := resolve_call_args(
		cx, ast, ex, fn_info.param_names, fn_info.param_types, fn_info.param_is_var,
		fn_info.param_defaults, 0, name, span.clone(), f_mod, f_decl, false,
		param_modes: fn_info.param_modes, ret_escapes: ret_escapes,
		is_extern_c: fn_info.is_extern and fn_info.c_op == C_OP_NONE
	)
	args := res.args
	if fn_info.c_op != C_OP_NONE {
		check_c_fn_call(cx, fn_info.c_op, node, fn_info.c_type_arg, args, span.clone())
	}

	hir_ex := cx.hir.push_extra(args.length().to_uint32() or 0)
	for a in args {
		void cx.hir.push_extra(a)
	}
	cx.note_status_call(fn_id)

	call_h := cx.hir.add_node(HK_CALL, fn_info.ret_type, fn_id, hir_ex, span.clone())
	return wrap_arg_pre(cx, call_h, res.pre, span, res.try_defs)
}

fn emit_bytes_index(var cx &Checker, target, idx UInt32, span Span) UInt32 {
	tag_n := cx.hir.tags.length()
	b_id := cx.declare_temp(f"__bi_b_{tag_n}", TY_BYTES, false)
	i_id := cx.declare_temp(f"__bi_i_{tag_n}", TY_INT, false)
	l_id := cx.declare_temp(f"__bi_l_{tag_n}", TY_INT, false)
	d_b := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, b_id, target, span.clone())
	d_i := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, i_id, idx, span.clone())
	g_b0 := cx.hir.add_node(HK_LOCAL_GET, TY_BYTES, b_id, 0, span.clone())
	ln := cx.hir.add_node(HK_LIST_LEN, TY_INT, g_b0, 0, span.clone())
	d_l := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, l_id, ln, span.clone())
	g_i0 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, i_id, 0, span.clone())
	z0 := cx.emit_int_lit(TY_INT, 0, span.clone())
	is_neg := cx.hir.add_node(HK_CMP_LT, TY_BOOL, g_i0, z0, span.clone())
	g_i1 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, i_id, 0, span.clone())
	g_l0 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, l_id, 0, span.clone())
	shifted := cx.hir.add_node(HK_ADD_CHECKED, TY_INT, g_i1, g_l0, span.clone())
	z1 := cx.emit_int_lit(TY_INT, 0, span.clone())
	in_range := cx.hir.add_node(HK_CMP_GE, TY_BOOL, shifted, z1, span.clone())
	use_shifted := cx.hir.add_node(HK_AND, TY_BOOL, is_neg, in_range, span.clone())
	g_i2 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, i_id, 0, span.clone())
	g_l1 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, l_id, 0, span.clone())
	shifted2 := cx.hir.add_node(HK_ADD_CHECKED, TY_INT, g_i2, g_l1, span.clone())
	g_i3 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, i_id, 0, span.clone())
	iex := cx.hir.push_extra(shifted2)
	void cx.hir.push_extra(g_i3)

	adj := cx.hir.add_node(HK_IF, TY_INT, use_shifted, iex, span.clone())
	g_b1 := cx.hir.add_node(HK_LOCAL_GET, TY_BYTES, b_id, 0, span.clone())
	got := cx.hir.add_node(HK_LIST_GET, TY_UINT8, g_b1, adj, span.clone())
	return cx.emit_block_expr(TY_UINT8, [d_b, d_i, d_l, got], span)
}

// `a[i][j] = v` where `a[i]` is itself a fixed array of a C struct: the row has no
// address of its own, so copy it out, set the element, and store the row back. The
// outer index is evaluated once.
fn assign_nested_c_array(
	var cx &Checker, ast &Ast, target, raw_rhs UInt32, span Span
) UInt32 {
	row_ast := ast.lhs(target)
	outer_ptr := check_lvalue_ptr(cx, ast, ast.lhs(row_ast), span.clone())
	if outer_ptr == HIR_NONE { return HIR_NONE }

	outer_ty := cx.hir.ty(outer_ptr)
	if not is_c_array(cx, outer_ty) { return HIR_NONE }

	row_ty := cx.hir.structs[struct_idx(outer_ty)].c_array_elem
	if not is_c_array(cx, row_ty) { return HIR_NONE }

	elem_ty := cx.hir.structs[struct_idx(row_ty)].c_array_elem
	tag_n := cx.hir.tags.length()
	row_idx_h := check_expr(cx, ast, ast.rhs(row_ast))
	row_idx_id := cx.declare_compiler(f"__nca_i_{tag_n}", cx.hir.ty(row_idx_h), false)
	d_idx := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, row_idx_id, row_idx_h, span.clone())
	g_idx_read := cx.hir.add_node(
		HK_LOCAL_GET, cx.hir.ty(row_idx_h), row_idx_id, 0, span.clone()
	)
	read_at := checked_index(cx, ast, ast.rhs(row_ast), g_idx_read)
	outer_val := check_expr(cx, ast, ast.lhs(row_ast))
	row_val := cx.hir.add_node(HK_LIST_GET, row_ty, outer_val, read_at, span.clone())
	row_id := cx.declare_compiler(f"__nca_r_{tag_n}", row_ty, true)
	d_row := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, row_id, row_val, span.clone())
	row_addr := cx.hir.add_node(HK_LOCAL_ADDR, row_ty, row_id, 0, span.clone())
	col_h := check_expr(cx, ast, ast.rhs(target))
	rhs := coerce_expr(cx, raw_rhs, elem_ty, span.clone())
	set_ex := cx.hir.push_extra(col_h)
	void cx.hir.push_extra(rhs)

	set_col := cx.hir.add_node(HK_LIST_SET, TY_VOID, row_addr, set_ex, span.clone())
	g_idx_write := cx.hir.add_node(
		HK_LOCAL_GET, cx.hir.ty(row_idx_h), row_idx_id, 0, span.clone()
	)
	g_row := cx.hir.add_node(HK_LOCAL_GET, row_ty, row_id, 0, span.clone())
	back_ex := cx.hir.push_extra(g_idx_write)
	void cx.hir.push_extra(g_row)

	set_row := cx.hir.add_node(HK_LIST_SET, TY_VOID, outer_ptr, back_ex, span.clone())
	return cx.emit_block_expr(TY_VOID, [d_idx, d_row, set_col, set_row], span)
}

fn check_index_value(
	var cx &Checker, ast &Ast, lhs_ast, rhs_ast, target, idx UInt32, span Span
) UInt32 {
	tty := cx.hir.ty(target)

	if is_c_array(cx, tty) {
		at := checked_index(cx, ast, rhs_ast, idx)
		elem := cx.hir.structs[struct_idx(tty)].c_array_elem
		return cx.hir.add_node(HK_LIST_GET, elem, target, at, span)
	}

	if is_list_ty(tty) {
		at := checked_index(cx, ast, rhs_ast, idx)

		if ast.tag(lhs_ast) == NK_LIST_LIT {
			cval := eval_const_int(ast, rhs_ast)

			if cval != null {
				len := ast.rhs(lhs_ast).to_int()
				if cval >= len or cval < -len {
					cx.report(
						span.clone(),
						"MS3070",
						f"index {cval} is outside this list literal of {len} element(s) and always faults",
					)
				}
			}
		}

		return cx.hir.add_node(HK_LIST_GET, cx.list_elem(tty), target, at, span)
	}

	if tty == TY_BYTES {
		at := checked_index(cx, ast, rhs_ast, idx)
		return emit_bytes_index(cx, target, at, span)
	}

	if is_map_ty(tty) {
		return emit_map_index(cx, target, tty, idx, span)
	}

	if tty != TY_ERROR and not cx.has_error_ty(tty) {
		msg := if tty == TY_STRING {
			"indexing a String by integer is not supported; use for c in s.chars(), s.scalar_at(offset, default) at a byte offset, or s.slice(start, end)"
		} else {
			"indexing requires List[T], Map[K, V] or Bytes; use the receiver's lookup method for other types"
		}
		cx.report(span.clone(), "MS3000", msg)
	}

	return cx.hir.add_node(HK_NULL, TY_ERROR, 0, 0, span)
}

fn emit_map_index(var cx &Checker, target, tty, idx UInt32, span Span) UInt32 {
	kt := cx.map_key(tty)
	vt := cx.map_val(tty)
	kh := coerce_expr(cx, idx, kt, span.clone())
	tag_n := cx.hir.tags.length()
	m_id := cx.declare_temp(f"__mi_m_{tag_n}", tty, false)
	k_id := cx.declare_temp(f"__mi_k_{tag_n}", kt, false)
	d_m := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, m_id, target, span.clone())
	d_k := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, k_id, kh, span.clone())
	g_m0 := cx.hir.add_node(HK_LOCAL_GET, tty, m_id, 0, span.clone())
	g_k0 := cx.hir.add_node(HK_LOCAL_GET, kt, k_id, 0, span.clone())
	has_k := cx.hir.add_node(HK_MAP_CONTAINS, TY_BOOL, g_m0, g_k0, span.clone())
	miss := cx.hir.add_node(HK_NOT, TY_BOOL, has_k, 0, span.clone())
	g_k1 := cx.hir.add_node(HK_LOCAL_GET, kt, k_id, 0, span.clone())
	k_str := if kt == TY_STRING {
		cx.extern_runtime_call(
			"msrt_string_quote", [TY_STRING], TY_STRING, [g_k1], span.clone()
		)
	} else {
		emit_to_string(cx, g_k1, kt, span.clone())
	}
	pref := cx.emit_str_lit("map key not found: ", span.clone())
	msg := cx.hir.add_node(HK_STR_CONCAT, TY_STRING, pref, k_str, span.clone())
	panic_h := cx.panic_call(msg, span.clone())
	iex := cx.hir.push_extra(panic_h)
	void cx.hir.push_extra(HIR_NONE)

	chk := cx.hir.add_node(HK_IF, TY_VOID, miss, iex, span.clone())
	g_m1 := cx.hir.add_node(HK_LOCAL_GET, tty, m_id, 0, span.clone())
	g_k2 := cx.hir.add_node(HK_LOCAL_GET, kt, k_id, 0, span.clone())
	got := cx.hir.add_node(HK_MAP_GET, make_nullable_ty(vt), g_m1, g_k2, span.clone())
	unw := if is_nullable_ty(vt) {
		got
	} else {
		cx.hir.add_node(HK_NULLABLE_UNWRAP, vt, got, 0, span.clone())
	}
	return cx.emit_block_expr(vt, [d_m, d_k, chk, unw], span)
}

// Whether `name` starts with a lowercase letter.
fn starts_lowercase(name &String) Bool {
	if name.is_empty() { return false }

	b := name.view_bytes().get(0)
	return b >= 97 and b <= 122
}

// The name an arm pattern writes: a bare name, a call of one, or a qualified one.
fn optional_arm_name(ast &Ast, pat UInt32) String {
	tag := ast.tag(pat)
	if tag == NK_IDENT {
		return ast.strings.get(ast.lhs(pat)).clone()
	}
	if tag == NK_MEMBER {
		return ast.strings.get(ast.rhs(pat)).clone()
	}
	if tag == NK_CALL_EXPR and ast.tag(ast.lhs(pat)) == NK_IDENT {
		return ast.strings.get(ast.lhs(ast.lhs(pat))).clone()
	}

	return ""
}

// Whether `name` starts with an uppercase letter.
fn starts_uppercase(name &String) Bool {
	if name.is_empty() { return false }

	b := name.view_bytes().get(0)
	return b >= 65 and b <= 90
}

// What follows the column in an interpolation's error: where the braces came from.
INTERPOLATION_ADVICE String := "starts an interpolation in f\"...\" text; write \\{ and \\} for literal braces, or drop the f)"

// Where an expression is written: a postfix chain
// starts at its leftmost operand, as its own span is that of its last token.
fn written_start(ast &Ast, expr UInt32) UInt32 {
	var at = expr

	while true {
		tag := ast.tag(at)
		if (
			tag != NK_CALL_EXPR and tag != NK_MEMBER and tag != NK_INDEX
			and tag != NK_TRY
		) {
			break
		}

		at = ast.lhs(at)
	}

	return ast.span(at).start
}

// The fix for `x.ok_or(cause)` on a nullable, which is `ok_or(x, cause)`: the written
// receiver and argument texts are moved, so a receiver of any shape stays as written.
fn attach_ok_or_fix(
	var cx &Checker, file, recv_start, name_start, call_end UInt32
) Void {
	if file.to_int() >= cx.sources.length().to_int_wrapping() { return }

	source := cx.sources[file.to_int()].clone()
	open := name_start.to_int() + "ok_or".length().to_int_wrapping()
	end := call_end.to_int()
	if (
		recv_start >= name_start or end > source.length().to_int_wrapping()
		or end <= open + 1
	) {
		return
	}
	if source.slice(open.to_uint64_wrapping(), (open + 1).to_uint64_wrapping()) != "(" {
		return
	}
	if source.slice((end - 1).to_uint64_wrapping(), end.to_uint64_wrapping()) != ")" {
		return
	}

	receiver := source.slice(
		recv_start.to_int().to_uint64_wrapping(),
		(name_start.to_int() - 1).to_uint64_wrapping()
	)
	cause := source.slice(
		(open + 1).to_uint64_wrapping(), (end - 1).to_uint64_wrapping()
	)
	last := cx.hir.diags.length().to_int_wrapping() - 1
	if last < 0 { return }

	cx.hir.diags[last].has_fix = true
	cx.hir.diags[last].fix_span = Span(file, recv_start, call_end)
	cx.hir.diags[last].fix_replacement = f"ok_or({receiver}, {cause})"
}

// The column of the byte at `offset` in file `file`, counted as the lexer does: a tab
// in the indentation is four columns.
fn column_at(cx &Checker, file, offset UInt32) Int {
	if file.to_int() >= cx.sources.length().to_int_wrapping() { return 1 }

	bytes := cx.sources[file.to_int()].view_bytes()
	var at = offset.to_int()
	if at > bytes.length().to_int_wrapping() { at = bytes.length().to_int_wrapping() }

	var line_start = at
	while line_start > 0 and bytes.get((line_start - 1).to_uint64_wrapping()) != 10 {
		line_start -= 1
	}

	var col = 1
	var indent = true

	for k in line_start..at {
		b := bytes.get(k.to_uint64_wrapping())

		if b == 9 and indent {
			col += 4
		} else {
			col += 1
			if b != 32 and b != 9 { indent = false }
		}
	}

	return col
}

// Synthesizes concrete wrapper functions (`__iface_bi_<cty>_<isid>_<mi>`) for built-in
// methods called through interface vtables (e.g. `List[Int]` boxed into an interface
// requiring `sorted`, `take`, `reversed`, `clone`, etc.).
export fn synthesize_pending_iface_boxes(var cx &Checker) Void {
	var pos = 0

	while pos + 1 < cx.pending_iface_boxes.length().to_int_wrapping() {
		ety := cx.pending_iface_boxes[pos]
		isid := cx.pending_iface_boxes[pos + 1]
		pos += 2
		if isid.to_int() >= cx.hir.structs.length().to_int_wrapping() { continue }

		tname := f"__itext_{ety}"

		if cx.fn_id(tname) == null {
			saved_locals := cx.locals
			saved_lnames := cx.local_names
			saved_lsites := cx.local_sites
			saved_ldepths := cx.local_depths
			saved_ltypes := cx.local_types
			saved_lmut := cx.local_mut
			saved_ltemp := cx.local_temp
			saved_lptr := cx.local_is_ptr
			saved_narrowed := cx.narrowed
			saved_scope_locals := cx.scope_locals
			saved_moved := cx.moved_locals
			saved_ret := cx.current_ret
			saved_purity := cx.current_purity
			saved_loop := cx.loop_depth
			cx.locals = Map[String, UInt32]()
			cx.local_names = []
			cx.local_sites = []
			cx.local_depths = []
			cx.local_types = []
			cx.local_mut = []
			cx.local_temp = []
			cx.local_is_ptr = []
			cx.narrowed = Map[String, UInt32]()
			cx.scope_locals = []
			cx.moved_locals = Map[UInt32, Bool]()
			cx.current_ret = TY_STRING
			cx.current_purity = PURITY_TOTAL
			cx.loop_depth = 0
			void cx.declare_local("__self", ety, true)

			sp0 := Span(0, 0, 0)
			self_g := cx.hir.add_node(HK_LOCAL_GET, ety, 0, 0, sp0.clone())
			str_h := if ety == TY_STRING {
				cx.hir.add_node(HK_STR_CLONE, TY_STRING, self_g, 0, sp0.clone())
			} else {
				emit_to_string(cx, self_g, ety, sp0.clone())
			}
			ret_h := cx.hir.add_node(HK_RETURN, TY_VOID, str_h, 0, sp0.clone())
			bex := cx.hir.push_extra(ret_h)
			blk_h := cx.hir.add_node(HK_BLOCK, TY_VOID, bex, 1, sp0.clone())
			tfid := cx.hir.funcs.length().to_uint32() or 0
			cx.body_nodes.append(AST_NONE)
			cx.body_mod_ids.append(0)
			cx.fn_decl_nodes.append(AST_NONE)
			cx.fn_substs.append(Map[String, UInt32]())
			cx.method_fns[tname.clone()] = tfid
			cx.hir.funcs.append(HirFunc(
				id: tfid, name: tname, exported: true, is_extern: false,
				purity: PURITY_TOTAL, param_names: ["__self"], param_types: [ety],
				ret_type: TY_STRING, local_names: cx.local_names.clone(),
				local_types: cx.local_types.clone(), local_mut: cx.local_mut.clone(),
				local_temp: cx.local_temp.clone(), body: blk_h, span: sp0,
				param_is_var: [true], param_modes: [0], param_defaults: [HIR_NONE],
				local_is_ptr: cx.local_is_ptr.clone()
			))
			cx.locals = saved_locals
			cx.local_names = saved_lnames
			cx.local_sites = saved_lsites
			cx.local_depths = saved_ldepths
			cx.local_types = saved_ltypes
			cx.local_mut = saved_lmut
			cx.local_temp = saved_ltemp
			cx.local_is_ptr = saved_lptr
			cx.narrowed = saved_narrowed
			cx.scope_locals = saved_scope_locals
			cx.moved_locals = saved_moved
			cx.current_ret = saved_ret
			cx.current_purity = saved_purity
			cx.loop_depth = saved_loop
		}

		imethods := cx.hir.structs[isid.to_int()].iface_methods.clone()

		for mi in 0..imethods.length().to_int_wrapping() {
			mfid := imethods[mi]
			if mfid.to_int() >= cx.hir.funcs.length().to_int_wrapping() { continue }

			mf := cx.hir.funcs[mfid.to_int()].clone()
			sep := (mf.name.last_index_of("__") or 18446744073709551615).to_int_wrapping()
			mname := if sep >= 0 {
				mf.name.slice((sep + 2).to_uint64_wrapping(), mf.name.length())
			} else {
				mf.name.clone()
			}

			if is_struct_ty(ety) {
				cs_name := cx.hir.structs[struct_idx(ety)].name
				if cx.fn_id(f"{cs_name}__{mname}") != null { continue }
			}

			wname := f"__iface_bi_{ety}_{isid}_{mi}"
			if cx.fn_id(wname) != null { continue }

			span := mf.span.clone()
			saved_locals := cx.locals
			saved_lnames := cx.local_names
			saved_lsites := cx.local_sites
			saved_ldepths := cx.local_depths
			saved_ltypes := cx.local_types
			saved_lmut := cx.local_mut
			saved_ltemp := cx.local_temp
			saved_lptr := cx.local_is_ptr
			saved_narrowed := cx.narrowed
			saved_scope_locals := cx.scope_locals
			saved_moved := cx.moved_locals
			saved_ret := cx.current_ret
			saved_purity := cx.current_purity
			saved_loop := cx.loop_depth
			cx.locals = Map[String, UInt32]()
			cx.local_names = []
			cx.local_sites = []
			cx.local_depths = []
			cx.local_types = []
			cx.local_mut = []
			cx.local_temp = []
			cx.local_is_ptr = []
			cx.narrowed = Map[String, UInt32]()
			cx.scope_locals = []
			cx.moved_locals = Map[UInt32, Bool]()
			cx.current_ret = mf.ret_type
			cx.current_purity = PURITY_TOTAL
			cx.loop_depth = 0

			self_is_var := not mf.param_is_var.is_empty() and mf.param_is_var[0]
			var wpnames = ["self"]
			var wptypes = [ety]
			var wpvars = [self_is_var]
			var wpmodes List[UInt32] = [0]
			var wpdefs = [HIR_NONE]
			void cx.declare_local("self", ety, self_is_var)

			var b_args = List[UInt32]()

			for pi in 1..mf.param_types.length().to_int_wrapping() {
				pt := if mf.param_types[pi] == TY_STRUCT_BASE + isid {
					ety
				} else {
					mf.param_types[pi]
				}
				pn := if pi < mf.param_names.length().to_int_wrapping() {
					mf.param_names[pi].clone()
				} else {
					f"__p{pi}"
				}
				pv := (
					pi < mf.param_is_var.length().to_int_wrapping()
					and mf.param_is_var[pi]
				)
				pm := if pi < mf.param_modes.length().to_int_wrapping() {
					mf.param_modes[pi]
				} else {
					0
				}
				wpnames.append(pn.clone())
				wptypes.append(pt)
				wpvars.append(pv)
				wpmodes.append(pm)
				wpdefs.append(HIR_NONE)

				pid := cx.declare_local(pn, pt, pv)
				b_args.append(cx.hir.add_node(HK_LOCAL_GET, pt, pid, 0, span.clone()))
			}

			self_v := cx.hir.add_node(HK_LOCAL_GET, ety, 0, 0, span.clone())
			self_ptr := if self_is_var {
				cx.hir.add_node(HK_LOCAL_ADDR, ety, 0, 0, span.clone())
			} else {
				HIR_NONE
			}
			var res_h = HIR_NONE

			if mname == "equals" and b_args.length() == 1 {
				res_h = emit_equal(cx, self_v, b_args[0], ety, span.clone())
			} else if mname == "hash" and b_args.is_empty() {
				res_h = emit_hash(cx, self_v, ety, span.clone())
			} else if mname == "to_string" and b_args.is_empty() {
				res_h = emit_to_string(cx, self_v, ety, span.clone())
			} else if ety == TY_STRING {
				res_h = emit_str_method(cx, self_v, mname, b_args, span.clone())
			} else if ety == TY_BYTES {
				res_h = emit_bytes_method(
					cx, self_v, self_ptr, mname, b_args, span.clone()
				)
			} else if is_int_type(ety) {
				res_h = emit_int_method(cx, self_v, ety, mname, b_args, span.clone())
			} else if is_float_type(ety) {
				res_h = emit_float_method(cx, self_v, ety, mname, b_args, span.clone())
			} else if is_list_ty(ety) {
				res_h = emit_list_method(
					cx, self_v, self_ptr, 0, ety, mname, b_args, span.clone()
				)
			} else if is_map_ty(ety) {
				res_h = emit_map_method(
					cx, self_v, self_ptr, ety, mname, b_args, span.clone()
				)
			} else if is_set_ty(ety) {
				res_h = emit_set_method(
					cx, self_v, self_ptr, ety, mname, b_args, span.clone()
				)
			} else if is_result_ty(ety) {
				res_h = emit_result_method(cx, self_v, ety, mname, b_args, span.clone())
			}

			if res_h != HIR_NONE {
				final_h := if mf.ret_type != TY_VOID {
					coerce_expr(cx, res_h, mf.ret_type, span.clone())
				} else {
					res_h
				}
				stmt_h := if mf.ret_type == TY_VOID {
					cx.hir.add_node(HK_EXPR_STMT, TY_VOID, final_h, 0, span.clone())
				} else {
					cx.hir.add_node(HK_RETURN, TY_VOID, final_h, 0, span.clone())
				}
				bex := cx.hir.push_extra(stmt_h)
				blk_h := cx.hir.add_node(HK_BLOCK, TY_VOID, bex, 1, span.clone())
				wfid := cx.hir.funcs.length().to_uint32() or 0
				cx.body_nodes.append(AST_NONE)
				cx.body_mod_ids.append(0)
				cx.fn_decl_nodes.append(AST_NONE)
				cx.fn_substs.append(Map[String, UInt32]())
				cx.method_fns[wname.clone()] = wfid
				cx.hir.funcs.append(HirFunc(
					id: wfid, name: wname, exported: false, is_extern: false,
					purity: PURITY_TOTAL, param_names: wpnames, param_types: wptypes,
					ret_type: mf.ret_type, local_names: cx.local_names.clone(),
					local_types: cx.local_types.clone(),
					local_mut: cx.local_mut.clone(), local_temp: cx.local_temp.clone(),
					body: blk_h, span: span, param_is_var: wpvars, param_modes: wpmodes,
					param_defaults: wpdefs, local_is_ptr: cx.local_is_ptr.clone()
				))
			}

			cx.locals = saved_locals
			cx.local_names = saved_lnames
			cx.local_sites = saved_lsites
			cx.local_depths = saved_ldepths
			cx.local_types = saved_ltypes
			cx.local_mut = saved_lmut
			cx.local_temp = saved_ltemp
			cx.local_is_ptr = saved_lptr
			cx.narrowed = saved_narrowed
			cx.scope_locals = saved_scope_locals
			cx.moved_locals = saved_moved
			cx.current_ret = saved_ret
			cx.current_purity = saved_purity
			cx.loop_depth = saved_loop
		}
	}

	cx.pending_iface_boxes = []
}
