// ms: allow_effect std.fs.read

import (
	expect_equal, expect_true from "@std/test/test.ms",

	check_ast from "./check.ms",
	parse from "@syntax/parser.ms",
)

fn messages(src String) List[String] {
	hir := check_ast(parse(0, src))
	return hir.diags.map(d => d.message.clone())
}

test "an alias is its target, whatever the declaration order" {
	src := """
		fn total(rows Rows) Id => rows.length()
		type Rows = List[Id]
		type Id = Int
		fn main() Void {
			x Id := total([1, 2])
			void x
		}
	"""
	expect_equal(messages(src).length(), 0)?
}

test "a generic alias binds its parameters at each use" {
	src := """
		type Maybe[T] = T?
		type Pair[A, B] = Map[A, B]
		fn first(values Maybe[Int]) Int => values or 0
		fn size(pairs Pair[String, Int]) Int => pairs.length()
		fn main() Void {
			void first(null)
			void size(Map[String, Int]())
		}
	"""
	expect_equal(messages(src).length(), 0)?
}

test "a value of the wrong type for an alias is rejected as its target" {
	src := """
		type Id = Int
		fn main() Void {
			x Id := "no"
			void x
		}
	"""
	got := messages(src)
	expect_equal(got.length(), 1)?
	expect_true(got[0].contains("expected Int, found String"))?
}

test "an alias that names itself is reported once, where it is declared" {
	src := """
		type A = B
		type B = A
	"""
	got := messages(src)
	expect_equal(got.length(), 1)?
	expect_true(got[0].starts_with("type alias A refers to itself"))?
}

test "an alias used with the wrong number of arguments says how to write it" {
	src := """
		type Maybe[T] = T?
		fn f(x Maybe) Int => 0
	"""
	got := messages(src)
	expect_equal(got.length(), 1)?
	expect_equal(got[0], "alias Maybe takes 1 type arguments, found 0; write Maybe[T1]")?
}
