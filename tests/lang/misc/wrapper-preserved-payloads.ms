// conform: tags=testing,tier-io
// conform: phase=test
import (
	Closeable, panic from "@std/core.ms",
	append_file, read_file, temporary, write_file from "@std/os/fs.ms",
	expect_equal, expect_ok from "@std/test/test.ms",
)

type Marker {
	id Int
	log String
}

fn move Marker.close() Void! => append_file(self.log, f"{self.id},").wait()

fn optional_cause(move log String) Void {
	value Marker? := Marker(1, log)
	_kept := ok_or(value, Error("failure"))
}

fn optional_callback(move log String) Void {
	value Marker? := Marker(2, log)
	_kept := ok_or(value, Error("failure"))
}

fn result_error_map(move log String) Void {
	value Marker! := ok(Marker(3, log))
	_kept := value.map_error(cause => Error("mapped", details: cause.details))
}

fn result_optional(move log String) Void {
	value Marker! := ok(Marker(4, log))
	_kept := value.to_optional()
}

fn transformed_success(log String) Void! {
	value Marker! := ok(Marker(8, log.clone()))
	mapped := value.map(item => Marker(item.id + 1, log.clone()))
	expect_equal(mapped.get().id, 9)?
}

fn transformed_then(log String) Void! {
	value Marker! := ok(Marker(12, log.clone()))
	mapped Marker! := value.and_then(item => ok(Marker(item.id + 1, log.clone())))
	expect_equal(mapped.get().id, 13)?
}

test "preserved resource payloads transfer exactly once" {
	tmp := expect_ok(temporary("wrapper-preserved-"))?
	log := f"{tmp.path()}/log"
	write_file(log, "").wait()?
	optional_cause(log.clone())
	optional_callback(log.clone())
	result_error_map(log.clone())
	result_optional(log.clone())
	expect_equal(read_file(log).wait().get().decode_utf8() or "", "1,2,3,4,")?
	transformed_success(log.clone())?
	transformed_then(log.clone())?
	expect_equal(read_file(log).wait().get().decode_utf8() or "", "1,2,3,4,8,9,12,13,")?
}

// `map` takes the Result; its callback reads the resource, which closes after the call.
fn transform_once(log String) Void! {
	value Marker! := ok(Marker(20, log.clone()))
	mapped := value.map(item => Marker(item.id + 1, log.clone()))
	expect_equal(mapped.get().id, 21)?
}

test "map takes a resource payload while reusable methods copy only retained data" {
	tmp := expect_ok(temporary("wrapper-callback-"))?
	log := f"{tmp.path()}/log"
	write_file(log, "").wait()?
	transform_once(log.clone())?
	expect_equal(read_file(log).wait().get().decode_utf8() or "", "20,21,")?

	data String! := ok("payload")
	convert := () => data.clone().to_optional()
	expect_equal(convert() or panic("called get() on null"), "payload")?
	expect_equal(convert() or panic("called get() on null"), "payload")?
	expect_equal(data.get(), "payload")?
}

test "empty and transformed branches do not manufacture retained payloads" {
	absent Int? := null
	expect_equal(ok_or(absent, Error("failure")).is_error(), true)?

	failed Int! := error(Error("three"))
	expect_equal(failed.clone().map_error(cause => Error("four", kind: cause.kind)).err().message, "four")?
	expect_equal(failed.to_optional() == null, true)?

	success Int! := ok(5)
	expect_equal(success.clone().map(item => item + 1).get(), 6)?
	expect_equal(success.and_then(item => ok(item + 2)).get(), 7)?
}

fn specialized_optional[T](create fn() Error, move value T?) T! {
	if value != null { return ok(value) }
	return error(create())
}

fn specialized_transfers(move log String) Void {
	present Marker? := Marker(60, log.clone())
	_first := specialized_optional(() => Error("absent"), present)
}

test "specialized direct generic methods transfer instead of retaining reusable captures" {
	tmp := expect_ok(temporary("wrapper-specialized-"))?
	log := f"{tmp.path()}/log"
	write_file(log, "").wait()?
	specialized_transfers(log.clone())
	expect_equal(read_file(log).wait().get().decode_utf8() or "", "60,")?
}

type Box {
	items List[Int]
}

fn hold Box.read[T](_tag T) &List[Int] => self.items

fn var Box.change[T](_tag T) UInt {
	self.items.append(3)
	return self.items.length()
}

test "specialized source methods and indexed function calls keep their receiver paths" {
	var box = Box([1, 2])
	expect_equal(box.read[Int](0).length(), 2)?
	expect_equal(box.change[Int](0), 3)?
	expect_equal(box.items, [1, 2, 3])?

	callbacks := [fn(value Int) Int => value + 1]
	expect_equal(callbacks[0](4), 5)?
}
// expect-exit: 0
// expect-tests: passed=5 failed=0
