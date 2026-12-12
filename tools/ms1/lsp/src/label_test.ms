// ms: allow_effect std.fs.read
// ms: allow_effect std.env.read

import (
	read_file from "@std/os/fs.ms",
	expect_true from "@std/test/test.ms",

	hover from "./hover.ms",
	interface_member_hover, label_hover from "./label_nav.ms",
	std_index_build from "./std_index.ms",
	Position from "./text.ms",
)

test "a label of a call of a prelude type shows its field" {
	source := "fn main() Void {\n\tfailed := Error(\"x\", kind: \"K\")\n}\n"
	found := label_hover(
		[], std_index_build(), "/tmp/probe.ms", source, Position(1, 24)
	)
	expect_true(found != null)?
	expect_true((found or "").contains("kind String"))?
}

test "a label of a call of a local function shows its parameter" {
	source := "fn make(n Int, scale Int = 1) Int {\n\treturn n * scale\n}\n\nfn main() Void {\n\tprint(make(1, scale: 2))\n}\n"
	found := label_hover(
		[], std_index_build(), "/tmp/probe.ms", source, Position(5, 17)
	)
	expect_true(found != null)?
	expect_true((found or "").contains("scale Int"))?
}

test "a top-level constant and a function declared in a block show their types" {
	source := "esc := \"x\"\n\nfn main() Void {\n\tfn twice(n Int) Int {\n\t\treturn n + n\n\t}\n\tprint(twice(1))\n\tprint(esc)\n}\n"
	std := std_index_build()
	files := {"/tmp/probe.ms": source.clone()}
	constant := hover("/tmp/probe.ms", source, files, std, Position(0, 0))
	expect_true(constant.contains("esc String"))?

	local := hover("/tmp/probe.ms", source, files, std, Position(6, 8))
	expect_true(local.contains("twice fn(Int) Int"))?

	param := hover("/tmp/probe.ms", source, files, std, Position(4, 10))
	expect_true(param.contains("n Int"))?
}

test "a generic body that nothing instantiates still shows its types" {
	source := "type Box[T] {\n\titems List[T?] = []\n\tsize Int = 0\n}\n\nfn Box[T].count() Int {\n\treturn self.size + self.items.length()\n}\n\nfn first[T](items List[T]) T {\n\treturn items[0]\n}\n"
	std := std_index_build()
	files := {"/tmp/probe.ms": source.clone()}
	field := hover("/tmp/probe.ms", source, files, std, Position(6, 14))
	expect_true(field.contains("size Int"))?

	items := hover("/tmp/probe.ms", source, files, std, Position(10, 9))
	expect_true(items.contains("items List[T]"))?
}

test "self, not and the functions an interface lists show their types" {
	source := "interface Sink {\n\tfn write(data String) Void!\n}\n\ntype Box {\n\tdone Bool = false\n}\n\nfn Box.finished() Bool {\n\treturn not self.done\n}\n\nfn main() Void {\n\tprint(Box().finished())\n}\n"
	std := std_index_build()
	files := {"/tmp/probe.ms": source.clone()}
	member := interface_member_hover(source, Position(1, 5))
	expect_true((member or "").contains("fn write(data String) Void!"))?

	itself := hover("/tmp/probe.ms", source, files, std, Position(9, 13))
	expect_true(itself.contains("self Box"))?

	negated := hover("/tmp/probe.ms", source, files, std, Position(9, 9))
	expect_true(negated.contains("not Bool"))?
}

test "a label of a built-in collection constructor shows its field" {
	source := "fn main() Void {\n\tnext := List[String](reserve: 4)\n}\n"
	found := label_hover(
		[], std_index_build(), "/tmp/probe.ms", source, Position(1, 26)
	)
	expect_true(found != null)?
	expect_true((found or "").contains("reserve Int?"))?
}

test "a local of a generic method of the collections shows its type" {
	path := "/home/user/manuscript/src/stdlib/collections/collections.ms"
	source := read_file(path).wait()?.decode_utf8() or ""
	files := {path.clone(): source.clone()}
	at := source.index_of("var acc = initial") or 0
	line := source.slice(0, at).split("\n").length().to_int_wrapping() - 1
	found := hover(path, source, files, std_index_build(), Position(line, 5))
	expect_true(found.contains("acc A"))?
}

test "a method called on a bounded type variable shows the bound's declaration" {
	source := "fn order[T Comparable & Clonable](a, b T) Int {\n\treturn a.compare(b)\n}\n"
	files := {"/tmp/probe.ms": source.clone()}
	found := hover("/tmp/probe.ms", source, files, std_index_build(), Position(1, 12))
	expect_true(found.contains("compare"))?
	expect_true(found.contains("fn(T) Int"))?
}

test "a label of a call in a module that imports names finds its field" {
	path := "/home/user/manuscript/src/stdlib/collections/collections.ms"
	source := read_file(path).wait()?.decode_utf8() or ""
	at := source.index_of("kind: \"EINVAL\"") or 0
	line := source.slice(0, at).split("\n").length().to_int_wrapping() - 1
	column := source.slice(0, at).split("\n").last() or ""
	found := label_hover(
		[], std_index_build(), path, source,
		Position(line, (column.length() + 1).to_int_wrapping())
	)
	expect_true(found != null)?
}
