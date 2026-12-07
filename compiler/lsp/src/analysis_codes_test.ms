import (
	expect_equal, expect_true from "@std/test/test.ms",

	lex from "@syntax/lexer.ms",
	parse from "@syntax/parser.ms",
)

test "lexer and parser set explicit MS1000, MS1001, and MS1002 codes on diagnostics" {
	grammar := parse(0, "fn f( Void {}\n")
	expect_true(not grammar.diags.is_empty())?
	expect_equal(grammar.diags[0].code, "MS1000")?

	lit := lex(0, "fn main() Void {\n\tx := 0x\n}\n")
	expect_true(not lit.diags.is_empty())?
	expect_equal(lit.diags[0].code, "MS1001")?

	esc := lex(0, "fn main() Void {\n\tx := \"\\q\"\n}\n")
	expect_true(not esc.diags.is_empty())?
	expect_equal(esc.diags[0].code, "MS1001")?

	indent := lex(0, "fn main() Void {\n\tx := \"\"\"\n\ta\n\t\t\"\"\"\n}\n")
	expect_true(not indent.diags.is_empty())?
	expect_equal(indent.diags[0].code, "MS1002")?
}
