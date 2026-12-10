// conform: tags=closures,control-flow,formatter,modules,records,stdlib-testing,testing,tier-core,try-result
// conform: phase=test,parse
// conform: origin=tests/e2e/testdata/accept/boolean-optimization.ms
import expect_false from "@std/test/test.ms"

type Counter {
	calls Int
}

fn touch(var counter &Counter) Bool {
	counter.calls += 1
	return true
}

fn unexpected(var counter &Counter) Bool {
	counter.calls += 1
	return false
}

fn defaulted(flag Bool = not (false or false)) Bool {
	return flag
}

test "boolean optimization preserves source evaluation order" {
	var counter = Counter(0)
	skipped_and := false and unexpected(counter)
	skipped_or := true or unexpected(counter)
	expect_false(skipped_and or not skipped_or)?
	expect_false(counter.calls != 0)?

	left_and := touch(counter) and false
	left_or := touch(counter) or true
	expect_false(left_and or not left_or or counter.calls != 2)?

	right_and := (not false) and touch(counter)
	right_or := (not true) or touch(counter)
	expect_false(not right_and or not right_or or counter.calls != 4)?

	callback := () => not (true and false)
	expect_false(not defaulted() or not callback())?
}

test "bindings read only by a folded-away operand still compile" {
	only_dropped := 10
	dropped_or := true or only_dropped > 0
	for item in [1, 2] {
		expect_false(false and item > 0)?
	}
	expect_false(not dropped_or)?
}
// expect-exit: 0
// expect-tests: passed=2 failed=0
