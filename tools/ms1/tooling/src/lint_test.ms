import (
	expect_equal, expect_true from "@std/test/test.ms",

	lint_printable, lint_source from "./lint.ms",
	LintFinding from "./lint_finding.ms",
	lint_is_error, lint_rule, lint_rules from "./lint_rules.ms",
)

fn codes(file, source &String) List[String] {
	return lint_source(file, source).map(f => f.code.clone())
}

test "rule table is ordered and finds rules case-insensitively" {
	rules := lint_rules()
	expect_equal(rules.length(), 33)?
	expect_equal(rules[0].code, "MSL001")?
	expect_true(lint_is_error("MSL107"))?
	expect_true(not lint_is_error("msl001"))?
	expect_true(lint_rule("msl136") != null)?
	expect_true(lint_rule("MSL999") == null)?
}

test "trailing whitespace and a missing final newline" {
	found := lint_source("main.ms", "fn main() Void {  \n}")
	expect_equal(found.length(), 2)?
	expect_equal(found[0].code, "MSL001")?
	expect_equal(found[0].start, 16)?
	expect_equal(found[1].code, "MSL002")?
	expect_equal(found[1].start, 20)?
}

test "trailing whitespace inside a multi-line string is text" {
	src := "x := \"\"\"\n  a  \n\"\"\"\n"
	expect_equal(codes("main.ms", src).length(), 0)?
}

test "floor division reads like a comment" {
	src := "fn f(lo, hi Int) Int {\n\treturn (lo + hi) // 2\n}\n"
	expect_equal(codes("main.ms", src), ["MSL133"])?
	expect_equal(codes("main.ms", "total := 1 + 2 // 3\n").length(), 0)?
}

test "nested match is reported and the allowance silences it" {
	src := "fn f(a Int, b Int) Int {\n\treturn match a {\n\t\t1 => match b {\n\t\t\t2 => 3\n\t\t\t_ => 4\n\t\t}\n\t\t_ => 5\n\t}\n}\n"
	found := lint_source("main.ms", src)
	expect_equal(found.length(), 1)?
	expect_equal(found[0].code, "MSL107")?
	expect_equal(found[0].start, 50)?

	allowed := "fn f(a Int, b Int) Int {\n\treturn match a {\n\t\t// manuscript:allow-nested-match small table\n\t\t1 => match b {\n\t\t\t2 => 3\n\t\t\t_ => 4\n\t\t}\n\t\t_ => 5\n\t}\n}\n"
	expect_equal(codes("main.ms", allowed).length(), 0)?
}

test "markdown fences lint their code, as a module or as statements" {
	doc := "# T\n\n```ms\nfn f(a Int) Int {\n    return match a {\n        1 => match a {\n            _ => 1\n        }\n        _ => 2\n    }\n}\n```\n\n```ms\nx := match 1 {\n    1 => match 2 {\n        _ => 3\n    }\n    _ => 4\n}\n```\n"
	found := lint_source("doc.md", doc)
	expect_equal(found.length(), 2)?
	expect_equal(found[0].start, 63)?
	expect_equal(found[1].start, 160)?
}

test "findings print with their rule severity" {
	found := lint_source("main.ms", "x := 1 \n")
	printable := lint_printable("main.ms", found[0])
	expect_true(printable.warning)?
	expect_equal(printable.code, "MSL001")?
}

fn apply(source &String, finding &LintFinding) String {
	bs := source.to_bytes()
	head := (
		bs.view(0, finding.fix_start.to_int().to_uint64_wrapping()).decode_utf8() or ""
	)
	tail := (
		bs.view(
			finding.fix_end.to_int().to_uint64_wrapping(), bs.length()
		).decode_utf8()
		or ""
	)
	return head + finding.replacement + tail
}

test "an unused import is reported with the edit that removes its line" {
	src := "import read_file from \"@std/os/fs.ms\"\n\nfn main() Void {\n\tprint(\"hi\")\n}\n"
	found := lint_source("main.ms", src)
	expect_equal(found.length(), 1)?
	expect_equal(found[0].code, "MSL102")?
	expect_equal(found[0].message, "Import read_file is never used")?
	expect_equal(found[0].start, 7)?
	expect_equal(found[0].fix_start, 0)?
	expect_equal(found[0].fix_end, 38)?
	expect_equal(apply(src, found[0]), "\nfn main() Void {\n\tprint(\"hi\")\n}\n")?
}

