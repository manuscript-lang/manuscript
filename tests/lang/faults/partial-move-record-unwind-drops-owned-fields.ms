// conform: tags=testing,scope-cleanup,tier-core
// conform: phase=test
// Unwinding a resource-holding record after a partial field move must drop
// remaining owned non-resource fields as well as closing remaining resources.
import (
	Closeable, panic from "@std/core.ms",
	memory_usage from "@std/os/system.ms",
	expect_equal, expect_fault, expect_true from "@std/test/test.ms",
)

type Res {
	id Int
}

fn move Res.close() Void! {
	return ok()
}

type Holder {
	payload List[Int]
	res Res
}

fn refill_or_panic(fail Bool) Res {
	if fail {
		panic("refill failed")
	}
	return Res(id: 2)
}

fn partial_move_unwind(fail Bool) Void {
	var xs = List[Int](reserve: 16384)
	for i in 0..16384 {
		xs.append(i)
	}

	var h = Holder(payload: xs, res: Res(id: 1))
	r := h.res
	_ := r.close()
	h.res = refill_or_panic(fail)
	void h.payload.length()
}

test "unwinding a partially moved resource record drops remaining owned fields" {
	for i in 0..5 {
		_ := expect_fault(() => partial_move_unwind(true))?
	}

	before := memory_usage()?.heap_used
	for i in 0..100 {
		_ := expect_fault(() => partial_move_unwind(true))?
	}

	after := memory_usage()?.heap_used
	delta := if after > before { after - before } else { 0 }
	expect_true(delta < 1048576)?
	expect_equal(refill_or_panic(false).id, 2)?
}
// expect-exit: 0
// expect-tests: passed=1 failed=0
