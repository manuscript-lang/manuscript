// Diagnostic classification, terminal caret rendering, and format-1 JSON output. Exact
// parity with src/compiler/syntax/diag_codes.c, diag_json.c, src/tooling/snippet.c, and
// src/tooling/findings.c.
import (
	Bytes from "@std/bytes.ms",
	from_scalars from "@std/string.ms",

	Diagnostic, Span from "@syntax/span.ms",
)

TAB_WIDTH Int := 4
LINE_LIMIT Int := 200
CONTEXT_BEFORE Int := 60
WINDOW Int := 160
MARK_LIMIT Int := 80
RUNE_ERROR UInt32 := 0xFFFD

export type SourcePos {
	line, column, offset UInt32
}

export type TextFix {
	start, end UInt32
	replacement String
}

export type DiagNote {
	span Span
	message String
}

export type CodeInfo {
	code, title, hint String
}

export type PrintableDiag {
	file, phase, code String
	warning Bool
	span Span
	has_end Bool
	message String
	notes List[DiagNote]
	fix TextFix?
	// A lint finding the checker's facts produced; its columns follow the lexer's rule
	// like an error's, where a source-text finding counts plain columns.
	semantic Bool = false
}

type Utf8Rune {
	rune UInt32
	width Int
}

type WindowSlice {
	text String
	from Int
	reached_end Bool
}

// --- UTF-8 helpers ---

fn utf8_decode(bs Bytes, at Int) Utf8Rune {
	n := bs.length()
	if at >= n {
		return Utf8Rune(RUNE_ERROR, 1)
	}

	b0 := bs[at].to_int()
	if b0 < 0x80 {
		return Utf8Rune(b0.to_uint32() or 0, 1)
	}

	if b0 >= 0xC2 and b0 <= 0xDF and at + 1 < n {
		b1 := bs[at + 1].to_int()

		if b1 >= 0x80 and b1 <= 0xBF {
			cp := (b0 - 0xC0) * 64 + (b1 - 0x80)
			return Utf8Rune(cp.to_uint32() or 0, 2)
		}
	}

	if b0 >= 0xE0 and b0 <= 0xEF and at + 2 < n {
		b1 := bs[at + 1].to_int()
		b2 := bs[at + 2].to_int()

		if b1 >= 0x80 and b1 <= 0xBF and b2 >= 0x80 and b2 <= 0xBF {
			cp := (b0 - 0xE0) * 4096 + (b1 - 0x80) * 64 + (b2 - 0x80)
			if cp >= 0x800 and not (cp >= 0xD800 and cp <= 0xDFFF) {
				return Utf8Rune(cp.to_uint32() or 0, 3)
			}
		}
	}

	if b0 >= 0xF0 and b0 <= 0xF4 and at + 3 < n {
		b1 := bs[at + 1].to_int()
		b2 := bs[at + 2].to_int()
		b3 := bs[at + 3].to_int()

		if (
			b1 >= 0x80
			and b1 <= 0xBF
			and b2 >= 0x80
			and b2 <= 0xBF
			and b3 >= 0x80
			and b3 <= 0xBF
		) {
			cp := (
				(b0 - 0xF0) * 262144
				+ (b1 - 0x80) * 4096
				+ (b2 - 0x80) * 64
				+ (b3 - 0x80)
			)
			if cp >= 0x10000 and cp <= 0x10FFFF {
				return Utf8Rune(cp.to_uint32() or 0, 4)
			}
		}
	}

	return Utf8Rune(RUNE_ERROR, 1)
}

export fn utf8_encode_scalar(cp UInt32) String {
	return from_scalars([cp.to_int()]).get_or("")
}

fn repeat_char(ch String, count Int) String {
	if count <= 0 {
		return ""
	}

	var parts = List[String]()
	var i = 0

	while i < count {
		parts.append(ch.clone())
		i += 1
	}

	return parts.join("")
}

// --- Source position calculation (lex.c:262-267 leading tab = 4 rule) ---

// The position of a lint finding: every column counts one byte-wide character, a
// leading tab included (src/tooling/lint.c).
export fn plain_pos(src String, offset UInt32) SourcePos {
	bs := src.to_bytes()
	var target = offset.to_int()
	if target > bs.length() { target = bs.length() }

	var line UInt32 = 1
	var col UInt32 = 1

	for i in 0..target {
		if bs[i] == 10 {
			line += 1
			col = 1
		} else if (bs[i] < 128 or bs[i] >= 192) {
			col += 1
		}
	}

	return SourcePos(line, col, target.to_uint32() or 0)
}

