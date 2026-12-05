// Built-in method emitters, structural equality, to_string, and binary operators.
import (
	satisfies from "./check_bounds.ms",
	emit_equal, is_word_ty from "./check_methods_eq.ms",
	report_logical_operands, report_operand_mismatch from "./check_operand_diag.ms",
	Checker from "./check_state.ms",
	coerce_expr from "./check_types.ms",
	HIR_NONE,
	HK_ADD_CHECKED,
	HK_AND,
	HK_CALL,
	HK_CMP_EQ,
	HK_CMP_GE,
	HK_CMP_GT,
	HK_CMP_LE,
	HK_CMP_LT,
	HK_CMP_NE,
	HK_DIV_CHECKED,
	HK_EXPR_STMT,
	HK_FLOAT_LIT,
	HK_IF,
	HK_INT_LIT,
	HK_IS_NOT_NULL,
	HK_LIST_APPEND,
	HK_LIST_LIT,
	HK_LOCAL_ADDR,
	HK_LOCAL_DEF,
	HK_LOCAL_GET,
	HK_LOCAL_SET,
	HK_MOD_CHECKED,
	HK_MUL_CHECKED,
	HK_NOT,
	HK_NULLABLE_OR,
	HK_OR,
	HK_STR_CONCAT,
	HK_STR_EQ,
	HK_SUB_CHECKED,
	HK_WHILE,
	PURITY_PARTIAL from "./hir.ms",
	declared_name, type_show from "./type_show.ms",
	TY_BOOL,
	TY_BYTES,
	TY_ERROR,
	TY_INT,
	TY_NEVER,
	TY_NULL,
	TY_STRING,
	TY_VOID,
	is_enum_ty,
	is_float_type,
	is_int_type,
	is_list_ty,
	is_map_ty,
	is_nullable_ty,
	is_result_ty,
	is_set_ty,
	is_struct_ty,
	nullable_inner,
	struct_idx from "./types.ms",
	BOP_ADD,
	BOP_AND,
	BOP_DIV,
	BOP_EQ,
	BOP_GE,
	BOP_GT,
	BOP_LE,
	BOP_LT,
	BOP_MOD,
	BOP_MUL,
	BOP_NE,
	BOP_OR,
	BOP_RANGE,
	BOP_SUB from "@syntax/ast.ms",
	Span from "@syntax/span.ms",
)

export fn builtin_param_names(rty UInt32, mname String) List[String] {
	if is_list_ty(rty) {
		if mname == "get_or" { return ["index", "default"] }
		if mname == "insert" or mname == "replace" or mname == "set" {
			return ["index", "value"]
		}
		if mname == "splice" { return ["start", "delete_count", "replacement"] }
		if mname == "swap" { return ["first", "second"] }
		if mname == "slice" or mname == "drain" { return ["start", "end"] }
		if mname == "fold" { return ["initial", "step"] }

		return []
	}

	if rty == TY_STRING {
		if mname == "normalize" { return ["form", "max_bytes"] }
		if mname == "count" { return ["part"] }
		if mname == "replace" or mname == "replace_first" { return ["old", "new"] }
		if mname == "slice" { return ["start", "end"] }
		if mname == "pad_start" or mname == "pad_end" { return ["width", "fill"] }
		if mname == "compare" { return ["other"] }

		return []
	}

	if rty == TY_BYTES {
		if mname == "get_or" { return ["index", "default"] }
		if mname == "slice" or mname == "view" or mname == "decode_utf8_range" {
			return ["start", "end"]
		}
		if mname == "with_value" { return ["index", "value"] }

		return []
	}

	if is_map_ty(rty) {
		if mname == "get_or" { return ["key", "default"] }
		if mname == "add" or mname == "add_default" {
			return ["key", "value"]
		}
		if mname == "update" { return ["key", "initial", "step"] }

		return []
	}

	if is_float_type(rty) {
		if mname == "to_fixed" or mname == "to_exponential" { return ["digits"] }
		if mname == "to_precision" { return ["precision"] }
		if mname == "compare" { return ["other"] }

		return []
	}

	if is_int_type(rty) {
		if mname == "compare" { return ["other"] }
		if mname == "to_string_radix" { return ["radix"] }

		return []
	}

	if is_result_ty(rty) {
		if mname == "get_or" { return ["default"] }
		return []
	}

	return []
}

