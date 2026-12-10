// conform: tags=testing,tier-stdlib
// conform: phase=test
import expect_equal, expect_true from "@std/test/test.ms"

type Plain {
	n Int
}

fn smallest[T Comparable](hold values &List[T]) &T? {
	return values.min()
}

test "List operations written in Manuscript apply without an import" {
	expect_equal([4, 5].sum(), 9)?
	expect_equal([4, 5].min(), 4)?
	expect_equal([4, 5].max(), 5)?
	expect_equal([5, 4].sorted(), [4, 5])?
}

test "a comparator-less call and a comparator call share a name" {
	items := [Plain(3), Plain(1), Plain(2)]
	ordered := items.sorted((a, b) => a.n - b.n)
	expect_equal(ordered.map(p => p.n), [1, 2, 3])?

	var numbers = [2, 3, 1]
	numbers.sort()
	expect_equal(numbers, [1, 2, 3])?
	numbers.sort((a, b) => b - a)
	expect_equal(numbers, [3, 2, 1])?
}

test "the bound is carried through a generic function" {
	expect_equal(smallest(["b", "a"]), "a")?
	expect_true(smallest(List[UInt]()) == null)?
}

test "keys of a temporary list is built and released once" {
	expect_equal([7, 8, 9].keys(), [0, 1, 2])?
	expect_equal(["a", "b"].keys().length() + ["c"].keys().length(), 3)?
	expect_equal(List[UInt]().keys(), List[UInt]())?
}
// expect-exit: 0
// expect-tests: passed=4 failed=0
