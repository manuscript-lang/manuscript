// Token spacing and comment reflow for the formatter.
import (
	Bytes from "@std/bytes.ms",

	FMT_WIDTH,
	FTK_BLOCK_CLOSE,
	FTK_BLOCK_OPEN,
	FmtTok,
	fmt_chars,
	fmt_indent_of,
	fmt_is_blank,
	fmt_is_close,
	fmt_is_open,
	fmt_is_string_kind,
	fmt_slice,
	fmt_spaces,
	fmt_trim_start_spaces from "./fmt_text.ms",
	TK_AMP,
	TK_TILDE,
	TK_BANG,
	TK_COLON,
	TK_COMMA,
	TK_DOT,
	TK_DOT_DOT,
	TK_FALSE,
	TK_FLOAT,
	TK_FN,
	TK_IDENT,
	TK_INT,
	TK_LBRACE,
	TK_LBRACKET,
	TK_LPAREN,
	TK_MINUS,
	TK_NEWLINE,
	TK_NULL,
	TK_QUESTION,
	TK_RBRACE,
	TK_RBRACKET,
	TK_RPAREN,
	TK_SELF,
	TK_TRUE,
	TK_UNDERSCORE from "@syntax/token.ms",
)

// --- Token spacing (src/compiler/syntax/format_spacing.c:204-336) ---

fn closes_parameter_list(tokens &List[FmtTok], count Int) Int {
	var depth = 0
	var found = false
	var at = 0
	var idx = count

	while idx > 0 {
		idx -= 1

		k := tokens[idx].kind

		if k == TK_RPAREN {
			depth += 1
		} else if k == TK_LPAREN {
			depth -= 1

			if depth == 0 {
				at = idx
				found = true
				break
			}
		}
	}

	if not found {
		return -1
	}

	if at > 0 and tokens[at - 1].kind == TK_RBRACKET {
		depth = 0

		while at > 0 {
			at -= 1

			if tokens[at].kind == TK_RBRACKET {
				depth += 1
			} else if tokens[at].kind == TK_LBRACKET {
				depth -= 1
				if depth == 0 {
					break
				}
			}
		}
	}

	one_fn := at >= 1 and tokens[at - 1].kind == TK_FN
	named_fn := (
		at >= 2 and tokens[at - 1].kind == TK_IDENT and tokens[at - 2].kind == TK_FN
	)
	if one_fn or named_fn {
		return 1
	}

	return 0
}

fn minus_is_unary(tokens &List[FmtTok], at Int) Bool {
	if at == 1 {
		return true
	}

	k := tokens[at - 2].kind
	if k == TK_IDENT or k == TK_INT or k == TK_FLOAT or fmt_is_string_kind(k) {
		return false
	}
	if k == TK_TRUE or k == TK_FALSE or k == TK_SELF or k == TK_UNDERSCORE {
		return false
	}
	if (
		k == TK_RPAREN or k == TK_RBRACKET or k == TK_RBRACE or k == FTK_BLOCK_CLOSE
		or k == TK_QUESTION
	) {
		return false
	}

	return true
}

export fn fmt_token_space(tokens &List[FmtTok], at Int) Bool {
	cur := tokens[at].kind
	prev := tokens[at - 1].kind
	if prev == TK_BANG and cur == TK_IDENT and tokens[at].lo == tokens[at - 1].hi {
		return false
	}

	if prev == TK_AMP and at >= 2 {
		before := tokens[at - 2].kind
		joins := (
			(before == TK_IDENT or before == TK_RBRACKET)
			and (
				tokens[at].lo > tokens[at - 1].hi
				or tokens[at - 1].lo == tokens[at - 2].hi
			)
		)
		return joins
	}

	if cur == TK_DOT_DOT or prev == TK_DOT_DOT or prev == TK_AMP or prev == TK_TILDE {
		return false
	}
	if (
		cur == TK_RPAREN or cur == TK_RBRACKET or cur == TK_RBRACE or cur == TK_COMMA
		or cur == TK_DOT or cur == TK_COLON or cur == TK_QUESTION or cur == TK_BANG
	) {
		return false
	}
	if prev == TK_LPAREN or prev == TK_LBRACKET or prev == TK_LBRACE or prev == TK_DOT {
		return false
	}

	if (
		cur == TK_LPAREN
		and (
			prev == TK_IDENT or prev == TK_NULL or prev == TK_RPAREN
			or prev == TK_RBRACKET or prev == TK_FN
		)
	) {
		if prev == TK_IDENT or prev == TK_NULL {
			return tokens[at].lo != tokens[at - 1].hi
		}
		if prev != TK_RPAREN {
			return false
		}

		closes := closes_parameter_list(tokens, at)
		if closes < 0 {
			return tokens[at].lo != tokens[at - 1].hi
		}

		return closes == 1
	}

	if (
		prev == TK_RBRACKET and cur == TK_IDENT and at >= 3
		and tokens[at - 3].kind == TK_LBRACKET and tokens[at - 2].kind == TK_INT
	) {
		return false
	}

	if (
		cur == TK_LBRACKET
		and (
			prev == TK_IDENT or prev == TK_SELF or prev == TK_RBRACKET
			or prev == TK_RPAREN
		)
	) {
		if prev == TK_IDENT {
			return tokens[at].lo != tokens[at - 1].hi
		}
		return false
	}

	if prev == TK_MINUS and minus_is_unary(tokens, at) {
		return false
	}

	return true
}