test "imports used as code, as a type or inside an f-string are kept" {
	src := "import a, b, c from \"x.ms\"\n\nfn main(v b) Void {\n\tprint(f\"{c(1)}\")\n\ta()\n}\n"
	expect_equal(codes("main.ms", src).length(), 0)?
}

test "one unused name leaves the others and the comma goes with it" {
	src := "import a, b, c from \"x.ms\"\n\nfn main() Void {\n\ta()\n\tc()\n}\n"
	found := lint_source("main.ms", src)
	expect_equal(found.length(), 1)?
	expect_equal(
		apply(src, found[0]),
		"import a, c from \"x.ms\"\n\nfn main() Void {\n\ta()\n\tc()\n}\n"
	)?

	last := "import a, b from \"x.ms\"\n\nfn main() Void {\n\ta()\n}\n"
	found_last := lint_source("main.ms", last)
	expect_equal(
		apply(last, found_last[0]),
		"import a from \"x.ms\"\n\nfn main() Void {\n\ta()\n}\n"
	)?
}

test "grouped imports drop an unused clause or the whole group" {
	src := "import (\n\ta from \"x.ms\",\n\tb from \"y.ms\",\n)\n\nfn main() Void {\n\ta()\n}\n"
	found := lint_source("main.ms", src)
	expect_equal(found.length(), 1)?
	expect_equal(
		apply(src, found[0]),
		"import (\n\ta from \"x.ms\",\n)\n\nfn main() Void {\n\ta()\n}\n"
	)?

	all := "import (\n\ta from \"x.ms\",\n\tb from \"y.ms\",\n)\n\nfn main() Void {\n}\n"
	every := lint_source("main.ms", all)
	expect_equal(every.length(), 2)?
	expect_equal(apply(all, every[0]), "\nfn main() Void {\n}\n")?
}

test "an index loop that only reads xs[i] is MSL123" {
	src := "fn f(xs List[Int]) Int {\n\tvar total = 0\n\tfor i in 0..xs.length().to_int_wrapping() {\n\t\ttotal += xs[i]\n\t}\n\treturn total\n}\n"
	found := lint_source("main.ms", src)
	expect_equal(found.map(f => f.code.clone()), ["MSL123"])?
	expect_equal(
		found[0].message,
		"Loop over the list directly: `for item in xs:` instead of indexing xs[i]"
	)?

	other := "fn f(xs List[Int]) Int {\n\tvar total = 0\n\tfor i in 0..xs.length().to_int_wrapping() {\n\t\ttotal += xs[i] * i\n\t}\n\treturn total\n}\n"
	expect_equal(codes("main.ms", other).length(), 0)?
}

test "an index read in an f-string counts as a use of the counter" {
	src := "fn f(xs List[String]) Void {\n\tfor i in 0..xs.length().to_int_wrapping() {\n\t\tprint(f\"{i}: {xs[i]}\")\n\t}\n}\n"
	expect_equal(codes("main.ms", src).length(), 0)?
}

test "accumulating loops are MSL124 and appending loops are MSL125" {
	build := "fn f(xs List[Int]) List[Int] {\n\tvar out List[Int] = []\n\tfor x in xs {\n\t\tif x > 0 {\n\t\t\tout.append(x)\n\t\t}\n\t}\n\treturn out\n}\n"
	expect_equal(codes("main.ms", build), ["MSL124"])?

	sum := "fn f(xs List[Int]) Int {\n\tvar total = 0\n\tfor x in xs {\n\t\ttotal += x\n\t}\n\treturn total\n}\n"
	expect_equal(codes("main.ms", sum), ["MSL124"])?

	every := "fn f(xs List[Int], out List[Int]) Void {\n\tfor x in xs {\n\t\tout.append(x.clone())\n\t}\n}\n"
	expect_equal(codes("main.ms", every), ["MSL125"])?

	early := "fn f(xs List[Int]) List[Int]! {\n\tvar out = List[Int]()\n\tfor x in xs {\n\t\tout.append(check(x)?)\n\t}\n\treturn out\n}\n"
	expect_equal(codes("main.ms", early).length(), 0)?
}

test "a binding returned on the next line is MSL126 with a rewrite" {
	src := "fn f(a, b Int) Int {\n\ttotal := a + b\n\treturn total\n}\n"
	found := lint_source("main.ms", src)
	expect_equal(found.map(f => f.code.clone()), ["MSL126"])?
	expect_equal(apply(src, found[0]), "fn f(a, b Int) Int {\n\treturn a + b\n}\n")?
}

