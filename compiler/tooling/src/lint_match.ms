// Syntax-only lint: nested matches (MSL107), over a source file or the code fences of a
// Markdown file (src/tooling/lint_matches.c, lint_syntax.c). A line
// `// manuscript:allow-nested-match <reason>` before a match allows it.
import (
	min from "@std/math/math.ms",

	fmt_slice, fmt_split_lines from "./fmt_text.ms",
	LintFinding, lint_finding from "./lint_finding.ms",
	AST_NONE,
	Ast,
	NK_ASSIGN,
	NK_ASSIGN_TARGET,
	NK_BINARY,
	NK_BLOCK,
	NK_CALL,
	NK_CALL_EXPR,
	NK_CONST_DECL,
	NK_EXPR_STMT,
	NK_FN_DECL,
	NK_FOR,
	NK_IF,
	NK_INDEX,
	NK_INTERFACE_DECL,
	NK_LAMBDA,
	NK_LET,
	NK_LIST_LIT,
	NK_MAP_LIT,
	NK_MATCH,
	NK_MEMBER,
	NK_NAMED_ARG,
	NK_RANGE,
	NK_RETURN,
	NK_TEST_DECL,
	NK_TRY,
	NK_TYPED_BIND,
	NK_TYPE_APPLY,
	NK_UNARY,
	NK_VAR,
	NK_VOID_STMT,
	NK_WHILE from "@syntax/ast.ms",
	parse from "@syntax/parser.ms",
)

ALLOWANCE String := "// manuscript:allow-nested-match "
MESSAGE String := "Nested match obscures control flow; bind the outer payload with an early exit, use a compatible trailing '?', or call a small helper"

// The extra-pool entries `[from, from + count)` of `ast`.
fn extras(ast Ast, from, count Int) List[UInt32] {
	end := min(from + count, ast.extra.length())
	return (from..end).map(i => ast.extra[i].clone())
}

// The child nodes of `id`, in source order (layouts are in @syntax/ast.ms).
fn children(ast Ast, id UInt32) List[UInt32] {
	tag := ast.tag(id)
	a := ast.lhs(id)
	b := ast.rhs(id)
	bi := b.to_int()
	if tag == NK_BLOCK { return extras(ast, a.to_int(), bi) }
	if tag == NK_LIST_LIT { return extras(ast, a.to_int(), bi) }
	if tag == NK_MAP_LIT { return extras(ast, a.to_int(), bi * 2) }
	if (
		tag == NK_RETURN
		or tag == NK_EXPR_STMT
		or tag == NK_VOID_STMT
		or tag == NK_MEMBER
		or tag == NK_TRY
	) { return [a] }
	if (
		tag == NK_LET
		or tag == NK_VAR
		or tag == NK_ASSIGN
		or tag == NK_UNARY
		or tag == NK_NAMED_ARG
	) { return [b] }
	if tag == NK_WHILE or tag == NK_ASSIGN_TARGET or tag == NK_INDEX or tag == NK_RANGE {
		return [a, b]
	}
	if tag == NK_TYPE_APPLY { return [a] }
	if tag == NK_LAMBDA { return [b] }
	if tag == NK_TEST_DECL { return [b] }
	if tag == NK_FOR { return extras(ast, bi, 2) }
	if tag == NK_BINARY { return extras(ast, bi, 2) }
	if tag == NK_IF {
		return [a].concat(extras(ast, bi, 2))
	}
	if tag == NK_TYPED_BIND { return extras(ast, bi + 2, 1) }
	if tag == NK_CONST_DECL { return extras(ast, bi + 2, 1) }

	if tag == NK_CALL or tag == NK_CALL_EXPR {
		count := ast.extra[bi].to_int()
		args := extras(ast, bi + 1, count)
		return if tag == NK_CALL_EXPR {
			[a].concat(args)
		} else {
			args
		}
	}

	if tag == NK_MATCH {
		count := ast.extra[bi].to_int()
		return [a].concat(extras(ast, bi + 1, count * 2))
	}

	if tag == NK_INTERFACE_DECL { return extras(ast, bi + 2, ast.extra[bi + 1].to_int()) }

	if tag == NK_FN_DECL {
		count := ast.extra[bi + 2].to_int()
		return extras(ast, bi + 3 + count * 2, 1)
	}

	return []
}

