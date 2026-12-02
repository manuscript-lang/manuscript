import (
	from_scalars from "@std/string.ms",
	expect_equal, expect_true from "@std/test/test.ms",

	DiagNote,
	PrintableDiag,
	SourcePos,
	TextFix,
	classify_diag,
	classify_subcode,
	explain_code,
	format_diag_json,
	json_escape_string,
	offset_to_pos,
	plain_pos,
	render_diag_terminal,
	render_diag_with_notes,
	render_diags_json,
	render_findings_json,
	render_findings_terminal from "./diag_fmt.ms",
	Diagnostic, Span from "@syntax/span.ms",
)

test "offset_to_pos counts leading tabs as 4 columns and handles CRLF" {
	src := "fn main() {\r\n\tx := 1\r\n}\r\n"

	// Offset 14 is 'x' on line 2 after 1 leading tab -> col 5
	p := offset_to_pos(src, 14)
	expect_equal(p.line, 2)?
	expect_equal(p.column, 5)?
	expect_equal(p.offset, 14)?
}

test "plain_pos counts a leading tab as one column, as lint findings do" {
	p := plain_pos("fn main() {\n\tx := 1\n}\n", 13)
	expect_equal(p.line, 2)?
	expect_equal(p.column, 2)?
}

test "render_diag_terminal formats gutter, tabs, CRLF, multi-line, and EOF spans" {
	src := "fn main() {\r\n\tx Int := \"no\"\r\n}\r\n"
	d := Diagnostic("type", Span(0, 23, 27), "expected Int, found String")
	out := render_diag_terminal(d, src, "main.ms")
	expected := "main.ms:2:14: type: expected Int, found String\n   |\n 2 |     x Int := \"no\"\n   |              ^^^^"
	expect_equal(out, expected)?

	// Multi-line span clamps to end of starting line
	ml := Diagnostic("parse", Span(0, 14, 30), "unterminated")
	ml_out := render_diag_terminal(ml, src, "main.ms")
	expect_true(ml_out.contains(" 2 |     x Int := \"no\"\n   |     ^^^^^^^^^^^^^"))?

	// EOF / zero-width span renders single caret
	eof_src := "fn f() Int"
	eof_d := Diagnostic("parse", Span(0, 10, 10), "expected '{'")
	eof_out := render_diag_terminal(eof_d, eof_src, "a.ms")
	expect_true(eof_out.ends_with(" 1 | fn f() Int\n   |           ^"))?
}

test "render_diag_terminal handles long-line windowing, control chars, and notes" {
	// Long line (> 200 cells) windows with ellipsis
	var parts = List[String]()
	var i = 0

	while i < 240 {
		parts.append("a")
		i += 1
	}

	long_line := parts.join("")
	d := Diagnostic("type", Span(0, 150, 155), "bad")
	out := render_diag_terminal(d, long_line, "long.ms")
	ellipsis := from_scalars([0x2026]).get_or("")
	expect_true(out.contains(ellipsis))?
	expect_true(out.contains("^^^^^"))?

	// Control characters become Unicode Control Pictures
	esc := from_scalars([0x1B]).get_or("")
	ctrl_src := f"x := \"{esc}\""
	cd := Diagnostic("parse", Span(0, 6, 7), "control char")
	cout := render_diag_terminal(cd, ctrl_src, "c.ms")
	pic := from_scalars([0x241B]).get_or("")
	expect_true(cout.contains(pic))?

	// Notes appended cleanly
	notes := [DiagNote(Span(0, 0, 0), "declared here")]
	nout := render_diag_with_notes(cd, notes, ctrl_src, "c.ms")
	expect_true(nout.ends_with("\nnote: declared here"))?
}

