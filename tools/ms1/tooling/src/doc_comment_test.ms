import (
	expect_equal from "@std/test/test.ms",

	declaration_comment, declared_effects, leading_comment from "./doc_comment.ms",
)

test "leading comment joins the // lines above a declaration" {
	src := "import a from \"x.ms\"\n\n// Parses text.\n// Returns a value.\nfn parse(text String) Int { ... }\n"
	at := src.index_of("parse") or 0
	expect_equal(
		leading_comment(src, at.to_int_wrapping()), "Parses text.\nReturns a value."
	)?
}

test "leading comment skips ms directives and stops at a blank line" {
	src := "// Not docs.\n\n// Reads it.\n// ms: effect std.fs.read\nexport fn read() Int { ... }\n"
	at := src.index_of("export fn") or 0
	expect_equal(leading_comment(src, at.to_int_wrapping()), "Reads it.")?
	expect_equal(declared_effects(src, at.to_int_wrapping()), ["std.fs.read"])?
}

test "leading comment falls back to a trailing comment" {
	src := "fn parse() Int  // Parses it.\n"
	expect_equal(leading_comment(src, 3), "Parses it.")?
}

test "a name inside a parameter list is not the declaration" {
	src := "// Docs.\nfn a(\n\tx Int,\n) Int { ... }\n"
	at := src.index_of("x Int") or 0
	expect_equal(leading_comment(src, at.to_int_wrapping()), "")?
}

test "block comments lose their markers and common indentation" {
	src := "/*\nParses text.\n  Indented.\n*/\nfn parse() Int { ... }\n"
	at := src.index_of("fn parse") or 0
	expect_equal(
		leading_comment(src, at.to_int_wrapping()), "Parses text.\n  Indented."
	)?
}

test "declaration_comment reads the block above at any indentation and trims it" {
	src := "type T {\n\t// The size.\n\tsize Int\n}\n"
	at := src.index_of("size Int") or 0
	expect_equal(declaration_comment(src, at.to_int_wrapping(), 3), "The size.")?
	expect_equal(declaration_comment(src, at.to_int_wrapping(), 1), "")?
}