export fn is_builtin_method(rty UInt32, mname String, argc Int) Bool {
	if rty == TY_STRING {
		if (
			mname == "length"
			or mname == "is_empty"
			or mname == "clone"
			or mname == "upper"
			or mname == "lower"
			or mname == "reverse"
			or mname == "scalar_length"
			or mname == "trim_start"
			or mname == "trim_end"
			or mname == "quote"
			or mname == "chars"
			or mname == "lines"
			or mname == "fields"
			or mname == "scalar_values"
			or mname == "view_bytes"
			or mname == "to_bytes"
			or mname == "as_bytes"
			or mname == "parse_int"
			or mname == "parse_float"
			or mname == "trim"
			or mname == "view"
		) {
			return true
		}
		if (
			(
				mname == "compare"
				or mname == "min"
				or mname == "max"
				or mname == "count"
				or mname == "repeat"
				or mname == "contains"
				or mname == "starts_with"
				or mname == "ends_with"
				or mname == "split"
				or mname == "last_index_of"
				or mname == "repeated"
				or mname == "index_of"
				or mname == "concat"
			)
			and argc == 1
		) {
			return true
		}
		if (
			(
				mname == "replace_first"
				or mname == "slice"
				or mname == "replace"
				or mname == "clamp"
			)
			and argc == 2
		) {
			return true
		}
		if (
			(
				mname == "normalize"
				or mname == "scalar_at"
				or mname == "pad_start"
				or mname == "pad_end"
				or mname == "cut_prefix"
				or mname == "cut_suffix"
			)
			and argc >= 1
		) {
			return true
		}

		return false
	}

	if rty == TY_BYTES {
		if (
			mname == "length"
			or mname == "is_empty"
			or mname == "decode_utf8"
			or mname == "into_string"
		) {
			return true
		}
		if (
			(
				mname == "build"
				or mname == "drain"
				or mname == "drain_string"
				or mname == "to_list"
				or mname == "values"
				or mname == "reversed"
				or mname == "clear"
			)
			and argc == 0
		) {
			return true
		}
		if (
			(
				mname == "get"
				or mname == "concat"
				or mname == "append"
				or mname == "append_bytes"
				or mname == "append_string"
				or mname == "contains"
				or mname == "starts_with"
				or mname == "ends_with"
				or mname == "index_of"
				or mname == "last_index_of"
				or mname == "split"
			)
			and argc == 1
		) {
			return true
		}
		if (
			(
				mname == "decode_utf8_range"
				or mname == "get_or"
				or mname == "view"
				or mname == "slice"
				or mname == "with_value"
				or mname == "set"
			)
			and argc == 2
		) {
			return true
		}
		if mname == "index_of_byte" and argc >= 1 { return true }

		return false
	}

	if is_list_ty(rty) {
		if (
			mname == "length"
			or mname == "is_empty"
			or mname == "to_string"
			or mname == "clone"
			or mname == "first"
			or mname == "last"
			or mname == "reversed"
			or mname == "reverse"
			or mname == "distinct"
			or mname == "clear"
			or mname == "pop"
			or mname == "sum"
			or mname == "min"
			or mname == "max"
			or mname == "clamp"
			or mname == "keys"
		) {
			return true
		}
		if (mname == "sorted" or mname == "sort") and (argc == 0 or argc == 1) {
			return true
		}
		if (
			(
				mname == "take"
				or mname == "drop"
				or mname == "concat"
				or mname == "contains"
				or mname == "index_of"
				or mname == "repeated"
				or mname == "join"
				or mname == "get"
				or mname == "append"
				or mname == "append_all"
				or mname == "extend"
				or mname == "remove"
				or mname == "prepend"
				or mname == "truncate"
				or mname == "any"
				or mname == "all"
				or mname == "count"
				or mname == "for_each"
				or mname == "find"
				or mname == "find_index"
				or mname == "flat_map"
				or mname == "sorted_by_key"
				or mname == "chunks"
				or mname == "windows"
			)
			and argc == 1
		) {
			return true
		}
		if (
			(
				mname == "set"
				or mname == "get_or"
				or mname == "insert"
				or mname == "replace"
				or mname == "swap"
				or mname == "slice"
				or mname == "drain"
				or mname == "fold"
			)
			and argc == 2
		) {
			return true
		}
		if mname == "splice" and argc == 3 { return true }

		return false
	}

	if is_map_ty(rty) {
		if (
			mname == "length"
			or mname == "is_empty"
			or mname == "clone"
			or mname == "keys"
			or mname == "values"
			or mname == "entries"
			or mname == "clear"
		) {
			return true
		}
		if (
			(
				mname == "get"
				or mname == "contains"
				or mname == "remove"
				or mname == "for_each"
				or mname == "all"
				or mname == "any"
			)
			and argc == 1
		) {
			return true
		}
		if (
			(mname == "get_or" or mname == "add" or mname == "add_default")
			and argc == 2
		) {
			return true
		}
		if mname == "update" and argc == 3 { return true }

		return false
	}

	if is_set_ty(rty) {
		if (
			mname == "length"
			or mname == "is_empty"
			or mname == "clone"
			or mname == "values"
			or mname == "clear"
		) {
			return true
		}
		if (
			(
				mname == "add"
				or mname == "contains"
				or mname == "remove"
				or mname == "union"
				or mname == "intersection"
				or mname == "difference"
				or mname == "symmetric_difference"
				or mname == "is_subset_of"
				or mname == "is_superset_of"
				or mname == "is_disjoint_from"
				or mname == "for_each"
				or mname == "map"
				or mname == "filter"
				or mname == "any"
				or mname == "all"
			)
			and argc == 1
		) {
			return true
		}

		return false
	}

	if is_int_type(rty) {
		if (
			mname == "to_int"
			or mname == "to_int64"
			or mname == "to_int8"
			or mname == "to_int16"
			or mname == "to_int32"
			or mname == "to_uint8"
			or mname == "to_uint16"
			or mname == "to_uint32"
			or mname == "to_uint64"
			or mname == "to_float"
			or mname == "to_float32"
			or mname == "to_decimal"
			or mname == "to_string"
			or mname == "to_hex"
			or mname == "to_binary"
			or mname == "abs"
			or mname == "sign"
		) {
			return true
		}
		if (
			(
				mname == "compare"
				or mname == "min"
				or mname == "max"
				or mname == "to_string_radix"
			)
			and argc == 1
		) {
			return true
		}
		if mname == "clamp" and argc == 2 { return true }

		return false
	}

	if is_float_type(rty) {
		if (
			mname == "to_string"
			or mname == "truncate_to_int"
			or mname == "to_int"
			or mname == "to_float"
			or mname == "to_float64"
			or mname == "to_float32"
			or mname == "abs"
			or mname == "sign"
			or mname == "is_nan"
			or mname == "is_finite"
			or mname == "is_infinite"
			or mname == "floor"
			or mname == "ceil"
			or mname == "round"
			or mname == "trunc"
			or mname == "sqrt"
		) {
			return true
		}
		if (
			(
				mname == "compare"
				or mname == "min"
				or mname == "max"
				or mname == "to_fixed"
				or mname == "to_precision"
				or mname == "to_exponential"
			)
			and argc == 1
		) {
			return true
		}
		if mname == "clamp" and argc == 2 { return true }

		return false
	}

	if rty == TY_BOOL and mname == "to_string" { return true }

	if is_result_ty(rty) {
		if (
			mname == "is_ok"
			or mname == "is_error"
			or mname == "get"
			or mname == "err"
			or mname == "to_optional"
		) {
			return true
		}
		if (
			(
				mname == "get_or"
				or mname == "get_or_else"
				or mname == "map"
				or mname == "map_error"
				or mname == "and_then"
				or mname == "or_else"
			)
			and argc == 1
		) {
			return true
		}

		return false
	}

	return false
}

