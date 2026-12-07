// ms: allow_effect std.system.read
// ms: allow_effect std.fs.read
// ms: allow_effect std.env.read

import (
	working_directory from "@std/os/env.ms",
	expect_true from "@std/test/test.ms",

	canonical_path from "./analysis.ms",
	hover from "./hover.ms",
	StdIndex, std_index_build from "./std_index.ms",
	Position from "./text.ms",
)

fn shown(source String, line, character Int) String {
	path := canonical_path(f"{working_directory().get_or(".")}/src/hover_probe.ms")
	var overlay = Map[String, String]()
	overlay[path.clone()] = source.clone()
	return hover(path, source, overlay, StdIndex(), Position(line, character))
}

test "a parameter reads as its annotation and a local as its initializer's type" {
	source := "fn f(count Int) Int {\n\ttotal := count + 1\n\treturn total\n}\n\nfn main() Void {\n\tprint(f(1))\n}\n"
	expect_true(shown(source, 0, 6).contains("count Int\\n"))?
	expect_true(shown(source, 1, 12).contains("count Int"))?
	expect_true(shown(source, 1, 2).contains("total Int"))?
	expect_true(shown(source, 2, 9).contains("total Int"))?
}

test "a function reads as its header with the comment above it, a type as its keyword" {
	source := "// Doubles.\nexport fn double(value Int) Int {\n\treturn value * 2\n}\n\ntype Box[T] {\n\titem T\n}\n\nfn main() Void {\n\tprint(double(1))\n}\n"
	fn_text := shown(source, 10, 8)
	expect_true(
		fn_text.contains(
			"export fn double(value Int) Int\\n```\\n\\neffects: pure (ambient authority only)\\n\\nDoubles."
		)
	)?
	expect_true(shown(source, 5, 6).contains("type Box[T]"))?
}

test "an imported name reads as the declaration it comes from" {
	source := "import Bytes from \"@std/bytes.ms\"\n\nfn main() Void {\n\tx := Bytes\n}\n"
	expect_true(shown(source, 0, 8).contains("type Bytes"))?
}

test "a field reads as its type and a method as its declaration" {
	source := "type Box {\n\titem Int\n}\n\nfn Box.size() Int {\n\treturn self.item\n}\n\nfn main() Void {\n\tb := Box(item: 1)\n\tprint(b.item)\n\tprint(b.size())\n}\n"
	expect_true(shown(source, 10, 10).contains("item Int"))?
	expect_true(shown(source, 11, 10).contains("fn Box.size() Int"))?
}

test "a method of a bundled type reads as the declaration the standard library gives" {
	source := "fn main() Void {\n\titems := [1, 2]\n\tprint(items.length())\n}\n"
	path := canonical_path(f"{working_directory().get_or(".")}/src/hover_probe.ms")
	var overlay = Map[String, String]()
	overlay[path.clone()] = source.clone()

	text := hover(path, source, overlay, std_index_build(), Position(2, 15))
	expect_true(text.contains("fn List[T].length() Int"))?
}

test "a type parameter reads as itself and a built-in type as its declaration" {
	source := "fn first[T](items List[T]) T {\n\treturn items[0]\n}\n\nfn main() Void {\n}\n"
	path := canonical_path(f"{working_directory().get_or(".")}/src/hover_probe.ms")
	var overlay = Map[String, String]()
	overlay[path.clone()] = source.clone()

	index := std_index_build()
	type_param := hover(path, source, overlay, index, Position(0, 27))
	expect_true(type_param.contains("T T"))?

	built_in := hover(path, source, overlay, index, Position(0, 19))
	expect_true(built_in.contains("type List[T]"))?
}

test "an operation of a built-in type reads as a method of that type" {
	source := "fn main() Void {\n\tname := \"ab\"\n\tprint(name.starts_with(\"a\"))\n\tprint(name.clone())\n}\n"
	path := canonical_path(f"{working_directory().get_or(".")}/src/hover_probe.ms")
	var overlay = Map[String, String]()
	overlay[path.clone()] = source.clone()

	index := std_index_build()
	starts := hover(path, source, overlay, index, Position(2, 18))
	expect_true(starts.contains("fn String.starts_with(prefix String) Bool"))?

	cloned := hover(path, source, overlay, index, Position(3, 15))
	expect_true(cloned.contains("fn String.clone() String"))?
}

test "a field and an enum case read where they are declared" {
	source := "type Box {\n\t// The item.\n\titem Int\n}\n\nenum Kind {\n\tBig\n\tSmall(size Int)\n}\n\nfn main() Void {\n}\n"
	field := shown(source, 2, 2)
	expect_true(field.contains("item Int"))?
	expect_true(field.contains("The item."))?
	expect_true(shown(source, 7, 2).contains("Small Kind"))?
}

test "a loop variable reads as the type of what the loop walks" {
	source := "fn main() Void {\n\titems := [\"a\"]\n\tfor item in items {\n\t\tprint(item)\n\t}\n\tfor i in 0..2 {\n\t\tprint(i)\n\t}\n}\n"
	expect_true(shown(source, 2, 6).contains("item String"))?
	expect_true(shown(source, 5, 6).contains("i Int"))?
	expect_true(shown(source, 3, 9).contains("item String"))?
}

test "a lambda parameter reads as the type the call gives it" {
	source := "fn main() Void {\n\titems := [1, 2]\n\tbig := items.filter(n => n > 1)\n\tprint(big.length())\n}\n"
	expect_true(shown(source, 2, 21).contains("n Int"))?
}

test "a BytesBuilder reads as its own type, and its method as the declaration it has" {
	source := "import BytesBuilder from \"@std/bytes.ms\"\n\nfn main() Void {\n\tvar b = BytesBuilder()\n\tb.append(1)\n}\n"
	expect_true(shown(source, 3, 6).contains("b BytesBuilder"))?
	expect_true(shown(source, 4, 3).contains("BytesBuilder.append"))?
}

test "a local inside a generic struct method with its own type parameter reads its concrete type" {
	source := "type Box[T] {\n\tvalue T\n}\n\nfn Box[T].fold[U](init U, f fn(U, T) U) U {\n\tacc := f(init, self.value)\n\treturn acc\n}\n\nfn main() Void {\n\tb := Box(value: 5)\n\tprint(b.fold(10, fn(a, x Int) Int => a + x))\n}\n"
	text := shown(source, 5, 2)
	expect_true(text.contains("acc Int"))?
	expect_true(not text.contains("<error>"))?
}
