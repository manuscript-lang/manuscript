import (
	expect_equal, expect_true from "@std/test/test.ms",

	NK_ENUM_DECL,
	NK_FN_DECL,
	NK_IMPORT_DECL,
	NK_INTERFACE_DECL,
	NK_TYPE_DECL from "./ast.ms",
	parse from "./parser.ms",
	DiagNote, Diagnostic, Span from "./span.ms",
)

test "parses arrow function and block function with control flow" {
	src := """
		fn add(a Int, b Int) Int => a + b

		fn main() Int {
			var acc = 0
			var i = 0
			while i < 5 {
				acc += add(i, 1)
				i += 1
			}
			return acc
		}
	"""
	ast := parse(0, src)
	expect_equal(ast.diags.length(), 0)?
	expect_equal(ast.decls.length(), 2)?
	expect_true(ast.tag(ast.decls[0]) == NK_FN_DECL)?
	expect_true(ast.tag(ast.decls[1]) == NK_FN_DECL)?
}

test "parses full Manuscript declarations and expressions" {
	src := """
		import (
			a,
			b as c,
		) from "@std/core.ms"

		export type Box[T = Int] {
			value T
			label String = "default"
		}

		export enum Shape {
			Circle(r Float)
			Empty
		}

		export interface Named {
			fn name() String
		}

		export fn move(x Int, f (fn(Int) Bool)? = null) Int {
			{value, label} := Box(value: x)
			var out = value
			match Shape.Empty {
				Circle(_) => out += 1
				Empty => void
			}
			_cb := (var s) => s
			_fn := fn(v Int) => return v + 1
			return out
		}
	"""
	ast := parse(0, src)
	expect_equal(ast.diags.length(), 0)?
	expect_equal(ast.decls.length(), 5)?
	expect_true(ast.tag(ast.decls[0]) == NK_IMPORT_DECL)?
	expect_true(ast.tag(ast.decls[1]) == NK_TYPE_DECL)?
	expect_true(ast.tag(ast.decls[2]) == NK_ENUM_DECL)?
	expect_true(ast.tag(ast.decls[3]) == NK_INTERFACE_DECL)?
	expect_true(ast.tag(ast.decls[4]) == NK_FN_DECL)?
}

test "parses decimals, compound bounds, destructuring, and extern structs" {
	src := """
		extern type Opaque {
			id Int
			...
		}

		fn var hold Box[T Hashable & Clonable].update(var hold cursor Int) Void {
			var (
				price = 12.50d
				pos = +1
			)
			var [a, b] = [1, 2]
			[c, d] := [3, 4]
			{x, y} := Pair(x: 1, y: 2)
			for [k, v] in entries {
				void k
			}
			_f := ([p, q]) => void p
			_g := fn(v) Void { return }
			_h := mapped[Key(0, "lookup")]
			_m := map_from_entries[Int, Int]
			void price
			void pos
			void a
			void b
			void c
			void d
			void x
			void y
		}
	"""
	ast := parse(0, src)
	expect_equal(ast.diags.length(), 0)?
	expect_equal(ast.decls.length(), 2)?
}

test "Diagnostic defaults code and notes and accepts explicit values" {
	d_default := Diagnostic("parse", Span(0, 1, 2), "unexpected token")
	expect_equal(d_default.phase, "parse")?
	expect_equal(d_default.code, "")?
	expect_equal(d_default.notes.length(), 0)?

	note := DiagNote(Span(0, 0, 1), "opened here")
	d_full := Diagnostic(
		phase: "type",
		span: Span(1, 10, 15),
		message: "type mismatch",
		code: "MS3001",
		notes: [note],
	)
	expect_equal(d_full.phase, "type")?
	expect_equal(d_full.code, "MS3001")?
	expect_equal(d_full.notes.length(), 1)?
	expect_equal(d_full.notes[0].message, "opened here")?

	diags := [d_default, d_full]
	cloned := diags.clone()
	expect_equal(cloned.length(), 2)?
	expect_equal(cloned[1].code, "MS3001")?
	expect_equal(cloned[1].notes.length(), 1)?
}
