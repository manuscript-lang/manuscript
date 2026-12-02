// ms: allow_effect std.fs.read
// ms: allow_effect std.env.read

import (
	expect_true from "@std/test/test.ms",

	hover from "./hover.ms",
	Position from "./text.ms",
)

fn shown(source String, line, character Int) String {
	path := "/tmp/ms-lsp-hover/main.ms"
	var overlay = Map[String, String]()
	overlay[path.clone()] = source.clone()
	return hover(path, source, overlay, Position(line, character))
}

test "a parameter reads as its annotation and a local as its initializer's type" {
	source := "fn f(count Int) Int {\n\ttotal := count + 1\n\treturn total\n}\n\nfn main() Void {\n\tprint(f(1))\n}\n"
	expect_true(shown(source, 0, 6).contains("count Int\\n"))?
	expect_true(shown(source, 1, 12).contains("count Int"))?
	expect_true(shown(source, 1, 2).contains("total Int"))?
	expect_true(shown(source, 2, 9).contains("total Int"))?
}
