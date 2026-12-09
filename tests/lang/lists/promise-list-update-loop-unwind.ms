// conform: tags=testing,tier-stdlib
// conform: phase=test
import (
	promise from "@std/concurrency/promise.ms",
	expect_equal from "@std/test/test.ms",
)

fn histogram(seed Int) Int! {
	var hist List[Int] = []
	for b in 0..16 { hist.append(0) }

	var x = seed
	i_end UInt := 1000

	for i in 0..i_end {
		x = (x * 48271) % 2147483647

		slot := (x % 16).to_uint64() or 0
		hist[slot] += 1
	}

	var total = 0
	for b in 0..16 { total += hist[b] * (b + 1) }
	return ok(total)
}

fn overflows_late(width UInt) Int! {
	var hist List[Int] = []
	for b in 0..8 { hist.append(0) }

	i_end UInt := 100
	for i in 0..i_end {
		hist[i % width] = hist[i % width] + 1
	}
	return ok(hist[0])
}

test "a task that updates a list in a loop gives the same answer as a direct call" {
	for seed in [1, 7, 99] {
		direct := histogram(seed).get_or(-1)
		p := promise(() => histogram(seed))
		expect_equal(p.wait().get_or(-2), direct)?
	}
}

test "a task that faults in the loop frees the list once" {
	width_list List[UInt] := [8, 20, 8, 20]

	for width in width_list {
		p := promise(() => overflows_late(width))
		expect_equal(p.wait().is_ok(), width == 8)?
	}
}
// expect-exit: 0
// expect-tests: passed=2 failed=0