test "classify_diag, classify_subcode, and explain_code cover family codes and subcodes" {
	expect_equal(classify_diag("parse", "expected '{'"), "MS1000")?
	expect_equal(classify_diag("parse", "invalid UTF-8 sequence"), "MS1001")?
	expect_equal(classify_diag("parse", "bad indent in suite"), "MS1002")?
	expect_equal(classify_diag("resolution", "unknown binding foo"), "MS2001")?
	expect_equal(classify_diag("resolution", "unknown standard module foo"), "MS2002")?
	expect_equal(classify_diag("resolution", "redundant prelude import Int"), "MS2003")?
	expect_equal(classify_diag("type", "expected Int, found String"), "MS3001")?
	expect_equal(classify_diag("type", "duplicate argument x"), "MS3002")?
	expect_equal(classify_diag("type", "missing argument y"), "MS3003")?
	expect_equal(classify_diag("type", "unknown argument z"), "MS3004")?
	expect_equal(classify_diag("type", "overlapping implementation"), "MS3010")?
	expect_equal(classify_diag("type", "nominal source data required"), "MS3012")?
	expect_equal(classify_diag("type", "key must satisfy Hashable"), "MS3021")?
	expect_equal(classify_diag("type", "captured value moved"), "MS3030")?
	expect_equal(classify_diag("type", "recursive type infinite"), "MS3040")?
	expect_equal(classify_diag("type", "match is not exhaustive"), "MS3050")?
	expect_equal(classify_diag("type", "x is an immutable binding"), "MS3060")?
	expect_equal(classify_diag("type", "numeric literal out of range"), "MS3070")?
	expect_equal(classify_diag("type", "cannot infer type argument"), "MS3080")?
	expect_equal(classify_diag("lowering", "internal error"), "MS4000")?
	expect_equal(classify_diag("other", "something"), "MS0000")?
	expect_equal(
		classify_subcode("MS2001", "unknown binding x; declare it") or "",
		"MS2001.1",
	)?
	expect_equal(
		classify_subcode("MS3001", "expected Int, found String") or "",
		"MS3001.1",
	)?
	expect_equal(
		classify_subcode("MS3060", "x is an immutable binding; add var") or "",
		"MS3060.2",
	)?
	expect_equal(classify_subcode("MS3080", "cannot infer T") or "", "MS3080.1")?

	info := explain_code("ms3001.1")
	expect_true(info != null)?

	if info != null {
		expect_equal(info.code, "MS3001.1")?
		expect_equal(info.title, "Type mismatch")?
	}
}

test "json_escape_string and render_diags_json emit HTML-safe format-1 JSON" {
	ls := from_scalars([0x2028]).get_or("")
	ps := from_scalars([0x2029]).get_or("")
	escaped := json_escape_string(f"<tag>&{ls}{ps}\"\\")
	expect_equal(escaped, "\"\\u003ctag\\u003e\\u0026\\u2028\\u2029\\\"\\\\\"")?

	empty_json := render_diags_json(List[Diagnostic]())
	expect_equal(empty_json, "{\n  \"format\": 1,\n  \"diagnostics\": []\n}\n")?

	d := Diagnostic("type", Span(0, 5, 8), "expected Int, found String")
	one_json := render_diags_json([d])
	expect_true(one_json.contains("\"code\": \"MS3001\""))?
	expect_true(one_json.contains("\"subcode\": \"MS3001.1\""))?
	expect_true(one_json.contains("\"phase\": \"type\""))?

	// Findings JSON with fix and --with-text
	src := "var x = 1\n"
	pd := PrintableDiag(
		"main.ms",
		"type",
		"",
		false,
		Span(0, 4, 5),
		true,
		"expected Int, found String",
		List[DiagNote](),
		TextFix(4, 5, "y"),
	)
	var sources = Map[String, String]()
	sources["main.ms"] = src

	fjson := render_findings_json([pd.clone()], sources, true, "ok", "")
	expect_true(fjson.contains("\"fix\": {"))?
	expect_true(fjson.contains("\"text\": {"))?
	expect_true(fjson.contains("\"replacement\": \"y\""))?

	fterm := render_findings_terminal("", [pd], sources, false)
	expect_true(fterm.contains("1 error; fix them and re-run\n"))?
	void format_diag_json(
		"a.ms",
		"parse",
		"err",
		SourcePos(1, 1, 0),
		false,
		SourcePos(1, 1, 0),
		null,
		"",
	)
}

test "render_findings_terminal does not increment errors summary for lint errors" {
	src := "fn f() Int => 1\n"
	lint_err := PrintableDiag(
		"main.ms",
		"",
		"MSL107",
		false,
		Span(0, 0, 2),
		true,
		"avoid nested match",
		List[DiagNote](),
		null,
	)
	lint_warn1 := PrintableDiag(
		"main.ms",
		"",
		"MSL001",
		true,
		Span(0, 3, 4),
		true,
		"unused binding",
		List[DiagNote](),
		null,
	)
	lint_warn2 := PrintableDiag(
		"main.ms",
		"",
		"MSL002",
		true,
		Span(0, 7, 10),
		true,
		"another warning",
		List[DiagNote](),
		null,
	)
	var sources = Map[String, String]()
	sources["main.ms"] = src

	out := render_findings_terminal(
		"",
		[lint_err, lint_warn1, lint_warn2],
		sources,
		false,
	)
	expect_true(out.contains("main.ms:1:1: MSL107: avoid nested match"))?
	expect_true(not out.contains("fix them and re-run"))?
	expect_true(out.contains("2 warnings;"))?
}
