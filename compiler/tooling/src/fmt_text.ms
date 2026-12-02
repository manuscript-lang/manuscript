// Text, token, masking, comment reflow, token spacing, and suite-header helpers for the
// formatter.
import (
	Bytes from "@std/bytes.ms",
	from_scalars from "@std/string.ms",

	lex from "@syntax/lexer.ms",
	TK_AMP,
	TK_AND,
	TK_BANG,
	TK_BANG_EQ,
	TK_COLON,
	TK_COLON_EQ,
	TK_COMMA,
	TK_DOT,
	TK_DOT_DOT,
	TK_EOF,
	TK_EQ,
	TK_EQ_EQ,
	TK_FALSE,
	TK_FLOAT,
	TK_FN,
	TK_FOR,
	TK_FSTRING,
	TK_GT,
	TK_GT_EQ,
	TK_IDENT,
	TK_IN,
	TK_INT,
	TK_LBRACE,
	TK_LBRACKET,
	TK_LPAREN,
	TK_LT,
	TK_LT_EQ,
	TK_MINUS,
	TK_NEWLINE,
	TK_NOT,
	TK_OR,
	TK_PERCENT,
	TK_PIPE,
	TK_PLUS,
	TK_QUESTION,
	TK_RBRACE,
	TK_RBRACKET,
	TK_RETURN,
	TK_RPAREN,
	TK_RSTRING,
	TK_SELF,
	TK_SLASH,
	TK_STAR,
	TK_STRING,
	TK_TRUE,
	TK_UNDERSCORE,
	TK_VAR from "@syntax/token.ms",
)

export FMT_WIDTH Int := 88
export FMT_FLOW_WIDTH Int := 50
export INDENT_STEP Int := 4
export FTK_BLOCK_OPEN UInt8 := 80
export FTK_BLOCK_CLOSE UInt8 := 81
export FTK_COMMENT UInt8 := 82

export type FmtTok {
	kind UInt8
	lo, hi, line, col, end_line, end_col UInt32
}

export type FmtEdit {
	start, end Int
	text String
}

export type ByteRange {
	start, end Int
}

export LIT_STRING UInt8 := 0
export LIT_BLOCK_LINE UInt8 := 1
export LIT_BLOCK_INLINE UInt8 := 2

export type LitSpan {
	lo, hi Int
	kind UInt8
}

export type FmtLexed {
	tokens List[FmtTok]
	blocks List[ByteRange]
	ok Bool
}

// --- Basic UTF-8 & string helpers ---

export fn fmt_slice(s String, lo, hi Int) String {
	bs := s.to_bytes()
	n := bs.length()
	var a = lo
	var b = hi
	if a < 0 { a = 0 }
	if b > n { b = n }
	if a >= b { return "" }

	return bs.view(a, b).decode_utf8() or ""
}

export fn fmt_chars(s String) Int {
	bs := s.to_bytes()
	var count = 0
	var i = 0
	n := bs.length()

	while i < n {
		b := bs[i].to_int()
		if b < 0x80 or b >= 0xC0 {
			count += 1
		}
		i += 1
	}

	return count
}

export fn fmt_spaces(count Int) String {
	if count <= 0 {
		return ""
	}

	var parts = List[String]()
	var i = 0

	while i < count {
		parts.append(" ")
		i += 1
	}

	return parts.join("")
}

export fn fmt_indent_of(line String) Int {
	bs := line.to_bytes()
	var i = 0
	while i < bs.length() and bs[i] == 32 {
		i += 1
	}
	return i
}

export fn indent_columns(line String) Int {
	bs := line.to_bytes()
	var cols = 0
	var i = 0

	while i < bs.length() {
		b := bs[i]

		if b == 32 {
			cols += 1
		} else if b == 9 {
			cols += 4
		} else {
			break
		}

		i += 1
	}

	return cols
}

export fn fmt_is_blank(line String) Bool {
	bs := line.to_bytes()
	var i = 0

	while i < bs.length() {
		b := bs[i]
		if b != 32 and b != 9 and b != 13 {
			return false
		}

		i += 1
	}

	return true
}

