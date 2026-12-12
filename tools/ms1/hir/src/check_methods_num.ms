// Integer, float, bool, and Result built-in methods.
import (
	Checker from "./check_state.ms",
	coerce_expr from "./check_types.ms",
	HIR_NONE,
	HK_AND,
	HK_BLOCK,
	HK_CAST,
	HK_CMP_EQ,
	HK_CMP_GE,
	HK_CMP_GT,
	HK_CMP_LE,
	HK_CMP_LT,
	HK_CMP_NE,
	HK_EXPR_STMT,
	HK_FLOAT_TO_STR,
	HK_IF,
	HK_INT_TO_STR,
	HK_INT_TO_U32,
	HK_LOCAL_DEF,
	HK_LOCAL_GET,
	HK_NEG_CHECKED,
	HK_NOT,
	HK_NULL,
	HK_NULLABLE_WRAP,
	HK_OR,
	HK_STR_LIT,
	HK_SUB_CHECKED,
	HirStruct from "./hir.ms",
	TY_BOOL,
	TY_ERROR,
	TY_FLOAT32,
	TY_FLOAT64,
	TY_INT,
	TY_INT16,
	TY_INT32,
	TY_INT8,
	TY_STRING,
	TY_STRUCT_BASE,
	TY_UINT16,
	TY_UINT32,
	TY_UINT64,
	TY_UINT8,
	TY_VOID,
	is_unsigned_int,
	make_nullable_ty from "./types.ms",
	AST_NONE from "@syntax/ast.ms",
	Span from "@syntax/span.ms",
)

fn int_bit_width(ty UInt32) Int {
	if ty == TY_INT8 or ty == TY_UINT8 { return 8 }
	if ty == TY_INT16 or ty == TY_UINT16 { return 16 }
	if ty == TY_INT32 or ty == TY_UINT32 { return 32 }

	return 64
}

fn int_conv_always_fits(rty, target_ty UInt32) Bool {
	if rty == target_ty { return true }

	ru := is_unsigned_int(rty)
	tu := is_unsigned_int(target_ty)
	rw := int_bit_width(rty)
	tw := int_bit_width(target_ty)
	if ru == tu { return rw <= tw }
	if ru and not tu { return rw < tw }

	return false
}

