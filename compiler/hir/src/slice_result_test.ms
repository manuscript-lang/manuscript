import (
	expect_equal, expect_true from "@std/test/test.ms",

	check_ast from "./check.ms",
	HIR_NONE,
	HK_ADD_CHECKED,
	HK_BLOCK,
	HK_CMP_LT,
	HK_IF,
	HK_INT_LIT,
	HK_LOCAL_DEF,
	HK_LOCAL_GET,
	HK_LOCAL_SET,
	HK_RES_ERR,
	HK_RES_OK,
	HirModule from "./hir.ms",
	parse from "@syntax/parser.ms",
)

fn is_neg_norm_if(hir HirModule, node, idx_local, len_local UInt32) Bool {
	if hir.tags[node.to_int()] != HK_IF {
		return false
	}

	cond := hir.a[node.to_int()].to_int()
	if hir.tags[cond] != HK_CMP_LT {
		return false
	}

	lhs := hir.a[cond].to_int()
	rhs := hir.b[cond].to_int()
	if hir.tags[lhs] != HK_LOCAL_GET or hir.a[lhs] != idx_local {
		return false
	}
	if hir.tags[rhs] != HK_INT_LIT or hir.ints[hir.a[rhs].to_int()] != 0 {
		return false
	}

	ex := hir.b[node.to_int()].to_int()
	then_n := hir.extra[ex].to_int()
	else_n := hir.extra[ex + 1]
	if (
		else_n != HIR_NONE
		or hir.tags[then_n] != HK_LOCAL_SET
		or hir.a[then_n] != idx_local
	) {
		return false
	}

	sum := hir.b[then_n].to_int()
	if hir.tags[sum] != HK_ADD_CHECKED {
		return false
	}

	add_l := hir.a[sum].to_int()
	add_r := hir.b[sum].to_int()
	return (
		hir.tags[add_l] == HK_LOCAL_GET
		and hir.a[add_l] == len_local
		and hir.tags[add_r] == HK_LOCAL_GET
		and hir.a[add_r] == idx_local
	)
}

fn has_normalized_slice_block(hir HirModule) Bool {
	for i in 0..hir.tags.length() {
		if hir.tags[i] != HK_BLOCK {
			continue
		}

		ex := hir.a[i].to_int()
		cnt := hir.b[i].to_int()
		if cnt != 9 {
			continue
		}

		d_st := hir.extra[ex + 3].to_int()
		d_en := hir.extra[ex + 4].to_int()
		d_len := hir.extra[ex + 5].to_int()
		norm_st := hir.extra[ex + 6]
		norm_en := hir.extra[ex + 7]
		res_if := hir.extra[ex + 8].to_int()
		if (
			hir.tags[d_st] != HK_LOCAL_DEF
			or hir.tags[d_en] != HK_LOCAL_DEF
			or hir.tags[d_len] != HK_LOCAL_DEF
		) {
			continue
		}
		if hir.tags[res_if] != HK_IF {
			continue
		}

		res_ex := hir.b[res_if].to_int()
		if (
			hir.tags[hir.extra[res_ex].to_int()] != HK_RES_OK
			or hir.tags[hir.extra[res_ex + 1].to_int()] != HK_RES_ERR
		) {
			continue
		}

		st_id := hir.a[d_st]
		en_id := hir.a[d_en]
		len_id := hir.a[d_len]
		if (
			is_neg_norm_if(hir, norm_st, st_id, len_id)
			and is_neg_norm_if(hir, norm_en, en_id, len_id)
		) {
			return true
		}
	}

	return false
}

test "emit_slice_result normalizes negative bounds for List.slice" {
	src := """
		fn f(hold values List[Int]) List[Int]! {
			return values.slice(-2, 6)
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?
	expect_true(has_normalized_slice_block(hir))?
}

test "emit_slice_result normalizes negative bounds for Bytes.slice" {
	src := """
		fn f(hold buf Bytes) Bytes! {
			return buf.slice(-2, -1)
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?
	expect_true(has_normalized_slice_block(hir))?
}