export fn fmt_trim_start_spaces(line String) String {
	bs := line.to_bytes()
	var i = 0
	while i < bs.length() and bs[i] == 32 {
		i += 1
	}
	return fmt_slice(line, i, bs.length())
}

export fn fmt_trim_start_ws(line String) String {
	bs := line.to_bytes()
	var i = 0
	while i < bs.length() and (bs[i] == 32 or bs[i] == 9) {
		i += 1
	}
	return fmt_slice(line, i, bs.length())
}

export fn fmt_trim_end_ws(line String) String {
	bs := line.to_bytes()
	var end = bs.length()
	while end > 0 and (bs[end - 1] == 32 or bs[end - 1] == 9 or bs[end - 1] == 13) {
		end -= 1
	}
	return fmt_slice(line, 0, end)
}

export fn fmt_is_string_kind(k UInt8) Bool {
	return k == TK_STRING or k == TK_FSTRING or k == TK_RSTRING
}

export fn fmt_is_open(k UInt8) Bool {
	return k == TK_LPAREN or k == TK_LBRACKET or k == TK_LBRACE
}

export fn fmt_is_close(k UInt8) Bool {
	return k == TK_RPAREN or k == TK_RBRACKET or k == TK_RBRACE
}

export fn fmt_normalize_crlf(text String) String {
	if not text.contains("\r") {
		return text.clone()
	}

	bs := text.to_bytes()
	var parts = List[String]()
	var seg_start = 0
	var i = 0
	n := bs.length()

	while i < n {
		if bs[i] == 13 and i + 1 < n and bs[i + 1] == 10 {
			if i > seg_start {
				parts.append(bs.view(seg_start, i).decode_utf8() or "")
			}
			seg_start = i + 1
		}

		i += 1
	}

	if seg_start < n {
		parts.append(bs.view(seg_start, n).decode_utf8() or "")
	}
	return parts.join("")
}

export fn fmt_split_lines(text String) List[String] {
	bs := text.to_bytes()
	var lines = List[String]()
	var start = 0
	var i = 0
	n := bs.length()

	while i <= n {
		if i == n or bs[i] == 10 {
			lines.append(bs.view(start, i).decode_utf8() or "")
			start = i + 1
		}

		i += 1
	}

	return lines
}

export fn fmt_join_lines(lines List[String]) String {
	return lines.join("\n")
}

export fn fmt_tabify(text String) String {
	lines := fmt_split_lines(text)
	var out = List[String]()
	var i = 0

	while i < lines.length() {
		line := lines[i]
		spaces := fmt_indent_of(line)
		tabs := spaces / 4

		if tabs == 0 {
			out.append(line.clone())
		} else {
			var prefix = List[String]()
			var t = 0

			while t < tabs {
				prefix.append("\t")
				t += 1
			}

			prefix.append(fmt_slice(line, tabs * 4, line.to_bytes().length()))
			out.append(prefix.join(""))
		}

		i += 1
	}

	return out.join("\n")
}

// --- Edit application ---

export fn fmt_apply_edits(src String, edits List[FmtEdit]) String {
	if edits.is_empty() {
		return src.clone()
	}

	// Copy and insertion-sort edits by (start, end)
	var sorted = List[FmtEdit]()
	var i = 0

	while i < edits.length() {
		e := edits[i]
		sorted.append(FmtEdit(e.start, e.end, e.text.clone()))
		i += 1
	}

	var k = 1

	while k < sorted.length() {
		cur := FmtEdit(sorted[k].start, sorted[k].end, sorted[k].text.clone())
		var j = k

		while (
			j > 0
			and (
				sorted[j - 1].start > cur.start
				or (
					sorted[j - 1].start == cur.start
					and sorted[j - 1].end > cur.end
				)
			)
		) {
			sorted[j] = FmtEdit(
				sorted[j - 1].start,
				sorted[j - 1].end,
				sorted[j - 1].text.clone(),
			)
			j -= 1
		}

		sorted[j] = cur
		k += 1
	}

	var out = List[String]()
	var copied = 0
	var idx = 0

	while idx < sorted.length() {
		e := sorted[idx]

		if e.start >= copied {
			if e.start > copied {
				out.append(fmt_slice(src, copied, e.start))
			}
			if not e.text.is_empty() {
				out.append(e.text.clone())
			}
			copied = e.end
		}

		idx += 1
	}

	n := src.to_bytes().length()
	if copied < n {
		out.append(fmt_slice(src, copied, n))
	}
	return out.join("")
}

