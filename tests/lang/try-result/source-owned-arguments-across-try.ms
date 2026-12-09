// conform: tags=testing,tier-stdlib
// conform: phase=test
import expect_equal from "@std/test/test.ms"

fn successful_value(value UInt) UInt! {
	return ok(value)
}

fn consume(move key String, value UInt) UInt {
	keys := [key]
	return keys.length() + value
}

type Box {
	text String
}

fn Box.consume(value UInt) UInt {
	boxes := [self.clone()]
	return boxes.length() + value
}

test "source consuming argument remains owned after later try" {
	key := f"long-dynamic-map-key-{1}"
	expect_equal(consume(key, successful_value(7)?), 8)?
}

test "source consuming receiver remains owned after later try" {
	box := Box(f"long-dynamic-map-key-{1}")
	expect_equal(box.consume(successful_value(7)?), 8)?
}
// expect-exit: 0
// expect-tests: passed=2 failed=0
