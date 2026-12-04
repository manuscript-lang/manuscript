// ms: allow_effect std.fs.read
import (
	list, read_file from "@std/os/fs.ms",
	from_scalars from "@std/string.ms",
	expect_equal, expect_true from "@std/test/test.ms",

	format_source from "./fmt.ms",
	drop_redundant_labels, format_drop_labels_error from "./fmt_labels.ms",
	fmt_find_marker from "./fmt_mask.ms",
	fmt_document, format_file_outcome from "./fmt_report.ms",
	fmt_slice, fmt_split_lines from "./fmt_text.ms",
	render from "./json_document.ms",
	check_ast from "@hir/check.ms",
	parse from "@syntax/parser.ms",
	Diagnostic, Span from "@syntax/span.ms",
)

test "format_source handles T!Error, compound assignment, grouped names, and imports" {
	src := "import b from \"./local.ms\"\nimport a from \"@std/bytes.ms\"\n\nfn add(x Int, y Int) Int!Error {\n    var total = x\n    total = total + y\n    return total\n}\n"
	res := format_source(src)
	expect_true(res.ok)?

	expected := "import (\n\ta from \"@std/bytes.ms\",\n\n\tb from \"./local.ms\",\n)\n\nfn add(x, y Int) Int! {\n\tvar total = x\n\ttotal += y\n\treturn total\n}\n"
	expect_equal(res.text, expected)?

	// Idempotent
	res2 := format_source(res.text)
	expect_true(res2.ok)?
	expect_equal(res2.text, res.text)?
}

test "format_source preserves multiline strings, block comments, and reflows wide prose comments" {
	src := "/* block\n   comment */\n// This is a very long prose comment line that definitely exceeds eighty eight characters in total width and should be reflowed.\nfn main() String {\n    return \"\"\"\n        hello\n        world\n    \"\"\"\n}\n"
	res := format_source(src)
	expect_true(res.ok)?
	expect_true(res.text.contains("/* block\n   comment */"))?
	expect_true(res.text.contains("\treturn \"\"\"\n"))?

	// Every reflowed prose comment line must fit within 88 chars
	out_lines := fmt_split_lines(res.text)
	var ci = 0

	while ci < out_lines.length() {
		if out_lines[ci].starts_with("// ") {
			expect_true(out_lines[ci].length() <= 88)?
		}
		ci += 1
	}

	res2 := format_source(res.text)
	expect_true(res2.ok)?
	expect_equal(res2.text, res.text)?
}

test "drop_redundant_labels removes redundant call labels and preserves enum labels and comments" {
	src := "enum Box {\n\tItem(key Int)\n}\n\nfn pair(key Int, other Int) Int {\n\treturn key + other\n}\n\nfn main() Int {\n\tkey := 1\n\t_b := Box.Item(key: key)\n\treturn pair(key: key, other: 2)\n}\n"
	ast := parse(0, src)
	expect_equal(ast.diags.length(), 0)?

	hir := check_ast(ast)
	dropped := drop_redundant_labels(hir, src)
	expect_true(dropped.contains("pair(key, other: 2)"))?
	expect_true(dropped.contains("Box.Item(key: key)"))?
}

test "fmt format-1 JSON report matches ms fmt --check --json schema" {
	clean_src := "fn main() Int => 1\n"
	o1 := format_file_outcome("main.ms", clean_src, true, null, null)
	expect_equal(o1.status, "clean")?

	j1 := render(fmt_document([o1]))
	expect_equal(
		j1,
		"{\n  \"format\": 1,\n  \"files\": [\n    {\n      \"path\": \"main.ms\",\n      \"status\": \"clean\"\n    }\n  ],\n  \"diagnostics\": []\n}",
	)?

	dirty_src := "fn main() Int!Error => 1\n"
	o2 := format_file_outcome("b.ms", dirty_src, true, null, null)
	expect_equal(o2.status, "needs_formatting")?

	j2 := render(fmt_document([o2]))
	expect_true(j2.contains("\"code\": \"MSF001\""))?
	expect_true(j2.contains("\"phase\": \"format\""))?

	bad_src := "fn main( {\n"
	o3 := format_file_outcome("bad.ms", bad_src, true, null, null)
	expect_equal(o3.status, "error")?
	expect_true(o3.console.contains("fmt only formats source that parses"))?

	j3 := render(fmt_document([o3]))
	expect_true(j3.contains("\"phase\": \"parse\""))?
}

