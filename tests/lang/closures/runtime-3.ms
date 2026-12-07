// conform: tags=closures,control-flow,generics,interfaces,interpolation,match,modules,records,stdlib-errors,stdlib-testing,strings,testing,tier-stdlib,try-result
// conform: phase=test
// conform: origin=tests/e2e/testdata/accept/runtime-3.ms
import expect_equal, expect_true, fail from "@std/test/test.ms"

fn identity[T](hold value T) &T {
	return value
}

fn probe() Void! {
	first := fn() Int! {
		return ok(3)
	}
	second := () => {
		return true
	}
	number := identity(first)()
	flag := second()
	expect_true(flag)?

	match number {
		ok(value) => {
			expect_equal(value, 3)?
		}
		error(_) => {
			return fail(message: "Unexpected case")
		}
	}
}

test "typed callback helper" {
	match probe() {
		ok(_) => {
			_completed := void
		}
		error(_) => {
			return fail(message: "Unexpected case")
		}
	}
}

type Code {
	number Int
}

fn describe(outcome Int!Code) Int! {
	match outcome {
		ok(value) => {
			return ok(value)
		}
		error(cause) => {
			return error(Error(f"Error {cause.number}"))
		}
	}
}

test "explicit error conversion" {
	failed Int!Code := error(Code(7))
	expected Int! := error(Error("Error 7"))
	expect_equal(describe(outcome: failed), expected)?

	succeeded Int!Code := ok(3)
	unchanged Int! := ok(3)
	expect_equal(describe(outcome: succeeded), unchanged)?
}
// expect-exit: 0
// expect-tests: passed=2 failed=0
