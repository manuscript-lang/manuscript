// Tab expansion and literal masking for the formatter.
import (
	Bytes from "@std/bytes.ms",
	from_scalars from "@std/string.ms",

	ByteRange,
	FmtLexed,
	LIT_BLOCK_INLINE,
	LIT_BLOCK_LINE,
	LIT_STRING,
	LitSpan,
	fmt_indent_of,
	fmt_is_string_kind,
	fmt_slice,
	fmt_spaces,
	fmt_split_lines,
	fmt_trim_start_ws,
	indent_columns from "./fmt_text.ms",
)

// --- Tab expansion & literal/block-comment masking ---

export fn fmt_expand_indent_tabs(text &String, lexed &FmtLexed) String {
	var str_ranges = List[ByteRange]()
	var i = 0

	while i < lexed.tokens.length().to_int_wrapping() {
		t := lexed.tokens[i]

		if fmt_is_string_kind(t.kind) {
			tok_text := fmt_slice(text, t.lo.to_int(), t.hi.to_int())
			if tok_text.contains("\n") {
				str_ranges.append(ByteRange(t.lo.to_int(), t.hi.to_int()))
			}
		}

		i += 1
	}

	bs := text.view_bytes()
	n := bs.length()
	var si = 0
	var bi = 0
	var parts = List[String]()
	var at = 0

	while at < n.to_int_wrapping() {
		var end = at
		while end < n.to_int_wrapping() and bs[end] != 10 {
			end += 1
		}
		if end < n.to_int_wrapping() {
			end += 1
		}
		while si < str_ranges.length().to_int_wrapping() and str_ranges[si].end <= at {
			si += 1
		}
		while (
			bi < lexed.blocks.length().to_int_wrapping() and lexed.blocks[bi].end <= at
		) {
			bi += 1
		}

		inside := (
			(
				si < str_ranges.length().to_int_wrapping() and str_ranges[si].start < at
			)
			or (
				bi < lexed.blocks.length().to_int_wrapping()
				and lexed.blocks[bi].start < at
			)
		)
		line := fmt_slice(text, at, end)

		if inside or bs[at] != 9 {
			parts.append(line)
		} else {
			body := fmt_trim_start_ws(line)
			lead_len := line.length() - body.length()
			var j = 0

			while j < lead_len.to_int_wrapping() {
				if bs[at + j] == 9 {
					parts.append("    ")
				} else {
					parts.append(" ")
				}

				j += 1
			}

			parts.append(body)
		}

		at = end
	}

	return parts.join("")
}

fn strip_columns(line &String, columns Int) String? {
	bs := line.view_bytes()
	var taken = 0
	var at = 0

	while at < bs.length().to_int_wrapping() {
		if taken == columns {
			return fmt_slice(line, at, bs.length().to_int_wrapping())
		}

		b := bs[at]

		if b == 32 {
			taken += 1
		} else if b == 9 {
			taken += 4
		} else {
			return null
		}

		if taken > columns {
			return null
		}

		at += 1
	}

	if taken == columns {
		return ""
	}

	return null
}

fn shift_lines(text &String, before, after Int) String {
	lines := fmt_split_lines(text)
	var out = List[String]()
	var i = 0

	while i < lines.length().to_int_wrapping() {
		line := lines[i]

		if i == 0 {
			out.append(line.clone())
		} else if line.is_empty() {
			out.append("")
		} else if after >= before {
			out.append(fmt_spaces(after - before) + line)
		} else {
			rest := strip_columns(line, before - after)
			if rest == null {
				return text.clone()
			}

			out.append(rest)
		}

		i += 1
	}

	return out.join("\n")
}

export fn fmt_find_marker(text &String) String {
	var cp = 0xE000

	while cp <= 0xF8FF {
		s := from_scalars([cp]).get_or("")
		if not s.is_empty() and not text.contains(s) {
			return s
		}

		cp += 1
	}

	base := from_scalars([0xE000]).get_or("")
	var idx = 0

	while idx < 1000000 {
		cand := f"{base}{idx}{base}"
		if not text.contains(cand) {
			return cand
		}

		idx += 1
	}

	return base
}

fn has_code_after_on_line(src &String, offset Int) Bool {
	bs := src.view_bytes()
	n := bs.length()
	var i = offset

	while i < n.to_int_wrapping() and bs[i] != 10 {
		b := bs[i]

		if b == 32 or b == 9 or b == 13 {
			i += 1
			continue
		}

		// A `//` comment runs to end of line; no code follows.
		if b == 47 and i + 1 < n.to_int_wrapping() and bs[i + 1] == 47 {
			return false
		}

		// Skip any following `/* ... */` block comment; if unclosed, no code follows.
		if b == 47 and i + 1 < n.to_int_wrapping() and bs[i + 1] == 42 {
			i += 2

			var closed = false

			while i + 1 < n.to_int_wrapping() {
				if bs[i] == 42 and bs[i + 1] == 47 {
					i += 2
					closed = true
					break
				}

				i += 1
			}

			if not closed {
				return false
			}

			continue
		}

		return true
	}

	return false
}

