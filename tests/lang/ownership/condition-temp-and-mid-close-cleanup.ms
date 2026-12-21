// conform: tags=ownership,testing,tier-io
// conform: phase=test
import (
	panic from "@std/core.ms",
	expect_equal, expect_error, expect_fault from "@std/test/test.ms",
)

// Regression tests for:
// - `while` condition temporaries dropped on every iteration
// - `if x := expr` condition temporaries dropped on then/else/early-return/break
// - mid-function `Closeable` error return dropping live non-resource locals and
//   respecting partial field moves / borrowed resources without double-close
// - moving a resource-field holder into an escaping closure clearing res_field_mask
type Tracker {
	id Int
	fail Bool
	label String
}

fn move Tracker.close() Void! {
	if self.fail { return error(Error("boom")) }
}

type Pair {
	first, second Tracker
}

fn make_long_label(n Int) String {
	return f"temporary-heap-string-{n}-long-enough-to-allocate-on-heap"
}

fn maybe_err(n Int) String! {
	if n % 2 == 0 { return ok(make_long_label(n)) }
	return error(Error(make_long_label(n)))
}

fn early_return_if_binding(n Int) Bool {
	if s := maybe_err(n) {
		return s.length() > 0
	} else {
		return false
	}
}

fn mid_close_drops_locals(borrowed &Tracker) Void! {
	keep := make_long_label(42)
	var items = [make_long_label(1), make_long_label(2)]
	var p = Pair(
		first: Tracker(id: 1, fail: false, label: make_long_label(10)),
		second: Tracker(id: 2, fail: false, label: make_long_label(20))
	)
	moved := p.first
	void moved.id
	void borrowed.id

	if true {
		failing := Tracker(id: 3, fail: true, label: make_long_label(30))
		void failing.id
	}

	void keep.length()
	void items.length()
	return ok(void)
}

fn move_pair_to_closure_then_fault() Void {
	p := Pair(
		first: Tracker(id: 1, fail: false, label: make_long_label(10)),
		second: Tracker(id: 2, fail: false, label: make_long_label(20))
	)
	f := () => p.first.id + p.second.id
	panic("unwind after move")
	void f()
}

test "while and if-binding condition temporaries are cleaned up" {
	var i = 0
	var hits = 0

	while make_long_label(i).length() > 0 and i < 20 {
		if s := maybe_err(i) {
			if s.length() > 10 { hits += 1 }

			if i == 18 {
				i += 1
				break
			}
		} else {
			i += 1
			continue
		}

		i += 1
	}

	expect_equal(hits, 10)?
	expect_equal(early_return_if_binding(0), true)?
	expect_equal(early_return_if_binding(1), false)?
}

test "mid-function close error drops locals and skips borrowed/moved fields" {
	b := Tracker(id: 0, fail: false, label: make_long_label(0))
	err := expect_error(mid_close_drops_locals(b))?
	expect_equal(err.message, "boom")?
}

test "escaping closure move clears res_field_mask on unwind" {
	void expect_fault(() => move_pair_to_closure_then_fault())?
}
// expect-exit: 0
// expect-tests: passed=3 failed=0
