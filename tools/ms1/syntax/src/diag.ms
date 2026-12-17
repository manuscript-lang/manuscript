// Diagnostic code classification, line/column tables, and terminal caret snippets.
// Port of src/compiler/syntax/diag_codes.c and src/tooling/snippet.c.
import Bytes from "@std/bytes.ms"

export type DiagCodeInfo {
	code, family, repair String
}

export type LineCol {
	line, column Int
}

export type LineTable {
	source String
	starts List[UInt32]
}

type SubcodeRule {
	family, needle, code, title, repair String
}

type TypeRule {
	needle, code String
}

type Utf8Rune {
	scalar, width Int
}

TAB_WIDTH Int := 4
LINE_LIMIT Int := 200
CONTEXT_BEFORE Int := 60
WINDOW Int := 160
MARK_LIMIT Int := 80

export fn normalize_diag_phase(phase &String) String {
	if phase == "ownership" { return "type" }
	return phase.clone()
}

fn before_sep(text, sep &String) String {
	at := text.index_of(sep)
	if at == null { return text.clone() }

	return text.slice(0, at)
}

fn parse_code(cause &String) String {
	if cause.starts_with("string-literal match patterns") { return "MS1000" }
	if cause.contains("indent") or cause.contains("suite") or cause.contains("tabs") {
		return "MS1002"
	}
	if (
		cause.contains("UTF-8") or cause.contains("scalar") or cause.contains("escape")
		or cause.contains("literal")
	) {
		return "MS1001"
	}

	return "MS1000"
}

fn resolution_code(cause &String) String {
	if cause.starts_with("redundant prelude import ") { return "MS2003" }
	if (
		cause.contains("module") or cause.contains("import") or cause.contains("path")
		or cause.contains("alias")
	) {
		return "MS2002"
	}

	return "MS2001"
}

fn type_rules() List[TypeRule] {
	return [
		TypeRule("duplicate argument", "MS3002"),
		TypeRule("missing argument", "MS3003"), TypeRule("unknown argument", "MS3004"),
		TypeRule("overlapping implementation", "MS3010"),
		TypeRule("nominal source data", "MS3012"), TypeRule("Hashable", "MS3021"),
		TypeRule("captured", "MS3030"), TypeRule("recursive", "MS3040"),
		TypeRule("exhaustive", "MS3050"), TypeRule("immutable", "MS3060"),
		TypeRule("literal", "MS3070"), TypeRule("infer", "MS3080"),
		TypeRule("generic arity", "MS3080"), TypeRule("expected ", "MS3001"),
		TypeRule("same independently known type", "MS3001")
	]
}

fn type_code(cause &String) String {
	for rule in type_rules() {
		if cause.contains(rule.needle) { return rule.code.clone() }
	}
	return "MS3000"
}

export fn classify_diag(phase, message &String) String {
	cause := before_sep(before_sep(message, "; "), " (in ")
	norm := normalize_diag_phase(phase)
	if norm == "parse" { return parse_code(cause) }
	if norm == "resolution" { return resolution_code(cause) }
	if norm == "type" { return type_code(cause) }
	if norm == "lowering" { return "MS4000" }

	return "MS0000"
}

