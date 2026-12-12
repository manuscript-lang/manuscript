// Tests for synthetic Decimal inline24 struct layout when @std/math/decimal.ms is not
// imported.
import (
	expect_equal, expect_true from "@std/test/test.ms",

	check_ast from "./check.ms",
	TY_INT from "./types.ms",
	parse from "@syntax/parser.ms",
)

test "synthetic Decimal uses inline24 3-word non-word layout and runtime methods" {
	src := """
		fn demo(a Int8, b UInt64) String {
			d1 := a.to_decimal()
			d2 := b.to_decimal()
			less := d1 < d2
			return f"{d1} {d2} {less}"
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.map(d => d.message.clone()), [])?

	var found_idx = -1

	for i in 0..hir.structs.length().to_int_wrapping() {
		if hir.structs[i].name == "Decimal" {
			found_idx = i
			break
		}
	}

	expect_true(found_idx >= 0)?

	dec := hir.structs[found_idx]
	expect_equal(dec.field_names, ["w0", "w1", "w2"])?
	expect_equal(dec.field_types, [TY_INT, TY_INT, TY_INT])?
	expect_true(dec.is_data)?
	expect_true(not dec.is_word)?

	fn_names := hir.funcs.map(f => f.name.clone())
	expect_true(fn_names.contains("msstd_decimal_from_int"))?
	expect_true(fn_names.contains("msstd_decimal_from_uint"))?
	expect_true(fn_names.contains("msstd_decimal_to_string"))?
	expect_true(fn_names.contains("msstd_decimal_compare"))?
	expect_true(not fn_names.contains("__str_Decimal"))?
}