// The position of `offset` for the kind of diagnostic `d` is: source-text findings
// count plain columns, errors and semantic findings use the lexer's rule.
fn pos_for(d PrintableDiag, src String, offset UInt32) SourcePos {
	return if d.phase.is_empty() and not d.semantic {
		plain_pos(src, offset)
	} else {
		offset_to_pos(src, offset)
	}
}

export fn offset_to_pos(src String, offset UInt32) SourcePos {
	bs := src.to_bytes()
	n := bs.length()
	var target = offset.to_int()
	if target > n {
		target = n
	}

	var line UInt32 = 1
	var col UInt32 = 1
	var leading = true
	var i = 0

	while i < target {
		b := bs[i]

		if b == 10 {
			line += 1
			col = 1
			leading = true
			i += 1
		} else if leading and b == 9 {
			col += 4
			i += 1
		} else if leading and b == 32 {
			col += 1
			i += 1
		} else {
			leading = false
			col += 1
			i += 1
		}
	}

	return SourcePos(line, col, target.to_uint32() or 0)
}

// --- Diagnostic code classification (src/compiler/syntax/diag_codes.c) ---

fn before_sep(text, sep String) String {
	at := text.index_of(sep)
	if at == null {
		return text.clone()
	}

	return text.to_bytes().view(0, at).decode_utf8() or text.clone()
}

fn parse_code(cause String) String {
	if cause.starts_with("string-literal match patterns") {
		return "MS1000"
	}
	if cause.contains("indent") or cause.contains("suite") or cause.contains("tabs") {
		return "MS1002"
	}

	is_lit := (
		cause.contains("UTF-8")
		or cause.contains("scalar")
		or cause.contains("escape")
		or cause.contains("literal")
	)
	if is_lit {
		return "MS1001"
	}

	return "MS1000"
}

fn resolution_code(cause String) String {
	if cause.starts_with("redundant prelude import ") {
		return "MS2003"
	}

	is_mod := (
		cause.contains("module")
		or cause.contains("import")
		or cause.contains("path")
		or cause.contains("alias")
	)
	if is_mod {
		return "MS2002"
	}

	return "MS2001"
}

fn type_code(cause String) String {
	if cause.contains(
		"duplicate argument"
	) { return "MS3002" }
	if cause.contains(
		"missing argument"
	) { return "MS3003" }
	if cause.contains(
		"unknown argument"
	) { return "MS3004" }
	if cause.contains(
		"overlapping implementation"
	) { return "MS3010" }
	if cause.contains(
		"nominal source data"
	) { return "MS3012" }
	if cause.contains(
		"Hashable"
	) { return "MS3021" }
	if cause.contains(
		"captured"
	) { return "MS3030" }
	if cause.contains(
		"recursive"
	) { return "MS3040" }
	if cause.contains(
		"exhaustive"
	) { return "MS3050" }
	if cause.contains(
		"immutable"
	) { return "MS3060" }
	if cause.contains(
		"literal"
	) { return "MS3070" }
	if cause.contains(
		"infer"
	) { return "MS3080" }
	if cause.contains(
		"generic arity"
	) { return "MS3080" }
	if cause.contains(
		"expected "
	) { return "MS3001" }
	if cause.contains(
		"same independently known type"
	) { return "MS3001" }

	return "MS3000"
}

export fn classify_diag(phase, message String) String {
	cause := before_sep(before_sep(message, "; "), " (in ")
	if phase == "parse" {
		return parse_code(cause)
	}
	if phase == "resolution" {
		return resolution_code(cause)
	}
	if phase == "type" {
		return type_code(cause)
	}
	if phase == "lowering" {
		return "MS4000"
	}

	return "MS0000"
}

