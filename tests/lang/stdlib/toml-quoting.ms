// conform: tags=testing,tier-stdlib
// conform: phase=test
import (
	TomlValue, parse, stringify from "@std/data/toml.ms",
	from_scalars from "@std/string.ms",
	expect_equal from "@std/test/test.ms",
)

fn table(move text String) TomlValue {
	var fields = Map[String, TomlValue]()
	fields.add("value", TomlValue.StringValue(text))
	return TomlValue.TableValue(fields)
}

test "TOML quoting preserves empty plain and Unicode text" {
	for text in [
		"",
		"Ada",
		"space punctuation : ; # ' []",
		"é🙂日本語",
		"é🙂日本語".repeat(1024),
	] {
		root := table(text.clone())
		out := stringify(root)?
		expect_equal(out, "value = \"".concat(text).concat("\"\n"))?
		expect_equal(parse(out)?, root)?
	}
}

test "TOML quoting preserves escaped control and Unicode text" {
	for text in [
		"\"",
		"\\",
		"\n",
		"\t",
		"\r",
		"\u{8}",
		"\u{c}",
		"\u{0}",
		"\u{1f}",
		"\u{7f}",
		"é🙂\n日本語\\",
		"abcdefgh".repeat(2048).concat("\n"),
	] {
		root := table(text)
		expect_equal(parse(stringify(root)?)?, root)?
	}

	(
		expect_equal(
			stringify(table("\"\\\n\t\r\u{8}\u{c}\u{0}\u{1f}\u{7f}")),
			ok("value = \"\\\"\\\\\\n\\t\\r\\b\\f\\u0000\\u001f\\u007f\"\n"),
		)?
	)
}

test "TOML quoting retains exact and invalid output budgets" {
	root := table("é🙂")
	text := stringify(root)?
	expect_equal(stringify(root, max_bytes: text.length()), ok(text.clone()))?
	(
		expect_equal(
			stringify(root, max_bytes: text.length() - 1),
			error(Error("TOML limit exceeded", kind: "EOVERFLOW")),
		)?
	)
	(
		expect_equal(
			stringify(root, max_bytes: -1),
			error(Error("invalid TOML input", kind: "EINVAL")),
		)?
	)
}

test "TOML quoting preserves quoted keys and all ASCII control escapes" {
	for key in ["", "é🙂", "quote\"", "slash\\", "line\n", "\u{7f}"] {
		var fields = Map[String, TomlValue]()
		fields.add(key, TomlValue.IntValue(7))

		root := TomlValue.TableValue(fields)
		expect_equal(parse(stringify(root)?)?, root)?
	}

	var fields = Map[String, TomlValue]()
	fields.add("é🙂", TomlValue.StringValue("plain"))
	expect_equal(stringify(TomlValue.TableValue(fields)), ok("\"é🙂\" = \"plain\"\n"))?

	var controls = ""
	for code in 0..32 {
		controls = controls.concat(from_scalars([code]).get())
	}

	root := table(controls)
	expect_equal(parse(stringify(root)?)?, root)?
}
// expect-exit: 0
// expect-tests: passed=4 failed=0