export fn needs_lvalue_ptr(rty UInt32, mname String) Bool {
	if rty == TY_BYTES {
		return (
			mname == "append"
			or mname == "append_bytes"
			or mname == "append_string"
			or mname == "clear"
			or mname == "set"
			or mname == "drain"
			or mname == "drain_string"
		)
	}
	if is_list_ty(rty) {
		return (
			mname == "append"
			or mname == "append_all"
			or mname == "extend"
			or mname == "clear"
			or mname == "pop"
			or mname == "sort"
			or mname == "remove"
			or mname == "set"
			or mname == "reverse"
			or mname == "insert"
			or mname == "splice"
			or mname == "replace"
			or mname == "swap"
			or mname == "prepend"
			or mname == "drain"
			or mname == "truncate"
		)
	}
	if is_map_ty(rty) {
		return (
			mname == "add"
			or mname == "add_default"
			or mname == "clear"
			or mname == "remove"
			or mname == "update"
		)
	}
	if is_set_ty(rty) {
		return mname == "add" or mname == "remove" or mname == "clear"
	}

	return false
}

// `-value` on a word type: the runtime's `negate`, or `HIR_NONE` when the type has none.
export fn emit_word_negate(var cx Checker, operand, ty UInt32, move span Span) UInt32 {
	name := f"msstd_{declared_name(cx.hir.structs[struct_idx(ty)].name).lower()}_negate"
	if not has_native(cx, name) { return HIR_NONE }

	return cx.extern_runtime_call(name, [ty], ty, [operand], span)
}