export fn classify_subcode(family, message String) String? {
	cause := before_sep(message, "; ")

	if family == "MS2001" {
		if cause.contains(
			"unknown binding"
		) { return "MS2001.1" }
		if cause.contains(
			"unknown type"
		) { return "MS2001.2" }
		if cause.contains(
			"unknown or ambiguous member"
		) { return "MS2001.3" }
		if cause.contains(
			"unknown case"
		) { return "MS2001.4" }
		if cause.contains(
			"reuses a prelude name"
		) { return "MS2001.5" }
		if cause.contains("fixture is available only") { return "MS2001.6" }

		return null
	}

	if family == "MS2002" {
		if cause.contains("unknown standard module") { return "MS2002.1" }
		return null
	}

	if family == "MS3000" {
		if cause.contains(
			"is never read"
		) { return "MS3000.1" }
		if cause.contains(
			"is moved here but used again"
		) { return "MS3000.2" }
		if cause.contains(
			"shadows an outer binding"
		) { return "MS3000.4" }
		if cause.contains(
			"this statement discards"
		) { return "MS3000.5" }
		if cause.contains(
			"reachable fallthrough"
		) { return "MS3000.6" }
		if cause.contains(
			"division by zero"
		) { return "MS3000.7" }
		if cause.contains(
			"does not satisfy"
		) { return "MS3000.8" }
		if cause.contains(
			"cannot be constructed"
		) { return "MS3000.9" }
		if cause.contains(
			"cannot move "
		) { return "MS3000.11" }
		if cause.contains(
			"requires a type field"
		) { return "MS3000.12" }
		if cause.contains(
			"parameter"
		) { return "MS3000.18" }
		if cause.contains(
			"does not change its receiver"
		) { return "MS3000.19" }
		if cause.contains("type arguments, found ") { return "MS3000.20" }

		return null
	}

	if family == "MS3001" and cause.contains(
		"expected "
	) { return "MS3001.1" }
	if family == "MS3010" and cause.contains(
		"overlapping implementation"
	) { return "MS3010.1" }
	if family == "MS3012" and cause.contains(
		"implementation receiver must be nominal"
	) { return "MS3012.1" }
	if family == "MS3050" and cause.contains(
		"exhaustive"
	) { return "MS3050.1" }
	if family == "MS3060" and cause.contains(
		"is an immutable binding"
	) { return "MS3060.2" }
	if family == "MS3080" and cause.contains(
		"cannot infer"
	) { return "MS3080.1" }

	return null
}

fn ascii_upper(s String) String {
	bs := s.to_bytes()
	var out = List[Int]()
	var i = 0

	while i < bs.length() {
		b := bs[i].to_int()

		if b >= 97 and b <= 122 {
			out.append(b - 32)
		} else {
			out.append(b)
		}

		i += 1
	}

	return from_scalars(out).get_or(s.clone())
}