// --- Block comment scanner & formatter token adapter ---

fn is_ascii_ident_byte(b UInt8) Bool {
	return (
		(b >= 65 and b <= 90)
		or (b >= 97 and b <= 122)
		or (b >= 48 and b <= 57)
		or b == 95
	)
}

fn skip_fstr_interp(bs Bytes, start Int) Int {
	n := bs.length()
	var i = start
	var depth = 1

	while i < n and depth > 0 {
		c := bs[i]

		if c == 123 {
			depth += 1
			i += 1
		} else if c == 125 {
			depth -= 1
			i += 1
		} else if c == 34 {
			i = skip_quoted_string(bs, i, false, false)
		} else if (c == 114 or c == 102) and i + 1 < n and bs[i + 1] == 34 {
			if i == 0 or not is_ascii_ident_byte(bs[i - 1]) {
				i = skip_quoted_string(bs, i + 1, c == 114, c == 102)
			} else {
				i += 1
			}
		} else {
			i += 1
		}
	}

	return i
}

fn skip_quoted_string(bs Bytes, start Int, is_raw, is_fstr Bool) Int {
	n := bs.length()
	var i = start

	// Check triple quote """
	if i + 2 < n and bs[i] == 34 and bs[i + 1] == 34 and bs[i + 2] == 34 {
		i += 3

		while i + 2 < n {
			if not is_raw and bs[i] == 92 {
				i += 2
				continue
			}

			if is_fstr and not is_raw and bs[i] == 123 {
				i = skip_fstr_interp(bs, i + 1)
				continue
			}

			if bs[i] == 34 and bs[i + 1] == 34 and bs[i + 2] == 34 {
				return i + 3
			}

			i += 1
		}

		return n
	}

	i += 1

	while i < n {
		if not is_raw and bs[i] == 92 {
			i += 2
			continue
		}

		if is_fstr and not is_raw and bs[i] == 123 {
			i = skip_fstr_interp(bs, i + 1)
			continue
		}

		if bs[i] == 34 {
			return i + 1
		}
		if bs[i] == 10 {
			return i
		}

		i += 1
	}

	return n
}

export fn fmt_scan_block_comments(src String) List[ByteRange] {
	bs := src.to_bytes()
	n := bs.length()
	var blocks = List[ByteRange]()
	var i = 0

	while i < n {
		b := bs[i]

		if b == 34 {
			i = skip_quoted_string(bs, i, false, false)
			continue
		}

		if (b == 114 or b == 102) and i + 1 < n and bs[i + 1] == 34 {
			if i == 0 or not is_ascii_ident_byte(bs[i - 1]) {
				i = skip_quoted_string(bs, i + 1, b == 114, b == 102)
				continue
			}
		}

		if b == 47 and i + 1 < n and bs[i + 1] == 47 {
			i += 2
			while i < n and bs[i] != 10 {
				i += 1
			}
			continue
		}

		// Block comments do not nest (matches @syntax/lexer.ms).
		if b == 47 and i + 1 < n and bs[i + 1] == 42 {
			start := i
			i += 2

			var closed = false

			while i + 1 < n {
				if bs[i] == 42 and bs[i + 1] == 47 {
					i += 2
					closed = true
					break
				}

				i += 1
			}

			if not closed {
				i = n
			}
			blocks.append(ByteRange(start, i))
			continue
		}

		i += 1
	}

	return blocks
}