// --- Comment reflow (src/compiler/syntax/format_spacing.c:7-197) ---

fn is_ascii_space(b UInt8) Bool {
	return b == 32 or b == 9 or b == 10 or b == 13
}

fn is_directive_key(body &String) Bool {
	bs := body.view_bytes()
	var start = 0
	while start < bs.length().to_int_wrapping() and is_ascii_space(bs[start]) {
		start += 1
	}

	var end = start
	while end < bs.length().to_int_wrapping() and not is_ascii_space(bs[end]) {
		end += 1
	}

	word := fmt_slice(body, start, end)
	colon := word.index_of(":")
	if colon == null or colon == 0 {
		return false
	}

	wbs := word.view_bytes()
	var i = 0

	while i < colon.to_int_wrapping() {
		c := wbs[i]
		ok := (c >= 97 and c <= 122) or c == 45 or c == 95 or c == 46
		if not ok {
			return false
		}

		i += 1
	}

	return true
}

fn is_pua_start(bs &Bytes) Bool {
	// U+E000..U+F8FF in UTF-8: 0xEE 0x80 0x80 .. 0xEF 0xA3 0xBF
	if bs.length() < 3 {
		return false
	}

	b0 := bs[0].to_int()
	b1 := bs[1].to_int()
	b2 := bs[2].to_int()
	if b0 == 0xEE and b1 >= 0x80 and b1 <= 0xBF and b2 >= 0x80 and b2 <= 0xBF {
		return true
	}
	if b0 == 0xEF and b1 >= 0x80 and b1 <= 0xA3 and b2 >= 0x80 and b2 <= 0xBF {
		return true
	}

	return false
}

fn prose_comment_body(line &String) String? {
	trimmed := fmt_trim_start_spaces(line)
	if not trimmed.starts_with("// ") {
		return null
	}

	body := fmt_slice(trimmed, 3, trimmed.length().to_int_wrapping())
	if body.is_empty() {
		return null
	}

	bbs := body.view_bytes()
	c := bbs[0]
	if is_ascii_space(c) {
		return null
	}

	listed := (
		c == 45 or c == 42 or c == 124 or c == 96 or c == 35 or c == 60 or c == 62
		or is_pua_start(bbs)
	)
	if listed {
		return null
	}

	dot := body.index_of(". ")

	if dot != null {
		var numbered = true
		var i = 0

		while i < dot.to_int_wrapping() {
			if bbs[i] < 48 or bbs[i] > 57 {
				numbered = false
				break
			}

			i += 1
		}

		if numbered {
			return null
		}
	}

	if is_directive_key(body) {
		return null
	}

	return body
}

fn append_comment_words(text &String, var words &List[String]) Void {
	bs := text.view_bytes()
	n := bs.length()
	var open = false
	var at = 0

	while at < n.to_int_wrapping() {
		while at < n.to_int_wrapping() and is_ascii_space(bs[at]) {
			at += 1
		}

		var end = at
		while end < n.to_int_wrapping() and not is_ascii_space(bs[end]) {
			end += 1
		}
		if end == at {
			break
		}

		word := fmt_slice(text, at, end)
		var ticks = 0
		var j = at

		while j < end {
			if bs[j] == 96 {
				ticks += 1
			}
			j += 1
		}

		nw := words.length()

		if nw > 0 and open and fmt_chars(words[nw - 1]) < 60 {
			words[nw - 1] = f"{words[nw - 1]} {word}"
		} else {
			words.append(word)
		}

		if ticks % 2 == 1 {
			open = not open
		}
		at = end
	}
}

