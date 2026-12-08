import (
	expect_equal, expect_true from "@std/test/test.ms",

	ApiDecl, ApiMember, ApiModule, StdSource, guide_build from "./guide.ms",
)

SOURCE String := """
// A growable box.
export type Box[T Clonable] {
	// What it holds.
	value T
	limit Int?
}

// Reads the value.
// ms: effect std.fs.read
export fn read(path String, max Int? = null, var out List[String]) String! {
	return ""
}

fn Box[T].size() Int { ... }

fn var Box[T].put(move value T) Void { ... }

fn Box[T Comparable].largest(other Box[T]) T { ... }

// The names a thing goes by.
export interface Named {
	// Returns the name.
	fn name() String
	move fn close() Void
}

export enum Shape {
	Dot
	// A rectangle.
	Rect(
		// Width.
		w Int,
		h Int,
	)
}

export opaque type Handle {
}

export mode_names := 3

hidden := 1
"""

fn find_decl(modules List[ApiModule], path, name String) ApiDecl {
	for m in modules {
		if m.path != path { continue }

		for d in m.decls {
			if d.name == name { return d.clone() }
		}
	}

	return ApiDecl("", "", "", "")
}

fn lines(members List[ApiMember]) List[String] {
	return members.map(m => f"{m.kind} {m.name}: {m.signature}")
}

test "documents declarations and module paths" {
	modules := guide_build(
		[
			StdSource("core/box.ms", SOURCE.clone()),
			StdSource("internal/skip.ms", SOURCE.clone()),
		]
	)
	paths := modules.map(m => m.path.clone())
	expect_true(paths.contains("@std/box.ms"))?
	expect_true(not paths.contains("@std/internal/skip.ms"))?
	expect_equal(paths[0], "prelude")?

	read := find_decl(modules, "@std/box.ms", "read")
	expect_equal(read.kind, "fn")?
	expect_equal(
		read.declaration,
		"fn read(path String, max Int? = null, var out List[String]) Result[String, Error] { ... }\n",
	)?
	expect_equal(read.effects, ["std.fs.read"])?
	expect_equal(read.doc, "Reads the value.")?
}

test "folds bodiless methods into the type and lists them as members" {
	modules := guide_build([StdSource("box.ms", SOURCE.clone())])
	box := find_decl(modules, "@std/box.ms", "Box")
	expect_equal(box.kind, "type")?
	expect_equal(
		box.declaration,
		"type Box[T Clonable] {\n    value T\n    limit Int? = null\n}\n\nfn Box[T].size() Int { ... }\nfn var Box[T].put(move value T) Void { ... }\nfn Box[T].largest(other Box[T]) T { ... }\n",
	)?
	expect_equal(
		lines(box.members),
		[
			"field limit: limit Int? = null", "field value: value T",
			"operation largest: fn largest(other Box[T]) T { ... }",
			"operation put: var fn put(move value T) Void { ... }",
			"operation size: fn size() Int { ... }"
		],
	)?
	expect_equal(box.members[1].doc, "What it holds.")?
}

test "documents interfaces, enums and opaque types" {
	modules := guide_build([StdSource("box.ms", SOURCE.clone())])
	named := find_decl(modules, "@std/box.ms", "Named")
	expect_equal(
		named.declaration,
		"interface Named {\n    fn name() String\n    move fn close() Void\n}\n",
	)?
	expect_equal(
		lines(named.members),
		[
			"operation close: move fn close() Void", "operation name: fn name() String"
		],
	)?
	expect_equal(named.members[1].doc, "Returns the name.")?

	shape := find_decl(modules, "@std/box.ms", "Shape")
	expect_equal(shape.kind, "alternative")?
	expect_equal(
		shape.declaration,
		"enum Shape {\n    Dot\n    Rect(w Int, h Int)\n}\n",
	)?
	expect_equal(
		lines(shape.members),
		[
			"case Dot: Dot", "case Rect: Rect(w Int, h Int)", "field Rect.h: h Int",
			"field Rect.w: w Int"
		],
	)?
	expect_equal(shape.members[1].doc, "A rectangle.")?
	expect_equal(shape.members[3].doc, "Width.")?

	handle := find_decl(modules, "@std/box.ms", "Handle")
	expect_true(handle.opaque)?
	expect_equal(handle.declaration, "opaque type Handle {\n}\n")?
	expect_equal(find_decl(modules, "@std/box.ms", "mode_names").kind, "constant")?
}

test "lists a method with its own body as an implementation with its receiver" {
	source := """
		export type Pile[T] {
			count Int
		}

		fn Pile[T Clonable].copy() Pile[T] {
			return self.clone()
		}

		fn Pile[T].total() Int {
			return self.count
		}
	"""
	modules := guide_build([StdSource("pile.ms", source)])
	pile := find_decl(modules, "@std/pile.ms", "Pile")
	expect_equal(pile.declaration, "type Pile[T] {\n    count Int\n}\n")?
	expect_equal(
		lines(pile.members),
		[
			"field count: count Int",
			"operation copy: // Receiver: Pile[T]; T Clonable\nfn copy() Pile[T]",
			"operation total: fn total() Int"
		],
	)?
}