fn brace_destructures(bs Bytes, offset Int) Bool {
	n := bs.length()
	var depth = 0
	var i = offset

	while i < n and bs[i] != 10 {
		c := bs[i]
		if c == 34 or c == 47 {
			return false
		}

		if c == 123 {
			depth += 1
		} else if c == 125 {
			depth -= 1
			if depth == 0 {
				break
			}
		}

		i += 1
	}

	if i >= n or bs[i] != 125 {
		return false
	}

	i += 1
	while i < n and bs[i] == 32 {
		i += 1
	}
	if i + 1 < n and bs[i] == 58 and bs[i + 1] == 61 {
		return true
	}

	if i < n and bs[i] == 61 {
		if i + 1 >= n {
			return true
		}
		return bs[i + 1] != 61 and bs[i + 1] != 62
	}

	return false
}

fn brace_is_map(last_kind UInt8) Bool {
	if last_kind == TK_LPAREN or last_kind == TK_LBRACKET or last_kind == TK_COMMA { return true }
	if last_kind == TK_EQ or last_kind == TK_COLON_EQ or last_kind == TK_COLON { return true }
	if last_kind == TK_RETURN or last_kind == TK_FOR or last_kind == TK_IN { return true }
	if (
		last_kind == TK_PLUS
		or last_kind == TK_MINUS
		or last_kind == TK_STAR
		or last_kind == TK_SLASH
		or last_kind == TK_PERCENT
	) { return true }
	if (
		last_kind == TK_EQ_EQ
		or last_kind == TK_BANG_EQ
		or last_kind == TK_LT
		or last_kind == TK_GT
		or last_kind == TK_LT_EQ
		or last_kind == TK_GT_EQ
	) { return true }
	if last_kind == TK_AND or last_kind == TK_OR or last_kind == TK_NOT { return true }
	if last_kind == TK_PIPE or last_kind == TK_AMP { return true }

	return false
}

fn next_line_continues(bs Bytes, after_nl Int) Bool {
	n := bs.length()
	var i = after_nl

	while i < n {
		while i < n and (bs[i] == 32 or bs[i] == 9 or bs[i] == 13) {
			i += 1
		}
		if i >= n {
			return false
		}

		if bs[i] == 10 {
			i += 1
			continue
		}

		if bs[i] == 47 and i + 1 < n and bs[i + 1] == 47 {
			while i < n and bs[i] != 10 {
				i += 1
			}
			continue
		}

		return bs[i] == 46 or bs[i] == 124
	}

	return false
}

fn build_line_starts(bs Bytes) List[Int] {
	var starts = List[Int]()
	starts.append(0)

	var i = 0
	n := bs.length()

	while i < n {
		if bs[i] == 10 {
			starts.append(i + 1)
		}
		i += 1
	}

	return starts
}

// A 1-based line and column.
type LineCol {
	line, col UInt32
}

fn offset_line_col(starts List[Int], bs Bytes, offset Int) LineCol {
	// Binary search for line
	var lo = 0
	var hi = starts.length()

	while lo + 1 < hi {
		mid := (lo + hi) / 2

		if starts[mid] <= offset {
			lo = mid
		} else {
			hi = mid
		}
	}

	line_start := starts[lo]
	var col = 1
	var leading = true
	var i = line_start

	while i < offset and i < bs.length() {
		b := bs[i]

		if leading and b == 9 {
			col += 4
		} else if leading and b == 32 {
			col += 1
		} else {
			leading = false
			col += 1
		}

		i += 1
	}

	return LineCol((lo + 1).to_uint32() or 1, col.to_uint32() or 1)
}

// The line and column where the token `lo..hi` ends: a token on one line moves the
// column by its length, so only one that spans lines is looked up again.
fn token_end_col(starts List[Int], bs Bytes, at LineCol, lo, hi Int) LineCol {
	for i in lo..hi {
		if bs[i] == 10 { return offset_line_col(starts, bs, hi) }
	}
	return LineCol(at.line, at.col + ((hi - lo).to_uint32() or 0))
}

