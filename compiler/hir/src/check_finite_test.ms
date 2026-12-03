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

test "a record that grows its own argument is reported at the field" {
	src := """
		type Grow[T] {
			next Grow[List[T]]
		}
	"""
	got := messages(src)
	expect_equal(got.length(), 1)?
	expect_true(
		got[0].starts_with(
			"recursive generic applications must preserve their parameters in Grow.next;"
		)
	)?
}

test "a record that keeps its argument, even inside a list, is accepted" {
	src := """
		type Tree[T] {
			value T
			children List[Tree[T]]
		}
	"""
	expect_equal(messages(src).length(), 0)?
}

test "each growing case field of an enum is named once" {
	src := """
		enum Tree[T] {
			Leaf(value T)
			Pair(left Tree[Int], right Tree[String])
		}
	"""
	got := messages(src)
	expect_equal(got.length(), 2)?
	expect_true(got[0].contains("in Tree.Pair.left;"))?
	expect_true(got[1].contains("in Tree.Pair.right;"))?
}

test "a cycle through two records reports the mention that grows, from either side" {
	src := """
		type B[T] {
			a A[List[T]]
		}

		type A[T] {
			b B[T]
		}
	"""
	got := messages(src)
	expect_equal(got.length(), 2)?
}

test "a recursive generic interface is reported and does not end the checker" {
	src := """
		interface I[T] {
			fn f(x I[List[T]]) Int
		}

		type Box[T] {
			v T
		}

		fn Box[T].f(x I[List[T]]) Int {
			return 1
		}

		fn main() Void {
			b := Box[Int](v: 1)
			i := I[Int](value: b)
		}
	"""
	got := messages(src)
	expect_true(got.any(m => m.contains("in I.f;")))?
	expect_true(
		got.any(
			m => m.starts_with(
				"I[Int] is an interface and cannot be constructed"
			)
		)
	)?
}
