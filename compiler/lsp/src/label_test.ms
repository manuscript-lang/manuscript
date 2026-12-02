// ms: allow_effect std.fs.read
// ms: allow_effect std.env.read

import (
	expect_true from "@std/test/test.ms",

	label_hover from "./label_nav.ms",
	std_index_build from "./std_index.ms",
	Position from "./text.ms",
)

test "a label of a call of a prelude type shows its field" {
	source := "fn main() Void {\n\tfailed := Error(\"x\", kind: \"K\")\n}\n"
	found := label_hover(
		[],
		std_index_build(),
		"/tmp/probe.ms",
		source,
		Position(1, 24),
	)
	expect_true(found != null)?
	expect_true((found or "").contains("kind String"))?
}

test "a label of a call of a local function shows its parameter" {
	source := "fn make(n Int, scale Int = 1) Int {\n\treturn n * scale\n}\n\nfn main() Void {\n\tprint(make(1, scale: 2))\n}\n"
	found := label_hover(
		[],
		std_index_build(),
		"/tmp/probe.ms",
		source,
		Position(5, 17),
	)
	expect_true(found != null)?
	expect_true((found or "").contains("scale Int"))?
}