export fn build_fmt_tokens(src String) FmtLexed {
	res := lex(0, src)
	if not res.diags.is_empty() {
		return FmtLexed(List[FmtTok](), List[ByteRange](), false)
	}

	bs := src.to_bytes()
	starts := build_line_starts(bs)
	blocks := fmt_scan_block_comments(src)
	var out = List[FmtTok]()
	var delims = List[UInt8]()
	var var_groups = List[Int]()
	var line_start_count = 0
	var last_kind UInt8 = TK_EOF
	var i = 0
	n := res.tokens.length()

	while i < n {
		k := res.tokens.kinds[i]
		lo := res.tokens.starts[i].to_int()
		hi := res.tokens.ends[i].to_int()

		if k == TK_NEWLINE {
			if out.length() > line_start_count {
				is_stmt_level := delims.is_empty() or delims[delims.length() - 1] == 66
				in_var_group := (
					not var_groups.is_empty()
					and var_groups[
						var_groups.length() - 1
					] == delims.length()
				)

				if is_stmt_level {
					if last_kind != FTK_BLOCK_CLOSE and not next_line_continues(bs, hi) {
						lc := offset_line_col(starts, bs, lo)
						out.append(
							FmtTok(
								TK_NEWLINE,
								lo.to_uint32() or 0,
								hi.to_uint32() or 0,
								lc.line,
								lc.col,
								lc.line,
								lc.col,
							)
						)
						last_kind = TK_NEWLINE
					}
				} else if in_var_group {
					lc := offset_line_col(starts, bs, lo)
					out.append(
						FmtTok(
							TK_NEWLINE,
							lo.to_uint32() or 0,
							hi.to_uint32() or 0,
							lc.line,
							lc.col,
							lc.line,
							lc.col,
						)
					)
					last_kind = TK_NEWLINE
				}
			}

			line_start_count = out.length()
			i += 1
			continue
		}

		var out_kind = k

		if k == TK_LBRACE {
			is_blk := not brace_is_map(last_kind) and not brace_destructures(bs, lo)

			if is_blk {
				delims.append(66)
				out_kind = FTK_BLOCK_OPEN
			} else {
				delims.append(123)
			}
		} else if k == TK_RBRACE {
			if not delims.is_empty() {
				top := delims[delims.length() - 1]
				delims.pop()
				if top == 66 {
					out_kind = FTK_BLOCK_CLOSE
				}
			}
		} else if k == TK_LPAREN {
			delims.append(40)
			if last_kind == TK_VAR {
				var_groups.append(delims.length())
			}
		} else if k == TK_RPAREN {
			if (
				not var_groups.is_empty()
				and var_groups[
					var_groups.length() - 1
				] == delims.length()
			) {
				var_groups.pop()
			}
			if not delims.is_empty() {
				delims.pop()
			}
		} else if k == TK_LBRACKET {
			delims.append(91)
		} else if k == TK_RBRACKET {
			if not delims.is_empty() {
				delims.pop()
			}
		}

		s_lc := offset_line_col(starts, bs, lo)
		e_lc := token_end_col(starts, bs, s_lc, lo, hi)
		out.append(
			FmtTok(
				out_kind,
				lo.to_uint32() or 0,
				hi.to_uint32() or 0,
				s_lc.line,
				s_lc.col,
				e_lc.line,
				e_lc.col,
			)
		)
		if out_kind != TK_EOF {
			last_kind = out_kind
		}
		i += 1
	}

	return FmtLexed(out, blocks, true)
}

// --- Tab expansion & literal/block-comment masking ---

