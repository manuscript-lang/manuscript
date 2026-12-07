// conform: tags=testing,tier-stdlib
// conform: phase=test
import (
	panic from "@std/core.ms",
	expect_equal from "@std/test/test.ms",
)

type Cause {
	code Int
	text String
}

// The interface the views convert to; `Reportable` is a plain record.
interface Reportable {
	fn message() String
}

fn Cause.message() String => f"cause {self.code}: {self.text}"

type Holder {
	err Reportable
	cause Cause
}

fn first_error(hold cause Cause) &Reportable {
	return cause
}

fn first_failure(cause Cause) Int!Reportable {
	return error(cause.clone())
}

fn fresh(hold cause Cause, make Bool) Reportable {
	if make { return Cause(9, "fresh and also heap allocated text") }
	return cause.clone()
}

fn relay(hold e Reportable) &Reportable {
	return e
}

fn held(cause Cause) String {
	e Reportable := cause
	return e.message()
}

fn through(hold cause Cause) Reportable {
	e := first_error(cause)
	return e
}

fn cond(hold cause, other Cause, c Bool) Reportable {
	e := first_error(cause)
	if c { return e }

	return other.clone()
}

fn looped(hold cause Cause) Reportable {
	for i in 0..3 {
		e Reportable := cause
		if i == 2 { return e }
	}

	return Cause(7, "fell through the loop with heap text")
}

fn maybe(hold cause Cause, b Bool) &Reportable? {
	if b { return cause }
	return null
}

fn either(hold r Holder, b Bool) &Reportable {
	if b { return r.err }
	return r.cause
}

fn owned_copy(cause Cause) List[Reportable] {
	e Reportable := cause.clone()
	return [e]
}

fn through_result(cause Cause) Int!Reportable {
	r Int!Reportable := error(cause.clone())
	return r
}

fn id[T](hold x T) &T {
	return x
}

fn lend_then_relay(hold cause Cause) Reportable {
	e := first_error(cause)
	return relay(e)
}

fn lend_id(hold cause Cause) &Reportable {
	return id(first_error(cause))
}

fn rebound(hold cause Cause) &Reportable {
	e Reportable := cause
	e2 := e
	return e2
}

fn rebound_result(cause Cause) Int!Reportable {
	r Int!Reportable := error(cause.clone())
	r2 := r
	return r2
}

fn rebound_alias_relay(hold cause Cause) &Reportable {
	e Reportable := cause
	e2 := e
	return relay(e2)
}

test "interface values converted from borrowed values are views" {
	var c = Cause(1, "a heap allocated text that is long")
	other := Cause(2, "another heap allocated text that is long")
	h := Holder(
		Cause(3, "held heap text that is long enough"),
		Cause(4, "held cause heap text long"),
	)
	kept := owned_copy(c)
	one := first_error(c)
	owned Reportable := c.clone()
	message := one.message()
	(
		expect_equal(
			first_failure(c).err().message(),
			"cause 1: a heap allocated text that is long",
		)?
	)
	expect_equal(relay(c).message(), "cause 1: a heap allocated text that is long")?
	expect_equal(held(c), "cause 1: a heap allocated text that is long")?
	expect_equal(through(c).message(), "cause 1: a heap allocated text that is long")?
	c.code = 5
	(
		expect_equal(
			cond(c, other, true).message(),
			"cause 5: a heap allocated text that is long",
		)?
	)
	(
		expect_equal(
			cond(c, other, false).message(),
			"cause 2: another heap allocated text that is long",
		)?
	)
	expect_equal(looped(c).message(), "cause 5: a heap allocated text that is long")?
	(
		expect_equal(
			fresh(c, false).message(),
			"cause 5: a heap allocated text that is long",
		)?
	)
	(
		expect_equal(
			fresh(c, true).message(),
			"cause 9: fresh and also heap allocated text",
		)?
	)
	(
		expect_equal(
			(maybe(c, true) or panic("called get() on null")).message(),
			"cause 5: a heap allocated text that is long",
		)?
	)
	expect_equal(maybe(c, false) != null, false)?
	(
		expect_equal(
			either(h, true).message(),
			"cause 3: held heap text that is long enough",
		)?
	)
	expect_equal(either(h, false).message(), "cause 4: held cause heap text long")?
	expect_equal(kept[0].message(), "cause 1: a heap allocated text that is long")?
	expect_equal(owned.message(), "cause 1: a heap allocated text that is long")?
	expect_equal(message, "cause 1: a heap allocated text that is long")?
	(
		expect_equal(
			through_result(c).err().message(),
			"cause 5: a heap allocated text that is long",
		)?
	)
	(
		expect_equal(
			lend_then_relay(c).message(),
			"cause 5: a heap allocated text that is long",
		)?
	)
	expect_equal(lend_id(c).message(), "cause 5: a heap allocated text that is long")?
	expect_equal(rebound(c).message(), "cause 5: a heap allocated text that is long")?
	(
		expect_equal(
			rebound_result(c).err().message(),
			"cause 5: a heap allocated text that is long",
		)?
	)
	(
		expect_equal(
			rebound_alias_relay(c).message(),
			"cause 5: a heap allocated text that is long",
		)?
	)
}
// expect-exit: 0
// expect-tests: passed=1 failed=0