export fn explain_code(code String) CodeInfo? {
	k := ascii_upper(code)
	if k == "MS0000" {
		return CodeInfo(
			"MS0000",
			"Unclassified diagnostic",
			"read the message; it names the cause and the fix",
		)
	}
	if k == "MS1000" {
		return CodeInfo(
			"MS1000",
			"Grammar",
			"follow the expected token the message names; block headers end with '{'",
		)
	}
	if k == "MS1001" {
		return CodeInfo(
			"MS1001",
			"Literals and text",
			"fix the literal, escape or encoding the message names",
		)
	}
	if k == "MS1002" {
		return CodeInfo(
			"MS1002",
			"Layout",
			"indent with four spaces (or one tab) and keep each suite aligned",
		)
	}
	if k == "MS2001" {
		return CodeInfo(
			"MS2001",
			"Names and members",
			"apply the `fix` edit (nearest name or import), or declare the name",
		)
	}
	if k == "MS2002" {
		return CodeInfo(
			"MS2002",
			"Modules and imports",
			"check the path, extension and [aliases] entry the message names",
		)
	}
	if k == "MS2003" {
		return CodeInfo(
			"MS2003",
			"Redundant prelude import",
			"delete the import; the prelude already provides it",
		)
	}
	if k == "MS3000" {
		return CodeInfo(
			"MS3000",
			"General typing",
			"read the message; it names the rule and the fix",
		)
	}
	if k == "MS3001" {
		return CodeInfo(
			"MS3001",
			"Exact types and operators",
			"convert explicitly: to_float(), \"{value}\", or an explicit comparison",
		)
	}
	if k == "MS3002" {
		return CodeInfo("MS3002", "Duplicate argument", "pass each argument once")
	}
	if k == "MS3003" {
		return CodeInfo(
			"MS3003",
			"Missing argument",
			"supply the parameter the message names",
		)
	}
	if k == "MS3004" {
		return CodeInfo(
			"MS3004",
			"Unknown argument",
			"use one of the parameter names the message lists",
		)
	}
	if k == "MS3010" {
		return CodeInfo(
			"MS3010",
			"Overlapping implementation",
			"keep one method per name and receiver form",
		)
	}
	if k == "MS3012" {
		return CodeInfo(
			"MS3012",
			"Implementation receiver",
			"implement interfaces for types you declare",
		)
	}
	if k == "MS3021" { return CodeInfo("MS3021", "Hashing", "use a Hashable key type") }
	if k == "MS3030" {
		return CodeInfo(
			"MS3030",
			"Captures",
			"capture a copy with .clone(), or finish using the value first",
		)
	}
	if k == "MS3040" {
		return CodeInfo(
			"MS3040",
			"Recursion",
			"keep recursive types finite and generic arguments stable",
		)
	}
	if k == "MS3050" {
		return CodeInfo(
			"MS3050",
			"Exhaustiveness",
			"add the missing cases or a final `_ => ...`",
		)
	}
	if k == "MS3060" {
		return CodeInfo(
			"MS3060",
			"Mutation",
			"declare the binding with `var`; the `fix` edit rewrites the binding",
		)
	}
	if k == "MS3070" {
		return CodeInfo(
			"MS3070",
			"Numeric literals",
			"use a value inside the type's range",
		)
	}
	if k == "MS3080" {
		return CodeInfo(
			"MS3080",
			"Generic inference",
			"write the type arguments or annotate the binding",
		)
	}
	if k == "MS4000" {
		return CodeInfo(
			"MS4000",
			"Lowering",
			"report this as a compiler bug with the source",
		)
	}
	if k == "MS2001.1" {
		return CodeInfo(
			"MS2001.1",
			"Unknown name",
			"apply the `fix` edit, import the name, or declare it",
		)
	}
	if k == "MS2001.2" {
		return CodeInfo("MS2001.2", "Unknown type", "import the type or declare it")
	}
	if k == "MS2001.3" {
		return CodeInfo(
			"MS2001.3",
			"Unknown member",
			"use one of the members the message lists",
		)
	}
	if k == "MS2001.4" {
		return CodeInfo(
			"MS2001.4",
			"Unknown alternative case",
			"name a case the alternative declares",
		)
	}
	if k == "MS2001.5" {
		return CodeInfo("MS2001.5", "Prelude name reused", "rename the declaration")
	}
	if k == "MS2001.6" {
		return CodeInfo(
			"MS2001.6",
			"Fixture outside tests",
			"declare a make_fixture factory in the test module",
		)
	}
	if k == "MS2002.1" {
		return CodeInfo(
			"MS2002.1",
			"Unknown standard module",
			"check the module name against the standard library",
		)
	}
	if k == "MS3000.1" {
		return CodeInfo(
			"MS3000.1",
			"Unused local binding",
			"use the binding, or name it with a leading '_'",
		)
	}
	if k == "MS3000.2" {
		return CodeInfo(
			"MS3000.2",
			"Use after move",
			"pass `.clone()` to keep the value, or stop using it after the move",
		)
	}
	if k == "MS3000.4" {
		return CodeInfo(
			"MS3000.4",
			"Shadowed binding",
			"rename one binding, or assign to the outer `var`",
		)
	}
	if k == "MS3000.5" {
		return CodeInfo(
			"MS3000.5",
			"Discarded Result",
			"write a trailing `?` to propagate the failure, or handle it",
		)
	}
	if k == "MS3000.6" {
		return CodeInfo("MS3000.6", "Missing return", "return a value on every path")
	}
	if k == "MS3000.7" {
		return CodeInfo("MS3000.7", "Division by zero", "divide by a nonzero value")
	}
	if k == "MS3000.8" {
		return CodeInfo(
			"MS3000.8",
			"Bound not satisfied",
			"use a type that implements the interface",
		)
	}
	if k == "MS3000.9" {
		return CodeInfo(
			"MS3000.9",
			"Interface constructed",
			"construct a type that implements the interface",
		)
	}
	if k == "MS3000.11" {
		return CodeInfo(
			"MS3000.11",
			"Move out of a borrow",
			"take a copy with `.clone()`, or use the value in place",
		)
	}
	if k == "MS3000.12" {
		return CodeInfo(
			"MS3000.12",
			"Assignment target",
			"assign to a type field or a variable",
		)
	}
	if k == "MS3000.18" {
		return CodeInfo(
			"MS3000.18",
			"Parameter not declared var",
			"write `var` before the parameter",
		)
	}
	if k == "MS3000.19" {
		return CodeInfo(
			"MS3000.19",
			"Method does not change its receiver",
			"declare the method `fn var`",
		)
	}
	if k == "MS3000.20" {
		return CodeInfo(
			"MS3000.20",
			"Generic arity",
			"write every required type argument",
		)
	}
	if k == "MS3001.1" {
		return CodeInfo(
			"MS3001.1",
			"Type mismatch",
			"convert explicitly, or change the declared type",
		)
	}
	if k == "MS3010.1" {
		return CodeInfo(
			"MS3010.1",
			"Overlapping implementation",
			"keep one method per name and receiver form",
		)
	}
	if k == "MS3012.1" {
		return CodeInfo(
			"MS3012.1",
			"Implementation receiver",
			"implement interfaces for a type or alternative you declare",
		)
	}
	if k == "MS3050.1" {
		return CodeInfo(
			"MS3050.1",
			"Non-exhaustive match",
			"add the missing cases or a final `_ => ...`",
		)
	}
	if k == "MS3060.2" {
		return CodeInfo(
			"MS3060.2",
			"Immutable binding changed",
			"declare the binding with `var`",
		)
	}
	if k == "MS3080.1" {
		return CodeInfo(
			"MS3080.1",
			"Cannot infer",
			"write the type arguments or annotate the binding",
		)
	}

	return null
}

