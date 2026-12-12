import (
	expect_equal from "@std/test/test.ms",

	fstr_body, fstr_expression, fstr_interpolations from "./fstring.ms",
)

test "an f-text body lists its interpolations and skips \\u{..} escapes and quoted braces" {
	body := fstr_body("f\"a{x}\\u{41}{m[\"}\"]}\"")
	found := fstr_interpolations(body)
	expect_equal(
		found.map(
			f => body.slice(
				(f.open + 1).to_uint64_wrapping(), f.close.to_uint64_wrapping()
			)
		),
		["x", "m[\"}\"]"],
	)?
}

test "an interpolation's tree is placed where its text is written" {
	token := "f\"ab{k}\""
	body := fstr_body(token)
	found := fstr_interpolations(body)
	ast := fstr_expression(body, found[0], 0, 10)
	expect_equal(ast.span(ast.decls[0]).start, 15)?
}
