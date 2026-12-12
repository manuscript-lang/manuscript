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
	return match result {
		error(_) => 1
		ok(_) => 7
	}
}

fn failure_code[T](cause &Failure[T]) Int {
	return match cause {
		NotFound => 1
		Denied(_) => 2
	}
}

fn precise[T](result &Failure[T]!) Int {
	return match result {
		error(_) => 0
		ok(cause) => failure_code(cause)
	}
}

fn failure_reason(cause &Failure[String]) String {
	return match cause {
		NotFound => "not found"
		Denied(reason) => reason.clone()
	}
}

fn deliberate(result &Failure[String]!) String {
	return match result {
		error(cause) => cause.message.clone()
		ok(found) => failure_reason(found)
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