// --- Terminal snippet rendering (src/tooling/snippet.c) ---

fn byte_index_of_col(line Bytes, column UInt32) Int {
	target := if column == 0 { 0 } else { (column - 1).to_int() }
	var cols = 0
	var leading = true
	var at = 0

	while at < line.length() {
		r := utf8_decode(line, at)
		leading = leading and (r.rune == 9 or r.rune == 32)

		span := if leading and r.rune == 9 { TAB_WIDTH } else { r.width }
		if cols + span > target {
			return at
		}

		cols += span
		at += r.width
	}

	return line.length()
}

fn cell_width(c UInt32) Int {
	if c == 9 {
		return TAB_WIDTH
	}
	if (
		(c >= 0x200B and c <= 0x200F)
		or (c >= 0x0300 and c <= 0x036F)
		or (c >= 0xFE00 and c <= 0xFE0F)
	) {
		return 0
	}

	wide := (
		(c >= 0x1100 and c <= 0x115F)
		or (c >= 0x2E80 and c <= 0xA4CF)
		or (c >= 0xAC00 and c <= 0xD7A3)
		or (c >= 0xF900 and c <= 0xFAFF)
		or (c >= 0xFE30 and c <= 0xFE6F)
		or (c >= 0xFF00 and c <= 0xFF60)
		or (c >= 0xFFE0 and c <= 0xFFE6)
		or (c >= 0x1F300 and c <= 0x1F64F)
		or (c >= 0x1F900 and c <= 0x1F9FF)
		or (c >= 0x20000 and c <= 0x3FFFD)
	)
	if wide {
		return 2
	}

	return 1
}

fn text_width(bs Bytes, lo, hi Int) Int {
	var w = 0
	var at = lo

	while at < hi {
		r := utf8_decode(bs, at)
		w += cell_width(r.rune)
		at += r.width
	}

	return w
}

fn expand_line(line Bytes) String {
	var parts = List[String]()
	var at = 0

	while at < line.length() {
		r := utf8_decode(line, at)
		c := r.rune

		if c == 9 {
			parts.append("    ")
		} else if c < 0x20 {
			parts.append(utf8_encode_scalar((c.to_int() + 0x2400).to_uint32() or 0))
		} else if c == 0x7F {
			parts.append(utf8_encode_scalar(0x2421))
		} else if (c >= 0x80 and c <= 0x9F) or c == RUNE_ERROR {
			parts.append(utf8_encode_scalar(RUNE_ERROR))
		} else {
			parts.append(line.view(at, at + r.width).decode_utf8() or "")
		}

		at += r.width
	}

	return parts.join("")
}

fn slice_cells(text String, first, limit Int) WindowSlice {
	bs := text.to_bytes()
	var cells = 0
	var at = 0

	while at < bs.length() and cells < first {
		r := utf8_decode(bs, at)
		cells += cell_width(r.rune)
		at += r.width
	}

	from := cells
	var parts = List[String]()

	while at < bs.length() {
		r := utf8_decode(bs, at)
		w := cell_width(r.rune)
		if cells - from + w > limit {
			break
		}

		parts.append(bs.view(at, at + r.width).decode_utf8() or "")
		cells += w
		at += r.width
	}

	return WindowSlice(parts.join(""), from, at >= bs.length())
}

fn line_bytes_of(src Bytes, line_num UInt32) Bytes? {
	if line_num == 0 {
		return null
	}

	var start = 0
	var num UInt32 = 1

	while num < line_num {
		nl := src.index_of_byte(10, start)
		if nl == null {
			return null
		}

		start = nl + 1
		num += 1
	}

	var stop = src.length()
	nl := src.index_of_byte(10, start)
	if nl != null {
		stop = nl
	}
	if stop > start and src[stop - 1] == 13 {
		stop -= 1
	}
	return src.view(start, stop).clone()
}

