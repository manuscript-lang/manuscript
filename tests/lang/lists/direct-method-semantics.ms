// conform: tags=alternatives,control-flow,interfaces,lists,match,modules,records,stdlib-errors,stdlib-testing,strings,testing,tier-stdlib,try-result
// conform: phase=test
// conform: origin=tests/e2e/testdata/accept/direct-method-semantics.ms
import expect_true, fail from "@std/test/test.ms"

interface Shape {
	fn area() Int
	fn scaled(by Int) Int
	fn checked(limit Int) Int!
	fn grow(depth Int) Int
}

type Rect {
	w, h Int
}

enum Sign {
	Plus(n Int)
	Minus(n Int)
}

fn Rect.area() Int {
	return self.w * self.h
}

fn Rect.scaled(by Int) Int {
	return self.area() * by
}

fn Rect.checked(limit Int) Int! {
	if self.area() > limit {
		return error(cause: Error("too big"))
	}
	return ok(value: self.area())
}

fn Rect.grow(depth Int) Int {
	if depth == 0 {
		return self.w
	}
	return self.grow(depth: depth - 1) + 1
}

fn Sign.area() Int {
	match self {
		Plus(n) => return n
		Minus(n) => return 0 - n
	}
}

fn Sign.scaled(by Int) Int {
	return self.area() * by
}

fn Sign.checked(limit Int) Int! {
	return ok(value: self.area())
}

fn Sign.grow(depth Int) Int {
	return depth
}

fn through(shape &Shape) Int {
	return shape.scaled(by: 2)
}

fn tried(rect &Rect, limit Int) Int! {
	first := rect.checked(limit: limit)?
	return ok(value: first + (rect.checked(limit: limit + 100)?))
}

fn order(rect &Rect, var log &List[String]) Int {
	log.append(value: "receiver")
	return rect.scaled(by: id(log: log))
}

fn id(var log &List[String]) Int {
	log.append(value: "argument")
	return 1
}

test "direct methods" {
	rect := Rect(w: 3, h: 4)
	expect_true(rect.area() == 12)?
	expect_true(rect.scaled(by: 3) == 36)?
	expect_true(through(shape: rect) == 24)?
	expect_true(through(shape: Plus(n: 5)) == 10)?
	expect_true(Minus(n: 4).area() == 0 - 4)?
	expect_true(rect.grow(depth: 10) == 13)?

	match tried(rect: rect, limit: 12) {
		ok(value) => expect_true(value == 24)?
		error(cause) => return fail(cause.message)
	}

	match tried(rect: rect, limit: 11) {
		ok(_) => return fail("expected failure")
		error(cause) => expect_true(cause.message == "too big")?
	}

	var log = List[String]()
	expect_true(order(rect: rect, log: log) == 12)?
	expect_true(log.join(separator: ",") == "receiver,argument")?
}
// expect-exit: 0
// expect-tests: passed=1 failed=0