fn diag_code_table() List[DiagCodeInfo] {
	return [
		DiagCodeInfo(
			"MS0000", "Unclassified diagnostic",
			"read the message; it names the cause and the fix"
		),
		DiagCodeInfo(
			"MS1000", "Grammar",
			"follow the expected token the message names; block headers end with '{'"
		),
		DiagCodeInfo(
			"MS1001", "Literals and text",
			"fix the literal, escape or encoding the message names"
		),
		DiagCodeInfo(
			"MS1002", "Layout",
			"indent with four spaces (or one tab) and keep each suite aligned"
		),
		DiagCodeInfo(
			"MS2001", "Names and members",
			"apply the `fix` edit (nearest name or import), or declare the name"
		),
		DiagCodeInfo(
			"MS2002", "Modules and imports",
			"check the path, extension and [aliases] entry the message names"
		),
		DiagCodeInfo(
			"MS2003", "Redundant prelude import",
			"delete the import; the prelude already provides it"
		),
		DiagCodeInfo(
			"MS3000", "General typing",
			"read the message; it names the rule and the fix"
		),
		DiagCodeInfo(
			"MS3001", "Exact types and operators",
			"convert explicitly: to_float(), \"{value}\", or an explicit comparison"
		),
		DiagCodeInfo("MS3002", "Duplicate argument", "pass each argument once"),
		DiagCodeInfo(
			"MS3003", "Missing argument", "supply the parameter the message names"
		),
		DiagCodeInfo(
			"MS3004", "Unknown argument",
			"use one of the parameter names the message lists"
		),
		DiagCodeInfo(
			"MS3010", "Overlapping implementation",
			"keep one method per name and receiver form"
		),
		DiagCodeInfo(
			"MS3012", "Implementation receiver",
			"implement interfaces for types you declare"
		),
		DiagCodeInfo("MS3021", "Hashing", "use a Hashable key type"),
		DiagCodeInfo(
			"MS3030", "Captures",
			"capture a copy with .clone(), or finish using the value first"
		),
		DiagCodeInfo(
			"MS3040", "Recursion",
			"keep recursive types finite and generic arguments stable"
		),
		DiagCodeInfo(
			"MS3050", "Exhaustiveness", "add the missing cases or a final `_ => ...`"
		),
		DiagCodeInfo(
			"MS3060", "Mutation",
			"declare the binding with `var`; the `fix` edit rewrites the binding"
		),
		DiagCodeInfo(
			"MS3070", "Numeric literals", "use a value inside the type's range"
		),
		DiagCodeInfo(
			"MS3080", "Generic inference",
			"write the type arguments or annotate the binding"
		),
		DiagCodeInfo(
			"MS4000", "Lowering", "report this as a compiler bug with the source"
		),
	]
}

fn subcode_rules() List[SubcodeRule] {
	return [
		SubcodeRule(
			"MS2001", "unknown binding", "MS2001.1", "Unknown name",
			"apply the `fix` edit, import the name, or declare it"
		),
		SubcodeRule(
			"MS2001", "unknown type", "MS2001.2", "Unknown type",
			"import the type or declare it"
		),
		SubcodeRule(
			"MS2001", "unknown or ambiguous member", "MS2001.3", "Unknown member",
			"use one of the members the message lists"
		),
		SubcodeRule(
			"MS2001", "unknown case", "MS2001.4", "Unknown alternative case",
			"name a case the alternative declares"
		),
		SubcodeRule(
			"MS2001", "reuses a prelude name", "MS2001.5", "Prelude name reused",
			"rename the declaration"
		),
		SubcodeRule(
			"MS2001", "fixture is available only", "MS2001.6", "Fixture outside tests",
			"declare a make_fixture factory in the test module"
		),
		SubcodeRule(
			"MS2002", "unknown standard module", "MS2002.1", "Unknown standard module",
			"check the module name against the standard library"
		),
		SubcodeRule(
			"MS3000", "is never read", "MS3000.1", "Unused local binding",
			"use the binding, or name it with a leading '_'"
		),
		SubcodeRule(
			"MS3000", "is moved here but used again", "MS3000.2", "Use after move",
			"pass `.clone()` to keep the value, or stop using it after the move"
		),
		SubcodeRule(
			"MS3000", "shadows an outer binding", "MS3000.4", "Shadowed binding",
			"rename one binding, or assign to the outer `var`"
		),
		SubcodeRule(
			"MS3000", "this statement discards", "MS3000.5", "Discarded Result",
			"write a trailing `?` to propagate the failure, or handle it"
		),
		SubcodeRule(
			"MS3000", "reachable fallthrough", "MS3000.6", "Missing return",
			"return a value on every path"
		),
		SubcodeRule(
			"MS3000", "division by zero", "MS3000.7", "Division by zero",
			"divide by a nonzero value"
		),
		SubcodeRule(
			"MS3000", "does not satisfy", "MS3000.8", "Bound not satisfied",
			"use a type that implements the interface"
		),
		SubcodeRule(
			"MS3000", "cannot be constructed", "MS3000.9", "Interface constructed",
			"construct a type that implements the interface"
		),
		SubcodeRule(
			"MS3000", "cannot move ", "MS3000.11", "Move out of a borrow",
			"take a copy with `.clone()`, or use the value in place"
		),
		SubcodeRule(
			"MS3000", "requires a type field", "MS3000.12", "Assignment target",
			"assign to a type field or a variable"
		),
		SubcodeRule(
			"MS3001", "expected ", "MS3001.1", "Type mismatch",
			"convert explicitly, or change the declared type"
		),
		SubcodeRule(
			"MS3010", "overlapping implementation", "MS3010.1",
			"Overlapping implementation", "keep one method per name and receiver form"
		),
		SubcodeRule(
			"MS3012", "implementation receiver must be nominal", "MS3012.1",
			"Implementation receiver",
			"implement interfaces for a type or alternative you declare"
		),
		SubcodeRule(
			"MS3050", "exhaustive", "MS3050.1", "Non-exhaustive match",
			"add the missing cases or a final `_ => ...`"
		),
		SubcodeRule(
			"MS3000", "parameter", "MS3000.18", "Parameter not declared var",
			"write `var` before the parameter"
		),
		SubcodeRule(
			"MS3060", "is an immutable binding", "MS3060.2",
			"Immutable binding changed", "declare the binding with `var`"
		),
		SubcodeRule(
			"MS3000", "does not change its receiver", "MS3000.19",
			"Method does not change its receiver", "declare the method `fn var`"
		),
		SubcodeRule(
			"MS3080", "cannot infer", "MS3080.1", "Cannot infer",
			"write the type arguments or annotate the binding"
		),
		SubcodeRule(
			"MS3000", "type arguments, found ", "MS3000.20", "Generic arity",
			"write every required type argument"
		),
	]
}

