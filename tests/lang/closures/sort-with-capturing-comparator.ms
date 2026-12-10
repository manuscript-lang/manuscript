// conform: tags=testing,tier-stdlib
// conform: phase=test
import expect_equal from "@std/test/test.ms"

// A comparator that captures a variable is called from the generated sort thunk instead
// of being inlined into it (its `closure.cap` reads need the closure's own layout).
// Capturing lambdas, nested functions and capture-free comparators must all sort the
// same way.
type Task {
	name String
	priority Int
}

fn by_length(a, b &String) Int {
	return (a.length().to_int() or 0) - (b.length().to_int() or 0)
}

test "a lambda that captures a map orders by the looked-up counts" {
	var freq = Map[String, Int]()
	freq.add("the", 3)
	freq.add("fox", 1)
	freq.add("dog", 2)

	words := ["fox", "the", "dog"].sorted(
		compare: fn(a, b &String) Int => return (freq[b] - freq[a])
	)
	expect_equal(words, ["the", "dog", "fox"])?
}

test "a nested function that captures a scalar sorts strings" {
	direction := -1
	fn by_len(a, b &String) Int {
		return ((a.length().to_int() or 0) - (b.length().to_int() or 0)) * direction
	}
	words := ["a", "ccc", "bb"].sorted(compare: by_len)
	expect_equal(words, ["ccc", "bb", "a"])?
}

test "a captured weight orders records and integers" {
	weight := 10
	tasks := [Task(name: "b", priority: 2), Task(name: "a", priority: 1)].sorted(
		compare: fn(x, y &Task) Int => return (
			x.priority * weight - y.priority * weight
		)
	)
	expect_equal(tasks[0].name, "a")?

	offset := 100
	ints := [3, 1, 2].sorted(
		compare: fn(x, y Int) Int => return ((y + offset) - (x + offset))
	)
	expect_equal(ints, [3, 2, 1])?
}

test "a capture-free comparator still sorts" {
	expect_equal(["ccc", "a", "bb"].sorted(compare: by_length), ["a", "bb", "ccc"])?

	plain := ["b", "a"].sorted(compare: fn(a, b &String) Int => return a.compare(b))
	expect_equal(plain, ["a", "b"])?
}
// expect-exit: 0
// expect-tests: passed=4 failed=0