fn unescape_fixture_line(s String) String {
	bs := s.to_bytes()
	var parts = List[String]()
	var seg = 0
	var i = 0
	n := bs.length()

	while i < n {
		if bs[i] == 92 and i + 1 < n {
			nxt := bs[i + 1]

			if nxt == 116 or nxt == 92 {
				if i > seg {
					parts.append(fmt_slice(s, seg, i))
				}

				if nxt == 116 {
					parts.append("\t")
				} else {
					parts.append("\\")
				}

				i += 2
				seg = i
				continue
			}
		}

		i += 1
	}

	if seg < n {
		parts.append(fmt_slice(s, seg, n))
	}
	return parts.join("")
}

test "format_source matches tests/format fixtures" {
	entries := list("../../tests/format")?
	var checked = 0
	var matched = 0
	var mismatches = List[String]()
	var i = 0

	while i < entries.length() {
		name := entries[i].name

		if not name.ends_with(".ms") {
			i += 1
			continue
		}

		raw := read_file(f"../../tests/format/{name}").wait()?.decode_utf8() or ""
		lines := fmt_split_lines(raw)
		var raw_src_lines = List[String]()
		var exp_lines = List[String]()
		var expect_mode = ""
		var has_error = false
		var li = 0

		while li < lines.length() {
			ln := lines[li]

			if (
				ln.starts_with("// expect-error:")
				or ln.starts_with("// expect-format-exit:")
			) {
				has_error = true
				li += 1
				continue
			}

			if ln.starts_with("// expect-fix:") {
				li += 1
				continue
			}

			if ln.starts_with("// expect-format:") {
				expect_mode = fmt_slice(ln, 17, ln.to_bytes().length()).trim().clone()
				li += 1
				continue
			}

			if ln == "// expect-formatted:" {
				exp_lines.append("")
				li += 1
				continue
			}

			if ln.starts_with("// expect-formatted: ") {
				body := fmt_slice(ln, 21, ln.to_bytes().length())
				exp_lines.append(unescape_fixture_line(body))
				li += 1
				continue
			}

			raw_src_lines.append(ln.clone())
			li += 1
		}

		if (
			not raw_src_lines.is_empty()
			and raw_src_lines[raw_src_lines.length() - 1].is_empty()
		) {
			raw_src_lines.pop()
		}

		src := raw_src_lines.join("\n") + "\n"

		if has_error or expect_mode.is_empty() {
			i += 1
			continue
		}

		// Skip fixtures that @syntax itself does not yet parse (e.g. bare `=> return`)
		if not parse(0, src).diags.is_empty() {
			i += 1
			continue
		}

		var stripped_before = List[String]()
		var bi = 0

		while bi < raw_src_lines.length() {
			if not raw_src_lines[bi].starts_with("// conform:") {
				stripped_before.append(raw_src_lines[bi].clone())
			}
			bi += 1
		}

		expected := if expect_mode == "unchanged" {
			stripped_before.join("\n") + "\n"
		} else {
			exp_lines.join("\n") + "\n"
		}
		res := format_source(src)
		checked += 1

		if not res.ok {
			mismatches.append(f"{name}: format_source failed unexpectedly")
		} else {
			res_lines := fmt_split_lines(res.text)
			var stripped_after = List[String]()
			var ai = 0

			while ai < res_lines.length() {
				if not res_lines[ai].starts_with("// conform:") {
					stripped_after.append(res_lines[ai].clone())
				}
				ai += 1
			}

			got := stripped_after.join("\n")

			if got != expected {
				al := fmt_split_lines(got)
				el := fmt_split_lines(expected)
				var d = 0
				while d < al.length() and d < el.length() and al[d] == el[d] {
					d += 1
				}

				got_ln := if d < al.length() { al[d].clone() } else { "<EOF>" }
				exp_ln := if d < el.length() { el[d].clone() } else { "<EOF>" }
				mismatches.append(f"{name} L{d + 1}: got [{got_ln}] exp [{exp_ln}]")
			} else {
				res2 := format_source(res.text)

				if not res2.ok or res2.text != res.text {
					mismatches.append(f"{name}: not idempotent")
				} else {
					matched += 1
				}
			}
		}

		i += 1
	}

	expect_true(checked >= 147)?

	if not mismatches.is_empty() {
		var msg = f"Matched {matched}/{checked}. Mismatches:\n"
		var m = 0

		while m < mismatches.length() and m < 40 {
			msg += "  " + mismatches[m] + "\n"
			m += 1
		}

		expect_equal(msg, "")?
	}

	expect_equal(matched, checked)?
}

