// conform: tags=testing,tier-io
// conform: phase=test
import (
	panic from "@std/core.ms",
	TomlOptions, TomlValue, parse, stringify from "@std/data/toml.ms",
	expect_equal, expect_false, expect_ok, expect_true, fail from "@std/test/test.ms",
	monotonic from "@std/time.ms",
)

fn entries(value TomlValue) Map[String, TomlValue]! {
	match value {
		TableValue(values) => return ok(values.clone())
		_ => return error(Error("expected TOML table"))
	}
}

fn items(value TomlValue) List[TomlValue]! {
	match value {
		ArrayValue(values) => return ok(values.clone())
		_ => return error(Error("expected TOML array"))
	}
}

fn limits(bytes, depth, values Int?) TomlOptions {
	return TomlOptions(max_bytes: bytes, max_depth: depth, max_values: values)
}

test "TOML scalars quoted keys comments exact integers and dates" {
	source := "title = \"é🙂 # text\" # comment\n'' = 'literal\\n'\nbool = true\nlarge = 9007199254740993\nhex = 0xDEAD_BEEF\noct = 0o755\nbin = 0b1010\nfloat = -1_2.5e+2\ndate = 2024-02-29\ntime = 07:32:00.123\nstamp = 1979-05-27 07:32:00-07:00\n"
	root := (entries(expect_ok(parse(text: source))?)?)
	(expect_equal(root["title"], TomlValue.StringValue("é🙂 # text"))?)
	expect_equal(root[""], TomlValue.StringValue("literal\\n"))?
	expect_equal(root["large"], TomlValue.IntValue(9007199254740993))?
	expect_equal(root["hex"], TomlValue.IntValue(3735928559))?
	expect_equal(root["oct"], TomlValue.IntValue(493))?
	expect_equal(root["bin"], TomlValue.IntValue(10))?
	expect_equal(root["float"], TomlValue.FloatValue(-1250.0))?
	expect_false(
		(root["stamp"] != TomlValue.DateTimeValue("1979-05-27 07:32:00-07:00"))
	)?
	expect_equal(root["date"], TomlValue.DateTimeValue("2024-02-29"))?
	expect_equal(root["time"], TomlValue.DateTimeValue("07:32:00.123"))?
}

test "TOML multiline strings Unicode escapes arrays and inline tables" {
	root := (
		entries(
			(
				expect_ok(
					parse(
						text: "basic = \"\"\"\nhello \\\n    world\\u0021\"\"\"\nliteral = '''\nraw\\text\nnext'''\narray = [1, # first\n true, {name = 'Ada', meta.age = 37},]\n"
					)
				)?
			)
		)?
	)
	expect_equal(root["basic"], TomlValue.StringValue("hello world!"))?
	expect_equal(root["literal"], TomlValue.StringValue("raw\\text\nnext"))?

	array := (items(root.get("array") or panic("called get() on null"))?)
	expect_equal(array.length(), 3)?

	person := (entries(array[2].clone())?)
	expect_equal(person["name"], TomlValue.StringValue("Ada"))?
	expect_false(
		(
			(
				(
					entries(
						person.get("meta") or panic(
							"called get() on null"
						)
					)?
				).get("age")
				or panic("called get() on null")
			) != TomlValue.IntValue(37)
		)
	)?
}

test "TOML implicit parents dotted keys and arrays of tables" {
	text := "[owner.details]\nname = 'Ada'\n[owner]\nactive = true\n[[products]]\nname = 'Hammer'\n[products.meta]\nstock = 3\n[[products]]\nname = 'Nail'\n[[products.variants]]\nsize = 1\n[[products.variants]]\nsize = 2\n"
	root := (entries(expect_ok(parse(text: text))?)?)
	owner := (entries(root.get("owner") or panic("called get() on null"))?)
	expect_false(
		(
			(
				(
					entries(
						owner.get("details") or panic(
							"called get() on null"
						)
					)?
				).get("name")
				or panic("called get() on null")
			) != TomlValue.StringValue("Ada")
		)
	)?

	products := (items(root.get("products") or panic("called get() on null"))?)
	expect_equal(products.length(), 2)?
	expect_false(
		(
			(
				entries(
					(
						entries(
							products.first() or panic(
								"called get() on null"
							)
						)?
					).get("meta") or panic("called get() on null")
				)?
			)["stock"] != TomlValue.IntValue(3)
		)
	)?
	(
		expect_equal(
			(
				items(
					(
						entries(
							products.last() or panic(
								"called get() on null"
							)
						)?
					)["variants"]
				)?
			).length(),
			2,
		)?
	)

	dotted := (entries(expect_ok(parse(text: "a.b.c = 1\na.b.d = 2\n"))?)?)
	(
		expect_equal(
			(
				entries(
					(
						entries(
							dotted.get("a") or panic(
								"called get() on null"
							)
						)?
					).get("b") or panic("called get() on null")
				)?
			).length(),
			2,
		)?
	)
}

