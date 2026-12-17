// conform: tags=testing,tier-io
// conform: phase=test
import (
	promise from "@std/concurrency/promise.ms",
	memory_usage from "@std/os/system.ms",
	expect_equal, expect_ok, expect_true from "@std/test/test.ms",
)

// Takes the lines for good, then faults when `at` is past the end: the lines are
// released here.
fn longer(lines List[String], at UInt) List[String] {
	head := lines[at].clone()
	var more = lines
	more.append(head)
	return more
}

// `lines = longer(lines, ..)` moves the value out of the `var` parameter. When `longer` faults, the caller's
// variable must hold nothing, so the lines are released once.
fn extend(var lines &List[String], at UInt) Void {
	lines = longer(lines, at)
}

fn attempt(at UInt) UInt! {
	var lines = ["x".repeat(1000000)]
	extend(lines, at)
	return ok(lines.length())
}

interface Shape {
	fn sides() Int
}

type Box { n Int }

fn Box.sides() Int { return self.n }

type Wrap {
	inner Shape
	extra Int
}

fn Wrap.sides() Int { return self.inner.sides() + self.extra }

// Takes the shape for good, then faults when `n` is zero.
fn grow(shape Shape, n Int) Shape {
	return Wrap(inner: shape, extra: 10 / n)
}

fn regrow(var shape &Shape, n Int) Void {
	shape = grow(shape, n)
}

// Only one branch moves the shape out, so the old value is the hole on one path and the
// shape on the other.
fn regrow_if(var shape &Shape, yes Bool) Void {
	shape = if yes { grow(shape, 5) } else { Box(n: 1) }
}

fn shaped(n Int) Int! {
	var shape Shape = Box(n: 4)
	regrow(shape, n)
	return ok(shape.sides())
}

test "a refilled var parameter keeps the new value" {
	expect_equal(expect_ok(attempt(0))?, 2)?
}

test "a fault in the call refilling a var parameter releases the value once" {
	before := (expect_ok(memory_usage())?).resident
	for i in 0..60 {
		void promise[UInt](() => attempt(5)).wait()
	}

	// Each leaked fault kept 1 MB, so 60 faults would grow the process by 60 MB.
	now := (expect_ok(memory_usage())?).resident
	grown := if now > before { now - before } else { 0 }
	expect_true(grown < 20000000)?
}

test "an interface var parameter refilled from a call, in one branch, or under a fault" {
	expect_equal(expect_ok(shaped(2))?, 9)?

	var shape Shape = Box(n: 4)
	regrow_if(shape, true)
	expect_equal(shape.sides(), 6)?
	regrow_if(shape, false)
	expect_equal(shape.sides(), 1)?
	expect_true(promise[Int](() => shaped(0)).wait().is_error())?
}

type Page {
	lines List[String]
}

fn longer_page(page Page, at UInt) Page {
	head := page.lines[at].clone()
	var more = page.lines
	more.append(head)
	return Page(lines: more)
}

fn extend_page(var page &Page, at UInt) Void {
	page = longer_page(page, at)
}

fn attempt_page(at UInt) UInt! {
	var page = Page(lines: ["y".repeat(1000000)])
	extend_page(page, at)
	return ok(page.lines.length())
}

test "a refilled var record parameter keeps the new value and releases once on fault" {
	expect_equal(expect_ok(attempt_page(0))?, 2)?

	before := (expect_ok(memory_usage())?).resident
	for i in 0..40 {
		void promise[UInt](() => attempt_page(5)).wait()
	}

	now := (expect_ok(memory_usage())?).resident
	grown := if now > before { now - before } else { 0 }
	expect_true(grown < 20000000)?
}
// expect-exit: 0
// expect-tests: passed=4 failed=0