// Whether the runtime has a native called `name`.
fn has_native(var cx Checker, name String) Bool => cx.has_native(name)

// `left op right` on a word type, as C lowers it: the runtime's `msstd_<type>_<word>`,
// or the word a type without it has instead. A comparison reads `compare` against
// zero. `/` and `%` are `quotient` and `modulo`, which fault on a zero divisor.
fn emit_word_op(var cx Checker, op, lhs, rhs, ty UInt32, move span Span) UInt32 {
	var word = ""
	var fallback = ""

	if op == BOP_ADD {
		word = "add"
	} else if op == BOP_SUB {
		word = "subtract"
	} else if op == BOP_MUL {
		word = "multiply"
	} else if op == BOP_DIV {
		word = "quotient"
		fallback = "divide"
	} else if op == BOP_MOD {
		word = "modulo"
		fallback = "remainder"
	} else if op == BOP_EQ or op == BOP_NE {
		word = "equal"
		fallback = "compare"
	} else {
		word = "compare"
	}

	prefix := f"msstd_{declared_name(cx.hir.structs[struct_idx(ty)].name).lower()}_"
	if not has_native(cx, f"{prefix}{word}") { word = fallback }
	if word.is_empty() or not has_native(cx, f"{prefix}{word}") { return HIR_NONE }

	arith := (
		op == BOP_ADD
		or op == BOP_SUB
		or op == BOP_MUL
		or op == BOP_DIV
		or op == BOP_MOD
	)
	rty := if arith {
		ty
	} else if word == "equal" {
		TY_BOOL
	} else {
		TY_INT
	}
	call := cx.extern_runtime_call(
		f"{prefix}{word}",
		[ty, ty],
		rty,
		[lhs, rhs],
		span.clone(),
	)
	if arith { return call }

	if word == "equal" {
		if op == BOP_EQ { return call }
		return cx.hir.add_node(HK_NOT, TY_BOOL, call, 0, span)
	}

	var hk = HK_CMP_GE

	if op == BOP_EQ {
		hk = HK_CMP_EQ
	} else if op == BOP_NE {
		hk = HK_CMP_NE
	} else if op == BOP_LT {
		hk = HK_CMP_LT
	} else if op == BOP_LE {
		hk = HK_CMP_LE
	} else if op == BOP_GT {
		hk = HK_CMP_GT
	}

	zero := cx.emit_int_lit(TY_INT, 0, span.clone())
	return cx.hir.add_node(hk, TY_BOOL, call, zero, span)
}