export fn render_snippet(
	src String,
	pos SourcePos,
	has_end Bool,
	end_pos SourcePos,
) String {
	line := line_bytes_of(src.to_bytes(), pos.line)
	if line == null {
		return ""
	}

	start := byte_index_of_col(line, pos.column)
	var stop = start

	if has_end and end_pos.line == pos.line {
		stop = byte_index_of_col(line, end_pos.column)
	} else if has_end and end_pos.line > pos.line {
		stop = line.length()
	}

	indent := text_width(line, 0, start)
	mark_end := if stop > start { stop } else { start }
	var marks = text_width(line, start, mark_end)
	if marks == 0 {
		marks = 1
	}

	line_str := f"{pos.line}"
	digits := line_str.length()
	pad := repeat_char(" ", digits)
	var out = List[String]()
	out.append("\n ")
	out.append(pad.clone())
	out.append(" |\n ")
	out.append(line_str)
	out.append(" | ")

	var caret_indent = indent

	if indent + marks <= LINE_LIMIT and text_width(line, 0, line.length()) <= LINE_LIMIT {
		out.append(expand_line(line))
	} else {
		expanded := expand_line(line)
		first := if indent > CONTEXT_BEFORE { indent - CONTEXT_BEFORE } else { 0 }
		if first > 0 {
			out.append(utf8_encode_scalar(0x2026))
		}

		win := slice_cells(expanded, first, WINDOW)
		out.append(win.text.clone())
		if not win.reached_end {
			out.append(utf8_encode_scalar(0x2026))
		}

		lead := if first > 0 { 1 } else { 0 }
		caret_indent = indent - win.from + lead
		if marks > MARK_LIMIT {
			marks = MARK_LIMIT
		}
	}

	out.append("\n ")
	out.append(pad)
	out.append(" | ")
	out.append(repeat_char(" ", caret_indent))
	out.append(repeat_char("^", marks))
	return out.join("")
}

export fn render_diag_with_notes(
	d Diagnostic,
	notes List[DiagNote],
	src,
	path String,
) String {
	pos := offset_to_pos(src, d.span.start)
	has_end := d.span.end > d.span.start
	end_pos := if has_end {
		offset_to_pos(src, d.span.end)
	} else {
		SourcePos(pos.line, pos.column, pos.offset)
	}
	snippet := render_snippet(src, pos, has_end, end_pos)
	var out = List[String]()
	out.append(f"{path}:{pos.line}:{pos.column}: {d.phase}: {d.message}{snippet}")

	var i = 0

	while i < notes.length() {
		note := notes[i]

		if note.span.start > 0 or note.span.end > 0 {
			npos := offset_to_pos(src, note.span.start)
			n_has_end := note.span.end > note.span.start
			nend := if n_has_end {
				offset_to_pos(src, note.span.end)
			} else {
				SourcePos(npos.line, npos.column, npos.offset)
			}
			nsnip := render_snippet(src, npos, n_has_end, nend)
			out.append(
				f"\n{path}:{npos.line}:{npos.column}: note: {note.message}{nsnip}"
			)
		} else {
			out.append(f"\nnote: {note.message}")
		}

		i += 1
	}

	return out.join("")
}

export fn render_diag_terminal(d Diagnostic, src, path String) String {
	return render_diag_with_notes(d, List[DiagNote](), src, path)
}

fn format_display_path(root, file String) String {
	if root.is_empty() {
		return file.clone()
	}
	if file.starts_with("/") {
		return file.clone()
	}
	if file.starts_with("@") and not file.starts_with("@std/") {
		return file.clone()
	}
	if root.ends_with("/") {
		return f"{root}{file}"
	}

	return f"{root}/{file}"
}

export fn render_findings_terminal(
	root String,
	diags List[PrintableDiag],
	sources Map[String, String],
	deny_warnings Bool,
) String {
	var out = List[String]()
	var errors = 0
	var warnings = 0
	var i = 0

	while i < diags.length() {
		d := diags[i]
		src := sources.get(d.file) or ""
		pos := pos_for(d, src, d.span.start)
		has_end := d.has_end and d.span.end > d.span.start
		end_pos := if has_end {
			pos_for(d, src, d.span.end)
		} else {
			SourcePos(pos.line, pos.column, pos.offset)
		}
		loc := format_display_path(root, d.file)

		// `@<package>/<file>` names a package copy, not a file to quote.
		snip := if d.file.starts_with("@") {
			""
		} else {
			render_snippet(src, pos, has_end, end_pos)
		}

		if not d.phase.is_empty() {
			out.append(f"{loc}:{pos.line}:{pos.column}: {d.phase}: {d.message}{snip}\n")
			errors += 1
		} else if d.warning {
			out.append(
				f"{loc}:{pos.line}:{pos.column}: warning {d.code}: {d.message}{snip}\n"
			)
			warnings += 1
		} else {
			out.append(f"{loc}:{pos.line}:{pos.column}: {d.code}: {d.message}{snip}\n")
		}

		var j = 0

		while j < d.notes.length() {
			note := d.notes[j]
			out.append(f"note: {note.message}\n")
			j += 1
		}

		i += 1
	}

	if errors > 0 {
		word := if errors == 1 { "error" } else { "errors" }
		out.append(f"{errors} {word}; fix them and re-run\n")
	}

	if warnings > 0 {
		word := if warnings == 1 { "warning" } else { "warnings" }

		if deny_warnings {
			out.append(f"{warnings} {word}; failing because of --deny-warnings\n")
		} else {
			out.append(
				f"{warnings} {word}; warnings do not fail ms check --only lint; pass --deny-warnings to fail on them\n"
			)
		}
	}

	return out.join("")
}

