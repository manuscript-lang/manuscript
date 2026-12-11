// conform: tags=testing,tier-io
// conform: phase=test
import (
	Bytes from "@std/bytes.ms",
	wrap_error from "@std/core.ms",
	expect_equal, expect_error, expect_ok from "@std/test/test.ms",
	Duration, parse_duration from "@std/time.ms",
)

fn read_number(data &Bytes) UInt64! {
	decoded := data.uvarint(0).map_error(cause => wrap_error("read number", cause))?
	return ok(decoded.value)
}

fn read_duration(text &String) Duration! {
	return parse_duration(text).map_error(cause => wrap_error("read duration", cause))
}

fn read_prefixed(text &String) String! {
	return ok_or(
		text.cut_prefix("name=").clone(), Error("missing prefix", kind: "ENOENT")
	)
}

fn sorted_index(values &List[UInt], target UInt) UInt! {
	position := values.binary_search(target)
	if not position.found {
		return error(
			Error(
				"missing key", kind: "ENOENT", details: {"key": target.to_string()}
			)
		)
	}

	return ok(position.index)
}

test "library errors gain context with map_error and keep their kind" {
	number := expect_ok(read_number(Bytes([172, 2])))?
	expect_equal(number, 300)?

	binary := expect_error(read_number(Bytes([128])))?
	expect_equal(binary.message, "read number: incomplete varint")?
	expect_equal(binary.kind, "EBADMSG")?

	duration := expect_ok(read_duration("1.5us"))?
	expect_equal(duration.to_nanoseconds(), 1500)?

	time := expect_error(read_duration("invalid"))?
	expect_equal(time.message, "read duration: invalid data")?
	expect_equal(time.kind, "EBADMSG")?
}

test "absence adapters and sorted lookup fail with a kind and details" {
	value := expect_ok(read_prefixed("name=value"))?
	expect_equal(value, "value")?
	expect_equal((expect_error(read_prefixed("missing"))?).kind, "ENOENT")?
	expect_equal((expect_ok(sorted_index([1, 3, 3], 3))?), 1)?
	expect_equal((expect_error(sorted_index([1, 3, 3], 2))?).details["key"], "2")?
}
// expect-exit: 0
// expect-tests: passed=2 failed=0