test "format_source handles block comments, wide return if, and wide if statements idempotently" {
	// A /* ... */ block comment on its own line inside a body
	inline_src := "fn add(x Int, y Int) Int {\n\t/* plus */\n\treturn x + y\n}\n"
	r1 := format_source(inline_src)
	expect_true(r1.ok)?
	expect_true(r1.text.contains("/* plus */"))?

	r1b := format_source(r1.text)
	expect_true(r1b.ok)?
	expect_equal(r1b.text, r1.text)?

	// Wide single-line `return if ... { ... } else { ... }` (random.ms reproducer)
	ret_if := "fn hex_byte(value Int) UInt8 {\n\treturn if value < 10 { (48 + value).to_uint8() or 0 } else { (87 + value).to_uint8() or 0 }\n}\n"
	r2 := format_source(ret_if)
	expect_true(r2.ok)?
	expect_true(not r2.text.contains("return (\n"))?

	r2b := format_source(r2.text)
	expect_true(r2b.ok)?
	expect_equal(r2b.text, r2.text)?

	// Wide single-line `if` statement (env.ms reproducer): no spurious outer parens
	wide_if := "fn f(text String?) Void! {\n\tif text == null { return error(Error(\"environment: invalid data\", kind: \"EBADMSG\")) }\n}\n"
	r3 := format_source(wide_if)
	expect_true(r3.ok)?
	expect_true(not r3.text.contains("(\n\t\tif text == null"))?

	r3b := format_source(r3.text)
	expect_true(r3b.ok)?
	expect_equal(r3b.text, r3.text)?
}

test "drop_redundant_labels resolves methods, closures, enum/fn collisions, comments, and error wording" {
	// 1. Free function does NOT shadow method with reversed parameter order
	src1 := "fn combine(x Int, y Int) Int => x - y\n\ntype T {\n\tv Int\n}\n\nfn T.combine(y Int, x Int) Int => x - y\n\nfn main() Int {\n\tx := 10\n\ty := 2\n\tt := T(v: 0)\n\treturn t.combine(x: x, y: y)\n}\n"
	h1 := check_ast(parse(0, src1))
	d1 := drop_redundant_labels(h1, src1)
	expect_true(d1.contains("t.combine(x: x, y)"))?
	expect_true(not d1.contains("t.combine(x, y)"))?

	// 2. Shadowed local closure binding is NOT rewritten using top-level fn params
	src2 := "fn calc(a Int, b Int) Int => a - b\n\nfn main() Int {\n\ta := 10\n\tb := 2\n\tcalc := fn(b Int, a Int) Int => a - b\n\treturn calc(a: a, b: b)\n}\n"
	h2 := check_ast(parse(0, src2))
	d2 := drop_redundant_labels(h2, src2)
	expect_true(d2.contains("calc(a: a, b: b)"))?

	// 3. Methods A.sub(x, y) vs B.sub(y, x) resolve by receiver type
	src3 := "type A {\n\tv Int\n}\n\ntype B {\n\tv Int\n}\n\nfn A.sub(x Int, y Int) Int => x - y\n\nfn B.sub(y Int, x Int) Int => x - y\n\nfn main() Int {\n\tx := 10\n\ty := 2\n\ta := A(v: 0)\n\tb := B(v: 0)\n\treturn a.sub(x: x, y: y) + b.sub(x: x, y: y)\n}\n"
	h3 := check_ast(parse(0, src3))
	d3 := drop_redundant_labels(h3, src3)
	expect_true(d3.contains("a.sub(x, y)"))?
	expect_true(d3.contains("b.sub(x: x, y)"))?

	// 4. Enum case name colliding with free function does NOT block free function
	src4 := "enum Kind {\n\tpair(a Int, b Int)\n}\n\nfn pair(a Int, b Int) Int => a + b\n\nfn main() Int {\n\ta := 1\n\tb := 2\n\t_k := Kind.pair(a: a, b: b)\n\treturn pair(a: a, b: b)\n}\n"
	h4 := check_ast(parse(0, src4))
	d4 := drop_redundant_labels(h4, src4)
	expect_true(d4.contains("Kind.pair(a: a, b: b)"))?
	expect_true(d4.contains("return pair(a, b)"))?

	// 5. format_drop_labels_error emits literal `(N error(s))`
	err_msg := format_drop_labels_error(
		"a.ms",
		"fn f() Int => \"x\"\n",
		[Diagnostic("type", Span(0, 14, 17), "expected Int, found String")],
	)
	expect_true(err_msg.contains("(1 error(s))"))?

	// 6. Generic method calls unwrap NK_TYPE_APPLY over NK_MEMBER
	src7 := "type Box {\n\tv Int\n}\n\nfn Box.wrap[T](x T) T => x\n\nfn Box.pair[T](x, y T) T => x\n\nfn main() Int {\n\tb := Box(v: 1)\n\tx := 2\n\ty := 3\n\treturn b.wrap[Int](x: x) + b.pair[Int](y: y, x: x)\n}\n"
	h7 := check_ast(parse(0, src7))
	d7 := drop_redundant_labels(h7, src7)
	expect_true(d7.contains("b.wrap[Int](x)"))?
	expect_true(d7.contains("b.pair[Int](y: y, x)"))?
}