fn refill_paragraph(
	lines &List[String], start, end, indent Int, first &String, var out &List[String]
) Void {
	prefix := fmt_spaces(indent) + "// "
	prefix_chars := fmt_chars(prefix)
	room := if FMT_WIDTH > prefix_chars { FMT_WIDTH - prefix_chars } else { 0 }
	var words = List[String]()
	append_comment_words(first, words)

	var k = start + 1

	while k < end {
		body := prose_comment_body(lines[k])
		if body != null {
			append_comment_words(body, words)
		}
		k += 1
	}

	var row = ""
	var w = 0

	while w < words.length().to_int_wrapping() {
		sep := if row.is_empty() { 0 } else { 1 }
		width := fmt_chars(row) + sep + fmt_chars(words[w])

		if not row.is_empty() and width > room {
			out.append(prefix + row)
			row = ""
		}

		if not row.is_empty() {
			row += " "
		}
		row += words[w]
		w += 1
	}

	out.append(prefix + row)
}

export fn fmt_wrap_comments(lines &List[String]) List[String] {
	var out = List[String]()
	var fenced = false
	var i = 0
	n := lines.length()

	while i < n.to_int_wrapping() {
		trimmed := fmt_trim_start_spaces(lines[i])
		if trimmed.starts_with("// ```") {
			fenced = not fenced
		}

		first := prose_comment_body(lines[i])

		if fenced or first == null {
			out.append(lines[i].clone())
			i += 1
			continue
		}

		indent := fmt_indent_of(lines[i])
		var end = i + 1
		while (
			end < n.to_int_wrapping() and fmt_indent_of(lines[end]) == indent
			and prose_comment_body(lines[end]) != null
		) {
			end += 1
		}

		var wide = false
		var k = i

		while k < end {
			if fmt_chars(lines[k]) > FMT_WIDTH {
				wide = true
				break
			}

			k += 1
		}

		if not wide {
			var j = i

			while j < end {
				out.append(lines[j].clone())
				j += 1
			}

			i = end
			continue
		}

		refill_paragraph(lines, i, end, indent, first, out)
		i = end
	}

	return out
}

// --- Suite header alignment (src/compiler/syntax/format_spacing.c:342-419) ---

export fn fmt_align_suite_headers(
	lines &List[String], tokens &List[FmtTok]
) List[String]? {
	nlines := lines.length()
	var shift = List[Int]()
	var s = 0

	while s < (nlines + 2).to_int_wrapping() {
		shift.append(0)
		s += 1
	}

	var changed = false
	var depth = 0
	var i = 0
	ntokens := tokens.length()

	while i < ntokens.to_int_wrapping() {
		k := tokens[i].kind

		if fmt_is_open(k) {
			depth += 1
		} else if fmt_is_close(k) {
			depth -= 1
		}

		if (
			k != FTK_BLOCK_OPEN or depth != 0 or i < 2
			or i + 1 >= ntokens.to_int_wrapping()
		) {
			i += 1
			continue
		}

		var start = i
		var groups = 0

		while start > 0 {
			before := tokens[start - 1].kind

			if fmt_is_close(before) {
				groups += 1
			} else if fmt_is_open(before) {
				groups -= 1
			} else if (
				(
					before == TK_NEWLINE or before == FTK_BLOCK_OPEN
					or before == FTK_BLOCK_CLOSE
				)
				and groups == 0
			) {
				break
			}

			start -= 1
		}

		header := tokens[i].line.to_int()
		first := tokens[start].line.to_int()

		if (
			header == first or header > nlines.to_int_wrapping()
			or fmt_indent_of(lines[header - 1]) == fmt_indent_of(lines[first - 1])
		) {
			i += 1
			continue
		}

		var end = nlines
		var nesting = 0
		var later = i

		while later < ntokens.to_int_wrapping() {
			lk := tokens[later].kind

			if lk == FTK_BLOCK_OPEN {
				nesting += 1
			} else if lk == FTK_BLOCK_CLOSE {
				nesting -= 1

				if nesting == 0 {
					line := tokens[later].line.to_int()
					if line < end.to_int_wrapping() {
						end = line.to_uint64_wrapping()
					}
					break
				}
			}

			later += 1
		}

		delta := fmt_indent_of(lines[first - 1]) - fmt_indent_of(lines[header - 1])
		var slot = header

		while slot <= end.to_int_wrapping() and slot < (nlines + 2).to_int_wrapping() {
			slot_at := slot.to_uint64_wrapping()
			shift[slot_at] += delta
			slot += 1
		}

		changed = true
		i += 1
	}

	if not changed {
		return null
	}

	var out = List[String]()
	var idx = 0

	while idx < nlines.to_int_wrapping() {
		delta := shift[idx + 1]

		if delta > 0 and not fmt_is_blank(lines[idx]) {
			out.append(fmt_spaces(delta) + lines[idx])
		} else if delta < 0 {
			ind := fmt_indent_of(lines[idx])
			cut := if -delta < ind { -delta } else { ind }
			out.append(fmt_slice(
				lines[idx], cut, lines[idx].to_bytes().length().to_int_wrapping()
			))
		} else {
			out.append(lines[idx].clone())
		}

		idx += 1
	}

	return out
}
