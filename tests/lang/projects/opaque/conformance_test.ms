import (
	expect_equal, expect_false, expect_true from "@std/test/test.ms",

	Approved,
	Counter,
	Mode,
	approve,
	counter,
	entity,
	level,
	nonce_of,
	safe,
	wild from "./gate.ms",
)

fn show[T](value &T) String {
	return f"{value}"
}

test "module functions and methods work on an opaque value" {
	a := approve("u1")
	expect_equal(entity(a), "u1")?
	expect_equal(nonce_of(a), "n1")?
	expect_equal(a.label(), "approved:u1")?
}

test "a mutating method changes an opaque value" {
	var c = counter()
	c.bump()
	c.bump()
	expect_equal(c.value(), 2)?
}

test "an opaque value copies, clones and compares" {
	a := approve("u1")
	b := a.clone()
	expect_true(a == b)?
	expect_false(a == approve("u2"))?
	expect_equal(entity(b), "u1")?
}

test "an opaque value prints only its type name" {
	a := approve("u1")
	expect_equal(f"{a}", "Approved")?
	expect_equal(a.to_string(), "Approved")?
	expect_equal(show(a), "Approved")?
	expect_equal(show([a, approve("u2")]), "[Approved, Approved]")?
	expect_equal(show(counter()), "Counter")?
	expect_equal(show(safe()), "Mode")?
	expect_equal(show(wild(7)), "Mode")?
}

test "an opaque value lives in collections and optionals" {
	var all = List[Approved]()
	all.append(approve("u1"))
	all.append(approve("u2"))
	expect_equal(all.length(), 2)?
	expect_equal(entity(all[1]), "u2")?

	maybe Approved? := approve("u3")
	found := maybe

	if found != null {
		expect_equal(entity(found), "u3")?
	} else {
		expect_true(false)?
	}
}

test "an opaque alternative is built and read through the module" {
	expect_equal(level(safe()), 0)?
	expect_equal(level(wild(4)), 4)?
}