fn emit_checked_int_narrow(
	var cx &Checker, recv_val, rty, target_ty UInt32, span Span
) UInt32 {
	if int_conv_always_fits(rty, target_ty) {
		return cx.hir.add_node(HK_CAST, target_ty, recv_val, 0, span)
	}

	res_ty := make_nullable_ty(target_ty)
	if target_ty == TY_UINT32 and (rty == TY_INT or rty == TY_UINT64) {
		return cx.hir.add_node(HK_INT_TO_U32, res_ty, recv_val, 0, span)
	}

	tag_n := cx.hir.tags.length()
	v_id := cx.declare_compiler(f"__nw_{tag_n}", rty, false)
	d_v := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, v_id, recv_val, span.clone())
	g_v := cx.hir.add_node(HK_LOCAL_GET, rty, v_id, 0, span.clone())
	var cond = HIR_NONE

	if rty == TY_UINT64 {
		hi := if target_ty == TY_INT {
			9223372036854775807
		} else if target_ty == TY_INT32 {
			2147483647
		} else if target_ty == TY_INT16 {
			32767
		} else if target_ty == TY_INT8 {
			127
		} else if target_ty == TY_UINT16 {
			65535
		} else {
			255
		}
		hi_lit := cx.emit_int_lit(TY_UINT64, hi, span.clone())
		cond = cx.hir.add_node(HK_CMP_LE, TY_BOOL, g_v, hi_lit, span.clone())
	} else {
		iv := if rty == TY_INT {
			g_v
		} else {
			cx.hir.add_node(HK_CAST, TY_INT, g_v, 0, span.clone())
		}

		if target_ty == TY_UINT64 {
			z := cx.emit_int_lit(TY_INT, 0, span.clone())
			cond = cx.hir.add_node(HK_CMP_GE, TY_BOOL, iv, z, span.clone())
		} else {
			lo := if target_ty == TY_INT8 {
				-128
			} else if target_ty == TY_INT16 {
				-32768
			} else if target_ty == TY_INT32 {
				-2147483648
			} else {
				0
			}
			hi := if target_ty == TY_INT8 {
				127
			} else if target_ty == TY_INT16 {
				32767
			} else if target_ty == TY_INT32 {
				2147483647
			} else if target_ty == TY_UINT8 {
				255
			} else if target_ty == TY_UINT16 {
				65535
			} else {
				4294967295
			}

			if is_unsigned_int(rty) {
				hi_lit := cx.emit_int_lit(TY_INT, hi, span.clone())
				cond = cx.hir.add_node(HK_CMP_LE, TY_BOOL, iv, hi_lit, span.clone())
			} else {
				g_v1 := cx.hir.add_node(HK_LOCAL_GET, rty, v_id, 0, span.clone())
				iv2 := if rty == TY_INT {
					g_v1
				} else {
					cx.hir.add_node(HK_CAST, TY_INT, g_v1, 0, span.clone())
				}
				lo_lit := cx.emit_int_lit(TY_INT, lo, span.clone())
				hi_lit := cx.emit_int_lit(TY_INT, hi, span.clone())
				c_lo := cx.hir.add_node(HK_CMP_GE, TY_BOOL, iv, lo_lit, span.clone())
				c_hi := cx.hir.add_node(HK_CMP_LE, TY_BOOL, iv2, hi_lit, span.clone())
				cond = cx.hir.add_node(HK_AND, TY_BOOL, c_lo, c_hi, span.clone())
			}
		}
	}

	g_v2 := cx.hir.add_node(HK_LOCAL_GET, rty, v_id, 0, span.clone())
	casted := cx.hir.add_node(HK_CAST, target_ty, g_v2, 0, span.clone())
	wrapped := cx.hir.add_node(HK_NULLABLE_WRAP, res_ty, casted, 0, span.clone())
	null_h := cx.hir.add_node(HK_NULL, res_ty, 0, 0, span.clone())
	iex := cx.hir.push_extra(wrapped)
	void cx.hir.push_extra(null_h)

	if_h := cx.hir.add_node(HK_IF, res_ty, cond, iex, span.clone())
	return cx.emit_block_expr(res_ty, [d_v, if_h], span)
}

export fn ensure_decimal_ty(var cx &Checker) UInt32 {
	found := cx.intrinsic_type_ids.get("Decimal")
	if found != null { return found }

	sid := cx.hir.structs.length().to_uint32() or 0
	cx.hir.structs.append(HirStruct(
		id: sid, name: "Decimal", field_names: ["w0", "w1", "w2"],
		field_types: [TY_INT, TY_INT, TY_INT], is_data: true, is_word: false
	))
	cx.struct_decl_nodes.append(AST_NONE)
	cx.struct_mod_ids.append(-1)
	cx.struct_method_decls.append([])

	dty := TY_STRUCT_BASE + sid
	cx.intrinsic_type_ids["Decimal"] = dty

	to_str_fid := cx.runtime_fn(
		"msstd_decimal_to_string", [dty], TY_STRING, Span(0, 0, 0)
	)
	cx.method_fns["Decimal__to_string"] = to_str_fid

	cmp_fid := cx.runtime_fn("msstd_decimal_compare", [dty, dty], TY_INT, Span(0, 0, 0))
	cx.method_fns["Decimal__compare"] = cmp_fid
	return dty
}

// The exactly equal Decimal: an unsigned 64-bit value keeps its range, every other
// integer widens to Int first.
fn emit_int_to_decimal(var cx &Checker, recv_val, rty UInt32, span Span) UInt32 {
	dty := ensure_decimal_ty(cx)
	if rty == TY_UINT64 {
		return cx.extern_runtime_call(
			"msstd_decimal_from_uint", [TY_UINT64], dty, [recv_val], span
		)
	}

	wide := if rty == TY_INT {
		recv_val
	} else {
		cx.hir.add_node(HK_CAST, TY_INT, recv_val, 0, span.clone())
	}
	return cx.extern_runtime_call("msstd_decimal_from_int", [TY_INT], dty, [wide], span)
}

