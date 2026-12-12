// conform: tags=closures,control-flow,faults,formatter,lists,maps,modules,parser,stdlib-testing,testing,tier-core,try-result
// conform: phase=parse
// conform: origin=tests/e2e/testdata/accept/closed-local-int-map.ms
import (
	panic from "@std/core.ms",
	expect_contains,
	expect_equal,
	expect_false,
	expect_fault,
	expect_true from "@std/test/test.ms",
)

fn effect(var visits &List[Int], value Int) Int {
	visits.append(value)
	return value
}

fn missing() Int {
	values := Map[Int, Int]()
	return values.get(0) or panic("called get() on null")
}

fn returned_alias() Map[Int, Int] {
	var values = Map[Int, Int]()
	values.add(2, 20)
	return values
}

test "closed maps preserve lookup replacement and absence" {
	var values = Map[Int, Int]()
	expect_equal(values.length(), 0)?
	expect_false(values.contains(7))?
	expect_true(values.get(7) == null)?
	values.add(7, 10)
	values.add(7, 20)
	values.add(-1, 30)
	expect_equal(values.length(), 2)?
	expect_true(values.contains(7))?
	expect_equal(values.get(7) or panic("called get() on null"), 20)?
	expect_equal(values.get(-1) or panic("called get() on null"), 30)?
	expect_equal(values.get_or(0, 99), 99)?
}

test "closed map arguments retain written evaluation order" {
	var visits List[Int] = []
	var values = Map[Int, Int]()
	values.add(value: effect(visits, 20), key: effect(visits, 2))
	values.add(key: effect(visits, 3), value: effect(visits, 30))
	expect_equal(visits, [20, 2, 3, 30])?
	expect_equal(values.get(2) or panic("called get() on null"), 20)?
	expect_equal(values.get(3) or panic("called get() on null"), 30)?
}

test "missing local lookups keep nullable faults" {
	expect_contains(expect_fault(() => _ignored := missing())?, "get")?
}

test "escaped map results keep insertion order" {
	var values = returned_alias()
	values.add(1, 10)
	values.add(2, 21)

	var seen = values.map(entry => entry.key)
	expect_equal(seen, [2, 1])?
	expect_equal(values.get(2) or panic("called get() on null"), 21)?
}

test "captured maps read the entries present at capture" {
	var values = Map[Int, Int]()
	values.add(1, 10)

	callback := fn() Int => values.get(1) or panic("called get() on null")
	expect_equal(callback(), 10)?
}
// expect-format: rewritten
// expect-formatted: import (
// expect-formatted: \tpanic from "@std/core.ms",
// expect-formatted: \texpect_contains, expect_equal, expect_false, expect_fault,
// expect-formatted: \texpect_true from "@std/test/test.ms",
// expect-formatted: )
// expect-formatted:
// expect-formatted: fn effect(var visits &List[Int], value Int) Int {
// expect-formatted: \tvisits.append(value)
// expect-formatted: \treturn value
// expect-formatted: }
// expect-formatted:
// expect-formatted: fn missing() Int {
// expect-formatted: \tvalues := Map[Int, Int]()
// expect-formatted: \treturn values.get(0) or panic("called get() on null")
// expect-formatted: }
// expect-formatted:
// expect-formatted: fn returned_alias() Map[Int, Int] {
// expect-formatted: \tvar values = Map[Int, Int]()
// expect-formatted: \tvalues.add(2, 20)
// expect-formatted: \treturn values
// expect-formatted: }
// expect-formatted:
// expect-formatted: test "closed maps preserve lookup replacement and absence" {
// expect-formatted: \tvar values = Map[Int, Int]()
// expect-formatted: \texpect_equal(values.length(), 0)?
// expect-formatted: \texpect_false(values.contains(7))?
// expect-formatted: \texpect_true(values.get(7) == null)?
// expect-formatted: \tvalues.add(7, 10)
// expect-formatted: \tvalues.add(7, 20)
// expect-formatted: \tvalues.add(-1, 30)
// expect-formatted: \texpect_equal(values.length(), 2)?
// expect-formatted: \texpect_true(values.contains(7))?
// expect-formatted: \texpect_equal(values.get(7) or panic("called get() on null"), 20)?
// expect-formatted: \texpect_equal(values.get(-1) or panic("called get() on null"), 30)?
// expect-formatted: \texpect_equal(values.get_or(0, 99), 99)?
// expect-formatted: }
// expect-formatted:
// expect-formatted: test "closed map arguments retain written evaluation order" {
// expect-formatted: \tvar visits List[Int] = []
// expect-formatted: \tvar values = Map[Int, Int]()
// expect-formatted: \tvalues.add(value: effect(visits, 20), key: effect(visits, 2))
// expect-formatted: \tvalues.add(key: effect(visits, 3), value: effect(visits, 30))
// expect-formatted: \texpect_equal(visits, [20, 2, 3, 30])?
// expect-formatted: \texpect_equal(values.get(2) or panic("called get() on null"), 20)?
// expect-formatted: \texpect_equal(values.get(3) or panic("called get() on null"), 30)?
// expect-formatted: }
// expect-formatted:
// expect-formatted: test "missing local lookups keep nullable faults" {
// expect-formatted: \texpect_contains(expect_fault(() => _ignored := missing())?, "get")?
// expect-formatted: }
// expect-formatted:
// expect-formatted: test "escaped map results keep insertion order" {
// expect-formatted: \tvar values = returned_alias()
// expect-formatted: \tvalues.add(1, 10)
// expect-formatted: \tvalues.add(2, 21)
// expect-formatted:
// expect-formatted: \tvar seen = values.map(entry => entry.key)
// expect-formatted: \texpect_equal(seen, [2, 1])?
// expect-formatted: \texpect_equal(values.get(2) or panic("called get() on null"), 21)?
// expect-formatted: }
// expect-formatted:
// expect-formatted: test "captured maps read the entries present at capture" {
// expect-formatted: \tvar values = Map[Int, Int]()
// expect-formatted: \tvalues.add(1, 10)
// expect-formatted:
// expect-formatted: \tcallback := fn() Int => values.get(1) or panic("called get() on null")
// expect-formatted: \texpect_equal(callback(), 10)?
// expect-formatted: }
