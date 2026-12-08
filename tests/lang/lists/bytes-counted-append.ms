// conform: tags=lists,stdlib-testing,testing,tier-stdlib
// conform: phase=test,parse
import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	expect_equal from "@std/test/test.ms",
)

// A loop that appends once per step after `reserve` of its whole count skips the
// capacity test; every other shape keeps it, so each of these must grow, stop or fault
// exactly as before.

fn fill(n Int) Bytes {
	var out = BytesBuilder()
	out.reserve(n)
	for at in 0..n {
		out.append((at % 251).to_uint8() or 0)
	}
	return out.build()
}

test "a reserved counted loop fills the builder" {
	expect_equal(fill(0).length(), 0)?
	expect_equal(fill(1).length(), 1)?
	expect_equal(fill(300).length(), 300)?
	expect_equal(fill(300)[299], 48)?
}

test "a fresh builder in an outer loop is reserved each time" {
	var total = 0

	for round in 0..50 {
		var out = BytesBuilder()
		out.reserve(round)
		for at in 0..round {
			out.append(at.to_uint8() or 0)
		}
		total += out.build().length()
	}

	expect_equal(total, 1225)?
}

test "a loop longer than its reserve still grows" {
	var out = BytesBuilder()
	out.reserve(4)
	for at in 0..40 {
		out.append(at.to_uint8() or 0)
	}
	expect_equal(out.build().length(), 40)?
}

test "two appends per step still grow" {
	var out = BytesBuilder()
	out.reserve(10)

	for at in 0..10 {
		out.append(1)
		out.append(2)
	}

	expect_equal(out.build().length(), 20)?
}

test "a builder already holding bytes still grows" {
	var out = BytesBuilder()
	out.append(7)
	out.reserve(3)
	for at in 0..3 {
		out.append(at.to_uint8() or 0)
	}
	out.append(9)
	for at in 0..3 {
		out.append(at.to_uint8() or 0)
	}
	expect_equal(out.build().length(), 8)?
}

test "a loop that stops early appends only what ran" {
	var out = BytesBuilder()
	out.reserve(1000)

	for at in 0..1000 {
		if at == 5 { break }

		out.append(at.to_uint8() or 0)
	}

	expect_equal(out.build().length(), 5)?
}

test "appends after the loop use the builder as usual" {
	var out = BytesBuilder()
	out.reserve(2)
	for at in 0..2 {
		out.append(at.to_uint8() or 0)
	}
	for at in 0..100 {
		out.append(at.to_uint8() or 0)
	}
	expect_equal(out.build().length(), 102)?
}

fn plain(n Int) Bytes {
	var out = BytesBuilder()
	for at in 0..n {
		out.append((at % 251).to_uint8() or 0)
	}
	return out.build()
}

fn sparse(n Int) Bytes {
	var out = BytesBuilder()
	for at in 0..n {
		if at % 1000 == 0 {
			out.append(7)
		}
	}
	return out.build()
}

test "a loop with no reserve reserves its count itself" {
	expect_equal(plain(0).length(), 0)?
	expect_equal(plain(-5).length(), 0)?
	expect_equal(plain(300).length(), 300)?
	expect_equal(plain(300)[299], 48)?
}

test "a loop that does not append every step keeps growing as needed" {
	expect_equal(sparse(5000).length(), 5)?
}
