// conform: tags=strings,tier-stdlib
// conform: phase=test
import expect_equal from "@std/test/test.ms"

fn classify(text &String) Int {
	var n = 0

	for c in text.chars() {
		if c == "é" {
			n += 100
		} else if c >= "a" and c <= "z" {
			n += 1
		} else if "0" < c {
			n += 10
		}
	}

	return n
}

fn echo(text &String) String {
	c := text.chars()[0].clone()
	if c == "x" { return c }

	return c + "!"
}

fn not_a(text &String) Int {
	var n = 0
	for c in text.chars() {
		if c != "a" {
			n += 1
		}
	}
	return n
}

fn keep(text &String) List[String] {
	var out List[String] = []
	for c in text.chars() {
		if c == "b" {
			out.append(c.clone())
		}
	}
	return out
}

test "get compared with one-character literals" {
	expect_equal(classify("abé9 Z"), 122)?
	expect_equal("aé".chars()[1] == "é", true)?
	expect_equal("€".chars()[0] > "z", true)?
	expect_equal("a".chars()[0] <= "a", true)?
}

test "a name that is also used as a String stays a String" {
	expect_equal(echo("xy"), "x")?
	expect_equal(echo("yz"), "y!")?
}

test "chars elements compared and kept" {
	expect_equal(not_a("aéb"), 2)?
	expect_equal(keep("abcb"), ["b", "b"])?
}

fn digits(text &String) Int {
	var n = 0
	for c in text.chars() {
		n = n * 10 + (c.parse_int() or 0)
	}
	return n
}

fn both(text &String) Int {
	c := text.chars()[0].clone()
	if c == "7" { return (c.parse_int() or (-1)) + (c.length().to_int() or 0) }

	return -1
}

test "parse_int of a one-character string" {
	expect_equal(digits("4096"), 4096)?
	expect_equal(digits("1a2"), 102)?
	expect_equal(digits("é+"), 0)?
	expect_equal(both("7"), 8)?
	expect_equal("x5".chars()[1].parse_int(), 5)?
}
// expect-exit: 0
// expect-tests: passed=4 failed=0