test "TOML parses a long array of tables in order" {
	var source = ""
	for i in 0..30000 {
		source += f"[[items]]\nid = {i}\n"
	}

	root := (entries(expect_ok(parse(text: source))?)?)
	rows := items(root.get("items") or panic("called get() on null"))?
	expect_equal(rows.length(), 30000)?

	last := entries(rows[29999].clone())?
	expect_equal(last["id"], TomlValue.IntValue(29999))?
}

test "TOML dotted extensions define existing implicit parents" {
	for text in [
		"[a.b.c]\n[a]\nb.d=2\n[a.b]", "[a.b.c.d]\n[a]\nb.c.e=2\n[a.b]",
		"[a.b.c.d]\n[a]\nb.c.e=2\n[a.b.c]",
		"[a.'odd.key'.c]\n[a]\n'odd.key'.d=2\n[a.'odd.key']",
		"[[items]]\n[items.a.b.c]\n[items.a]\nb.d=2\n[items.a.b]"
	] {
		result := parse(text)
		expect_true(result.is_error())?
		expect_equal(result.err().kind, "EBADMSG")?
	}
}

test "TOML dotted extensions keep sibling assignments and child headers valid" {
	source := "[a.b.c]\nx=1\n[a]\nb.d=2\nb.e=3\n[a.b.f]\ny=4"
	expected := "[a.b]\nd=2\ne=3\n[a.b.c]\nx=1\n[a.b.f]\ny=4"
	parsed := expect_ok(parse(source))?
	expect_equal(parsed, expect_ok(parse(expected))?)?
	(expect_equal(expect_ok(parse(expect_ok(stringify(parsed))?))?, parsed)?)
}

test "TOML untouched implicit parents can still receive table headers" {
	source := "[a.b.c]\nx=1\n[a.b]\ny=2\n[a]\nz=3"
	expected := "[a]\nz=3\n[a.b]\ny=2\n[a.b.c]\nx=1"
	(expect_equal(expect_ok(parse(source))?, expect_ok(parse(expected))?)?)
}

test "TOML rejects malformed data redefinitions and closed inline tables" {
	for text in [
		"a=1\na=2", "[a]\n[a]", "a=1\n[a]", "a={b=1}\na.c=2", "a.b=1\n[a]", "a=[1 2]",
		"a=[,]", "a={b=1,}", "a={b=1\nb=2}", "a=01", "a=1_", "a=_1", "a=1__2", "a=+0x1",
		"a=1.", "a=.1", "a=1e", "a=9223372036854775808", "a=2023-02-29", "a=24:00:00",
		"a='unterminated", "a=\"\\uD800\"", "a=\"\\q\"", "a=true false", "a=1\rb=2",
		"[a.b.c]\nz=9\n[a]\nb.c.t=1", "[[a.b]]\n[a]\nb.y=2"
	] {
		cause := match parse(text: text) {
			ok(_) => return fail(f"invalid TOML accepted: {text}")
			error(cause) => cause
		}

		expect_equal(cause.kind, "EBADMSG")?
		(
			expect_false(
				(
					cause.details["line"].parse_int()
					or panic("called get() on null")
				) < 1
			)?
		)
		(
			expect_false(
				(
					cause.details["column"].parse_int()
					or panic("called get() on null")
				) < 1
			)?
		)
		(expect_true(cause.message.starts_with("TOML "))?)
	}
}

