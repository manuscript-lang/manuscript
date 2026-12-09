// conform: tags=testing,tier-core
// conform: phase=test
import expect_equal from "@std/test/test.ms"

// A list built with a length the checker cannot see: the first access at an index
// checks it, and a later access at the same index, even on the updated list, needs no
// check of its own.
fn filled(n UInt) UInt {
	zeros List[UInt] := [0]
	var xs = zeros.repeated(n)
	var total UInt = 0

	for i in 0..n {
		xs[i] = i * 2
		total += xs[i] + xs[i]
	}

	return total
}

fn after_clone(n UInt) UInt {
	ones List[UInt] := [1]
	var xs = ones.repeated(n)
	var ys = xs.clone()
	var total UInt = 0

	for i in 0..n {
		ys[i] = xs[i] + i
		total += ys[i]
	}

	return total
}

test "an access that has run guards a later access at the same index" {
	expect_equal(filled(5), 40)?
	expect_equal(filled(0), 0)?
	expect_equal(after_clone(4), 10)?
}
// expect-exit: 0
// expect-tests: passed=1 failed=0
