// conform: tags=testing,tier-stdlib
// conform: phase=test
import (
	panic from "@std/core.ms",
	expect_equal, expect_false, fail from "@std/test/test.ms",
)

enum Expr {
	Num(value Int)
	Add(left, right Expr)
	Neg(inner Expr)
}

fn evaluate(expr &Expr) Int {
	match expr {
		Num(value) => return value
		Add(left, right) => return evaluate(left) + evaluate(right)
		Neg(inner) => return -evaluate(inner)
	}
}

enum Tree[T] {
	Leaf(value T)
	Branch(left, right Tree[T])
}

enum Forest {
	Empty
	More(tree MutualTree)
}

type MutualTree {
	value Int
	rest Forest
}

type Node {
	value Int
	next Node?
}

type DefaultNode {
	value Int
	next DefaultNode?
}

type Link {
	value Int
	next Link?
}

fn Link.equals(other &Link) Bool {
	return self.value == other.value
}

fn Link.hash() Int => return self.value

test "recursive alternatives construct match compare and clone" {
	expr := Expr.Add(left: Expr.Num(7), right: Expr.Neg(Expr.Num(2)))
	expect_false(evaluate(expr.clone()) != 5 or expr != expr.clone())?

	tree := Tree[Int].Branch(left: Tree[Int].Leaf(1), right: Tree[Int].Leaf(2))
	(
		expect_equal(
			tree,
			Tree[Int].Branch(
				left: Tree[Int].Leaf(1),
				right: Tree[Int].Leaf(2),
			),
		)?
	)

	forest := Forest.More(MutualTree(value: 3, rest: Forest.Empty))

	match forest {
		More(first) => {
			(expect_false(first.value != 3 or first.rest != Forest.Empty)?)
		}
		Empty => return fail("lost mutual tree")
	}
}

test "recursive records clone into independent storage" {
	child := Node(value: 2, next: null)
	root := Node(value: 1, next: child.clone())
	var alias = root.clone()
	var copy = root.clone()
	alias.value = 3

	var inner = (copy.next or panic("called get() on null")).clone()
	inner.value = 4
	copy.next = inner
	(
		expect_false(
			root.value != 1 or alias.value != 3 or (
				copy.next
				or panic("called get() on null")
			).value != 4 or child.value != 2
		)?
	)
	copy.next = null
	expect_false(root.next == null)?
}

test "recursive structural equality checks nested and unequal fields" {
	var left = Node(value: 1, next: null)
	var right = Node(value: 1, next: null)
	left.next = left.clone()
	right.next = right.clone()
	expect_equal(left.clone(), right.clone())?

	var copy = left.clone()
	var inner = (copy.next or panic("called get() on null")).clone()
	inner.value = 2
	copy.next = inner
	(expect_false(left.value != 1 or copy.value != 1 or left == copy or left != right)?)

	var a = Node(value: 1, next: null)
	b := Node(value: 1, next: a.clone())
	a.next = b
	expect_false(right == a)?
}

test "recursive domain hashing uses explicit implementations" {
	var left = Link(value: 7, next: null)
	var right = Link(value: 7, next: null)
	left.next = left.clone()
	right.next = right.clone()
	expect_false(left != right or left.hash() != right.hash())?

	var values = Map[Link, Int]()
	values.add(key: left.clone(), value: 9)

	var members = Set[Link]([left.clone()])
	(
		expect_false(
			(
				values.get(right.clone())
				or panic("called get() on null")
			) != 9 or not members.contains(right.clone())
		)?
	)
	values.add(key: right.clone(), value: 10)
	members.add(right.clone())
	(
		expect_false(
			values.length() != 1 or members.length() != 1 or (
				values.get(left.clone())
				or panic("called get() on null")
			) != 10
		)?
	)
}

test "recursive defaults construct independent complete objects" {
	var first = DefaultNode(value: 1)
	second := DefaultNode(value: 2)
	first.next = first.clone()
	(
		expect_false(
			(second.next != null) or (
				first.next
				or panic("called get() on null")
			).value != 1
		)?
	)
}

type Entry {
	name String
	nickname String?
}

type Person {
	primary Entry?
}

enum NestedNullable {
	Value(value Int??)
}

type NestedResult {
	value Int!!
}

type Box[T] {
	value T
}

type Pair[T, U] {
	first T
	second U
}

test "finite nested generic composition constructs and extracts values" {
	person := Person(Entry(name: "Ada", nickname: "A"))
	(
		expect_equal(
			(
				person.primary
				or panic("called get() on null")
			).nickname or panic("called get() on null"),
			"A",
		)?
	)

	four Int? := 4
	nested_four Int?? := four
	optional := NestedNullable.Value(nested_four)

	match optional {
		Value(value) => {
			expect_equal(value or panic("called get() on null"), 4)?
		}
	}

	result := NestedResult(ok(ok(5)))

	inner := match result.value {
		ok(inner) => inner.clone()
		error(_) => return fail("unexpected outer result error")
	}

	match inner {
		ok(value) => {
			expect_equal(value, 5)?
		}
		error(_) => return fail("unexpected inner result error")
	}

	box := Box(Box(6))
	expect_equal(box.value.value, 6)?

	inner_text String? := "nested"
	pair Pair[Int?, String??] := Pair(first: 7, second: inner_text)
	(
		expect_false(
			(pair.first or panic("called get() on null")) != 7 or (
				pair.second
				or panic("called get() on null")
			) != "nested"
		)?
	)
}
// expect-exit: 0
// expect-tests: passed=6 failed=0
