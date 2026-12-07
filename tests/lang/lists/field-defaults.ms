// conform: tags=closures,control-flow,faults,generics,interfaces,lists,modules,optional,records,stdlib-testing,testing,tier-core,try-result
// conform: phase=test
// conform: origin=tests/e2e/testdata/accept/field-defaults.ms
import expect_equal, expect_false, expect_true from "@std/test/test.ms"

type Counter {
	value Int = 0
}

fn mark(var counter Counter, value Int) Int {
	counter.value = counter.value * 10 + value
	return value
}

type Ordered {
	counter Counter
	first Int = mark(counter: counter, value: 3)
	second Int = mark(counter: counter, value: 4)
	third Int = first + second
}

type Data {
	number Int = 5
	values List[Int] = [number]
	callback fn() Int = (
		() => {
			return number
		}
	)
}

type Box[T Clonable] {
	value T
	copy T = value.clone()
}

fn unit_default(var calls List[Int]) Void {
	calls.append(1)
}

type Explicit {
	calls List[Int]
	nothing Void = unit_default(calls)
	option Int? = 9
}

test "record defaults and explicit overrides" {
	data := Data()
	(expect_false(data.number != 5 or data.values[0] != 5 or data.callback() != 5)?)

	changed := Data(number: 0)
	(
		expect_false(
			(
				changed.number != 0
				or changed.values[0] != 0
				or changed.callback() != 0
			)
		)?
	)

	calls List[Int] := []
	explicit := Explicit(calls: calls.clone(), nothing: void, option: null)
	expect_true(calls.is_empty())?
	expect_true(explicit.option == null)?

	box := Box(value: "text")
	expect_equal(box.copy, "text")?

	specified := Box[Int](value: 7, copy: 0)
	expect_equal(specified.copy, 0)?
}

test "supplied fields precede defaults in field order" {
	var log = Counter()
	ordered := Ordered(
		counter: Counter(),
		third: mark(counter: log, value: 1),
		second: mark(counter: log, value: 2),
	)
	(
		expect_false(
			(
				log.value != 12
				or ordered.first != 3
				or ordered.second != 2
				or ordered.third != 1
			)
		)?
	)

	again := Ordered(counter: Counter())
	expect_false(again.third != 7)?
}

test "mutable defaults have fresh storage" {
	var first = Data()
	second := Data()
	first.values.append(8)
	expect_false(first.values.length() != 2 or second.values.length() != 1)?
}

interface ReadWithDefault {
	fn get(fallback Int?) Int
}

type Reader {
	number Int = 5
}

fn Reader.get(fallback Int?) Int {
	return fallback or self.number
}

type Marker { ... }

fn no_op() Void { ... }

test "ordinary empty declarations and interface omission" {
	no_op()

	_marker := Marker()
	view ReadWithDefault := Reader()
	expect_false(view.get() != 5 or view.get(fallback: 7) != 7)?
}
// expect-exit: 0
// expect-tests: passed=4 failed=0