// --- JSON rendering (src/compiler/syntax/diag_json.c) ---

fn hex_nibble(n Int) String {
	v := n % 16
	if v == 0 { return "0" }
	if v == 1 { return "1" }
	if v == 2 { return "2" }
	if v == 3 { return "3" }
	if v == 4 { return "4" }
	if v == 5 { return "5" }
	if v == 6 { return "6" }
	if v == 7 { return "7" }
	if v == 8 { return "8" }
	if v == 9 { return "9" }
	if v == 10 { return "a" }
	if v == 11 { return "b" }
	if v == 12 { return "c" }
	if v == 13 { return "d" }
	if v == 14 { return "e" }

	return "f"
}

fn unicode_escape(cp UInt32) String {
	v := cp.to_int()
	h0 := hex_nibble(v / 4096)
	h1 := hex_nibble(v / 256)
	h2 := hex_nibble(v / 16)
	h3 := hex_nibble(v)
	return f"\\u{h0}{h1}{h2}{h3}"
}

export fn json_escape_string(text String) String {
	bs := text.to_bytes()
	var parts = List[String]()
	parts.append("\"")

	var at = 0

	while at < bs.length() {
		r := utf8_decode(bs, at)
		c := r.rune

		if c == 34 {
			parts.append("\\\"")
		} else if c == 92 {
			parts.append("\\\\")
		} else if c == 10 {
			parts.append("\\n")
		} else if c == 13 {
			parts.append("\\r")
		} else if c == 9 {
			parts.append("\\t")
		} else if c == 8 {
			parts.append("\\b")
		} else if c == 12 {
			parts.append("\\f")
		} else if (
			c == 60
			or c == 62
			or c == 38
			or c == 0x2028
			or c == 0x2029
			or c < 0x20
		) {
			parts.append(unicode_escape(c))
		} else {
			parts.append(bs.view(at, at + r.width).decode_utf8() or "")
		}

		at += r.width
	}

	parts.append("\"")
	return parts.join("")
}

export fn render_json_position(file String, pos SourcePos, depth Int) String {
	ind := repeat_char(" ", depth * 2)
	inner := repeat_char(" ", (depth + 1) * 2)
	qfile := json_escape_string(file)
	return f"\{\n{inner}\"file\": {qfile},\n{inner}\"line\": {pos.line},\n{inner}\"column\": {pos.column},\n{inner}\"offset\": {pos.offset}\n{ind}\}"
}

fn render_json_fix(file String, fix TextFix, src String, plain Bool = false) String {
	fpos := if plain { plain_pos(src, fix.start) } else { offset_to_pos(src, fix.start) }
	fend := if plain { plain_pos(src, fix.end) } else { offset_to_pos(src, fix.end) }
	p1 := render_json_position(file, fpos, 4)
	p2 := render_json_position(file, fend, 4)
	rep := json_escape_string(fix.replacement)
	return f",\n      \"fix\": \{\n        \"position\": {p1},\n        \"end\": {p2},\n        \"replacement\": {rep}\n      \}"
}

export fn format_diag_json(
	file,
	phase,
	message String,
	pos SourcePos,
	has_end Bool,
	end_pos SourcePos,
	fix TextFix?,
	src String,
) String {
	family := classify_diag(phase, message)
	sub := classify_subcode(family, message)
	var out = List[String]()
	out.append("    {\n      \"code\": ")
	out.append(json_escape_string(family))

	if sub != null {
		out.append(",\n      \"subcode\": ")
		out.append(json_escape_string(sub))
	}

	out.append(",\n      \"phase\": ")
	out.append(json_escape_string(phase))
	out.append(",\n      \"message\": ")
	out.append(json_escape_string(message))
	out.append(",\n      \"position\": ")
	out.append(render_json_position(file, pos, 3))

	if has_end {
		out.append(",\n      \"end\": ")
		out.append(render_json_position(file, end_pos, 3))
	}

	if fix != null {
		out.append(render_json_fix(file, fix, src))
	}
	out.append("\n    }")
	return out.join("")
}

