// conform: tags=testing,tier-stdlib
// conform: phase=test
import expect_equal from "@std/test/test.ms"

fn first(hold words &List[String]) &String {
	return words[0]
}

type Text {
	value String
}

fn hold Text.read() &String {
	return self.value
}

fn fresh() String {
	return "aé😀"
}

fn dynamic_text() String {
	var text = ""
	for part in ["allocated prefix ", "a", "é", "😀", " allocated suffix"] {
		text += part
	}
	return text
}

fn initial(words &List[String]) String {
	for c in first(words).chars() {
		return c.clone()
	}
	return ""
}

fn failed_scan(words &List[String]) Void! {
	for c in first(words).chars() {
		expect_equal(c, "not the first character")?
	}
}

test "helper and receiver strings support character and scalar scans" {
	words := ["aé😀"]
	var chars = List[String]()
	chars.extend(first(words).chars())
	expect_equal(chars, ["a", "é", "😀"])?

	var sum = first(words).scalar_values().sum()
	expect_equal(sum, 128842)?
	expect_equal(words[0], "aé😀")?

	text := Text("aé😀")
	sum = 0
	for c in text.read().scalar_values() {
		sum += c
	}
	expect_equal(sum, 128842)?
	expect_equal(text.value, "aé😀")?
}

test "helper scans match materialized snapshots while the source changes" {
	var words = [dynamic_text()]
	expected := first(words).chars().clone()
	var actual = List[String]()

	for c in first(words).chars().clone() {
		words[0] = ""
		actual.append(c)
	}

	expect_equal(actual, expected)?
	expect_equal(words[0], "")?
	words = ["aé😀"]

	scalars := first(words).scalar_values()
	var actual_scalars = List[Int]()

	for c in first(words).scalar_values() {
		words = ["replacement text longer than the source"]
		actual_scalars.append(c)
	}

	expect_equal(actual_scalars, scalars)?
	expect_equal(words[0], "replacement text longer than the source")?
}

test "direct scans snapshot a changed source and retain unchanged fast paths" {
	var text = "aé😀"
	var output = ""

	for c in text.chars().clone() {
		text = ""
		output += c
	}

	expect_equal(output, "aé😀")?
	expect_equal(text, "")?

	words := ["aé😀"]
	bound := first(words)
	var sum = bound.scalar_values().sum()
	expect_equal(sum, 128842)?
	sum = 0
	for c in words[0].scalar_values() {
		sum += c
	}
	expect_equal(sum, 128842)?
}

test "owned temporary and empty helper strings remain valid" {
	var output = ""
	for c in first(["aé😀"]).chars() {
		output += c
	}
	expect_equal(output, "aé😀")?

	var sum = fresh().scalar_values().sum()
	expect_equal(sum, 128842)?
	for c in first([""]).scalar_values() {
		sum += 1
	}
	expect_equal(sum, 128842)?
}

test "borrowed string scans support break continue return and try" {
	words := ["aé😀b"]
	var output = ""

	for c in first(words).chars() {
		if c == "é" { continue }
		if c == "b" { break }

		output += c
	}

	expect_equal(output, "a😀")?
	expect_equal(initial(words), "a")?
	expect_equal(failed_scan(words).is_error(), true)?
	expect_equal(words[0], "aé😀b")?
}
// expect-exit: 0
// expect-tests: passed=5 failed=0
