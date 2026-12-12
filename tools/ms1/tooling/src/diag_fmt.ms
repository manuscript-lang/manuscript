// Diagnostic classification, terminal caret rendering, and format-1 JSON output. Exact
// parity with src/compiler/syntax/diag_codes.c, diag_json.c, src/tooling/snippet.c, and
// src/tooling/findings.c.
import (
	Bytes from "@std/bytes.ms",
	from_scalars from "@std/string.ms",

	classify_diag, classify_subcode from "./diag_codes.ms",
	FindingsDocument, JsonEntry, JsonFix, JsonPos, JsonText from "./json_document.ms",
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

fn utf8_decode(bs &Bytes, at Int) Utf8Rune {
	n := bs.length()
	if at >= n.to_int_wrapping() {
		return Utf8Rune(RUNE_ERROR, 1)
	}

	b0 := bs[at].to_int()
	if b0 < 0x80 {
		return Utf8Rune(b0.to_uint32() or 0, 1)
	}

	if b0 >= 0xC2 and b0 <= 0xDF and at + 1 < n.to_int_wrapping() {
		b1 := bs[at + 1].to_int()

		if b1 >= 0x80 and b1 <= 0xBF {
			cp := (b0 - 0xC0) * 64 + (b1 - 0x80)
			return Utf8Rune(cp.to_uint32() or 0, 2)
		}
	}

	if b0 >= 0xE0 and b0 <= 0xEF and at + 2 < n.to_int_wrapping() {
		b1 := bs[at + 1].to_int()
		b2 := bs[at + 2].to_int()

		if b1 >= 0x80 and b1 <= 0xBF and b2 >= 0x80 and b2 <= 0xBF {
			cp := (b0 - 0xE0) * 4096 + (b1 - 0x80) * 64 + (b2 - 0x80)
			if cp >= 0x800 and not (cp >= 0xD800 and cp <= 0xDFFF) {
				return Utf8Rune(cp.to_uint32() or 0, 3)
			}
		}
	}

	if b0 >= 0xF0 and b0 <= 0xF4 and at + 3 < n.to_int_wrapping() {
		b1 := bs[at + 1].to_int()
		b2 := bs[at + 2].to_int()
		b3 := bs[at + 3].to_int()

		if (
			b1 >= 0x80 and b1 <= 0xBF and b2 >= 0x80 and b2 <= 0xBF and b3 >= 0x80
			and b3 <= 0xBF
		) {
			cp := (
				(b0 - 0xF0) * 262144 + (b1 - 0x80) * 4096 + (b2 - 0x80) * 64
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

fn repeat_char(ch &String, count Int) String {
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
export fn plain_pos(src &String, offset UInt32) SourcePos {
	bs := src.view_bytes()
	var target = offset.to_int()
	if target > bs.length().to_int_wrapping() { target = bs.length().to_int_wrapping() }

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
fn pos_for(d &PrintableDiag, src &String, offset UInt32) SourcePos {
	return if d.phase.is_empty() and not d.semantic {
		plain_pos(src, offset)
	} else {
		offset_to_pos(src, offset)
	}
}

export fn offset_to_pos(src &String, offset UInt32) SourcePos {
	bs := src.view_bytes()
	n := bs.length()
	var target = offset.to_int()
	if target > n.to_int_wrapping() {
		target = n.to_int_wrapping()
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

// --- Terminal snippet rendering (src/tooling/snippet.c) ---

fn byte_index_of_col(line &Bytes, column UInt32) Int {
	target := if column == 0 { 0 } else { (column - 1).to_int() }
	var cols = 0
	var leading = true
	var at = 0

	while at < line.length().to_int_wrapping() {
		r := utf8_decode(line, at)
		leading = leading and (r.rune == 9 or r.rune == 32)

		span := if leading and r.rune == 9 { TAB_WIDTH } else { r.width }
		if cols + span > target {
			return at
		}

		cols += span
		at += r.width
	}

	return line.length().to_int_wrapping()
}

fn cell_width(c UInt32) Int {
	if c == 9 {
		return TAB_WIDTH
	}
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
	if wide {
		return 2
	}

	return 1
}

fn text_width(bs &Bytes, lo, hi Int) Int {
	var w = 0
	var at = lo

	while at < hi {
		r := utf8_decode(bs, at)
		w += cell_width(r.rune)
		at += r.width
	}

	return w
}

fn expand_line(line &Bytes) String {
	var parts = List[String]()
	var at = 0

	while at < line.length().to_int_wrapping() {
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
			parts.append(
				line.view(
					at.to_uint64_wrapping(), (at + r.width).to_uint64_wrapping()
				).decode_utf8() or ""
			)
		}

		at += r.width
	}

	return parts.join("")
}

fn slice_cells(text &String, first, limit Int) WindowSlice {
	bs := text.view_bytes()
	var cells = 0
	var at = 0

	while at < bs.length().to_int_wrapping() and cells < first {
		r := utf8_decode(bs, at)
		cells += cell_width(r.rune)
		at += r.width
	}

	from := cells
	var parts = List[String]()

	while at < bs.length().to_int_wrapping() {
		r := utf8_decode(bs, at)
		w := cell_width(r.rune)
		if cells - from + w > limit {
			break
		}

		parts.append(
			bs.view(
				at.to_uint64_wrapping(), (at + r.width).to_uint64_wrapping()
			).decode_utf8() or ""
		)
		cells += w
		at += r.width
	}

	return WindowSlice(parts.join(""), from, at >= bs.length().to_int_wrapping())
}

fn line_bytes_of(src &Bytes, line_num UInt32) Bytes? {
	if line_num == 0 {
		return null
	}

	var start = 0
	var num UInt32 = 1

	while num < line_num {
		nl := src.index_of_byte(10, start.to_uint64_wrapping())
		if nl == null {
			return null
		}

		start = (nl + 1).to_int_wrapping()
		num += 1
	}

	var stop = src.length()
	nl := src.index_of_byte(10, start.to_uint64_wrapping())
	if nl != null {
		stop = nl
	}
	if stop.to_int_wrapping() > start and src[stop - 1] == 13 {
		stop -= 1
	}
	return src.view(start.to_uint64_wrapping(), stop).clone()
}

export fn render_snippet(
	src &String, pos &SourcePos, has_end Bool, end_pos &SourcePos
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
		stop = line.length().to_int_wrapping()
	}

	indent := text_width(line, 0, start)
	mark_end := if stop > start { stop } else { start }
	var marks = text_width(line, start, mark_end)
	if marks == 0 {
		marks = 1
	}

	line_str := f"{pos.line}"
	digits := line_str.length()
	pad := repeat_char(" ", digits.to_int_wrapping())
	var out = List[String]()
	out.append("\n ")
	out.append(pad.clone())
	out.append(" |\n ")
	out.append(line_str)
	out.append(" | ")

	var caret_indent = indent

	if (
		indent + marks <= LINE_LIMIT
		and text_width(line, 0, line.length().to_int_wrapping()) <= LINE_LIMIT
	) {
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
	d &Diagnostic, notes &List[DiagNote], src, path &String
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

	while i < notes.length().to_int_wrapping() {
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

export fn render_diag_terminal(d &Diagnostic, src, path &String) String {
	return render_diag_with_notes(d, List[DiagNote](), src, path)
}

fn format_display_path(root, file &String) String {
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
	root &String, diags &List[PrintableDiag], sources &Map[String, String],
	deny_warnings Bool
) String {
	var out = List[String]()
	var errors = 0
	var warnings = 0
	var i = 0

	while i < diags.length().to_int_wrapping() {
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

		while j < d.notes.length().to_int_wrapping() {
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

// --- JSON documents (src/compiler/syntax/diag_json.c) ---

fn json_position(file &String, pos &SourcePos) JsonPos {
	return JsonPos(
		file.clone(), pos.line.to_int(), pos.column.to_int(), pos.offset.to_int()
	)
}

fn json_fix(file &String, fix &TextFix, src &String, plain Bool) JsonFix {
	start := if plain { plain_pos(src, fix.start) } else { offset_to_pos(src, fix.start) }
	end := if plain { plain_pos(src, fix.end) } else { offset_to_pos(src, fix.end) }
	return JsonFix(
		json_position(file, start), json_position(file, end), fix.replacement.clone()
	)
}

// A diagnostic of a phase, its code and subcode classified from the message.
export fn phase_entry(
	file, phase, message &String, pos &SourcePos, has_end Bool, end_pos &SourcePos,
	fix &TextFix?, src &String
) JsonEntry {
	family := classify_diag(phase, message)
	var entry = JsonEntry(family.clone(), message.clone(), json_position(file, pos))
	entry.phase = phase.clone()
	entry.subcode = classify_subcode(family, message)
	if has_end { entry.end = json_position(file, end_pos) }
	if fix != null { entry.fix = json_fix(file, fix, src, false) }
	return entry
}

// A diagnostic of a given code at the top of `file`.
export fn plain_entry(code, phase, message, file &String) JsonEntry {
	var entry = JsonEntry(code.clone(), message.clone(), JsonPos(file.clone(), 1, 1, 0))
	entry.phase = phase.clone()
	return entry
}

// One finding or diagnostic of `ms check` and `ms lint`.
export fn finding_entry(d &PrintableDiag, src &String) JsonEntry {
	pos := pos_for(d, src, d.span.start)
	has_end := d.has_end and d.span.end > d.span.start
	end_pos := if has_end {
		pos_for(d, src, d.span.end)
	} else {
		SourcePos(pos.line, pos.column, pos.offset)
	}
	if not d.phase.is_empty() and d.code.is_empty() {
		return phase_entry(
			d.file, d.phase, d.message, pos, has_end, end_pos, d.fix, src
		)
	}

	var entry = JsonEntry(d.code.clone(), d.message.clone(), json_position(d.file, pos))

	if not d.phase.is_empty() {
		entry.phase = d.phase.clone()
	} else {
		entry.severity = if d.warning { "warning" } else { "error" }
	}

	if has_end { entry.end = json_position(d.file, end_pos) }

	fix := d.fix
	if fix != null { entry.fix = json_fix(d.file, fix, src, d.phase.is_empty()) }
	return entry
}

export fn diags_document(diags &List[Diagnostic]) FindingsDocument {
	entries := diags.map(
		d => phase_entry(
			"", d.phase, d.message, SourcePos(1, 1, d.span.start),
			d.span.end > d.span.start, SourcePos(1, 1, d.span.end), null, ""
		)
	)
	return FindingsDocument(1, entries)
}

export fn findings_document(
	diags &List[PrintableDiag], sources &Map[String, String], text &JsonText? = null
) FindingsDocument {
	entries := diags.map(d => finding_entry(d, sources.get(d.file) or ""))
	return FindingsDocument(1, entries, text.clone())
}