export fn classify_subcode(family, message &String) String? {
	cause := before_sep(message, "; ")
	for rule in subcode_rules() {
		if rule.family == family and cause.contains(rule.needle) {
			return rule.code.clone()
		}
	}
	return null
}

export fn explain_diag_code(code &String) DiagCodeInfo? {
	want := code.lower()
	for info in diag_code_table() {
		if info.code.lower() == want { return info.clone() }
	}
	for rule in subcode_rules() {
		if rule.code.lower() == want {
			return DiagCodeInfo(
				rule.code.clone(), rule.title.clone(), rule.repair.clone()
			)
		}
	}
	return null
}

export fn build_line_table(source &String) LineTable {
	var starts = List[UInt32]()
	starts.append(0)

	bytes := source.view_bytes()
	for i in 0..bytes.length().to_int_wrapping() {
		if bytes.get(i.to_uint64_wrapping()) == 10 {
			starts.append((i + 1).to_uint32() or 0)
		}
	}
	return LineTable(source: source.clone(), starts: starts)
}

fn LineTable.line_col(offset UInt32) LineCol {
	if self.starts.is_empty() { return LineCol(1, 1) }

	var lo = 0
	var hi = self.starts.length().to_int_wrapping() - 1

	while lo < hi {
		mid := (lo + hi + 1) / 2

		if self.starts[mid] <= offset {
			lo = mid
		} else {
			hi = (mid - 1)
		}
	}

	bytes := self.source.view_bytes()
	start := self.starts[lo].to_int()
	raw_limit := offset.to_int()
	limit := if raw_limit < bytes.length().to_int_wrapping() { raw_limit } else { bytes.length().to_int_wrapping() }
	var col = 1
	var leading = true

	for i in start..limit {
		b := bytes.get(i.to_uint64_wrapping())

		if leading and b == 9 {
			col += TAB_WIDTH
		} else {
			if b != 32 and b != 9 { leading = false }
			col += 1
		}
	}

	return LineCol(line: lo + 1, column: col)
}

fn LineTable.line_text(line Int) String {
	if line < 1 or line > self.starts.length().to_int_wrapping() { return "" }

	start := self.starts[line - 1].to_int()
	bytes := self.source.view_bytes()
	var stop = bytes.length()

	if line < self.starts.length().to_int_wrapping() {
		stop = (self.starts[line].to_int() - 1).to_uint64_wrapping()
	} else if stop.to_int_wrapping() > start and bytes.get(stop - 1) == 10 {
		stop -= 1
	}

	if stop.to_int_wrapping() > start and bytes.get(stop - 1) == 13 {
		stop -= 1
	}
	if stop.to_int_wrapping() <= start { return "" }

	return self.source.slice(start.to_uint64_wrapping(), stop)
}

