// conform: tags=closures,records,testing,tier-core
// conform: phase=test
import expect_equal from "@std/test/test.ms"

type NineI32 {
	a, b, c, d, e, f, g, h, i Int32
}

fn call_local(f fn() Int32) Int32 {
	return f()
}

fn make_escaping(prefix Int32, move wide NineI32) fn() Int32 {
	return fn() Int32 => return prefix + wide.a + wide.i
}

fn check_wide(prefix Int32) Result[Void, Error] {
	wide := NineI32(1, 2, 3, 4, 5, 6, 7, 8, 9)

	// Non-escaping framed closure (MOP_Slot(64)):
	local := fn() Int32 => return prefix + wide.e + wide.i
	expect_equal(call_local(local).to_int(), 24)?

	// Escaping heap closure (msrt_alloc(64)) and closure cloning:
	esc := make_escaping(prefix, wide)
	esc2 := esc
	var fns List[fn() Int32] = []
	fns.append(esc2)
	expect_equal(esc().to_int(), 20)?
	expect_equal(fns[0]().to_int(), 20)?
	return ok()
}

test "closure capturing Int32 plus 9-Int32 struct does not overrun allocation" {
	check_wide(10)?
}
// expect-exit: 0
// expect-tests: passed=1 failed=0
