import (
	expect_equal, expect_true from "@std/test/test.ms",

	OCC_IMPORT,
	OCC_LOCAL,
	OCC_PARAM,
	OCC_TOP,
	OCC_TYPE_PARAM,
	import_names,
	occurrences from "./occurrences.ms",
	parse from "@syntax/parser.ms",
)

test "uses resolve to params, locals and top-level names; shadowing and scopes are respected" {
	source := "fn twice(n Int) Int {\n\treturn n + n\n}\n\nfn main() Void {\n\tx := twice(1)\n\tif true {\n\t\tx := 2\n\t\tprint(x)\n\t}\n\tprint(x)\n}\n"
	found := occurrences(parse(0, source), source)

	// twice: declaration at 3, call at line 5 resolves to it.
	call := found.filter(o => o.name == "twice" and o.start != o.def_start)
	expect_equal(call.length(), 1)?
	expect_equal(call[0].def_start, 3)?
	expect_equal(call[0].kind, OCC_TOP)?

	// both uses of `n` resolve to the parameter.
	uses := found.filter(o => o.name == "n" and o.start != o.def_start)
	expect_equal(uses.length(), 2)?
	expect_true(uses.all(o => o.kind == OCC_PARAM and o.def_start == 9))?

	// the inner `x` shadows the outer one only inside its block.
	xs := found.filter(o => o.name == "x" and o.start != o.def_start)
	expect_equal(xs.length(), 2)?
	expect_true(xs[0].def_start != xs[1].def_start)?
	expect_true(xs.all(o => o.kind == OCC_LOCAL))?
}

test "a name that resolves to nothing has no occurrence" {
	source := "fn main() Void {\n\tprint(missing)\n}\n"
	expect_equal(
		occurrences(parse(0, source), source).filter(
			o => o.name == "missing"
		).length(),
		0,
	)?
}

test "imported names are declared where they are bound and uses resolve to them" {
	source := "import (\n\tparse as read, stringify from \"@std/data/json.ms\",\n\tBytes from \"@std/bytes.ms\",\n)\n\nfn main() Void {\n\tx := read(\"1\")\n\tprint(stringify(x))\n}\n"
	names := import_names(parse(0, source), source)
	expect_equal(names.length(), 3)?
	expect_equal(names[0].spec, "@std/data/json.ms")?
	expect_equal(names[0].orig, "parse")?
	expect_equal(names[0].local, "read")?
	expect_equal(names[2].spec, "@std/bytes.ms")?

	found := occurrences(parse(0, source), source)
	use := found.filter(o => o.name == "read" and o.start != o.def_start)
	expect_equal(use.length(), 1)?
	expect_equal(use[0].kind, OCC_IMPORT)?
	expect_equal(use[0].def_start, names[0].local_start)?
}

test "type names resolve to declarations, type parameters and imports; built-in types resolve to nothing" {
	source := "import Bytes from \"@std/bytes.ms\"\n\ntype Box[T] {\n\titem T\n}\n\nfn wrap[T](value T, bytes Bytes, count Int) Box[T] {\n\treturn Box(item: value)\n}\n"
	found := occurrences(parse(0, source), source)
	boxes := found.filter(o => o.name == "Box" and o.start != o.def_start)
	expect_equal(boxes.length(), 2)?
	expect_equal(boxes[0].kind, OCC_TOP)?

	ts := found.filter(o => o.name == "T" and o.start != o.def_start)
	expect_equal(ts.length(), 3)?
	expect_true(ts.all(o => o.kind == OCC_TYPE_PARAM))?

	imported := found.filter(o => o.name == "Bytes" and o.start != o.def_start)
	expect_equal(imported.length(), 1)?
	expect_equal(imported[0].kind, OCC_IMPORT)?

	builtin := found.filter(o => o.name == "Int")
	expect_equal(builtin.length(), 1)?
	expect_equal(builtin[0].def_start, -1)?
}

test "match bindings are declared per arm and assignments resolve to the variable" {
	source := "enum Shape {\n\tCircle(radius Int)\n\tDot\n}\n\nfn area(shape Shape) Int {\n\tvar total = 0\n\tmatch shape {\n\t\tCircle(radius) => total = radius\n\t\tDot => total = 1\n\t}\n\treturn total\n}\n"
	found := occurrences(parse(0, source), source)
	radius := found.filter(o => o.name == "radius" and o.kind == OCC_LOCAL)
	expect_equal(radius.length(), 2)?
	expect_equal(radius[0].def_start, radius[1].def_start)?

	total := found.filter(o => o.name == "total" and o.start != o.def_start)
	expect_equal(total.length(), 3)?
}

test "a function declared in a block is a local, and its parameters resolve in its body" {
	source := "fn main() Void {\n\tfn twice(n Int) Int {\n\t\treturn n + n\n\t}\n\tprint(twice(1))\n}\n"
	found := occurrences(parse(0, source), source)

	calls := found.filter(o => o.name == "twice" and o.start != o.def_start)
	expect_equal(calls.length(), 1)?
	expect_equal(calls[0].kind, OCC_LOCAL)?

	uses := found.filter(o => o.name == "n" and o.start != o.def_start)
	expect_equal(uses.length(), 2)?
	expect_true(uses.all(o => o.kind == OCC_PARAM))?
}
