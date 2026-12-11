// conform: tags=testing,tier-stdlib
// conform: phase=test
import (
	panic from "@std/core.ms",
	parse_dotenv, parse_ini from "@std/data/config.ms",
	expect_equal, expect_ok, expect_true, fail from "@std/test/test.ms",
)

test "dotenv reads names, quotes, comments and export" {
	text := "# settings\nPORT=8080\nexport HOST = example.com # primary\nNAME='my # app'\nTITLE=\"two\nlines\" # note\nEMPTY=\nTICK=`a b`\n"
	values := (expect_ok(parse_dotenv(text))?)
	expect_equal(values.keys(), ["PORT", "HOST", "NAME", "TITLE", "EMPTY", "TICK"])?
	expect_equal(values.get_or("PORT", ""), "8080")?
	expect_equal(values.get_or("HOST", ""), "example.com")?
	expect_equal(values.get_or("NAME", ""), "my # app")?
	expect_equal(values.get_or("TITLE", ""), "two\nlines")?
	expect_equal(values.get_or("EMPTY", "x"), "")?
	expect_equal(values.get_or("TICK", ""), "a b")?
}

test "dotenv ends a bare value only at a hash that starts it or follows a space" {
	values := (
		expect_ok(
			parse_dotenv(
				"A=ab#cd\nB=https://x/#top\nC=1\t# c\nD=#only\nE=x #y\n"
			)
		)?
	)
	expect_equal(values.get_or("A", "x"), "ab#cd")?
	expect_equal(values.get_or("B", "x"), "https://x/#top")?
	expect_equal(values.get_or("C", "x"), "1")?
	expect_equal(values.get_or("D", "x"), "")?
	expect_equal(values.get_or("E", "x"), "x")?
}

test "dotenv keeps spaces and tabs inside a multiline quoted value" {
	text := "A=\"hello  \nworld\"\nB='x \t\ny'\nC=`z   \nw` # c\nD=  \"one  \" \n"
	values := (expect_ok(parse_dotenv(text))?)
	expect_equal(values.get_or("A", ""), "hello  \nworld")?
	expect_equal(values.get_or("B", ""), "x \t\ny")?
	expect_equal(values.get_or("C", ""), "z   \nw")?
	expect_equal(values.get_or("D", ""), "one  ")?
}

test "dotenv later duplicates replace earlier values" {
	values := (expect_ok(parse_dotenv("A=1\nB=2\nA=3\n"))?)
	expect_equal(values.keys(), ["A", "B"])?
	expect_equal(values.get_or("A", ""), "3")?
}

test "dotenv accepts empty text and a byte-order mark" {
	expect_equal((expect_ok(parse_dotenv(""))?).length(), 0)?
	expect_equal((expect_ok(parse_dotenv("\u{feff}A=1"))?).get_or("A", ""), "1")?
	(
		expect_equal(
			(expect_ok(parse_dotenv("\r\nA=1\r\nB=2\r\n"))?).get_or(
				"B",
				"",
			),
			"2",
		)?
	)
}

test "dotenv rejects malformed lines with their line number" {
	bad := ["=x", "A B=1", "1A=2", "A='open", "A='x' junk", "NOEQUALS", "export  =bad"]
	for text in bad {
		if _ := parse_dotenv(text) { return fail(f"accepted {text}") }
	}

	result := parse_dotenv("A=1\n\nB='x' junk\n")
	if _ := result { return fail("accepted trailing text") }

	(
		expect_equal(
			result,
			error(
				Error(
					"config: line 3: unexpected text after quoted value",
					details: {"line": "3"},
					kind: "EBADMSG",
				)
			),
		)?
	)
}

test "ini reads sections, both separators, comments and quotes" {
	text := "top = 1\n; comment\n[db]\nhost = localhost\nport: 5432\nurl = a=b:c\n# note\n[ app ]\nname = \"x ; y\" \nmode = fast ; inline\n[db]\nuser = ann\n"
	ini := (expect_ok(parse_ini(text))?)
	expect_equal(ini.keys(), ["", "db", "app"])?
	expect_equal(ini.get_or("", Map[String, String]()).get_or("top", ""), "1")?

	db := ini.get_or("db", Map[String, String]())
	expect_equal(db.keys(), ["host", "port", "url", "user"])?
	expect_equal(db.get_or("port", ""), "5432")?
	expect_equal(db.get_or("url", ""), "a=b:c")?

	app := ini.get_or("app", Map[String, String]())
	expect_equal(app.get_or("name", ""), "x ; y")?
	expect_equal(app.get_or("mode", ""), "fast")?
}