// The integer type a `to_<type>_wrapping` method converts to, which keeps the low
// bits of the value, or `TY_ERROR` when the name is not one.
fn wrapping_target(mname &String) UInt32 {
	if mname == "to_int_wrapping" or mname == "to_int64_wrapping" { return TY_INT }
	if mname == "to_int8_wrapping" { return TY_INT8 }
	if mname == "to_int16_wrapping" { return TY_INT16 }
	if mname == "to_int32_wrapping" { return TY_INT32 }
	if mname == "to_uint8_wrapping" { return TY_UINT8 }
	if mname == "to_uint16_wrapping" { return TY_UINT16 }
	if mname == "to_uint32_wrapping" { return TY_UINT32 }
	if mname == "to_uint64_wrapping" or mname == "to_uint_wrapping" { return TY_UINT64 }

	return TY_ERROR
}

export fn emit_int_method(
	var cx &Checker, recv_val, rty UInt32, mname &String, args &List[UInt32], span Span
) UInt32 {
	if mname == "to_int" or mname == "to_int64" {
		return emit_checked_int_narrow(cx, recv_val, rty, TY_INT, span)
	}
	if mname == "to_int8" {
		return emit_checked_int_narrow(cx, recv_val, rty, TY_INT8, span)
	}
	if mname == "to_int16" {
		return emit_checked_int_narrow(cx, recv_val, rty, TY_INT16, span)
	}
	if mname == "to_int32" {
		return emit_checked_int_narrow(cx, recv_val, rty, TY_INT32, span)
	}
	if mname == "to_uint8" {
		return emit_checked_int_narrow(cx, recv_val, rty, TY_UINT8, span)
	}
	if mname == "to_uint16" {
		return emit_checked_int_narrow(cx, recv_val, rty, TY_UINT16, span)
	}
	if mname == "to_uint32" {
		return emit_checked_int_narrow(cx, recv_val, rty, TY_UINT32, span)
	}
	if mname == "to_uint64" {
		return emit_checked_int_narrow(cx, recv_val, rty, TY_UINT64, span)
	}
	wrapped := wrapping_target(mname)
	if wrapped != TY_ERROR {
		return cx.hir.add_node(HK_CAST, wrapped, recv_val, 0, span)
	}
	if mname == "to_float" {
		return cx.hir.add_node(HK_CAST, TY_FLOAT64, recv_val, 0, span)
	}
	if mname == "to_decimal" {
		return emit_int_to_decimal(cx, recv_val, rty, span)
	}

	if (mname == "min" or mname == "max") and args.length() == 1 {
		other := coerce_expr(cx, args[0], rty, span.clone())
		tag_n := cx.hir.tags.length()
		a_id := cx.declare_compiler(f"__imn_a_{tag_n}", rty, false)
		b_id := cx.declare_compiler(f"__imn_b_{tag_n}", rty, false)
		da := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, a_id, recv_val, span.clone())
		db := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, b_id, other, span.clone())
		ga0 := cx.hir.add_node(HK_LOCAL_GET, rty, a_id, 0, span.clone())
		gb0 := cx.hir.add_node(HK_LOCAL_GET, rty, b_id, 0, span.clone())
		var cmp_op = HK_CMP_GT
		if mname == "min" { cmp_op = HK_CMP_LT }

		cond := cx.hir.add_node(cmp_op, TY_BOOL, ga0, gb0, span.clone())
		ga1 := cx.hir.add_node(HK_LOCAL_GET, rty, a_id, 0, span.clone())
		gb1 := cx.hir.add_node(HK_LOCAL_GET, rty, b_id, 0, span.clone())
		ie := cx.hir.push_extra(ga1)
		void cx.hir.push_extra(gb1)

		res := cx.hir.add_node(HK_IF, rty, cond, ie, span.clone())
		fin := cx.hir.add_node(HK_EXPR_STMT, rty, res, 0, span.clone())
		return cx.emit_block_expr(rty, [da, db, fin], span)
	}

	if mname == "clamp" and args.length() == 2 {
		lo := coerce_expr(cx, args[0], rty, span.clone())
		hi := coerce_expr(cx, args[1], rty, span.clone())
		tag_n := cx.hir.tags.length()
		v_id := cx.declare_compiler(f"__icl_v_{tag_n}", rty, false)
		lo_id := cx.declare_compiler(f"__icl_l_{tag_n}", rty, false)
		hi_id := cx.declare_compiler(f"__icl_h_{tag_n}", rty, false)
		dv := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, v_id, recv_val, span.clone())
		dlo := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, lo_id, lo, span.clone())
		dhi := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, hi_id, hi, span.clone())
		gl0 := cx.hir.add_node(HK_LOCAL_GET, rty, lo_id, 0, span.clone())
		gh0 := cx.hir.add_node(HK_LOCAL_GET, rty, hi_id, 0, span.clone())
		bad := cx.hir.add_node(HK_CMP_GT, TY_BOOL, gl0, gh0, span.clone())
		msg_id := cx.hir.strings.intern("clamp: low must not be greater than high")
		msg_h := cx.hir.add_node(HK_STR_LIT, TY_STRING, msg_id, 0, span.clone())
		panic_h := cx.extern_runtime_call(
			"msrt_panic", [TY_STRING], TY_VOID, [msg_h], span.clone()
		)
		panic_st := cx.hir.add_node(HK_EXPR_STMT, TY_VOID, panic_h, 0, span.clone())
		pe := cx.hir.push_extra(panic_st)
		pblk := cx.hir.add_node(HK_BLOCK, TY_VOID, pe, 1, span.clone())
		chk_ex := cx.hir.push_extra(pblk)
		void cx.hir.push_extra(HIR_NONE)

		chk := cx.hir.add_node(HK_IF, TY_VOID, bad, chk_ex, span.clone())
		gv0 := cx.hir.add_node(HK_LOCAL_GET, rty, v_id, 0, span.clone())
		gl1 := cx.hir.add_node(HK_LOCAL_GET, rty, lo_id, 0, span.clone())
		lt_lo := cx.hir.add_node(HK_CMP_LT, TY_BOOL, gv0, gl1, span.clone())
		gv1 := cx.hir.add_node(HK_LOCAL_GET, rty, v_id, 0, span.clone())
		gh1 := cx.hir.add_node(HK_LOCAL_GET, rty, hi_id, 0, span.clone())
		gt_hi := cx.hir.add_node(HK_CMP_GT, TY_BOOL, gv1, gh1, span.clone())
		gh2 := cx.hir.add_node(HK_LOCAL_GET, rty, hi_id, 0, span.clone())
		gv2 := cx.hir.add_node(HK_LOCAL_GET, rty, v_id, 0, span.clone())
		ie2 := cx.hir.push_extra(gh2)
		void cx.hir.push_extra(gv2)

		hi_if := cx.hir.add_node(HK_IF, rty, gt_hi, ie2, span.clone())
		gl2 := cx.hir.add_node(HK_LOCAL_GET, rty, lo_id, 0, span.clone())
		ie1 := cx.hir.push_extra(gl2)
		void cx.hir.push_extra(hi_if)

		res := cx.hir.add_node(HK_IF, rty, lt_lo, ie1, span.clone())
		fin := cx.hir.add_node(HK_EXPR_STMT, rty, res, 0, span.clone())
		return cx.emit_block_expr(rty, [dv, dlo, dhi, chk, fin], span)
	}

	if mname == "to_float32" {
		return cx.hir.add_node(HK_CAST, TY_FLOAT32, recv_val, 0, span)
	}

	if mname == "to_string" {
		if rty == TY_UINT64 {
			iv := cx.hir.add_node(HK_CAST, TY_INT, recv_val, 0, span.clone())
			return cx.extern_runtime_call(
				"msrt_uint64_to_string", [TY_INT], TY_STRING, [iv], span
			)
		}

		iv := if rty == TY_INT {
			recv_val
		} else {
			cx.hir.add_node(HK_CAST, TY_INT, recv_val, 0, span.clone())
		}
		return cx.hir.add_node(HK_INT_TO_STR, TY_STRING, iv, 0, span)
	}

	if mname == "to_hex" {
		iv := if rty == TY_INT {
			recv_val
		} else {
			cx.hir.add_node(HK_CAST, TY_INT, recv_val, 0, span.clone())
		}
		sym := if rty == TY_UINT64 { "msrt_uint64_to_hex" } else { "msrt_int_to_hex" }
		return cx.extern_runtime_call(sym, [TY_INT], TY_STRING, [iv], span)
	}

	if mname == "to_binary" {
		iv := if rty == TY_INT {
			recv_val
		} else {
			cx.hir.add_node(HK_CAST, TY_INT, recv_val, 0, span.clone())
		}
		sym := if rty == TY_UINT64 {
			"msrt_uint64_to_binary"
		} else {
			"msrt_int_to_binary"
		}
		return cx.extern_runtime_call(sym, [TY_INT], TY_STRING, [iv], span)
	}

	if mname == "to_string_radix" and args.length() == 1 {
		iv := if rty == TY_INT {
			recv_val
		} else {
			cx.hir.add_node(HK_CAST, TY_INT, recv_val, 0, span.clone())
		}
		radix := coerce_expr(cx, args[0], TY_INT, span.clone())
		sym := if is_unsigned_int(rty) {
			"msrt_uint_to_string_radix"
		} else {
			"msrt_int_to_string_radix"
		}
		return cx.extern_runtime_call(
			sym, [TY_INT, TY_INT], make_nullable_ty(TY_STRING), [iv, radix], span
		)
	}

	if mname == "abs" {
		z := cx.emit_int_lit(rty, 0, span.clone())
		cond := cx.hir.add_node(HK_CMP_LT, TY_BOOL, recv_val, z, span.clone())
		neg := cx.hir.add_node(HK_NEG_CHECKED, rty, recv_val, 0, span.clone())
		iex := cx.hir.push_extra(neg)
		void cx.hir.push_extra(recv_val)
		return cx.hir.add_node(HK_IF, rty, cond, iex, span)
	}

	if mname == "sign" {
		z := cx.emit_int_lit(rty, 0, span.clone())
		return cx.emit_sign_cmp(recv_val, z, span)
	}

	if mname == "compare" and args.length() == 1 {
		other := coerce_expr(cx, args[0], rty, span.clone())
		return cx.emit_sign_cmp(recv_val, other, span)
	}

	return HIR_NONE
}