fn decode_utf8(bytes &Bytes, at Int) Utf8Rune {
	n := bytes.length()
	if at >= n.to_int_wrapping() { return Utf8Rune(0xFFFD, 1) }

	b0 := bytes.get(at.to_uint64_wrapping()).to_int()
	if b0 < 0x80 { return Utf8Rune(b0, 1) }

	if b0 >= 0xC2 and b0 <= 0xDF and at + 1 < n.to_int_wrapping() {
		b1 := bytes.get((at + 1).to_uint64_wrapping()).to_int()
		if b1 >= 0x80 and b1 <= 0xBF {
			return Utf8Rune((b0 - 0xC0) * 64 + (b1 - 0x80), 2)
		}
	}

	if b0 >= 0xE0 and b0 <= 0xEF and at + 2 < n.to_int_wrapping() {
		b1 := bytes.get((at + 1).to_uint64_wrapping()).to_int()
		b2 := bytes.get((at + 2).to_uint64_wrapping()).to_int()

		if b1 >= 0x80 and b1 <= 0xBF and b2 >= 0x80 and b2 <= 0xBF {
			cp := (b0 - 0xE0) * 4096 + (b1 - 0x80) * 64 + (b2 - 0x80)
			if cp >= 0x800 and not (cp >= 0xD800 and cp <= 0xDFFF) {
				return Utf8Rune(cp, 3)
			}
		}
	}

	if b0 >= 0xF0 and b0 <= 0xF4 and at + 3 < n.to_int_wrapping() {
		b1 := bytes.get((at + 1).to_uint64_wrapping()).to_int()
		b2 := bytes.get((at + 2).to_uint64_wrapping()).to_int()
		b3 := bytes.get((at + 3).to_uint64_wrapping()).to_int()

		if (
			b1 >= 0x80 and b1 <= 0xBF and b2 >= 0x80 and b2 <= 0xBF and b3 >= 0x80
			and b3 <= 0xBF
		) {
			cp := (
				(b0 - 0xF0) * 262144 + (b1 - 0x80) * 4096 + (b2 - 0x80) * 64
				+ (b3 - 0x80)
			)
			if cp >= 0x10000 and cp <= 0x10FFFF {
				return Utf8Rune(cp, 4)
			}
		}
	}

	return Utf8Rune(0xFFFD, 1)
}

fn byte_index(line &String, column Int) Int {
	target := if column <= 0 { 0 } else { column - 1 }
	bytes := line.view_bytes()
	var columns = 0
	var leading = true
	var at = 0

	while at < bytes.length().to_int_wrapping() {
		r := decode_utf8(bytes, at)
		leading = leading and (r.scalar == 9 or r.scalar == 32)

		span := if leading and r.scalar == 9 { TAB_WIDTH } else { r.width }
		if columns + span > target { return at }

		columns += span
		at += r.width
	}

	return bytes.length().to_int_wrapping()
}

fn cell_width(c Int) Int {
	if c == 9 { return TAB_WIDTH }
	if (
		(c >= 0x200B and c <= 0x200F) or (c >= 0x0300 and c <= 0x036F)
		or (c >= 0xFE00 and c <= 0xFE0F)
	) {
		return 0
	}

	wide := (
		(c >= 0x1100 and c <= 0x115F) or (c >= 0x2E80 and c <= 0xA4CF)
		or (c >= 0xAC00 and c <= 0xD7A3) or (c >= 0xF900 and c <= 0xFAFF)
		or (c >= 0xFE30 and c <= 0xFE6F) or (c >= 0xFF00 and c <= 0xFF60)
		or (c >= 0xFFE0 and c <= 0xFFE6) or (c >= 0x1F300 and c <= 0x1F64F)
		or (c >= 0x1F900 and c <= 0x1F9FF) or (c >= 0x20000 and c <= 0x3FFFD)
	)
	return if wide { 2 } else { 1 }
}

fn text_width(text &String) Int {
	bytes := text.view_bytes()
	var width = 0
	var at = 0

	while at < bytes.length().to_int_wrapping() {
		r := decode_utf8(bytes, at)
		width += cell_width(r.scalar)
		at += r.width
	}

	return width
}

