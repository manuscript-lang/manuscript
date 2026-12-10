// conform: tags=control-flow,maps,modules,mutation,sets,stdlib-testing,strings,testing,tier-core,try-result
// conform: phase=test
// conform: origin=tests/e2e/testdata/accept/cl-12.ms
import expect_equal from "@std/test/test.ms"

fn map_total(values &Map[String, Int]) Int {
	var total = 0

	for entry in values {
		value := entry.value
		total += value
	}

	return total
}

fn set_total(values &Set[Int]) Int {
	var total = 0
	for value in values {
		total += value
	}
	return total
}

test "map entry type" {
	entry := MapEntry[String, Int]("a", 3)
	expect_equal(entry.key, "a")?
	expect_equal(entry.value, 3)?
}
// expect-exit: 0
// expect-tests: passed=1 failed=0
