// conform: tags=testing,tier-stdlib
// conform: phase=test
import (
	SortedMap from "@std/collections/sorted.ms",
	expect_equal from "@std/test/test.ms",
)

fn filled(count UInt) SortedMap[Int, String] {
	var map = SortedMap[Int, String]()

	// Insert from both ends so the chunks split in more than one place.
	for i in 0..count {
		key := if i % 2 == 0 { i } else { count * 2 - i }
		map.add(key.to_int() or 0, f"v{key}")
	}

	return map
}

test "keys and values join every chunk in key order" {
	count_list List[UInt] := [0, 1, 2, 63, 64, 65, 129, 1000, 5000]

	for count in count_list {
		map := filled(count)
		keys := map.keys()
		values := map.values()
		expect_equal(keys.length(), count)?
		expect_equal(values.length(), count)?

		var previous = -1
		var index UInt = 0

		while index < keys.length() {
			expect_equal(keys[index].value > previous, true)?
			expect_equal(values[index].value, f"v{keys[index].value}")?
			previous = keys[index].value
			index += 1
		}
	}
}

test "keys returns an independent list" {
	var map = filled(300)
	var keys = List[Int]()
	for item in map.keys() {
		keys.append(item.value)
	}
	keys.set(0, -5)
	expect_equal(map.keys()[0].value, 0)?
	map.add(-1, "extra")
	expect_equal(keys.length(), 300)?
}
// expect-exit: 0
// expect-tests: passed=2 failed=0
