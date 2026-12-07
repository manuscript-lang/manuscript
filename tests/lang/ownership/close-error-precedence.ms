// conform: tags=testing,tier-io
// conform: phase=test
import (
	promise from "@std/concurrency/promise.ms",
	Closeable from "@std/core.ms",
	append_file, read_file, temporary from "@std/os/fs.ms",
	expect_equal, expect_error, expect_ok from "@std/test/test.ms",
)

type Failing {
	log String
	id Int
	closed Bool = false
	fail Bool = true
}

fn move Failing.close() Void! {
	if not self.closed {
		self.closed = true
		append_file(self.log, f"close {self.id}\n").wait()?
		if self.fail {
			return error(
				Error(
					f"close {self.id}",
					kind: "ECLOSE",
					details: {"id": f"{self.id}"},
				)
			)
		}
	}
}

fn events(log String) String {
	if bytes := read_file(log).wait() { return bytes.decode_utf8() or "" }
	return ""
}

fn work(log String, fail Bool) Int! {
	_first := Failing(log.clone(), 1)
	_second := Failing(log.clone(), 2)
	if fail {
		return error(
			Error(
				"original body error",
				kind: "EBODY",
				details: {"id": "body"},
			)
		)
	}

	return ok(77)
}

fn failure() Int! {
	return error(Error("original try error", kind: "ETRY", details: {"id": "try"}))
}

fn propagated(log String) Int! {
	_first := Failing(log.clone(), 1)
	_second := Failing(log.clone(), 2)
	return ok(failure()?)
}

fn borrowed(log String, move cause Error) Int! {
	_first := Failing(log.clone(), 1)
	return error(cause)
}

fn handled(log String) Int! {
	var first = Failing(log.clone(), 1)
	void first.close()
	return ok(77)
}

fn nested_success(log String) Result[Int!, Error] {
	_first := Failing(log.clone(), 1)
	return ok(error(Error("inner error", kind: "EINNER")))
}

fn break_scope(log String) Int! {
	for n in 0..2 {
		_first := Failing(log.clone(), n)
		break
	}

	return ok(77)
}

fn infallible(log String) Int {
	_first := Failing(log.clone(), 1)
	return 77
}

test "a pending body error survives all scope close errors" {
	dir := expect_ok(temporary("close-body-error-"))?
	log := f"{dir.path()}/events"
	cause := expect_error(work(log, true))?
	expect_equal(cause.message, "original body error")?
	expect_equal(cause.kind, "EBODY")?
	expect_equal(cause.details["id"], "body")?
	expect_equal(events(log), "close 2\nclose 1\n")?
}

test "a successful body returns the first close error" {
	dir := expect_ok(temporary("close-body-success-"))?
	log := f"{dir.path()}/events"
	cause := expect_error(work(log, false))?
	expect_equal(cause.message, "close 2")?
	expect_equal(cause.kind, "ECLOSE")?
	expect_equal(cause.details["id"], "2")?
	expect_equal(events(log), "close 2\nclose 1\n")?
}

test "a try error survives all scope close errors" {
	dir := expect_ok(temporary("close-try-error-"))?
	log := f"{dir.path()}/events"
	cause := expect_error(propagated(log))?
	expect_equal(cause.message, "original try error")?
	expect_equal(cause.kind, "ETRY")?
	expect_equal(cause.details["id"], "try")?
	expect_equal(events(log), "close 2\nclose 1\n")?
}

test "a pending borrowed error retains the caller's fields" {
	dir := expect_ok(temporary("close-borrowed-error-"))?
	log := f"{dir.path()}/events"
	original := Error("caller error", kind: "ECALLER", details: {"id": "caller"})
	cause := expect_error(borrowed(log, original.clone()))?
	expect_equal(cause.message, "caller error")?
	expect_equal(cause.kind, "ECALLER")?
	expect_equal(cause.details["id"], "caller")?
	expect_equal(original.message, "caller error")?
	expect_equal(original.details["id"], "caller")?
	expect_equal(events(log), "close 1\n")?
}

