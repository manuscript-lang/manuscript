// conform: tags=alternatives,control-flow,faults,formatter,interfaces,modules,records,stdlib-testing,strings,testing,tier-core,try-result
// conform: phase=test,parse
// conform: origin=tests/e2e/testdata/accept/cl-14.ms
import expect_equal from "@std/test/test.ms"

fn checked(value Int) Int! {
	if value < 0 {
		return error(Error("negative"))
	}
	return ok(value)
}

fn doubled(value Int) Int! {
	accepted := checked(value)?
	return ok(accepted * 2)
}

fn summarize(outcome &Int!) Int {
	return outcome.clone().get_or(-1)
}

test "unchanged propagated error" {
	expect_equal(summarize(doubled(3)), 6)?
	expect_equal(summarize(doubled(-1)), -1)?
}
// expect-exit: 0
// expect-tests: passed=1 failed=0