test "a call bound and returned on the next line keeps its closing parenthesis" {
	src := "fn f(n Int) Int {\n\tx := g(n - 1)\n\treturn x\n}\n"
	found := lint_source("main.ms", src)
	expect_equal(found.map(f => f.code.clone()), ["MSL126"])?
	expect_equal(apply(src, found[0]), "fn f(n Int) Int {\n\treturn g(n - 1)\n}\n")?
}

test "a final return the function already makes is MSL128 with its line removed" {
	src := "fn f() Void {\n\tprint(\"x\")\n\treturn\n}\n"
	found := lint_source("main.ms", src)
	expect_equal(found.map(f => f.code.clone()), ["MSL128"])?
	expect_equal(apply(src, found[0]), "fn f() Void {\n\tprint(\"x\")\n}\n")?

	result := "fn g() Void! {\n\tprint(\"x\")\n\treturn ok()\n}\n"
	expect_equal(codes("main.ms", result), ["MSL128"])?
	expect_equal(
		codes("main.ms", "fn h() Int {\n\tprint(\"x\")\n\treturn 1\n}\n").length(), 0
	)?
}

test "a default overridden by a one-line if is MSL121 with a rewrite" {
	src := "fn pick(flag Bool) Int {\n\tvar x = 1\n\tif flag {\n\t\tx = 2\n\t}\n\treturn x\n}\n"
	found := lint_source("main.ms", src)
	expect_equal(found.map(f => f.code.clone()), ["MSL121"])?
	expect_equal(
		apply(src, found[0]),
		"fn pick(flag Bool) Int {\n\tx := if flag { 2 } else { 1 }\n\treturn x\n}\n"
	)?

	later := "fn pick(flag Bool) Int {\n\tvar x = 1\n\tif flag {\n\t\tx = 2\n\t}\n\tx = 3\n\treturn x\n}\n"
	expect_equal(codes("main.ms", later).length(), 0)?
}

test "an integer interpolated into text reads as a quantifier" {
	src := "fn go(n Int) Void {\n\tx := f\"d{4} \\{3\\} {n} {12}{n} {0x10} {n + 4}\"\n\ty := r\"{9}\"\n}\n"
	found := lint_source("main.ms", src)
	expect_equal(found.map(f => f.code.clone()), ["MSL117", "MSL117"])?
	expect_equal(found[0].start, 30)?
	expect_equal(found[1].start, 44)?
	expect_equal(
		found[0].message,
		"`{4}` interpolates the number 4, not a literal brace; write `\\{4\\}` for braces (a regex quantifier), or use `r\"...\"` raw text",
	)?
}

test "a code point escape in an f-string is not an interpolation" {
	src := "fn go(n Int) String {\n\treturn f\"{n}\\u{2026}\"\n}\n"
	found := lint_source("main.ms", src)
	expect_equal(found.length(), 0)?
}

test "effect directives that are unknown or use a reserved name" {
	src := "// ms: allow_efect std.console.write\nfn typo() Void {\n\treturn\n}\n\n// ms: effect std.fake\nfn reserved() Void {\n\treturn\n}\n\n// ms: effect db.write\nfn fine() Void {\n\treturn\n}\n"
	found := lint_source("main.ms", src)
	expect_equal(found.map(f => f.code.clone()), ["MSL136", "MSL136"])?
	expect_equal(found[0].start, 0)?
	expect_equal(
		found[0].message,
		"unknown or incomplete `// ms:` directive `allow_efect std.console.write`; use `// ms: allow_effect <pattern>` or `// ms: effect <name>`",
	)?
	expect_equal(found[1].start, 88)?
	expect_equal(
		found[1].message,
		"effect `std.fake` uses the reserved `std.` prefix; choose a project-specific name such as `db.write`",
	)?
}

test "effect directive issues sit at the declaration keyword or name" {
	src := "// ms: effect std.a\nexport fn one() Void {\n\treturn\n}\n\ntype Box {\n\tv Int\n}\n\n// ms: effect std.b\nfn Box.m() Void {\n\treturn\n}\n\n// ms: effect std.c\nK Int := 1\n\n// ms: effect\nfn two() Void {\n\treturn\n}\n\nfn main() Void {\n\tone()\n\ttwo()\n}\n"
	found := lint_source("main.ms", src)
	expect_equal(found.map(f => f.start), [27, 102, 144, 156])?
}