test "TOML optional limits include implicit tables and zero" {
	limited TomlValue! := error(Error("TOML limit exceeded", kind: "EOVERFLOW"))
	invalid TomlValue! := error(Error("invalid TOML input", kind: "EINVAL"))
	expect_false(
		(
			parse(
				text: "a=1",
				options: limits(bytes: 2, depth: null, values: null),
			) != limited
		)
	)?
	expect_false(
		(
			parse(
				text: "a.b=1",
				options: limits(bytes: null, depth: 2, values: null),
			) != limited
		)
	)?
	expect_false(
		(
			parse(
				text: "a.b=1",
				options: limits(bytes: null, depth: null, values: 2),
			) != limited
		)
	)?
	expect_false(
		(
			parse(
				text: "",
				options: limits(bytes: 0, depth: 1, values: 1),
			) != parse(text: "")
		)
	)?
	(
		expect_equal(
			parse(
				text: "",
				options: limits(bytes: null, depth: null, values: 0),
			),
			limited,
		)?
	)
	expect_false(
		(
			parse(
				text: "",
				options: limits(bytes: null, depth: -1, values: null),
			) != invalid
		)
	)?
	expect_false(
		(
			parse(
				text: "a=1",
				options: limits(bytes: 3, depth: 2, values: 2),
			) != parse(text: "a=1")
		)
	)?
}

test "TOML nonfinite floats CRLF and repeated separators" {
	root := (
		entries(
			(
				expect_ok(
					parse(
						text: "positive=inf\r\nnegative=-inf\r\nnan=+nan\r\ninteger=1_000_000\r\n"
					)
				)?
			)
		)?
	)

	match root["positive"] {
		FloatValue(number) => {
			(expect_false(number.is_finite() or number < 0.0)?)
		}
		_ => return fail("expected float")
	}

	match root["negative"] {
		FloatValue(number) => {
			(expect_false(number.is_finite() or number > 0.0)?)
		}
		_ => return fail("expected float")
	}

	match root["nan"] {
		FloatValue(number) => {
			(expect_true(number.is_nan())?)
		}
		_ => return fail("expected float")
	}

	expect_equal(root["integer"], TomlValue.IntValue(1000000))?
}

fn failure(text String) String {
	match parse(text: text) {
		ok(_) => return "accepted"
		error(cause) => return cause.message
	}
}

test "TOML errors report the offending line and column" {
	(
		expect_equal(
			failure("x = 1\ny = \"a\u{1}b\""),
			"TOML 2:7: invalid control character",
		)?
	)
	expect_equal(failure("x = 1\ny = 2\rz = 3"), "TOML 2:6: bare carriage return")?
	expect_equal(failure("x = 1\n\u{0}"), "TOML 2:1: invalid control character")?
	expect_equal(failure("a = 1\u{0}"), "TOML 1:6: invalid control character")?
	expect_equal(failure("y = True"), "TOML 1:5: invalid value")?
	expect_equal(failure("y = yes"), "TOML 1:5: invalid value")?
	expect_equal(failure("y = abc"), "TOML 1:5: invalid value")?
	expect_equal(failure("x = 1\ny = 1e"), "TOML 2:5: invalid exponent")?
}

test "TOML option fields default to none or the depth and value guards" {
	limited TomlValue! := error(Error("TOML limit exceeded", kind: "EOVERFLOW"))
	expect_equal(parse(text: "a=1", options: TomlOptions(max_bytes: 2)), limited)?
	expect_equal(parse(text: "a=1", options: TomlOptions()), parse(text: "a=1"))?
}

test "TOML stringify round trips scalars tables and arrays of tables" {
	source := "title = \"é🙂 \\\"q\\\" \\t tab\\u0001\"\nint = -42\nfloat = 3.0\nbig = 1e+21\nflag = true\ndate = 1979-05-27\nmixed = [1, \"two\", [3.5], {a = 1}]\nempty = []\n\"odd key\" = 1\n\n[server]\nhost = \"h\"\n\n[server.limits]\nmax = 5\n\n[[products]]\nname = \"a\"\n\n[[products]]\nname = \"b\"\n[products.tags]\nx = 1\n"
	parsed := (expect_ok(parse(text: source))?)
	text := (expect_ok(stringify(value: parsed))?)
	(expect_equal(expect_ok(parse(text: text))?, parsed)?)
	(expect_equal(expect_ok(stringify(value: (expect_ok(parse(text: text))?)))?, text)?)

	// Classification must keep empty and mixed arrays inline, including a
	// non-table after a table prefix. Only nonempty all-table arrays get headers.
	for control in [
		"empty = []\n", "early = [1, {x = 2}]\n", "late = [{x = 2}, 1]\n",
		"nested = [[{x = 2}], [3]]\n", "[[single]]\nx = 2\n", "[[empty_table]]\n",
		"[[items]]\nname = 'é🙂'\n[items.child]\nx = 2\n[[items]]\nname = 'second'\n"
	] {
		value := parse(control)?
		encoded := stringify(value)?
		expect_equal(parse(encoded)?, value)?
		expect_equal(stringify(value, encoded.length())?, encoded)?
		expect_true(stringify(value, encoded.length() - 1).is_error())?
	}

	expect_equal(stringify(parse("empty = []")?)?, "empty = []\n")?
	expect_equal(stringify(parse("late = [{x=2},1]")?)?, "late = [{ x = 2 }, 1]\n")?
	expect_equal(stringify(parse("[[single]]\nx=2")?)?, "[[single]]\nx = 2\n")?
}

