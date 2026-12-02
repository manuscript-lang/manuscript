import (
	expect_equal, expect_true from "@std/test/test.ms",

	lint_printable, lint_source from "./lint.ms",
	lint_is_error, lint_rule, lint_rules from "./lint_rules.ms",
)

fn codes(file, source String) List[String] {
	return lint_source(file, source).map(f => f.code.clone())
}

test "rule table is ordered and finds rules case-insensitively" {
	rules := lint_rules()
	expect_equal(rules.length(), 33)?
	expect_equal(rules[0].code, "MSL001")?
	expect_true(lint_is_error("MSL107"))?
	expect_true(not lint_is_error("msl001"))?
	expect_true(lint_rule("msl136") != null)?
	expect_true(lint_rule("MSL999") == null)?
}

test "trailing whitespace and a missing final newline" {
	found := lint_source("main.ms", "fn main() Void {  \n}")
	expect_equal(found.length(), 2)?
	expect_equal(found[0].code, "MSL001")?
	expect_equal(found[0].start, 16)?
	expect_equal(found[1].code, "MSL002")?
	expect_equal(found[1].start, 20)?
}

test "trailing whitespace inside a multi-line string is text" {
	src := "x := \"\"\"\n  a  \n\"\"\"\n"
	expect_equal(codes("main.ms", src).length(), 0)?
}

test "floor division reads like a comment" {
	src := "fn f(lo, hi Int) Int {\n\treturn (lo + hi) // 2\n}\n"
	expect_equal(codes("main.ms", src), ["MSL133"])?
	expect_equal(codes("main.ms", "total := 1 + 2 // 3\n").length(), 0)?
}

test "nested match is reported and the allowance silences it" {
	src := "fn f(a Int, b Int) Int {\n\treturn match a {\n\t\t1 => match b {\n\t\t\t2 => 3\n\t\t\t_ => 4\n\t\t}\n\t\t_ => 5\n\t}\n}\n"
	found := lint_source("main.ms", src)
	expect_equal(found.length(), 1)?
	expect_equal(found[0].code, "MSL107")?
	expect_equal(found[0].start, 50)?

	allowed := "fn f(a Int, b Int) Int {\n\treturn match a {\n\t\t// manuscript:allow-nested-match small table\n\t\t1 => match b {\n\t\t\t2 => 3\n\t\t\t_ => 4\n\t\t}\n\t\t_ => 5\n\t}\n}\n"
	expect_equal(codes("main.ms", allowed).length(), 0)?
}

test "markdown fences lint their code, as a module or as statements" {
	doc := "# T\n\n```ms\nfn f(a Int) Int {\n    return match a {\n        1 => match a {\n            _ => 1\n        }\n        _ => 2\n    }\n}\n```\n\n```ms\nx := match 1 {\n    1 => match 2 {\n        _ => 3\n    }\n    _ => 4\n}\n```\n"
	found := lint_source("doc.md", doc)
	expect_equal(found.length(), 2)?
	expect_equal(found[0].start, 63)?
	expect_equal(found[1].start, 160)?
}

test "findings print with their rule severity" {
	found := lint_source("main.ms", "x := 1 \n")
	printable := lint_printable("main.ms", found[0])
	expect_true(printable.warning)?
	expect_equal(printable.code, "MSL001")?
}