test "an explicitly handled close error is not returned again" {
	dir := expect_ok(temporary("close-explicit-error-"))?
	log := f"{dir.path()}/events"
	expect_equal(handled(log)?, 77)?
	expect_equal(events(log), "close 1\n")?
}

test "an error inside a successful payload does not suppress a close error" {
	dir := expect_ok(temporary("close-nested-success-"))?
	log := f"{dir.path()}/events"
	cause := expect_error(nested_success(log))?
	expect_equal(cause.kind, "ECLOSE")?
	expect_equal(events(log), "close 1\n")?
}

test "a scope exited by break still returns its close error" {
	dir := expect_ok(temporary("close-break-error-"))?
	log := f"{dir.path()}/events"
	cause := expect_error(break_scope(log))?
	expect_equal(cause.kind, "ECLOSE")?
	expect_equal(events(log), "close 0\n")?
}

test "a close error still faults when the function cannot return Error" {
	dir := expect_ok(temporary("close-infallible-error-"))?
	log := f"{dir.path()}/events"
	work := promise(() => ok(infallible(log)))
	cause := expect_error(work.wait())?
	expect_equal(cause.kind, "EIO")?
	expect_equal(events(log), "close 1\n")?
}

fn borrowed_ok(log, payload String, fail Bool) String! {
	_resource := Failing(log.clone(), 1, fail: fail)
	return ok(payload.clone())
}

fn forward_ok(log, payload String, fail Bool) String! {
	return borrowed_ok(log, payload, fail)
}

fn mixed_error(source Int!) String! {
	_number := source.clone()?
	return ok("fresh success")
}

fn forward_error(log String, source Int!) String! {
	_resource := Failing(log.clone(), 1)
	return mixed_error(source)
}

fn generic_error[E](log String, move cause E) Int!E {
	_resource := Failing(log.clone(), 1)
	return error(cause)
}

type Domain {
	code Int
	label String
}

fn custom(log String, fail Bool) Int!Domain {
	_resource := Failing(log.clone(), 1)
	if fail { return error(Domain(73, "custom body")) }

	return ok(77)
}

fn borrowed_custom(log String, cause Domain) Int!Domain {
	_resource := Failing(log.clone(), 1)
	return error(cause.clone())
}

fn inner_close(log String, cause Error) Int! {
	if true {
		_resource := Failing(log.clone(), 1)
	}
	return error(cause.clone())
}

fn consume(move value Failing) Int {
	_values := [value]
	return 1
}

fn consumed_parameter(move value Failing, payload String, take Bool) String! {
	if take {
		_number := consume(value)
	}
	return ok(payload.clone())
}

test "a borrowed success survives a successful close through forwarding" {
	dir := expect_ok(temporary("close-borrowed-ok-"))?
	log := f"{dir.path()}/events"
	original := "borrowed payload"
	expect_equal(forward_ok(log, original, false)?, original)?
	expect_equal(original, "borrowed payload")?
	expect_equal(events(log), "close 1\n")?
}

test "a close error replaces borrowed success and leaves its source valid" {
	dir := expect_ok(temporary("close-borrowed-success-failed-"))?
	log := f"{dir.path()}/events"
	original := "borrowed payload"
	cause := expect_error(forward_ok(log, original, true))?
	expect_equal(cause.kind, "ECLOSE")?
	expect_equal(cause.details["id"], "1")?
	expect_equal(original, "borrowed payload")?
	expect_equal(events(log), "close 1\n")?
}

test "a forwarded borrowed error is preserved across a failing close" {
	dir := expect_ok(temporary("close-forwarded-error-"))?
	log := f"{dir.path()}/events"
	original Int! := error(
		Error("forwarded body", kind: "EFORWARD", details: {"id": "source"})
	)
	cause := expect_error(forward_error(log, original))?
	expect_equal(cause.message, "forwarded body")?
	expect_equal(cause.kind, "EFORWARD")?
	expect_equal(cause.details["id"], "source")?

	source := expect_error(original)?
	expect_equal(source.message, "forwarded body")?
	expect_equal(events(log), "close 1\n")?
}