export fn fmt_placeholder(marker &String, index Int, kind UInt8) String {
	if kind == LIT_BLOCK_LINE {
		return f"//{marker}{index}{marker}"
	}
	if kind == LIT_BLOCK_INLINE {
		return f"/*{marker}{index}{marker}*/"
	}

	return f"\"{marker}{index}\""
}

export fn fmt_collect_lit_spans(src &String, lexed &FmtLexed) List[LitSpan] {
	var spans = List[LitSpan]()
	var i = 0

	while i < lexed.tokens.length().to_int_wrapping() {
		t := lexed.tokens[i]

		if fmt_is_string_kind(t.kind) {
			tok_text := fmt_slice(src, t.lo.to_int(), t.hi.to_int())
			if tok_text.contains("\n") {
				spans.append(LitSpan(t.lo.to_int(), t.hi.to_int(), LIT_STRING))
			}
		}

		i += 1
	}

	var b = 0

	while b < lexed.blocks.length().to_int_wrapping() {
		blk := lexed.blocks[b]
		bkind := if has_code_after_on_line(src, blk.end) {
			LIT_BLOCK_INLINE
		} else {
			LIT_BLOCK_LINE
		}
		spans.append(LitSpan(blk.start, blk.end, bkind))
		b += 1
	}

	// Sort ascending by (lo, hi)
	var k = 1

	while k < spans.length().to_int_wrapping() {
		cur := LitSpan(spans[k].lo, spans[k].hi, spans[k].kind)
		var j = k

		while (
			j > 0
			and (
				spans[j - 1].lo > cur.lo
				or (spans[j - 1].lo == cur.lo and spans[j - 1].hi > cur.hi)
			)
		) {
			spans[j.to_uint64_wrapping()] = LitSpan(
				spans[j - 1].lo, spans[j - 1].hi, spans[j - 1].kind
			)
			j -= 1
		}

		spans[j.to_uint64_wrapping()] = cur
		k += 1
	}

	return spans
}

export fn fmt_mask_spans(src, marker &String, spans &List[LitSpan]) String {
	var parts = List[String]()
	var copied = 0
	var i = 0

	while i < spans.length().to_int_wrapping() {
		sp := spans[i]
		if sp.lo > copied {
			parts.append(fmt_slice(src, copied, sp.lo))
		}
		parts.append(fmt_placeholder(marker, i, sp.kind))
		copied = sp.hi
		i += 1
	}

	n := src.length()
	if copied < n.to_int_wrapping() {
		parts.append(fmt_slice(src, copied, n.to_int_wrapping()))
	}
	return parts.join("")
}

// The offset of the start of the line that ends at `before`.
fn line_start_before(bs &Bytes, before Int) Int {
	var i = before

	while i > 0 {
		i -= 1
		if bs[i] == 10 { return i + 1 }
	}

	return 0
}

export fn fmt_unmask_spans(
	src, formatted, marker &String, spans &List[LitSpan]
) String {
	src_bs := src.view_bytes()
	var acc = ""
	var copied = 0
	var i = 0

	while i < spans.length().to_int_wrapping() {
		sp := spans[i]
		orig := fmt_slice(src, sp.lo, sp.hi)
		line_start := line_start_before(src_bs, sp.lo)
		before := fmt_indent_of(
			fmt_slice(src, line_start, src_bs.length().to_int_wrapping())
		)
		ph := fmt_placeholder(marker, i, sp.kind)
		tail := fmt_slice(formatted, copied, formatted.length().to_int_wrapping())
		rel := tail.index_of(ph)

		if rel == null {
			i += 1
			continue
		}

		at := copied + rel.to_int_wrapping()
		acc += fmt_slice(formatted, copied, at)

		acc_bs := acc.view_bytes()
		res_line_start := line_start_before(acc_bs, acc_bs.length().to_int_wrapping())
		after := indent_columns(
			fmt_slice(
				acc, res_line_start, acc_bs.length().to_int_wrapping()
			)
		)
		acc += shift_lines(orig, before, after)
		copied = at + ph.length().to_int_wrapping()
		i += 1
	}

	acc += fmt_slice(formatted, copied, formatted.length().to_int_wrapping())
	return acc
}
