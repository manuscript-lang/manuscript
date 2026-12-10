// conform: tags=testing,tier-stdlib
// conform: phase=test
import expect_equal from "@std/test/test.ms"

// A function type may take a parameter `var`: a call through the value passes the
// caller's variable by address, and the callee changes it in place.

fn push_one(var values &List[Int]) Void {
	values.append(1)
}

fn bump(var count &Int, by Int) Void {
	count += by
}

type Hooks {
	change fn(var &List[Int]) Void
}

type Bag {
	items List[Int]
}

fn apply(change fn(var &List[Int]) Void, var values &List[Int]) Void {
	change(values)
}

test "a named function with a var parameter is a function value" {
	var values List[Int] = []
	change fn(var &List[Int]) Void := push_one
	change(values)
	change(values)
	expect_equal(values, [1, 1])?
}

test "a lambda declares a var parameter" {
	var values = [7]
	drop_all := fn(var xs &List[Int]) {
		xs = []
	}
	drop_all(values)
	expect_equal(values.length(), 0)?
}

test "a var parameter of a scalar type changes the caller's variable" {
	var count = 1
	add := fn(var n &Int, by Int) {
		n += by
	}
	add(count, 2)
	bump(count, 3)
	expect_equal(count, 6)?
}

test "a var parameter passes through a function parameter" {
	var values = [5]
	apply(push_one, values)
	apply(fn(var xs &List[Int]) => xs.append(2), values)
	expect_equal(values, [5, 1, 2])?
}

test "a var parameter changes a field in place" {
	var bag = Bag(items: [])
	change fn(var &List[Int]) Void := push_one
	change(bag.items)
	expect_equal(bag.items, [1])?
}

test "a function value in a field takes a var argument" {
	var values List[Int] = []
	hooks := Hooks(change: push_one)
	hooks.change(values)
	expect_equal(values, [1])?
}

fn twice(change fn(var &List[Int]) Void, var values &List[Int]) Void {
	// `values` is this function's own var parameter, passed on by address again.
	change(values)
	change(values)
}

test "a var parameter is passed on through another function value" {
	var values List[Int] = []
	twice(push_one, values)
	expect_equal(values, [1, 1])?
}

test "a var parameter of a one-owner value is not copied" {
	var words = ["a"]
	extend := fn(var xs &List[String], more &List[String]) {
		xs.extend(more)
	}
	extend(words, ["b", "c"])
	expect_equal(words, ["a", "b", "c"])?
}
// expect-exit: 0
// expect-tests: passed=8 failed=0