test "generic errors retain their fields across a failing close" {
	dir := expect_ok(temporary("close-generic-error-"))?
	log := f"{dir.path()}/events"
	cause := expect_error(generic_error(log, Error("generic body", kind: "EGENERIC")))?
	expect_equal(cause.message, "generic body")?
	expect_equal(cause.kind, "EGENERIC")?
	expect_equal(events(log), "close 1\n")?
}

test "a pending custom error survives an incompatible close error" {
	dir := expect_ok(temporary("close-custom-error-"))?
	log := f"{dir.path()}/events"
	cause := expect_error(custom(log, true))?
	expect_equal(cause.code, 73)?
	expect_equal(cause.label, "custom body")?
	expect_equal(events(log), "close 1\n")?
}

test "a pending borrowed custom error retains the caller value" {
	dir := expect_ok(temporary("close-custom-borrowed-"))?
	log := f"{dir.path()}/events"
	original := Domain(74, "borrowed custom")
	cause := expect_error(borrowed_custom(log, original))?
	expect_equal(cause.code, 74)?
	expect_equal(cause.label, "borrowed custom")?
	expect_equal(original.label, "borrowed custom")?
	expect_equal(events(log), "close 1\n")?
}

test "an incompatible close error still faults after pending success" {
	dir := expect_ok(temporary("close-custom-success-"))?
	log := f"{dir.path()}/events"
	work := promise(() => ok(custom(log, false)))
	cause := expect_error(work.wait())?
	expect_equal(cause.kind, "EIO")?
	expect_equal(events(log), "close 1\n")?
}

test "an earlier inner close error wins before the body selects its error" {
	dir := expect_ok(temporary("close-inner-first-"))?
	log := f"{dir.path()}/events"
	original := Error("later body", kind: "ELATER")
	cause := expect_error(inner_close(log, original))?
	expect_equal(cause.kind, "ECLOSE")?
	expect_equal(original.kind, "ELATER")?
	expect_equal(events(log), "close 1\n")?
}

test "a consumed parameter closes on its retained path before borrowed success" {
	dir := expect_ok(temporary("close-consumed-parameter-"))?
	log := f"{dir.path()}/events"
	payload := "still borrowed"
	cause := expect_error(consumed_parameter(Failing(log.clone(), 1), payload, false))?
	expect_equal(cause.kind, "ECLOSE")?
	expect_equal(payload, "still borrowed")?
	expect_equal(events(log), "close 1\n")?
}

fn whole_result(log String, hold source Int!, fail Bool) &Int! {
	_resource := Failing(log.clone(), 1, fail: fail)
	return source
}

type Holder {
	resource Failing
}

fn holder_result[T](log String, hold source T!) &T! {
	_holder := Holder(Failing(log.clone(), 1, fail: false))
	return source
}

fn overlapping(log, value String, cause Error, fail Bool) String! {
	_resource := Failing(log.clone(), 1, fail: false)
	if fail { return error(cause.clone()) }

	return ok(value.clone())
}

test "whole Result forwarding preserves the body error and caller source" {
	dir := expect_ok(temporary("close-whole-error-"))?
	log := f"{dir.path()}/events"
	original Int! := error(
		Error("whole body", kind: "EWHOLE", details: {"id": "whole"})
	)
	cause := expect_error(whole_result(log, original, true))?
	expect_equal(cause.message, "whole body")?
	expect_equal(cause.kind, "EWHOLE")?
	expect_equal(cause.details["id"], "whole")?

	source := expect_error(original)?
	expect_equal(source.kind, "EWHOLE")?
	expect_equal(events(log), "close 1\n")?
}

