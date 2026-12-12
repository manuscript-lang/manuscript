// Syntax-only lint: nested matches (MSL107), over a source file or the code fences of a
// Markdown file (src/tooling/lint_matches.c, lint_syntax.c). A line
// `// manuscript:allow-nested-match <reason>` before a match allows it.
import (
	fmt_slice, fmt_split_lines from "./fmt_text.ms",
	LintFinding, lint_finding from "./lint_finding.ms",
	children from "./lint_walk.ms",
	AST_NONE, Ast, NK_MATCH from "@syntax/ast.ms",
	parse from "@syntax/parser.ms",
)

ALLOWANCE String := "// manuscript:allow-nested-match "
MESSAGE String := "Nested match obscures control flow; bind the outer payload with an early exit, use a compatible trailing '?', or call a small helper"

// The offsets of the matches nested in another match, in walk order.
fn nested_matches(ast &Ast, id UInt32, depth Int, var out &List[UInt32]) Void {
	if id == AST_NONE { return }

	is_match := ast.tag(id) == NK_MATCH
	if is_match and depth > 0 {
		out.append(ast.span(id).start)
	}

	next := if is_match { depth + 1 } else { depth }
	for child in children(ast, id) {
		nested_matches(ast, child, next, out)
	}
}

fn trim_both(text &String) String => text.trim().clone()

// Whether the line before `line` (1-based) of `lines` carries the allowance with a
// reason.
fn allowed(lines &List[String], line Int) Bool {
	if line < 2 or line - 2 >= lines.length().to_int_wrapping() { return false }

	before := trim_both(lines[line - 2])
	return (
		before.starts_with("// manuscript:allow-nested-match")
		and before.length() > ALLOWANCE.length()
		and not trim_both(fmt_slice(
			before, ALLOWANCE.length().to_int_wrapping(),
			before.length().to_int_wrapping()
		)).is_empty()
	)
}

// The 1-based line of byte `offset` in `source`.
fn line_at(source &String, offset Int) Int {
	bs := source.view_bytes()
	var line = 1
	for i in 0..offset {
		if i < bs.length().to_int_wrapping() and bs[i] == 10 { line += 1 }
	}
	return line
}

// The offsets of the nested matches of one parsed unit, or none when it does not parse.
fn nested_offsets(source &String) List[UInt32] {
	ast := parse(0, source)
	var out = List[UInt32]()
	if not ast.diags.is_empty() { return out }

	for decl in ast.decls {
		nested_matches(ast, decl, 0, out)
	}
	return out
}

// The leading spaces and tabs of `line`.
fn indent_of(line &String) Int {
	bs := line.view_bytes()
	var n = 0
	while n < bs.length().to_int_wrapping() and (bs[n] == 32 or bs[n] == 9) {
		n += 1
	}
	return n
}

// The offsets (in `code`) of the nested matches of one unit of code. Code that declares
// nothing is the body of a
// function: every line is indented once so its statements parse, and offsets map back to `code`.
fn unit_offsets(code &String) List[UInt32] {
	ast := parse(0, code)
	if ast.diags.is_empty() and not ast.decls.is_empty() { return nested_offsets(code) }

	lines := fmt_split_lines(code)
	var common = -1
	for line in lines {
		if not line.trim().is_empty() and (common < 0 or indent_of(line) < common) {
			common = indent_of(line)
		}
	}

	drop := if common < 0 { 0 } else { common }
	var wrapped = List[String]()
	var starts = List[Int]()
	var skips = List[Int]()
	var cursor = 0

	for line in lines {
		skip := if line.length().to_int_wrapping() >= drop { drop } else { 0 }
		wrapped.append(
			"    " + fmt_slice(
				line, skip, line.length().to_int_wrapping()
			) + "\n"
		)
		starts.append(cursor)
		skips.append(skip)
		cursor += (line.length() + 1).to_int_wrapping()
	}

	text := "fn fragment() Void {\n" + wrapped.join("") + "}\n"
	return nested_offsets(text).map(
		offset => unmap(text, offset.to_int(), starts, skips)
	)
}

// The offset in the unwrapped code of byte `offset` of the wrapped `text`; `starts` and
// `skips` give, per code line, its offset in the code and the indent dropped from it.
fn unmap(text &String, offset Int, starts, skips &List[Int]) UInt32 {
	bs := text.view_bytes()
	var line = 0
	var line_start = 0

	for i in 0..offset {
		if bs[i] == 10 {
			line += 1
			line_start = i + 1
		}
	}

	if line == 0 or starts.is_empty() { return 0 }

	k := if line - 1 < starts.length().to_int_wrapping() {
		line - 1
	} else {
		(starts.length() - 1).to_int_wrapping()
	}
	column := offset - line_start
	within := if column >= 4 { column - 4 + skips[k] } else { 0 }
	return (starts[k] + within).to_uint32() or 0
}

// The nested matches (MSL107) of one unit of code, allowed ones left out; offsets are
// those of `code`.
fn unit_findings(code &String, base Int) List[LintFinding] {
	lines := fmt_split_lines(code)
	var findings = List[LintFinding]()

	for offset in unit_offsets(code) {
		if allowed(lines, line_at(code, offset.to_int())) { continue }

		at := (base + offset.to_int()).to_uint32() or 0
		findings.append(lint_finding("MSL107", at, MESSAGE))
	}

	return findings
}

fn is_code_fence(line &String) Bool => line == "```manuscript" or line == "```ms"

// The nested matches of the ```ms and ```manuscript fences of a Markdown file, each a
// unit.
fn fence_findings(source &String) List[LintFinding] {
	var findings = List[LintFinding]()
	bs := source.view_bytes()
	var offset = 0
	var body_start = 0
	var open = false

	while offset <= bs.length().to_int_wrapping() {
		var end = offset
		while end < bs.length().to_int_wrapping() and bs[end] != 10 {
			end += 1
		}

		var text = fmt_slice(source, offset, end)
		if text.ends_with("\r") {
			text = fmt_slice(text, 0, (text.length() - 1).to_int_wrapping())
		}

		if not open and is_code_fence(text) {
			open = true
			body_start = if end < bs.length().to_int_wrapping() { end + 1 } else { end }
		} else if open and text == "```" {
			open = false

			code := fmt_slice(source, body_start, offset)
			findings.extend(unit_findings(code, body_start))
		}

		if end >= bs.length().to_int_wrapping() { break }

		offset = end + 1
	}

	return findings
}

// The nested matches (MSL107) of a source file, which needs no type checking; a `.md`
// source is its code fences.
export fn lint_matches(file, source &String) List[LintFinding] {
	if file.ends_with(".md") { return fence_findings(source) }
	return unit_findings(source, 0)
}
