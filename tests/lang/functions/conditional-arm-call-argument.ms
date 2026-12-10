// conform: tags=testing,tier-stdlib
// conform: phase=test
import (
	panic from "@std/core.ms",
	expect_equal from "@std/test/test.ms",
)

type Options {
	harness, tag String
}

fn measure(name &String) UInt? {
	return name.length()
}

fn owned_options(options &Options, oracle Bool) UInt {
	var local = options.clone()
	return (
		measure(if oracle { "oracle" } else { local.harness })
		or panic("called get() on null")
	)
}

fn consumed_options(options &Options, oracle Bool) UInt {
	return (
		measure(if oracle { "oracle" } else { options.harness })
		or panic("called get() on null")
	)
}

test "a conditional with a literal arm and a field arm can be a call argument" {
	options := Options("abc", "t")
	expect_equal(owned_options(options.clone(), false), 3)?
	expect_equal(owned_options(options.clone(), true), 6)?
	expect_equal(consumed_options(options.clone(), false), 3)?
	expect_equal(consumed_options(options, true), 6)?
}
// expect-exit: 0
// expect-tests: passed=1 failed=0