test "whole Result forwarding returns the first close error after success" {
	dir := expect_ok(temporary("close-whole-success-"))?
	log := f"{dir.path()}/events"
	original Int! := ok(73)
	cause := expect_error(whole_result(log, original, true))?
	expect_equal(cause.kind, "ECLOSE")?
	expect_equal(original?, 73)?
	expect_equal(events(log), "close 1\n")?
}

test "holder cleanup does not withdraw a generic whole Result borrow" {
	dir := expect_ok(temporary("close-holder-result-"))?
	log := f"{dir.path()}/events"
	original String! := error(Error("holder body", kind: "EHOLDER"))
	cause := expect_error(holder_result(log, original))?
	expect_equal(cause.message, "holder body")?
	expect_equal(cause.kind, "EHOLDER")?

	source := expect_error(original)?
	expect_equal(source.kind, "EHOLDER")?
	expect_equal(events(log), "close 1\n")?
}

test "overlapping borrowed errors normalize without copying borrowed success" {
	dir := expect_ok(temporary("close-overlapping-"))?
	first := f"{dir.path()}/first"
	second := f"{dir.path()}/second"
	value := "borrowed success"
	original := Error("borrowed overlap", kind: "EOVERLAP")
	expect_equal(overlapping(first, value, original, false)?, value)?

	cause := expect_error(overlapping(second, value, original, true))?
	expect_equal(cause.kind, "EOVERLAP")?
	expect_equal(original.message, "borrowed overlap")?
	expect_equal(events(first), "close 1\n")?
	expect_equal(events(second), "close 1\n")?
}

type OwnHolder {
	resource Failing
}

fn move OwnHolder.close() Void! {
	return ok()
}

fn own_holder_result[T](log String, hold source T!) &T! {
	_holder := OwnHolder(Failing(log.clone(), 1, fail: false))
	return source
}

fn generic_whole[T](log String, hold source T!) &T! {
	_resource := Failing(log.clone(), 1, fail: false)
	return source
}

test "a holder with its own close still preserves a generic Result borrow" {
	dir := expect_ok(temporary("close-own-holder-"))?
	log := f"{dir.path()}/events"
	original String! := error(Error("own holder body", kind: "EOWNHOLDER"))
	cause := expect_error(own_holder_result(log, original))?
	expect_equal(cause.kind, "EOWNHOLDER")?

	source := expect_error(original)?
	expect_equal(source.message, "own holder body")?
	expect_equal(events(log), "close 1\n")?
}

test "a generic propagating closer consumes its whole Result without a forbidden copy" {
	dir := expect_ok(temporary("close-generic-whole-"))?
	log := f"{dir.path()}/events"
	expect_equal(generic_whole[String](log, ok("moved payload"))?, "moved payload")?
	expect_equal(events(log), "close 1\n")?
}

fn resource_domain_error(log String) Bool {
	result := generic_error(log, Failing(log.clone(), 2, fail: false))
	return result.is_error()
}

test "a generic resource error stays owned and closes exactly once" {
	dir := expect_ok(temporary("close-resource-error-"))?
	log := f"{dir.path()}/events"
	expect_equal(resource_domain_error(log), true)?
	expect_equal(events(log), "close 1\nclose 2\n")?
}

fn moved_holder_result[T](log String, hold source T!) &T! {
	resource := Failing(log.clone(), 1, fail: false)
	_holder := Holder(resource)
	return source
}

fn handled_result[T](log String, hold source T!) &T! {
	var resource = Failing(log.clone(), 1)
	void resource.close()
	return source
}

fn nested_closure_result[T](log String, hold source T!) &T! {
	_unused := () => {
		_resource := Failing(log.clone(), 1)
		return
	}

	return source
}

