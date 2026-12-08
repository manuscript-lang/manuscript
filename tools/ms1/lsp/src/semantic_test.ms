import (
	expect_equal from "@std/test/test.ms",

	semantic_tokens from "./semantic.ms",
)

// The recorded session `tests/lsp/semantic`: the tokens the C server gives this text.
test "semantic tokens match the recorded session" {
	source := "// Points.\ntype Point {\n\tx Int\n\ty Int\n}\n\nenum Shade {\n\tDark\n}\n\nfn Point.sum() Int {\n\treturn self.x + self.y\n}\n\nfn scale(p Point, by Int) Int {\n\treturn p.sum() * by\n}\n\nfn main() Void {\n\tp := Point(x: 1, y: 2)\n\tprint(f\"{scale(p, 3)}\")\n\ts := Shade.Dark\n}\n"
	expect_equal(
		semantic_tokens(source),
		"{\"data\":[1,0,4,0,0,0,5,5,6,0,1,1,1,7,0,0,2,3,6,0,1,1,1,7,0,0,2,3,6,0,3,0,4,0,0,0,5,5,6,0,1,1,4,9,0,3,0,2,0,0,0,3,5,6,0,0,6,3,5,0,0,6,3,6,0,1,1,6,0,0,0,7,4,0,0,0,5,1,7,0,0,4,4,0,0,0,5,1,7,0,3,0,2,0,0,0,3,5,5,0,0,6,1,8,0,0,2,5,6,0,0,7,2,8,0,0,3,3,6,0,0,5,3,6,0,1,1,6,0,0,0,7,1,8,0,0,2,3,5,0,0,8,2,8,0,3,0,2,0,0,0,3,4,5,0,0,7,4,6,0,1,1,1,1,0,0,5,5,6,0,0,6,1,7,0,0,3,1,2,0,0,3,1,7,0,0,3,1,2,0,1,1,5,5,0,0,6,16,3,0,1,1,1,1,0,0,5,5,6,0,0,6,4,9,0]}",
	)?
}