// The offsets of the matches nested in another match, in walk order.
fn nested_matches(ast Ast, id UInt32, depth Int, var out List[UInt32]) Void {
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

fn trim_both(text String) String => text.trim().clone()

// Whether the line before `line` (1-based) of `lines` carries the allowance with a
// reason.
fn allowed(lines List[String], line Int) Bool {
	if line < 2 or line - 2 >= lines.length() { return false }

	before := trim_both(lines[line - 2])
	return (
		before.starts_with("// manuscript:allow-nested-match")
		and before.length() > ALLOWANCE.length()
		and not trim_both(
			fmt_slice(before, ALLOWANCE.length(), before.length())
		).is_empty()
	)
}

// The 1-based line of byte `offset` in `source`.
fn line_at(source String, offset Int) Int {
	bs := source.to_bytes()
	var line = 1
	for i in 0..offset {
		if i < bs.length() and bs[i] == 10 { line += 1 }
	}
	return line
}

// The offsets of the nested matches of one parsed unit, or none when it does not parse.
fn nested_offsets(source String) List[UInt32] {
	ast := parse(0, source)
	var out = List[UInt32]()
	if not ast.diags.is_empty() { return out }

	for decl in ast.decls {
		nested_matches(ast, decl, 0, out)
	}
	return out
}

// The leading spaces and tabs of `line`.
fn indent_of(line String) Int {
	bs := line.to_bytes()
	var n = 0
	while n < bs.length() and (bs[n] == 32 or bs[n] == 9) {
		n += 1
	}
	return n
}

// The offsets (in `code`) of the nested matches of one unit of code. Code that declares
// nothing is the body of a
// function: every line is indented once so its statements parse, and offsets map back to `code`.
fn unit_offsets(code String) List[UInt32] {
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
		skip := if line.length() >= drop { drop } else { 0 }
		wrapped.append("    " + fmt_slice(line, skip, line.length()) + "\n")
		starts.append(cursor)
		skips.append(skip)
		cursor += line.to_bytes().length() + 1
	}

	text := "fn fragment() Void {\n" + wrapped.join("") + "}\n"
	return nested_offsets(text).map(
		offset => unmap(text, offset.to_int(), starts, skips)
	)
}

// The offset in the unwrapped code of byte `offset` of the wrapped `text`; `starts` and
// `skips` give, per code line, its offset in the code and the indent dropped from it.
fn unmap(text String, offset Int, starts, skips List[Int]) UInt32 {
	bs := text.to_bytes()
	var line = 0
	var line_start = 0

	for i in 0..offset {
		if bs[i] == 10 {
			line += 1
			line_start = i + 1
		}
	}

	if line == 0 or starts.is_empty() { return 0 }

	k := if line - 1 < starts.length() { line - 1 } else { starts.length() - 1 }
	column := offset - line_start
	within := if column >= 4 { column - 4 + skips[k] } else { 0 }
	return (starts[k] + within).to_uint32() or 0
}

// The nested matches (MSL107) of one unit of code, allowed ones left out; offsets are
// those of `code`.
fn unit_findings(code String, base Int) List[LintFinding] {
	lines := fmt_split_lines(code)
	var findings = List[LintFinding]()

	for offset in unit_offsets(code) {
		if allowed(lines, line_at(code, offset.to_int())) { continue }

		at := (base + offset.to_int()).to_uint32() or 0
		findings.append(lint_finding("MSL107", at, MESSAGE))
	}

	return findings
}

fn is_code_fence(line String) Bool => line == "```manuscript" or line == "```ms"

// The nested matches of the ```ms and ```manuscript fences of a Markdown file, each a
// unit.
fn fence_findings(source String) List[LintFinding] {
	var findings = List[LintFinding]()
	bs := source.to_bytes()
	var offset = 0
	var body_start = 0
	var open = false

	while offset <= bs.length() {
		var end = offset
		while end < bs.length() and bs[end] != 10 {
			end += 1
		}

		var text = fmt_slice(source, offset, end)
		if text.ends_with("\r") { text = fmt_slice(text, 0, text.length() - 1) }

		if not open and is_code_fence(text) {
			open = true
			body_start = if end < bs.length() { end + 1 } else { end }
		} else if open and text == "```" {
			open = false

			code := fmt_slice(source, body_start, offset)
			findings.extend(unit_findings(code, body_start))
		}

		if end >= bs.length() { break }

		offset = end + 1
	}

	return findings
}

// The nested matches (MSL107) of a source file, which needs no type checking; a `.md`
// source is its code fences.
export fn lint_matches(file, source String) List[LintFinding] {
	if file.ends_with(".md") { return fence_findings(source) }
	return unit_findings(source, 0)
}