test "ini rejects malformed lines" {
	for text in ["[open", "just words", "= value"] {
		if _ := parse_ini(text) { return fail(f"accepted {text}") }
	}

	result := parse_ini("a=1\nbad")
	if _ := result { return fail("accepted") }

	(
		expect_equal(
			result,
			error(
				Error(
					"config: line 2: expected key = value",
					details: {"line": "2"},
					kind: "EBADMSG",
				)
			),
		)?
	)
}

test "dotenv multi-line quotes stay linear" {
	lines := "x\n".repeat(200000)
	values := (expect_ok(parse_dotenv(f"A=\"{lines}end\" # c\nB=1"))?)
	expect_equal(values.get_or("B", ""), "1")?
	expect_equal(values.get_or("A", "").scalar_length(), 400003)?
	expect_true(parse_dotenv(f"A=\"{lines}").is_error())?
}

test "ini detects comments before trimming empty assignment values" {
	for separator in ["=", ":"] {
		for marker in ["#", ";"] {
			text := f"empty{separator} {marker} optional\n[設定]\nkey{separator}old\nkey{separator}   {marker} replaced\nplain{separator}\n"
			ini := parse_ini(text)?
			(
				expect_equal(
					(
						ini.get("")
						or panic("called get() on null")
					).get("empty") or panic("called get() on null"),
					"",
				)?
			)

			section := ini.get("設定") or panic("called get() on null")
			expect_equal(section.keys(), ["key", "plain"])?
			(expect_equal(section.get("key") or panic("called get() on null"), "")?)
			(expect_equal(section.get("plain") or panic("called get() on null"), "")?)
		}
	}
}

test "ini preserves literal markers and quoted whitespace" {
	ini := parse_ini(
		"hash=#literal\nsemi:;literal\ntab=\t#literal\ninner=x\t;literal\nquoted=  \" # text ; 界 \"  \nsingle:  ' ; text # é '  \nempty= \"\"\n"
	)?
	values := ini.get("") or panic("called get() on null")
	(expect_equal(values.get("hash") or panic("called get() on null"), "#literal")?)
	(expect_equal(values.get("semi") or panic("called get() on null"), ";literal")?)
	(expect_equal(values.get("tab") or panic("called get() on null"), "#literal")?)
	(expect_equal(values.get("inner") or panic("called get() on null"), "x\t;literal")?)
	(
		expect_equal(
			values.get("quoted") or panic("called get() on null"),
			" # text ; 界 ",
		)?
	)
	(
		expect_equal(
			values.get("single") or panic("called get() on null"),
			" ; text # é ",
		)?
	)
	expect_equal(values.get("empty") or panic("called get() on null"), "")?
}

test "dotenv keeps CRLF inside a quoted value and accepts CRLF records" {
	values := (
		expect_ok(
			parse_dotenv(
				"A=\"one\r\ntwo\"\r\nB=3\r\nC='x\r\n\r\ny' # c\r\nD=\"z\"\r\n"
			)
		)?
	)
	expect_equal(values.get_or("A", ""), "one\r\ntwo")?
	expect_equal(values.get_or("B", ""), "3")?
	expect_equal(values.get_or("C", ""), "x\r\n\r\ny")?
	expect_equal(values.get_or("D", ""), "z")?

	mixed := (expect_ok(parse_dotenv("A=\"a\nb\r\nc\"\nB=1"))?)
	expect_equal(mixed.get_or("A", ""), "a\nb\r\nc")?
}

test "INI comments follow quoted values" {
	ini := (
		expect_ok(
			parse_ini(
				"a = \"x # y\" # comment\nb = 'p ; q' ; note\nc = \"plain\" # n\nd = \"k\"#tight\ne = \"q\"\nf = \"w\" tail\""
			)
		)?
	)
	top := ini.get_or("", Map[String, String]())
	expect_equal(top.get_or("a", ""), "x # y")?
	expect_equal(top.get_or("b", ""), "p ; q")?
	expect_equal(top.get_or("c", ""), "plain")?
	expect_equal(top.get_or("d", ""), "\"k\"#tight")?
	expect_equal(top.get_or("e", ""), "q")?
	expect_equal(top.get_or("f", ""), "w\" tail")?
}

test "INI comments after quotes may contain the quote and ignore tab-only markers" {
	ini := (
		expect_ok(
			parse_ini(
				"a=\"x\" # note \"\nb='y' ; it's\nc=\"z\"  ;   \"q\"\nd=\"x\"\t#literal\ne='t'\t;literal"
			)
		)?
	)
	top := ini.get_or("", Map[String, String]())
	expect_equal(top.get_or("a", ""), "x")?
	expect_equal(top.get_or("b", ""), "y")?
	expect_equal(top.get_or("c", ""), "z")?
	expect_equal(top.get_or("d", ""), "\"x\"\t#literal")?
	expect_equal(top.get_or("e", ""), "'t'\t;literal")?
}
// expect-exit: 0
// expect-tests: passed=14 failed=0
