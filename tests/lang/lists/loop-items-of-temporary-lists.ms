// conform: tags=lists,ownership,tier-core
// conform: phase=test
import (
	Bytes from "@std/bytes.ms",
	expect_equal from "@std/test/test.ms",
)

type Key {
	id Int
	payload List[Int]
}

fn Key.equals(other Key) Bool {
	return self.id == other.id
}

fn Key.hash() Int {
	return 0
}

fn supplied(var log List[String], hold data Bytes) &Bytes {
	log.append("data")
	return data
}

fn size(data Bytes) UInt {
	return data.length()
}

fn take(move items List[Int]) UInt {
	return items.length()
}

test "a loop over a loop item of a temporary list leaves the items to the list" {
	var total UInt = 0
	for words in [["ab", "cd"], ["efg"]] {
		for word in words {
			total += word.length()
		}
	}
	expect_equal(total, 7)?
}

test "moving a loop item of a temporary list copies it" {
	var total UInt = 0
	for items in [[1, 2], [3]] {
		total += take(items)
	}
	expect_equal(total, 3)?
}

test "set intersection and difference copy the kept keys" {
	left := Set([Key(2, [20]), Key(0, [0]), Key(1, [10])])
	right := Set([Key(1, [999]), Key(3, [30])])
	expect_equal(left.intersection(right).values()[0].payload, [10])?
	expect_equal(left.difference(right).values().length(), 2)?
}

test "a borrowed result of a fresh hold argument is copied" {
	var log List[String] = []
	data := "data".to_bytes()
	expect_equal(size(data: supplied(log, data.clone())), 4)?
	expect_equal(log, ["data"])?
}
// expect-exit: 0
// expect-tests: passed=4 failed=0
