// conform: tags=alternatives,control-flow,formatter,generics,interfaces,match,modules,records,stdlib-testing,strings,testing,tier-core,try-result
// conform: phase=test,parse
// conform: origin=tests/e2e/testdata/accept/pattern-binding-capture.ms
import expect_equal, expect_false from "@std/test/test.ms"

enum Failure[T] {
	NotFound
	Denied(reason T)
}

// An advisory preserves the semantics of this fresh, capitalized binding.
fn captured[T](result &Failure[T]!) Int {
	match result {
		error(_) => return 1
		ok(_) => return 7
	}
}

fn failure_code[T](cause &Failure[T]) Int {
	match cause {
		NotFound => return 1
		Denied(_) => return 2
	}
}

fn precise[T](result &Failure[T]!) Int {
	match result {
		error(_) => return 0
		ok(cause) => return failure_code(cause)
	}
}

fn failure_reason(cause &Failure[String]) String {
	match cause {
		NotFound => return "not found"
		Denied(reason) => return reason.clone()
	}
}

fn deliberate(result &Failure[String]!) String {
	match result {
		error(cause) => return cause.message.clone()
		ok(found) => return failure_reason(found)
	}
}

test "a payload identifier binds every alternative without changing semantics" {
	denied Failure[String]! := ok(Failure[String].Denied("permission denied"))
	missing Failure[String]! := ok(Failure[String].NotFound)
	failed Failure[String]! := error(Error("unreadable"))
	expect_false(
		(
			captured(denied.clone()) != 7 or captured(missing.clone()) != 7
			or captured(failed.clone()) != 1
		)
	)?
	expect_false(
		(
			precise(denied.clone()) != 2 or precise(missing) != 1
			or precise(failed.clone()) != 0
		)
	)?
	expect_equal(deliberate(denied), "permission denied")?
	expect_equal(deliberate(failed), "unreadable")?
}
// expect-exit: 0
// expect-tests: passed=1 failed=0