export fn emit_binary_op(
	var cx Checker,
	op,
	lhs_raw,
	rhs_raw UInt32,
	move span Span,
) UInt32 {
	lty_raw := cx.hir.ty(lhs_raw)
	rty_raw := cx.hir.ty(rhs_raw)

	// A fallback for a value already in error is of unknown type, not Bool.
	if op == BOP_OR and lty_raw == TY_ERROR { return lhs_raw }

	if op == BOP_OR and is_nullable_ty(lty_raw) {
		if rty_raw == lty_raw or rty_raw == TY_NULL {
			tag_n := cx.hir.tags.length()
			t_id := cx.declare_compiler(f"__nor_{tag_n}", lty_raw, false)
			d_t := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, t_id, lhs_raw, span.clone())
			g_t0 := cx.hir.add_node(HK_LOCAL_GET, lty_raw, t_id, 0, span.clone())
			g_t1 := cx.hir.add_node(HK_LOCAL_GET, lty_raw, t_id, 0, span.clone())
			cond := cx.hir.add_node(HK_IS_NOT_NULL, TY_BOOL, g_t0, 0, span.clone())
			rhs := coerce_expr(cx, rhs_raw, lty_raw, span.clone())
			iex := cx.hir.push_extra(g_t1)
			_e := cx.hir.push_extra(rhs)
			if_h := cx.hir.add_node(HK_IF, lty_raw, cond, iex, span.clone())
			return cx.emit_block_expr(lty_raw, [d_t, if_h], span)
		}

		inner := nullable_inner(lty_raw)
		rhs := coerce_expr(cx, rhs_raw, inner, span.clone())
		rhs_ty := cx.hir.ty(rhs)
		if (
			rhs_ty != inner
			and rhs_ty != TY_NEVER
			and not cx.has_error_ty(rhs_ty)
			and not cx.has_error_ty(lty_raw)
		) {
			cx.report(
				span.clone(),
				"MS3000",
				f"`or` on {type_show(cx.hir, lty_raw)} needs {type_show(cx.hir, inner)} or {type_show(cx.hir, lty_raw)} on the right, found {type_show(cx.hir, rhs_ty)}",
			)
		}
		return cx.hir.add_node(HK_NULLABLE_OR, inner, lhs_raw, rhs, span)
	}

	if op == BOP_AND or op == BOP_OR {
		report_logical_operands(cx, op, lhs_raw, rty_raw, span.clone())

		hk := if op == BOP_AND { HK_AND } else { HK_OR }
		return cx.hir.add_node(hk, TY_BOOL, lhs_raw, rhs_raw, span)
	}

	if (op == BOP_EQ or op == BOP_NE) and (lty_raw == TY_NULL or rty_raw == TY_NULL) {
		opt_n := if lty_raw == TY_NULL { rhs_raw } else { lhs_raw }
		other_ty := cx.hir.ty(opt_n)
		if not is_nullable_ty(other_ty) and not cx.has_error_ty(other_ty) {
			cx.report(
				span.clone(),
				"MS3000",
				"null has no type of its own here; compare a nullable with `x == null`, or compare plain values with each other, e.g. x == 3",
			)
		}

		is_s := cx.hir.add_node(HK_IS_NOT_NULL, TY_BOOL, opt_n, 0, span.clone())
		if op == BOP_NE { return is_s }

		return cx.hir.add_node(HK_NOT, TY_BOOL, is_s, 0, span)
	}

	if (op == BOP_EQ or op == BOP_NE) and lty_raw == TY_STRING and rty_raw == TY_STRING {
		eq_n := cx.hir.add_node(HK_STR_EQ, TY_BOOL, lhs_raw, rhs_raw, span.clone())
		if op == BOP_EQ { return eq_n }

		return cx.hir.add_node(HK_NOT, TY_BOOL, eq_n, 0, span)
	}

	if op == BOP_RANGE {
		if not cx.has_error_ty(lty_raw) and lty_raw != TY_INT {
			cx.report(
				cx.hir.span(lhs_raw).clone(),
				"MS3001",
				f"expected Int, found {type_show(cx.hir, lty_raw)} (in argument 'start' of ..)",
			)
		}
		if not cx.has_error_ty(rty_raw) and rty_raw != TY_INT {
			cx.report(
				cx.hir.span(rhs_raw).clone(),
				"MS3001",
				f"expected Int, found {type_show(cx.hir, rty_raw)} (in argument 'end' of ..)",
			)
		}

		lty := cx.intern_list_ty(TY_INT)
		tag_n := cx.hir.tags.length()
		out_id := cx.declare_compiler(f"__rg_o_{tag_n}", lty, true)
		idx_id := cx.declare_compiler(f"__rg_i_{tag_n}", TY_INT, true)
		end_id := cx.declare_compiler(f"__rg_e_{tag_n}", TY_INT, false)
		lex := cx.hir.push_extra(0)
		empty_l := cx.hir.add_node(HK_LIST_LIT, lty, lex, 0, span.clone())
		d_out := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, out_id, empty_l, span.clone())
		d_idx := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, idx_id, lhs_raw, span.clone())
		d_end := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, end_id, rhs_raw, span.clone())
		g_i0 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
		g_e0 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, end_id, 0, span.clone())
		cond := cx.hir.add_node(HK_CMP_LT, TY_BOOL, g_i0, g_e0, span.clone())
		optr := cx.hir.add_node(HK_LOCAL_ADDR, lty, out_id, 0, span.clone())
		g_i1 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
		app := cx.hir.add_node(HK_LIST_APPEND, TY_VOID, optr, g_i1, span.clone())
		g_i2 := cx.hir.add_node(HK_LOCAL_GET, TY_INT, idx_id, 0, span.clone())
		one := cx.emit_int_lit(TY_INT, 1, span.clone())
		inc := cx.hir.add_node(HK_ADD_CHECKED, TY_INT, g_i2, one, span.clone())
		set_i := cx.hir.add_node(HK_LOCAL_SET, TY_VOID, idx_id, inc, span.clone())
		wbody := cx.emit_block_expr(TY_VOID, [app, set_i], span.clone())
		wloop := cx.hir.add_node(HK_WHILE, TY_VOID, cond, wbody, span.clone())
		g_out := cx.hir.add_node(HK_LOCAL_GET, lty, out_id, 0, span.clone())
		fin := cx.hir.add_node(HK_EXPR_STMT, lty, g_out, 0, span.clone())
		return cx.emit_block_expr(lty, [d_out, d_idx, d_end, wloop, fin], span)
	}

	if op == BOP_ADD and lty_raw == TY_STRING and rty_raw == TY_STRING {
		return cx.hir.add_node(HK_STR_CONCAT, TY_STRING, lhs_raw, rhs_raw, span)
	}

	var lhs = lhs_raw
	var rhs = rhs_raw

	if is_int_type(lty_raw) and is_int_type(rty_raw) and lty_raw != rty_raw {
		if cx.hir.tag(rhs) == HK_INT_LIT {
			rhs = coerce_expr(cx, rhs, lty_raw, span.clone())
		} else if cx.hir.tag(lhs) == HK_INT_LIT {
			lhs = coerce_expr(cx, lhs, rty_raw, span.clone())
		}
	}

	if is_float_type(lty_raw) and is_float_type(rty_raw) and lty_raw != rty_raw {
		if cx.hir.tag(rhs) == HK_FLOAT_LIT {
			rhs = coerce_expr(cx, rhs, lty_raw, span.clone())
		} else if cx.hir.tag(lhs) == HK_FLOAT_LIT {
			lhs = coerce_expr(cx, lhs, rty_raw, span.clone())
		}
	}

	var lty = cx.hir.ty(lhs)
	var rty = cx.hir.ty(rhs)

	if is_word_ty(cx, lty) and lty == rty {
		word := emit_word_op(cx, op, lhs, rhs, lty, span.clone())
		if word != HIR_NONE { return word }
	}

	if report_operand_mismatch(cx, op, lty, rty, span.clone()) {
		is_cmp := (
			op == BOP_EQ
			or op == BOP_NE
			or op == BOP_LT
			or op == BOP_LE
			or op == BOP_GT
			or op == BOP_GE
		)
		return cx.hir.add_node(
			HK_CMP_EQ,
			if is_cmp { TY_BOOL } else { TY_ERROR },
			lhs,
			rhs,
			span,
		)
	}

	if op == BOP_EQ or op == BOP_NE {
		if is_nullable_ty(lty) and nullable_inner(lty) == rty {
			rhs = coerce_expr(cx, rhs, lty, span.clone())
			rty = lty
		} else if is_nullable_ty(rty) and nullable_inner(rty) == lty {
			lhs = coerce_expr(cx, lhs, rty, span.clone())
			lty = rty
		}

		if not cx.has_error_ty(lty) and not cx.has_error_ty(rty) {
			if lty != rty {
				cx.report(
					span.clone(),
					"MS3000",
					f"cannot compare {type_show(cx.hir, lty)} and {type_show(cx.hir, rty)}",
				)
			} else if not satisfies(cx, lty, "Equal") {
				shown := type_show(cx.hir, lty)
				cx.report(
					span.clone(),
					"MS3000",
					f"equality requires Equal operands; {shown} has no equality, so give it 'fn {shown}.equals(other: {shown}) Bool' or compare fields",
				)
			}
		}

		if (
			is_list_ty(lty)
			or is_map_ty(lty)
			or is_set_ty(lty)
			or lty == TY_BYTES
			or is_nullable_ty(lty)
			or is_struct_ty(lty)
			or is_enum_ty(lty)
			or is_result_ty(lty)
		) {
			eq_h := emit_equal(cx, lhs, rhs, lty, span.clone())
			if op == BOP_EQ { return eq_h }

			return cx.hir.add_node(HK_NOT, TY_BOOL, eq_h, 0, span)
		}

		var eq_hk = HK_CMP_NE
		if op == BOP_EQ { eq_hk = HK_CMP_EQ }
		return cx.hir.add_node(eq_hk, TY_BOOL, lhs, rhs, span)
	}

	if op == BOP_LT or op == BOP_LE or op == BOP_GT or op == BOP_GE {
		var ord_hk = HK_CMP_GE

		if op == BOP_LT {
			ord_hk = HK_CMP_LT
		} else if op == BOP_LE {
			ord_hk = HK_CMP_LE
		} else if op == BOP_GT {
			ord_hk = HK_CMP_GT
		}

		if (lty == rty and (is_struct_ty(lty) or is_enum_ty(lty))) {
			cmp_fid := cx.lookup_method_fn(lty, "compare")

			if cmp_fid != null {
				cf := cx.hir.funcs[cmp_fid.to_int()]

				if (
					cf.param_types.length() == 2
					and cf.param_types[1] == lty
					and cf.ret_type == TY_INT
				) {
					cex := cx.hir.push_extra(2)
					_a0 := cx.hir.push_extra(lhs)
					_a1 := cx.hir.push_extra(rhs)
					cx.pending_funcs.append(cmp_fid)

					call_h := cx.hir.add_node(
						HK_CALL,
						TY_INT,
						cmp_fid,
						cex,
						span.clone(),
					)
					z_idx := cx.hir.add_int(0)
					zero_h := cx.hir.add_node(
						HK_INT_LIT,
						TY_INT,
						z_idx,
						0,
						span.clone(),
					)
					return cx.hir.add_node(ord_hk, TY_BOOL, call_h, zero_h, span)
				}
			}
		}

		is_num_iface := (
			is_struct_ty(lty)
			and declared_name(
				cx.hir.structs[struct_idx(lty)].name
			) == "Numeric"
		)
		ok_ord := (
			(is_int_type(lty) and is_int_type(rty))
			or (is_float_type(lty) and is_float_type(rty))
			or (lty == TY_STRING and rty == TY_STRING)
			or (
				lty == rty
				and (
					(
						cx.iface_types.contains(lty)
						and satisfies(cx, lty, "Comparable")
					)
					or is_num_iface
				)
			)
		)

		if not cx.has_error_ty(lty) and not cx.has_error_ty(rty) and not ok_ord {
			shown := type_show(cx.hir, lty)
			is_var := cx.is_free_type_variable(lty)
			own := not is_var and (is_struct_ty(lty) or is_enum_ty(lty))
			why := if is_var {
				f"{shown} has no order; bound it where it is declared, as in `[{shown} Comparable]`"
			} else if own {
				f"{shown} has no order; compare a field that has one, or give it 'fn {shown}.compare(other {shown}) Int'"
			} else {
				f"{shown} has no order; compare values that have one, such as numbers or text"
			}
			cx.report(
				span.clone(),
				"MS3000",
				f"ordering requires Comparable operands; {why}",
			)
		}

		return cx.hir.add_node(ord_hk, TY_BOOL, lhs, rhs, span)
	}

	// Arithmetic ops: explicit checked operations in HIR. An operand already in error
	// leaves the other unjudged, as C gives the whole operation no type.
	operands_known := not cx.has_error_ty(lty) and not cx.has_error_ty(rty)
	is_dec := (
		operands_known
		and lty == rty
		and is_struct_ty(lty)
		and declared_name(cx.hir.structs[struct_idx(lty)].name) == "Decimal"
	)

	if is_dec and (op == BOP_ADD or op == BOP_SUB or op == BOP_MUL or op == BOP_DIV) {
		cx.bump_purity(PURITY_PARTIAL)

		dname := if op == BOP_ADD {
			"msstd_decimal_add"
		} else if op == BOP_SUB {
			"msstd_decimal_subtract"
		} else if op == BOP_MUL {
			"msstd_decimal_multiply"
		} else {
			"msstd_decimal_divide"
		}
		return cx.extern_runtime_call(dname, [lty, rty], lty, [lhs, rhs], span)
	}

	if is_dec and op == BOP_MOD {
		cx.report(
			span.clone(),
			"MS3000",
			f"remainder requires integer operands, found {type_show(cx.hir, lty)}; convert to Int or use math functions",
		)
		return cx.hir.add_node(HK_MOD_CHECKED, TY_ERROR, lhs, rhs, span)
	}

	is_dur := (
		operands_known
		and lty == rty
		and is_struct_ty(lty)
		and declared_name(cx.hir.structs[struct_idx(lty)].name) == "Duration"
	)

	if is_dur and (op == BOP_ADD or op == BOP_SUB) {
		dm := if op == BOP_ADD { "add" } else { "subtract" }
		dfid := cx.lookup_method_fn(lty, dm)

		if dfid != null {
			cx.bump_purity(PURITY_PARTIAL)

			cex := cx.hir.push_extra(2)
			_a0 := cx.hir.push_extra(lhs)
			_a1 := cx.hir.push_extra(rhs)
			return cx.hir.add_node(HK_CALL, lty, dfid, cex, span)
		}
	}

	is_num_var := (
		is_struct_ty(lty)
		and declared_name(cx.hir.structs[struct_idx(lty)].name) == "Numeric"
	)

	if (
		operands_known
		and (
			lty != rty
			or (
				not is_int_type(lty)
				and not is_float_type(lty)
				and not is_num_var
			)
		)
	) {
		cx.report(span.clone(), "MS3000", "arithmetic requires numeric operands")
	} else if operands_known and op == BOP_MOD and is_float_type(lty) {
		cx.report(
			span.clone(),
			"MS3000",
			f"remainder requires integer operands, found {type_show(cx.hir, lty)}; convert to Int or use math functions",
		)
	}

	cx.bump_purity(PURITY_PARTIAL)

	var arith_hk = HK_MOD_CHECKED

	if op == BOP_ADD {
		arith_hk = HK_ADD_CHECKED
	} else if op == BOP_SUB {
		arith_hk = HK_SUB_CHECKED
	} else if op == BOP_MUL {
		arith_hk = HK_MUL_CHECKED
	} else if op == BOP_DIV {
		arith_hk = HK_DIV_CHECKED
	}

	var out_ty = lty
	if cx.has_error_ty(
		lty
	) or cx.has_error_ty(rty) { out_ty = TY_ERROR }
	return cx.hir.add_node(arith_hk, out_ty, lhs, rhs, span)
}
