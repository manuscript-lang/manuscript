// Operand-mismatch diagnostics.
import (
	expect_equal, expect_true from "@std/test/test.ms",

	check_ast from "./check.ms",
	parse from "@syntax/parser.ms",
	FIX_FLOAT_OPERAND, FIX_TEXT from "@syntax/span.ms",
)

test "float times int names both types and the conversion" {
	hir := check_ast(parse(0, "fn f(a Float, b Int) Float {\n\treturn a * b\n}\n"))
	diags := hir.diags
	expect_equal(diags.length(), 1)?
	expect_equal(diags[0].code, "MS3001")?
	expect_true(diags[0].message.contains("found Float * Int; convert the Int"))?
}

test "text times int points to repeat" {
	hir := check_ast(parse(0, "fn f(a String, b Int) String {\n\treturn a * b\n}\n"))
	diags := hir.diags
	expect_equal(diags.length(), 1)?
	expect_true(diags[0].message.contains("to repeat text"))?
}

test "an optional beside an int says it may be absent" {
	hir := check_ast(parse(0, "fn f(a Int?, b Int) Bool {\n\treturn a < b\n}\n"))
	diags := hir.diags
	expect_equal(diags.length(), 1)?
	expect_true(diags[0].message.contains("Int? may be absent"))?
}

test "operands of one type are not reported" {
	hir := check_ast(parse(0, "fn f(a Int, b Int) Int {\n\treturn a + b\n}\n"))
	diags := hir.diags
	expect_equal(diags.length(), 0)?
}

test "not and logical operators over non-Bool name the fix" {
	not_int := check_ast(parse(0, "fn f(a Int) Bool {\n\treturn not a\n}\n"))
	expect_equal(not_int.diags.length(), 1)?
	expect_true(
		not_int.diags[0].message.contains(
			"not requires Bool, found Int; compare explicitly"
		)
	)?

	both := check_ast(parse(0, "fn f(a, b Int) Bool {\n\treturn a and b\n}\n"))
	expect_equal(both.diags.length(), 1)?
	expect_true(
		both.diags[0].message.starts_with(
			"logical operands require Bool, found Int and Int"
		)
	)?
}

test "conditions and bare returns use C's wording" {
	cond := check_ast(parse(0, "fn f(a Int) Void {\n\tif a {\n\t\treturn\n\t}\n}\n"))
	expect_equal(cond.diags.length(), 1)?
	expect_true(cond.diags[0].message.ends_with("(in an if condition)"))?

	bare := check_ast(parse(0, "fn f() Int {\n\treturn\n}\n"))
	expect_equal(bare.diags.length(), 1)?
	expect_true(bare.diags[0].message.starts_with("bare return requires Void or Void!"))?
}

test "constant division by zero and overflow always fault" {
	zero := check_ast(parse(0, "fn f() Int {\n\treturn 4 / 0\n}\n"))
	expect_equal(zero.diags.length(), 1)?
	expect_true(zero.diags[0].message.starts_with("division by zero always faults"))?

	over := check_ast(parse(0, "fn f() Int {\n\treturn 9223372036854775807 + 1\n}\n"))
	expect_equal(over.diags.length(), 1)?
	expect_true(over.diags[0].message.contains("overflows Int and always faults"))?

	fine := check_ast(parse(0, "fn f(a Int) Int {\n\treturn a / 2 + 1\n}\n"))
	expect_equal(fine.diags.length(), 0)?
}

test "assigning to an immutable binding offers var as the fix" {
	hir := check_ast(parse(0, "fn f() Void {\n\tvalue := 1\n\tvalue = 2\n}\n"))
	expect_equal(hir.diags.length(), 1)?
	expect_true(hir.diags[0].has_fix)?
	expect_equal(hir.diags[0].fix_replacement, "var value =")?
	expect_equal(hir.diags[0].fix_span.end - hir.diags[0].fix_span.start, 8)?
}

test "an Int beside a Float is offered to_float, an uncalled method its parentheses" {
	mixed := check_ast(parse(0, "fn f(a Float, b Int) Float {\n\treturn a * b\n}\n"))
	expect_equal(mixed.diags[0].fix_kind, FIX_FLOAT_OPERAND)?
	expect_equal(mixed.diags[0].fix_span.end - mixed.diags[0].fix_span.start, 1)?

	literal := check_ast(parse(0, "fn f(a Float) Float {\n\treturn a * 2\n}\n"))
	expect_true(literal.diags[0].fix_literal)?
}

test "a value of the wrong type names the hint and the edit" {
	text := check_ast(parse(0, "fn main() Void {\n\tx String := 1\n}\n"))
	expect_equal(text.diags.length(), 1)?
	expect_true(
		text.diags[0].message.contains(
			"(in the initializer of 'x'); Int does not convert to String"
		)
	)?
	expect_equal(text.diags[0].fix_kind, FIX_TEXT)?

	entry := check_ast(parse(0, "fn f() Void {\n\txs := [1, \"a\"]\n}\n"))
	expect_equal(entry.diags.length(), 1)?
	expect_true(
		entry.diags[0].message.contains(
			"(in entry 2 of the literal, whose entries share one type)"
		)
	)?
}
