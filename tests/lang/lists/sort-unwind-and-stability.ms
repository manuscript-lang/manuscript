// conform: tags=lists,records,strings,stdlib-testing,testing,tier-core
// conform: phase=test
import (
	promise from "@std/concurrency/promise.ms",
	panic from "@std/core.ms",
	expect_equal from "@std/test/test.ms",
)

type Item {
	key, seq Int
	payload String
}

fn make_items(n Int) List[Item] {
	return (0..n).map(i => Item((n - i) % 13, i, f"heap-allocated-payload-string-{i}"))
}

fn sort_and_panic_after(n, limit Int) Int! {
	var items = make_items(n)
	var calls = 0

	items.sort(
		(a, b) => {
			calls += 1
			if calls == limit { panic("comparator failed") } return a.key - b.key
		}
	)

	return ok(items.length().to_int() or 0)
}

test "in-place sort is stable across forward and backward merges" {
	for n in [0, 1, 2, 17, 24, 25, 37, 63, 100, 300] {
		var items = make_items(n)
		items.sort((a, b) => a.key - b.key)
		expect_equal(items.length().to_int() or 0, n)?

		for i in 1..items.length() {
			prev := items[i - 1]
			cur := items[i]
			expect_equal(prev.key <= cur.key, true)?
			if prev.key == cur.key {
				expect_equal(prev.seq < cur.seq, true)?
			}
		}
	}
}

test "panicking comparator during run sort and merges unwinds without double-free or leak" {
	// Exercise panics during insertion sort (early), forward merge (mid), and backward
	// merge (late).
	var failed = 0

	for limit in [5, 20, 80, 140, 220] {
		p := promise(() => sort_and_panic_after(70, limit))
		if not p.wait().is_ok() { failed += 1 }
	}

	expect_equal(failed, 5)?
}
// expect-exit: 0
// expect-tests: passed=2 failed=0