test "TOML stringify requires a table root and honors max_bytes" {
	wrong String! := error(Error("invalid TOML input", kind: "EINVAL"))
	limited String! := error(Error("TOML limit exceeded", kind: "EOVERFLOW"))
	expect_equal(stringify(value: TomlValue.IntValue(1)), wrong)?

	root := (expect_ok(parse(text: "a = 1"))?)
	expect_equal(stringify(value: root, max_bytes: 3), limited)?

	exact String! := ok("a = 1\n")
	expect_equal(stringify(value: root, max_bytes: 6), exact)?
	expect_equal(stringify(value: root, max_bytes: -1), wrong)?
}

fn repeated(text String, count Int) String {
	if count <= 0 { return "" }
	if count == 1 { return text.clone() }

	half := repeated(text: text.clone(), count: count / 2)
	if count % 2 == 1 { return half.concat(half).concat(text) }

	return half.concat(half)
}

test "TOML long strings parse and stringify in linear time" {
	long := repeated(text: "x\\n", count: 150000)
	expected := repeated(text: "x\n", count: 150000)
	root := (expect_ok(parse(text: f"a = \"{long}\"\nb = '''{expected}'''"))?)
	table := (entries(root.clone())?)
	expect_equal(table["a"], TomlValue.StringValue(expected.clone()))?
	expect_equal(table["b"], TomlValue.StringValue(expected))?

	text := (expect_ok(stringify(value: root))?)
	(expect_equal(expect_ok(parse(text: text))?, root)?)
}

test "TOML stringify rejects invalid date-time text" {
	invalid String! := error(Error("invalid TOML input", kind: "EINVAL"))

	for text in ["bogus", "", "2024-13-01", "1979-05-27T07:32:00 junk"] {
		var table = Map[String, TomlValue]()
		table.add("x", TomlValue.DateTimeValue(text))
		expect_equal(stringify(TomlValue.TableValue(table.clone())), invalid)?

		var nested = Map[String, TomlValue]()
		nested.add("a", TomlValue.ArrayValue([TomlValue.TableValue(table)]))
		expect_equal(stringify(TomlValue.TableValue(nested)), invalid)?
	}

	var good = Map[String, TomlValue]()
	good.add("x", TomlValue.DateTimeValue("1979-05-27T07:32:00Z"))
	expect_equal((stringify(TomlValue.TableValue(good))?), "x = 1979-05-27T07:32:00Z\n")?
}

test "TOML deeply nested inline tables parse in linear time" {
	n := 6000
	text := "a = " + "{ b = ".repeat(n) + "1" + " }".repeat(n)
	started := monotonic()
	parsed := parse(text, TomlOptions())
	elapsed := monotonic().difference(started).to_milliseconds()
	value := parsed?
	expect_true(entries(value).is_ok())?
	if elapsed > 3000 { return fail(f"nested inline tables took {elapsed} ms") }
}

test "TOML parse without options stops deep nesting and none lifts it" {
	deep := "a = " + "[".repeat(20000) + "]".repeat(20000)
	if parse(deep).is_ok() { return fail("nesting over the default depth was accepted") }

	lifted := parse(deep, TomlOptions(max_depth: null, max_values: null))
	expect_true(lifted.is_ok())?
}
// expect-exit: 0
// expect-tests: passed=18 failed=0