test "a moved resource no longer contributes an outer close error" {
	dir := expect_ok(temporary("close-result-scope-"))?
	log := f"{dir.path()}/events"
	original String! := error(Error("source", kind: "ESOURCE"))
	returned := expect_error(moved_holder_result(log, original))?
	expect_equal(returned.kind, "ESOURCE")?

	source := expect_error(original)?
	expect_equal(source.kind, "ESOURCE")?
	expect_equal(events(log), "close 1\n")?
}

test "a handled close does not withdraw a whole Result borrow" {
	dir := expect_ok(temporary("close-result-scope-"))?
	log := f"{dir.path()}/events"
	original String! := error(Error("source", kind: "ESOURCE"))
	returned := expect_error(handled_result(log, original))?
	expect_equal(returned.kind, "ESOURCE")?

	source := expect_error(original)?
	expect_equal(source.kind, "ESOURCE")?
	expect_equal(events(log), "close 1\n")?
}

test "an uncalled closure cannot contribute an outer close error" {
	dir := expect_ok(temporary("close-result-scope-"))?
	log := f"{dir.path()}/events"
	original String! := error(Error("source", kind: "ESOURCE"))
	returned := expect_error(nested_closure_result(log, original))?
	expect_equal(returned.kind, "ESOURCE")?

	source := expect_error(original)?
	expect_equal(source.kind, "ESOURCE")?
	expect_equal(events(log), "")?
}

fn replaced_handled_result[T](log String, hold source T!) &T! {
	var resource = Failing(log.clone(), 1, fail: false)
	resource = Failing(log.clone(), 2)
	void resource.close()
	return source
}

fn replaced_unhandled_result(log String, hold source Int!) &Int! {
	var resource = Failing(log.clone(), 1, fail: false)
	void resource.close()
	resource = Failing(log.clone(), 2)
	return source
}

fn failing_replacement() Failing! {
	return error(Error("replacement", kind: "EREPLACE"))
}

fn replacement_exit(log String) Int! {
	var resource = Failing(log.clone(), 1)
	resource = failing_replacement()?
	void resource.close()
	return ok(7)
}

fn captured_result[T](log String, hold source T!) &T! {
	resource := Failing(log.clone(), 1, fail: false)
	_callbacks List[fn() Int] := [() => resource.id]
	return source
}

test "handled replacement lifetimes preserve whole Result borrowing" {
	dir := expect_ok(temporary("close-result-lifetime-"))?
	log := f"{dir.path()}/events"
	original String! := error(Error("source", kind: "ESOURCE"))
	returned := expect_error(replaced_handled_result(log, original))?
	expect_equal(returned.kind, "ESOURCE")?

	source := expect_error(original)?
	expect_equal(source.kind, "ESOURCE")?
	expect_equal(events(log), "close 1\nclose 2\n")?
}

test "a captured resource contributes no outer close error" {
	dir := expect_ok(temporary("close-result-lifetime-"))?
	log := f"{dir.path()}/events"
	original String! := error(Error("source", kind: "ESOURCE"))
	returned := expect_error(captured_result(log, original))?
	expect_equal(returned.kind, "ESOURCE")?

	source := expect_error(original)?
	expect_equal(source.kind, "ESOURCE")?
	expect_equal(events(log), "close 1\n")?
}

test "an unhandled final replacement still propagates its close error" {
	dir := expect_ok(temporary("close-result-unhandled-"))?
	log := f"{dir.path()}/events"
	original Int! := ok(7)
	cause := expect_error(replaced_unhandled_result(log, original))?
	expect_equal(cause.kind, "ECLOSE")?
	expect_equal(original?, 7)?
	expect_equal(events(log), "close 1\nclose 2\n")?
}

test "a try exit before replacement still closes the old resource" {
	dir := expect_ok(temporary("close-result-replacement-exit-"))?
	log := f"{dir.path()}/events"
	cause := expect_error(replacement_exit(log))?
	expect_equal(cause.kind, "EREPLACE")?
	expect_equal(cause.message, "replacement")?
	expect_equal(events(log), "close 1\n")?
}
// expect-exit: 0
// expect-tests: passed=31 failed=0
