// conform: tags=testing,tier-stdlib
// conform: phase=test
import expect_equal from "@std/test/test.ms"

fn singleton(var values &List[UInt]) List[UInt] {
	values.append(1)
	return values.clone()
}

fn bump(var values &List[UInt]) Void {
	values.append(1)
}

test "closure direct" {
	var values List[UInt] = []
	callback := fn() List[UInt] => singleton(values)
	void callback()
	expect_equal(values.length(), 1)?
}

test "closure unit" {
	var values List[UInt] = []
	callback := fn() Void => bump(values)
	callback()
	expect_equal(values.length(), 1)?
}

test "closure append" {
	var values List[UInt] = []
	callback := fn() Void => values.append(1)
	callback()
	expect_equal(values.length(), 1)?
}

test "closure default passes a captured variable" {
	var values List[UInt] = []
	callback := fn(value &List[UInt] = singleton(values)) UInt => value.length()
	expect_equal(callback(), 1)?
	expect_equal(values.length(), 1)?
}
// expect-exit: 0
// expect-tests: passed=4 failed=0