test "format_source preserves f-string nested quotes" {
	// f-string with nested string literal containing "/*"
	src3 := "fn f() String {\n\treturn f\"prefix {\"/*\"} suffix\" // keep\n}\n"
	r3 := format_source(src3)
	expect_true(r3.ok)?
	expect_equal(
		r3.text,
		"fn f() String {\n\treturn f\"prefix {\"/*\"} suffix\"  // keep\n}\n",
	)?
	expect_equal(format_source(r3.text).text, r3.text)?
}

// ms: allow_effect std.fs.read
fn collect_ms_files(dir String, var out List[String]) Void! {
	entries := list(dir)?
	var i = 0

	while i < entries.length() {
		e := entries[i]
		path := f"{dir}/{e.name}"

		if e.directory {
			collect_ms_files(path, out)?
		} else if e.name.ends_with(".ms") {
			out.append(path)
		}

		i += 1
	}
}

// ms: allow_effect std.fs.read
fn verify_corpus_dir(dir String, min_files Int) Void! {
	var files = List[String]()
	collect_ms_files(dir, files)?
	expect_true(files.length() >= min_files)?

	var failures = List[String]()
	var i = 0

	while i < files.length() {
		path := files[i]
		src := read_file(path).wait()?.decode_utf8() or ""
		r1 := format_source(src)

		if not r1.ok {
			failures.append(f"{path}: pass 1 failed")
		} else {
			r2 := format_source(r1.text)

			if not r2.ok {
				failures.append(f"{path}: pass 2 failed")
			} else if r2.text != r1.text {
				failures.append(f"{path}: not idempotent")
			}
		}

		i += 1
	}

	if not failures.is_empty() {
		var msg = f"{failures.length()} failures:\n"
		var f = 0

		while f < failures.length() and f < 30 {
			msg += "  " + failures[f] + "\n"
			f += 1
		}

		expect_equal(msg, "")?
	}

	expect_equal(failures.length(), 0)?
}

test "format_source succeeds and is idempotent across all compiler/ .ms files" {
	verify_corpus_dir("../../compiler", 40)?
}

test "format_source succeeds and is idempotent across all src/stdlib/ .ms files" {
	verify_corpus_dir("../../src/stdlib", 100)?
}

test "a void statement is one statement when blocks are paragraphed" {
	src := "fn a(x Bool) Int {\n\tif x {\n\t\tvoid stderr().write(\"a\").get()\n\t}\n\treturn 1\n}\n\nfn b(x Bool) Int {\n\tvoid foo()\n\treturn 1\n}\n"
	expect_equal(format_source(src).text, src)?
}

test "a nested fn with a body and a destructuring binding are paragraphs like C" {
	src := "fn a(red Int) Int {\n\tlevels := [0, 95]\n\n\tfn nearest(value Int) Int {\n\t\tvar best = 0\n\t\tbest += value\n\t\treturn best\n\t}\n\n\treturn nearest(red)\n}\n\nfn b(x Int) Int {\n\t{value, source} := draw(x)\n\tfraction := value / 2\n\tspan := x - 1\n\treturn span\n}\n"
	expect_equal(format_source(src).text, src)?
}

test "a text that holds every private-use scalar still gets a marker it does not hold" {
	var scalars = List[Int]()
	for cp in 0xE000..0xF900 {
		scalars.append(cp)
	}

	text := from_scalars(scalars).get_or("")
	marker := fmt_find_marker(text)
	expect_true(not marker.is_empty())?
	expect_true(not text.contains(marker))?
}
