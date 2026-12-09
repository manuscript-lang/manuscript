// conform: tags=testing,tier-io
// conform: phase=test
import (
	Closeable from "@std/core.ms",
	read_file, temporary, write_file from "@std/os/fs.ms",
	expect_equal, expect_false, expect_ok, expect_true from "@std/test/test.ms",
)

fn relay[T Clonable](result T!, var visits List[Int]) T! {
	value := result.clone()?
	visits.append(1)
	return ok(value)
}

fn text(result Int!) String! {
	value := result.clone()?
	return ok(value.to_string())
}

test "try preserves empty errors and skips success effects" {
	var visits List[Int] = []
	expect_true(relay(Result[Int].error(Error("")), visits).is_error())?
	expect_equal(visits.length(), 0)?
	expect_equal(relay(Result[Int].ok(0), visits).get(), 0)?
	expect_equal(visits.length(), 1)?
}

test "try can change the success type" {
	(
		expect_equal(
			text(Result[Int].error(Error("failed"))).err().message,
			"failed",
		)?
	)
	expect_equal(text(Result[Int].ok(42)).get(), "42")?
}

test "try retains aliases and error views" {
	var visits List[Int] = []
	original := Error("before", details: {"at": "relay"})
	exact := relay(Result[Int].error(original.clone()), visits)
	expect_equal(exact.err(), original)?
}

fn visit[T](hold result T!, var visits List[Int]) &T! {
	visits.append(1)
	return result
}

fn tail[T Clonable](result T!, var visits List[Int]) T! {
	value := visit(result, visits).clone()?
	return ok(value)
}

type TailCleanup {
	marker String
}

// Cleanup runs on a moved copy, so the marker file is the only way to observe it.
fn move TailCleanup.close() Void! {
	void write_file(self.marker, "closed", true).wait()
}

fn tail_cleanup(result Int!, var visits List[Int], marker String) Int! {
	_resource := TailCleanup(marker.clone())
	value := visit(result, visits).clone()?
	return ok(value)
}

fn function_tail(result (fn() Int)!) (fn() Int)! {
	value := result.clone()?
	return ok(value)
}

test "tail Results evaluate once and retain payload identity" {
	var visits List[Int] = []
	original := Error("before", details: {"at": "tail"})
	exact := tail(Result[Int].error(original.clone()), visits)
	expect_equal(exact.err(), original)?
	expect_equal(tail(Result[Int].ok(42), visits).get(), 42)?
	expect_true(tail(Result[Int].error(Error("")), visits).is_error())?
	expect_equal(visits, [1, 1, 1])?
}

test "tail Results preserve cleanup on success and failure" {
	var visits List[Int] = []
	temporary := expect_ok(temporary("manuscript-tail-"))?
	first := f"{temporary.path()}/first"
	second := f"{temporary.path()}/second"
	(
		expect_equal(
			tail_cleanup(
				Result[Int].ok(42),
				visits,
				first.clone(),
			).get(),
			42,
		)?
	)
	expect_equal(visits, [1])?
	expect_true(read_file(first).wait().is_ok())?
	expect_false(read_file(second).wait().is_ok())?
	(
		expect_true(
			tail_cleanup(
				Result[Int].error(Error("")),
				visits,
				second.clone(),
			).is_error()
		)?
	)
	expect_equal(visits, [1, 1])?
	expect_true(read_file(second).wait().is_ok())?
}

test "function Result payloads keep their calling convention" {
	original := fn() Int => 42
	wrapped := Result[fn() Int].ok(original)
	value := function_tail(wrapped)?
	expect_equal(value(), 42)?
}
// expect-exit: 0
// expect-tests: passed=6 failed=0
