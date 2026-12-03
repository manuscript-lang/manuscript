// Operand-mismatch diagnostics.
import (
	expect_equal, expect_true from "@std/test/test.ms",

	check_ast from "./check.ms",
	parse from "@syntax/parser.ms",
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