export fn emit_float_method(
	var cx &Checker, recv_val, rty UInt32, mname &String, args &List[UInt32], span Span
) UInt32 {
	if mname == "to_string" {
		return cx.hir.add_node(HK_FLOAT_TO_STR, TY_STRING, recv_val, 0, span)
	}

	if mname == "truncate_to_int" {
		fv := if rty == TY_FLOAT64 {
			recv_val
		} else {
			cx.hir.add_node(HK_CAST, TY_FLOAT64, recv_val, 0, span.clone())
		}
		return cx.extern_runtime_call(
			"msrt_float_truncate_to_int", [TY_FLOAT64], make_nullable_ty(TY_INT), [fv],
			span
		)
	}

	if mname == "to_int" {
		return cx.hir.add_node(HK_CAST, TY_INT, recv_val, 0, span)
	}

	if (mname == "min" or mname == "max") and args.length() == 1 {
		other := coerce_expr(cx, args[0], rty, span.clone())
		tag_n := cx.hir.tags.length()
		a_id := cx.declare_compiler(f"__fmn_a_{tag_n}", rty, false)
		b_id := cx.declare_compiler(f"__fmn_b_{tag_n}", rty, false)
		da := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, a_id, recv_val, span.clone())
		db := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, b_id, other, span.clone())
		var cmp_op = HK_CMP_GT
		var nan_id = b_id

		if mname == "min" {
			cmp_op = HK_CMP_LT
			nan_id = a_id
		}

		gn0 := cx.hir.add_node(HK_LOCAL_GET, rty, nan_id, 0, span.clone())
		gn1 := cx.hir.add_node(HK_LOCAL_GET, rty, nan_id, 0, span.clone())
		is_nan := cx.hir.add_node(HK_CMP_NE, TY_BOOL, gn0, gn1, span.clone())
		gb0 := cx.hir.add_node(HK_LOCAL_GET, rty, b_id, 0, span.clone())
		ga0 := cx.hir.add_node(HK_LOCAL_GET, rty, a_id, 0, span.clone())
		cmp_ba := cx.hir.add_node(cmp_op, TY_BOOL, gb0, ga0, span.clone())
		cond := cx.hir.add_node(HK_OR, TY_BOOL, is_nan, cmp_ba, span.clone())
		gb1 := cx.hir.add_node(HK_LOCAL_GET, rty, b_id, 0, span.clone())
		ga1 := cx.hir.add_node(HK_LOCAL_GET, rty, a_id, 0, span.clone())
		ie := cx.hir.push_extra(gb1)
		void cx.hir.push_extra(ga1)

		res := cx.hir.add_node(HK_IF, rty, cond, ie, span.clone())
		fin := cx.hir.add_node(HK_EXPR_STMT, rty, res, 0, span.clone())
		return cx.emit_block_expr(rty, [da, db, fin], span)
	}

	if mname == "clamp" and args.length() == 2 {
		lo := coerce_expr(cx, args[0], rty, span.clone())
		hi := coerce_expr(cx, args[1], rty, span.clone())
		tag_n := cx.hir.tags.length()
		v_id := cx.declare_compiler(f"__fcl_v_{tag_n}", rty, false)
		lo_id := cx.declare_compiler(f"__fcl_l_{tag_n}", rty, false)
		hi_id := cx.declare_compiler(f"__fcl_h_{tag_n}", rty, false)
		dv := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, v_id, recv_val, span.clone())
		dlo := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, lo_id, lo, span.clone())
		dhi := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, hi_id, hi, span.clone())
		gl0 := cx.hir.add_node(HK_LOCAL_GET, rty, lo_id, 0, span.clone())
		gh0 := cx.hir.add_node(HK_LOCAL_GET, rty, hi_id, 0, span.clone())
		bad := cx.hir.add_node(HK_CMP_GT, TY_BOOL, gl0, gh0, span.clone())
		msg_id := cx.hir.strings.intern("clamp: low must not be greater than high")
		msg_h := cx.hir.add_node(HK_STR_LIT, TY_STRING, msg_id, 0, span.clone())
		panic_h := cx.extern_runtime_call(
			"msrt_panic", [TY_STRING], TY_VOID, [msg_h], span.clone()
		)
		panic_st := cx.hir.add_node(HK_EXPR_STMT, TY_VOID, panic_h, 0, span.clone())
		pe := cx.hir.push_extra(panic_st)
		pblk := cx.hir.add_node(HK_BLOCK, TY_VOID, pe, 1, span.clone())
		chk_ex := cx.hir.push_extra(pblk)
		void cx.hir.push_extra(HIR_NONE)

		chk := cx.hir.add_node(HK_IF, TY_VOID, bad, chk_ex, span.clone())
		gv0 := cx.hir.add_node(HK_LOCAL_GET, rty, v_id, 0, span.clone())
		gl1 := cx.hir.add_node(HK_LOCAL_GET, rty, lo_id, 0, span.clone())
		lt_lo := cx.hir.add_node(HK_CMP_LT, TY_BOOL, gv0, gl1, span.clone())
		gv1 := cx.hir.add_node(HK_LOCAL_GET, rty, v_id, 0, span.clone())
		gh1 := cx.hir.add_node(HK_LOCAL_GET, rty, hi_id, 0, span.clone())
		gt_hi := cx.hir.add_node(HK_CMP_GT, TY_BOOL, gv1, gh1, span.clone())
		gh2 := cx.hir.add_node(HK_LOCAL_GET, rty, hi_id, 0, span.clone())
		gv2 := cx.hir.add_node(HK_LOCAL_GET, rty, v_id, 0, span.clone())
		ie2 := cx.hir.push_extra(gh2)
		void cx.hir.push_extra(gv2)

		hi_if := cx.hir.add_node(HK_IF, rty, gt_hi, ie2, span.clone())
		gl2 := cx.hir.add_node(HK_LOCAL_GET, rty, lo_id, 0, span.clone())
		ie1 := cx.hir.push_extra(gl2)
		void cx.hir.push_extra(hi_if)

		res := cx.hir.add_node(HK_IF, rty, lt_lo, ie1, span.clone())
		fin := cx.hir.add_node(HK_EXPR_STMT, rty, res, 0, span.clone())
		return cx.emit_block_expr(rty, [dv, dlo, dhi, chk, fin], span)
	}

	if mname == "to_float" or mname == "to_float64" {
		return cx.hir.add_node(HK_CAST, TY_FLOAT64, recv_val, 0, span)
	}

	if mname == "to_float32" {
		if rty == TY_FLOAT32 { return recv_val }
		return cx.extern_runtime_call(
			"msrt_float_to_float32", [TY_FLOAT64], make_nullable_ty(TY_FLOAT32),
			[recv_val], span
		)
	}

	if (
		(mname == "to_fixed" or mname == "to_precision" or mname == "to_exponential")
		and args.length() == 1
	) {
		fv := if rty == TY_FLOAT64 {
			recv_val
		} else {
			cx.hir.add_node(HK_CAST, TY_FLOAT64, recv_val, 0, span.clone())
		}
		sym := f"msrt_float_{mname}"
		return cx.extern_runtime_call(
			sym, [TY_FLOAT64, TY_INT], TY_STRING, [fv, args[0]], span
		)
	}

	if mname == "abs" {
		z0 := cx.emit_float_lit(rty, "0.0", span.clone())
		z1 := cx.emit_float_lit(rty, "0.0", span.clone())
		z2 := cx.emit_float_lit(rty, "0.0", span.clone())
		is_z := cx.hir.add_node(HK_CMP_EQ, TY_BOOL, recv_val, z0, span.clone())
		is_lt := cx.hir.add_node(HK_CMP_LT, TY_BOOL, recv_val, z1, span.clone())
		neg := cx.hir.add_node(HK_NEG_CHECKED, rty, recv_val, 0, span.clone())
		iex1 := cx.hir.push_extra(neg)
		void cx.hir.push_extra(recv_val)

		nz := cx.hir.add_node(HK_IF, rty, is_lt, iex1, span.clone())
		iex0 := cx.hir.push_extra(z2)
		void cx.hir.push_extra(nz)
		return cx.hir.add_node(HK_IF, rty, is_z, iex0, span)
	}

	if mname == "sign" {
		z0 := cx.emit_float_lit(rty, "0.0", span.clone())
		z1 := cx.emit_float_lit(rty, "0.0", span.clone())
		pos1 := cx.emit_float_lit(rty, "1.0", span.clone())
		neg1 := cx.emit_float_lit(rty, "-1.0", span.clone())
		is_lt := cx.hir.add_node(HK_CMP_LT, TY_BOOL, recv_val, z0, span.clone())
		is_gt := cx.hir.add_node(HK_CMP_GT, TY_BOOL, recv_val, z1, span.clone())
		iex1 := cx.hir.push_extra(pos1)
		void cx.hir.push_extra(recv_val)

		ge := cx.hir.add_node(HK_IF, rty, is_gt, iex1, span.clone())
		iex0 := cx.hir.push_extra(neg1)
		void cx.hir.push_extra(ge)
		return cx.hir.add_node(HK_IF, rty, is_lt, iex0, span)
	}

	if mname == "is_nan" {
		return cx.hir.add_node(HK_CMP_NE, TY_BOOL, recv_val, recv_val, span)
	}

	if mname == "is_finite" {
		diff := cx.hir.add_node(HK_SUB_CHECKED, rty, recv_val, recv_val, span.clone())
		z := cx.emit_float_lit(rty, "0.0", span.clone())
		return cx.hir.add_node(HK_CMP_EQ, TY_BOOL, diff, z, span)
	}

	if mname == "is_infinite" {
		not_nan := cx.hir.add_node(HK_CMP_EQ, TY_BOOL, recv_val, recv_val, span.clone())
		diff := cx.hir.add_node(HK_SUB_CHECKED, rty, recv_val, recv_val, span.clone())
		z := cx.emit_float_lit(rty, "0.0", span.clone())
		fin := cx.hir.add_node(HK_CMP_EQ, TY_BOOL, diff, z, span.clone())
		not_fin := cx.hir.add_node(HK_NOT, TY_BOOL, fin, 0, span.clone())
		return cx.hir.add_node(HK_AND, TY_BOOL, not_nan, not_fin, span)
	}

	if (
		mname == "floor" or mname == "ceil" or mname == "round" or mname == "trunc"
		or mname == "sqrt"
	) {
		fv := if rty == TY_FLOAT64 {
			recv_val
		} else {
			cx.hir.add_node(HK_CAST, TY_FLOAT64, recv_val, 0, span.clone())
		}
		res := cx.extern_runtime_call(
			mname, [TY_FLOAT64], TY_FLOAT64, [fv], span.clone()
		)
		return if rty == TY_FLOAT64 {
			res
		} else {
			cx.hir.add_node(HK_CAST, rty, res, 0, span)
		}
	}

	if mname == "compare" and args.length() == 1 {
		other := coerce_expr(cx, args[0], rty, span.clone())
		tag_n := cx.hir.tags.length()
		a_id := cx.declare_compiler(f"__fcmp_a_{tag_n}", rty, false)
		b_id := cx.declare_compiler(f"__fcmp_b_{tag_n}", rty, false)
		da := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, a_id, recv_val, span.clone())
		db := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, b_id, other, span.clone())
		ga0 := cx.hir.add_node(HK_LOCAL_GET, rty, a_id, 0, span.clone())
		ga1 := cx.hir.add_node(HK_LOCAL_GET, rty, a_id, 0, span.clone())
		a_nan := cx.hir.add_node(HK_CMP_NE, TY_BOOL, ga0, ga1, span.clone())
		gb0 := cx.hir.add_node(HK_LOCAL_GET, rty, b_id, 0, span.clone())
		gb1 := cx.hir.add_node(HK_LOCAL_GET, rty, b_id, 0, span.clone())
		b_nan := cx.hir.add_node(HK_CMP_NE, TY_BOOL, gb0, gb1, span.clone())
		gb2 := cx.hir.add_node(HK_LOCAL_GET, rty, b_id, 0, span.clone())
		gb3 := cx.hir.add_node(HK_LOCAL_GET, rty, b_id, 0, span.clone())
		b_nan2 := cx.hir.add_node(HK_CMP_NE, TY_BOOL, gb2, gb3, span.clone())
		zero_h := cx.emit_int_lit(TY_INT, 0, span.clone())
		one_h := cx.emit_int_lit(TY_INT, 1, span.clone())
		neg_h := cx.emit_int_lit(TY_INT, -1, span.clone())

		// If a is NaN: 0 if b is also NaN, else 1 (NaN > every finite/inf value).
		an_ex := cx.hir.push_extra(zero_h)
		void cx.hir.push_extra(one_h)

		if_a_nan := cx.hir.add_node(HK_IF, TY_INT, b_nan, an_ex, span.clone())

		// If a is not NaN: -1 if b is NaN, else normal sign compare.
		ga2 := cx.hir.add_node(HK_LOCAL_GET, rty, a_id, 0, span.clone())
		gb4 := cx.hir.add_node(HK_LOCAL_GET, rty, b_id, 0, span.clone())
		ord_h := cx.emit_sign_cmp(ga2, gb4, span.clone())
		bn_ex := cx.hir.push_extra(neg_h)
		void cx.hir.push_extra(ord_h)

		if_b_nan := cx.hir.add_node(HK_IF, TY_INT, b_nan2, bn_ex, span.clone())
		top_ex := cx.hir.push_extra(if_a_nan)
		void cx.hir.push_extra(if_b_nan)

		res := cx.hir.add_node(HK_IF, TY_INT, a_nan, top_ex, span.clone())
		fin := cx.hir.add_node(HK_EXPR_STMT, TY_INT, res, 0, span.clone())
		return cx.emit_block_expr(TY_INT, [da, db, fin], span)
	}

	return HIR_NONE
}

export fn emit_bool_method(
	var cx &Checker, recv_val UInt32, mname &String, span Span
) UInt32 {
	if mname == "to_string" {
		t_sid := cx.hir.strings.intern("true")
		f_sid := cx.hir.strings.intern("false")
		t_node := cx.hir.add_node(HK_STR_LIT, TY_STRING, t_sid, 0, span.clone())
		f_node := cx.hir.add_node(HK_STR_LIT, TY_STRING, f_sid, 0, span.clone())
		iex := cx.hir.push_extra(t_node)
		void cx.hir.push_extra(f_node)
		return cx.hir.add_node(HK_IF, TY_STRING, recv_val, iex, span)
	}

	return HIR_NONE
}
