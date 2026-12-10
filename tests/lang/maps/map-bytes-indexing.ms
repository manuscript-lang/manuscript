// conform: tags=testing,tier-stdlib
// conform: phase=test
import expect_equal from "@std/test/test.ms"

fn total(scores &Map[String, Int]) Int {
	return scores["a"] + scores["b"]
}

fn sizes(var table &Map[Int, String]) UInt {
	table[1] = "one"
	return table[1].length()
}

test "map index reads and writes" {
	var m = {"a": 1, "b": 2}
	expect_equal(m["a"], 1)?
	m["c"] = 3
	expect_equal(m["c"], 3)?
	m["a"] += 10
	expect_equal(m["a"], 11)?
	expect_equal(total(m), 13)?
	expect_equal(m.length(), 3)?
}

test "map index assignment keeps insertion position" {
	var m = {"x": 1, "y": 2, "z": 3}
	m["y"] = 20
	expect_equal(m.keys(), ["x", "y", "z"])?
	expect_equal(m["y"], 20)?
}

test "map index with Int keys and String values" {
	var table Map[Int, String] = {}
	expect_equal(sizes(table), 3)?

	var counts = {1: 10, 2: 20}
	counts[2] *= 2
	expect_equal(counts[2], 40)?
}

test "bytes index" {
	data := "abc".to_bytes()
	expect_equal(data[0], 97)?
	expect_equal(data[2], 99)?
	expect_equal(data[data.length() - 1], 99)?
	expect_equal(data[data.length() - 3], 97)?
}
// expect-exit: 0
// expect-tests: passed=4 failed=0