export fn fmt_expand_indent_tabs(text String, lexed FmtLexed) String {
	var str_ranges = List[ByteRange]()
	var i = 0

	while i < lexed.tokens.length() {
		t := lexed.tokens[i]

		if fmt_is_string_kind(t.kind) {
			tok_text := fmt_slice(text, t.lo.to_int(), t.hi.to_int())
			if tok_text.contains("\n") {
				str_ranges.append(ByteRange(t.lo.to_int(), t.hi.to_int()))
			}
		}

		i += 1
	}

	bs := text.to_bytes()
	n := bs.length()
	var si = 0
	var bi = 0
	var parts = List[String]()
	var at = 0

	while at < n {
		var end = at
		while end < n and bs[end] != 10 {
			end += 1
		}
		if end < n {
			end += 1
		}
		while si < str_ranges.length() and str_ranges[si].end <= at {
			si += 1
		}
		while bi < lexed.blocks.length() and lexed.blocks[bi].end <= at {
			bi += 1
		}

		inside := (
			(si < str_ranges.length() and str_ranges[si].start < at)
			or (bi < lexed.blocks.length() and lexed.blocks[bi].start < at)
		)
		line := fmt_slice(text, at, end)

		if inside or bs[at] != 9 {
			parts.append(line)
		} else {
			body := fmt_trim_start_ws(line)
			lead_len := line.to_bytes().length() - body.to_bytes().length()
			var j = 0

			while j < lead_len {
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

fn strip_columns(line String, columns Int) String? {
	bs := line.to_bytes()
	var taken = 0
	var at = 0

	while at < bs.length() {
		if taken == columns {
			return fmt_slice(line, at, bs.length())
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

fn shift_lines(text String, before, after Int) String {
	lines := fmt_split_lines(text)
	var out = List[String]()
	var i = 0

	while i < lines.length() {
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

export fn fmt_find_marker(text String) String {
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

fn has_code_after_on_line(src String, offset Int) Bool {
	bs := src.to_bytes()
	n := bs.length()
	var i = offset

	while i < n and bs[i] != 10 {
		b := bs[i]

		if b == 32 or b == 9 or b == 13 {
			i += 1
			continue
		}

		// A `//` comment runs to end of line; no code follows.
		if b == 47 and i + 1 < n and bs[i + 1] == 47 {
			return false
		}

		// Skip any following `/* ... */` block comment; if unclosed, no code follows.
		if b == 47 and i + 1 < n and bs[i + 1] == 42 {
			i += 2

			var closed = false

			while i + 1 < n {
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

export fn fmt_placeholder(marker String, index Int, kind UInt8) String {
	if kind == LIT_BLOCK_LINE {
		return f"//{marker}{index}{marker}"
	}
	if kind == LIT_BLOCK_INLINE {
		return f"/*{marker}{index}{marker}*/"
	}

	return f"\"{marker}{index}\""
}

export fn fmt_collect_lit_spans(src String, lexed FmtLexed) List[LitSpan] {
	var spans = List[LitSpan]()
	var i = 0

	while i < lexed.tokens.length() {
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

	while b < lexed.blocks.length() {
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

	while k < spans.length() {
		cur := LitSpan(spans[k].lo, spans[k].hi, spans[k].kind)
		var j = k

		while (
			j > 0
			and (
				spans[j - 1].lo > cur.lo
				or (
					spans[j - 1].lo == cur.lo
					and spans[j - 1].hi > cur.hi
				)
			)
		) {
			spans[j] = LitSpan(spans[j - 1].lo, spans[j - 1].hi, spans[j - 1].kind)
			j -= 1
		}

		spans[j] = cur
		k += 1
	}

	return spans
}

export fn fmt_mask_spans(src, marker String, spans List[LitSpan]) String {
	var parts = List[String]()
	var copied = 0
	var i = 0

	while i < spans.length() {
		sp := spans[i]
		if sp.lo > copied {
			parts.append(fmt_slice(src, copied, sp.lo))
		}
		parts.append(fmt_placeholder(marker, i, sp.kind))
		copied = sp.hi
		i += 1
	}

	n := src.to_bytes().length()
	if copied < n {
		parts.append(fmt_slice(src, copied, n))
	}
	return parts.join("")
}

fn rfind_newline_byte(bs Bytes, before Int) Int {
	var i = before

	while i > 0 {
		i -= 1
		if bs[i] == 10 {
			return i
		}
	}

	return -1
}

export fn fmt_unmask_spans(src, formatted, marker String, spans List[LitSpan]) String {
	src_bs := src.to_bytes()
	var acc = ""
	var copied = 0
	var i = 0

	while i < spans.length() {
		sp := spans[i]
		orig := fmt_slice(src, sp.lo, sp.hi)
		lb := rfind_newline_byte(src_bs, sp.lo)
		line_start := if lb < 0 { 0 } else { lb + 1 }
		before := fmt_indent_of(fmt_slice(src, line_start, src_bs.length()))
		ph := fmt_placeholder(marker, i, sp.kind)
		tail := fmt_slice(formatted, copied, formatted.to_bytes().length())
		rel := tail.index_of(ph)

		if rel == null {
			i += 1
			continue
		}

		at := copied + rel
		acc += fmt_slice(formatted, copied, at)

		acc_bs := acc.to_bytes()
		rlb := rfind_newline_byte(acc_bs, acc_bs.length())
		res_line_start := if rlb < 0 { 0 } else { rlb + 1 }
		after := indent_columns(fmt_slice(acc, res_line_start, acc_bs.length()))
		acc += shift_lines(orig, before, after)
		copied = at + ph.to_bytes().length()
		i += 1
	}

	acc += fmt_slice(formatted, copied, formatted.to_bytes().length())
	return acc
}

// --- Token spacing (src/compiler/syntax/format_spacing.c:204-336) ---

fn closes_parameter_list(tokens List[FmtTok], count Int) Int {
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
		at >= 2
		and tokens[at - 1].kind == TK_IDENT
		and tokens[at - 2].kind == TK_FN
	)
	if one_fn or named_fn {
		return 1
	}

	return 0
}

fn minus_is_unary(tokens List[FmtTok], at Int) Bool {
	if at == 1 {
		return true
	}

	k := tokens[at - 2].kind
	if k == TK_IDENT or k == TK_INT or k == TK_FLOAT or fmt_is_string_kind(k) { return false }
	if k == TK_TRUE or k == TK_FALSE or k == TK_SELF or k == TK_UNDERSCORE { return false }
	if (
		k == TK_RPAREN
		or k == TK_RBRACKET
		or k == TK_RBRACE
		or k == FTK_BLOCK_CLOSE
		or k == TK_QUESTION
	) { return false }

	return true
}

export fn fmt_token_space(tokens List[FmtTok], at Int) Bool {
	cur := tokens[at].kind
	prev := tokens[at - 1].kind
	if cur == TK_DOT and prev == TK_PIPE {
		return true
	}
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

	if cur == TK_DOT_DOT or prev == TK_DOT_DOT or prev == TK_AMP {
		return false
	}
	if (
		cur == TK_RPAREN
		or cur == TK_RBRACKET
		or cur == TK_RBRACE
		or cur == TK_COMMA
		or cur == TK_DOT
		or cur == TK_COLON
		or cur == TK_QUESTION
		or cur == TK_BANG
	) {
		return false
	}
	if prev == TK_LPAREN or prev == TK_LBRACKET or prev == TK_LBRACE or prev == TK_DOT {
		return false
	}

	if (
		cur == TK_LPAREN
		and (
			prev == TK_IDENT
			or prev == TK_RPAREN
			or prev == TK_RBRACKET
			or prev == TK_FN
		)
	) {
		if prev == TK_IDENT {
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
		cur == TK_LBRACKET
		and (
			prev == TK_IDENT
			or prev == TK_SELF
			or prev == TK_RBRACKET
			or prev == TK_RPAREN
		)
	) {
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

fn is_directive_key(body String) Bool {
	bs := body.to_bytes()
	var start = 0
	while start < bs.length() and is_ascii_space(bs[start]) {
		start += 1
	}

	var end = start
	while end < bs.length() and not is_ascii_space(bs[end]) {
		end += 1
	}

	word := fmt_slice(body, start, end)
	colon := word.index_of(":")
	if colon == null or colon == 0 {
		return false
	}

	wbs := word.to_bytes()
	var i = 0

	while i < colon {
		c := wbs[i]
		ok := (c >= 97 and c <= 122) or c == 45 or c == 95 or c == 46
		if not ok {
			return false
		}

		i += 1
	}

	return true
}

fn is_pua_start(bs Bytes) Bool {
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

fn prose_comment_body(line String) String? {
	trimmed := fmt_trim_start_spaces(line)
	if not trimmed.starts_with("// ") {
		return null
	}

	body := fmt_slice(trimmed, 3, trimmed.to_bytes().length())
	if body.is_empty() {
		return null
	}

	bbs := body.to_bytes()
	c := bbs[0]
	if is_ascii_space(c) {
		return null
	}

	listed := (
		c == 45
		or c == 42
		or c == 124
		or c == 96
		or c == 35
		or c == 60
		or c == 62
		or is_pua_start(bbs)
	)
	if listed {
		return null
	}

	dot := body.index_of(". ")

	if dot != null {
		var numbered = true
		var i = 0

		while i < dot {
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

fn append_comment_words(text String, var words List[String]) Void {
	bs := text.to_bytes()
	n := bs.length()
	var open = false
	var at = 0

	while at < n {
		while at < n and is_ascii_space(bs[at]) {
			at += 1
		}

		var end = at
		while end < n and not is_ascii_space(bs[end]) {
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
	lines List[String],
	start,
	end,
	indent Int,
	first String,
	var out List[String],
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

	while w < words.length() {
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

export fn fmt_wrap_comments(lines List[String]) List[String] {
	var out = List[String]()
	var fenced = false
	var i = 0
	n := lines.length()

	while i < n {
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
			end < n
			and fmt_indent_of(lines[end]) == indent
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
	lines List[String],
	tokens List[FmtTok],
) List[String]? {
	nlines := lines.length()
	var shift = List[Int]()
	var s = 0

	while s < nlines + 2 {
		shift.append(0)
		s += 1
	}

	var changed = false
	var depth = 0
	var i = 0
	ntokens := tokens.length()

	while i < ntokens {
		k := tokens[i].kind

		if fmt_is_open(k) {
			depth += 1
		} else if fmt_is_close(k) {
			depth -= 1
		}

		if k != FTK_BLOCK_OPEN or depth != 0 or i < 2 or i + 1 >= ntokens {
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
					before == TK_NEWLINE
					or before == FTK_BLOCK_OPEN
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
			header == first
			or header > nlines
			or fmt_indent_of(lines[header - 1]) == fmt_indent_of(
				lines[first - 1]
			)
		) {
			i += 1
			continue
		}

		var end = nlines
		var nesting = 0
		var later = i

		while later < ntokens {
			lk := tokens[later].kind

			if lk == FTK_BLOCK_OPEN {
				nesting += 1
			} else if lk == FTK_BLOCK_CLOSE {
				nesting -= 1

				if nesting == 0 {
					line := tokens[later].line.to_int()
					if line < end {
						end = line
					}
					break
				}
			}

			later += 1
		}

		delta := fmt_indent_of(lines[first - 1]) - fmt_indent_of(lines[header - 1])
		var slot = header

		while slot <= end and slot < nlines + 2 {
			shift[slot] += delta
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

	while idx < nlines {
		delta := shift[idx + 1]

		if delta > 0 and not fmt_is_blank(lines[idx]) {
			out.append(fmt_spaces(delta) + lines[idx])
		} else if delta < 0 {
			ind := fmt_indent_of(lines[idx])
			cut := if -delta < ind { -delta } else { ind }
			out.append(fmt_slice(lines[idx], cut, lines[idx].to_bytes().length()))
		} else {
			out.append(lines[idx].clone())
		}

		idx += 1
	}

	return out
}