export fn render_json_plain_diag(code, phase, message, file String) String {
	pos := SourcePos(1, 1, 0)
	var out = List[String]()
	out.append("    {\n      \"code\": ")
	out.append(json_escape_string(code))
	out.append(",\n      \"phase\": ")
	out.append(json_escape_string(phase))
	out.append(",\n      \"message\": ")
	out.append(json_escape_string(message))
	out.append(",\n      \"position\": ")
	out.append(render_json_position(file, pos, 3))
	out.append("\n    }")
	return out.join("")
}

export fn render_json_diag_entry(d PrintableDiag, src String) String {
	pos := pos_for(d, src, d.span.start)
	has_end := d.has_end and d.span.end > d.span.start
	end_pos := if has_end {
		pos_for(d, src, d.span.end)
	} else {
		SourcePos(pos.line, pos.column, pos.offset)
	}

	if not d.phase.is_empty() {
		if not d.code.is_empty() {
			var out = List[String]()
			out.append("    {\n      \"code\": ")
			out.append(json_escape_string(d.code))
			out.append(",\n      \"phase\": ")
			out.append(json_escape_string(d.phase))
			out.append(",\n      \"message\": ")
			out.append(json_escape_string(d.message))
			out.append(",\n      \"position\": ")
			out.append(render_json_position(d.file, pos, 3))

			if has_end {
				out.append(",\n      \"end\": ")
				out.append(render_json_position(d.file, end_pos, 3))
			}

			fix := d.fix
			if fix != null {
				out.append(render_json_fix(d.file, fix, src))
			}
			out.append("\n    }")
			return out.join("")
		}

		return format_diag_json(
			d.file,
			d.phase,
			d.message,
			pos,
			has_end,
			end_pos,
			d.fix,
			src,
		)
	}

	sev := if d.warning { "warning" } else { "error" }
	var out = List[String]()
	out.append("    {\n      \"code\": ")
	out.append(json_escape_string(d.code))
	out.append(",\n      \"severity\": ")
	out.append(json_escape_string(sev))
	out.append(",\n      \"message\": ")
	out.append(json_escape_string(d.message))
	out.append(",\n      \"position\": ")
	out.append(render_json_position(d.file, pos, 3))

	if has_end {
		out.append(",\n      \"end\": ")
		out.append(render_json_position(d.file, end_pos, 3))
	}

	fix := d.fix
	if fix != null {
		out.append(render_json_fix(d.file, fix, src, true))
	}
	out.append("\n    }")
	return out.join("")
}

export fn render_diags_json(diags List[Diagnostic]) String {
	if diags.is_empty() {
		return "{\n  \"format\": 1,\n  \"diagnostics\": []\n}\n"
	}

	var entries = List[String]()
	var i = 0

	while i < diags.length() {
		d := diags[i]
		pos := SourcePos(1, 1, d.span.start)
		has_end := d.span.end > d.span.start
		end_pos := SourcePos(1, 1, d.span.end)
		entries.append(
			format_diag_json(
				"",
				d.phase,
				d.message,
				pos,
				has_end,
				end_pos,
				null,
				"",
			)
		)
		i += 1
	}

	body := entries.join(",\n")
	return f"\{\n  \"format\": 1,\n  \"diagnostics\": [\n{body}\n  ]\n\}\n"
}

export fn render_findings_json(
	diags List[PrintableDiag],
	sources Map[String, String],
	with_text Bool,
	std_out,
	std_err String,
) String {
	var out = List[String]()
	out.append("{\n  \"format\": 1,\n  \"diagnostics\": ")

	if diags.is_empty() {
		out.append("[]")
	} else {
		var entries = List[String]()
		var i = 0

		while i < diags.length() {
			d := diags[i]
			src := sources.get(d.file) or ""
			entries.append(render_json_diag_entry(d, src))
			i += 1
		}

		out.append("[\n")
		out.append(entries.join(",\n"))
		out.append("\n  ]")
	}

	if with_text {
		out.append(",\n  \"text\": {\n    \"stdout\": ")
		out.append(json_escape_string(std_out))
		out.append(",\n    \"stderr\": ")
		out.append(json_escape_string(std_err))
		out.append("\n  }")
	}

	out.append("\n}\n")
	return out.join("")
}