fn control_picture(c Int) String {
	pics := [
		"␀", "␁", "␂", "␃", "␄", "␅", "␆", "␇", "␈", "␉", "␊", "␋", "␌", "␍", "␎", "␏",
		"␐", "␑", "␒", "␓", "␔", "␕", "␖", "␗", "␘", "␙", "␚", "␛", "␜", "␝", "␞", "␟"
	]
	if c >= 0 and c < pics.length().to_int_wrapping() { return pics[c].clone() }

	return "\u{FFFD}"
}

fn expand_line(line &String) String {
	bytes := line.view_bytes()
	var out = List[String]()
	var at = 0

	while at < bytes.length().to_int_wrapping() {
		r := decode_utf8(bytes, at)
		c := r.scalar

		if c == 9 {
			out.append("    ")
		} else if c < 0x20 {
			out.append(control_picture(c))
		} else if c == 0x7F {
			out.append("␡")
		} else if (c >= 0x80 and c <= 0x9F) or c == 0xFFFD {
			out.append("\u{FFFD}")
		} else {
			out.append(
				line.slice(
					at.to_uint64_wrapping(), (at + r.width).to_uint64_wrapping()
				)
			)
		}

		at += r.width
	}

	return out.join("")
}

fn repeat_char(ch &String, count Int) String {
	if count <= 0 { return "" }
	return (0..count).map(_i => ch.clone()).join("")
}

type CellWindow {
	text String
	from Int
	reached_end Bool
}

fn slice_cells(text &String, first, limit Int) CellWindow {
	bytes := text.view_bytes()
	var cells = 0
	var at = 0

	while at < bytes.length().to_int_wrapping() and cells < first {
		r := decode_utf8(bytes, at)
		cells += cell_width(r.scalar)
		at += r.width
	}

	from := cells
	var out = List[String]()

	while at < bytes.length().to_int_wrapping() {
		r := decode_utf8(bytes, at)
		w := cell_width(r.scalar)
		if cells - from + w > limit { break }

		out.append(
			text.slice(
				at.to_uint64_wrapping(), (at + r.width).to_uint64_wrapping()
			)
		)
		cells += w
		at += r.width
	}

	return CellWindow(
		text: out.join(""), from: from,
		reached_end: at >= bytes.length().to_int_wrapping()
	)
}

export fn render_snippet(table &LineTable, start, end &LineCol, has_end Bool) String {
	if start.line < 1 or start.line > table.starts.length().to_int_wrapping() {
		return ""
	}

	line := table.line_text(start.line)
	start_b := byte_index(line, start.column)
	var stop_b = start_b

	if has_end and end.line == start.line {
		stop_b = byte_index(line, end.column)
	} else if has_end and end.line > start.line {
		stop_b = line.length().to_int_wrapping()
	}

	indent := text_width(line.slice(0, start_b.to_uint64_wrapping()))
	span_end := if stop_b > start_b { stop_b } else { start_b }
	raw_marks := text_width(
		line.slice(start_b.to_uint64_wrapping(), span_end.to_uint64_wrapping())
	)
	var marks = if raw_marks == 0 { 1 } else { raw_marks }
	num_str := f"{start.line}"
	pad := repeat_char(" ", num_str.length().to_int_wrapping())
	var body = ""
	var caret_indent = indent

	if indent + marks <= LINE_LIMIT and text_width(line) <= LINE_LIMIT {
		body = expand_line(line)
	} else {
		expanded := expand_line(line)
		first := if indent > CONTEXT_BEFORE { indent - CONTEXT_BEFORE } else { 0 }
		win := slice_cells(expanded, first, WINDOW)
		prefix := if first > 0 { "…" } else { "" }
		suffix := if not win.reached_end { "…" } else { "" }
		body = f"{prefix}{win.text}{suffix}"
		caret_indent = indent - win.from + (if first > 0 { 1 } else { 0 })
		if marks > MARK_LIMIT { marks = MARK_LIMIT }
	}

	carets := repeat_char("^", marks)
	spaces := repeat_char(" ", caret_indent)
	return f"\n {pad} |\n {num_str} | {body}\n {pad} | {spaces}{carets}"
}
