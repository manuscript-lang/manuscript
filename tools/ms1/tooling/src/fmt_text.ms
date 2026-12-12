// Text, token, masking, comment reflow, token spacing, and suite-header helpers for the
// formatter.
import (
	Bytes from "@std/bytes.ms",

	lex from "@syntax/lexer.ms",
	TK_AMP,
	TK_AND,
	TK_BANG_EQ,
	TK_COLON,
	TK_COLON_EQ,
	TK_COMMA,
	TK_EOF,
	TK_EQ,
	TK_EQ_EQ,
	TK_FOR,
	TK_FSTRING,
	TK_GT,
	TK_GT_EQ,
	TK_IN,
	TK_LBRACE,
	TK_LBRACKET,
	TK_LPAREN,
	TK_LT,
	TK_LT_EQ,
	TK_MINUS,
	TK_NEWLINE,
	TK_NOT,
	TK_OR,
	TK_CARET,
	TK_PERCENT,
	TK_SHL,
	TK_SHR,
	TK_USHR,
	TK_PIPE,
	TK_PLUS,
	TK_RBRACE,
	TK_RBRACKET,
	TK_RETURN,
	TK_RPAREN,
	TK_RSTRING,
	TK_SLASH,
	TK_STAR,
	TK_STRING,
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

export fn fmt_slice(s &String, lo, hi Int) String {
	bs := s.view_bytes()
	n := bs.length()
	var a = lo
	var b = hi
	if a < 0 { a = 0 }
	if b > n.to_int_wrapping() { b = n.to_int_wrapping() }
	if a >= b { return "" }

	return bs.view(a.to_uint64_wrapping(), b.to_uint64_wrapping()).decode_utf8() or ""
}

export fn fmt_chars(s &String) Int {
	bs := s.view_bytes()
	var count = 0
	var i = 0
	n := bs.length()

	while i < n.to_int_wrapping() {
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

export fn fmt_indent_of(line &String) Int {
	bs := line.view_bytes()
	var i = 0
	while i < bs.length().to_int_wrapping() and bs[i] == 32 {
		i += 1
	}
	return i
}

export fn indent_columns(line &String) Int {
	bs := line.view_bytes()
	var cols = 0
	var i = 0

	while i < bs.length().to_int_wrapping() {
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

export fn fmt_is_blank(line &String) Bool {
	bs := line.view_bytes()
	var i = 0

	while i < bs.length().to_int_wrapping() {
		b := bs[i]
		if b != 32 and b != 9 and b != 13 {
			return false
		}

		i += 1
	}

	return true
}

export fn fmt_trim_start_spaces(line &String) String {
	bs := line.view_bytes()
	var i = 0
	while i < bs.length().to_int_wrapping() and bs[i] == 32 {
		i += 1
	}
	return fmt_slice(line, i, bs.length().to_int_wrapping())
}

export fn fmt_trim_start_ws(line &String) String {
	bs := line.view_bytes()
	var i = 0
	while i < bs.length().to_int_wrapping() and (bs[i] == 32 or bs[i] == 9) {
		i += 1
	}
	return fmt_slice(line, i, bs.length().to_int_wrapping())
}

export fn fmt_trim_end_ws(line &String) String {
	bs := line.view_bytes()
	var end = bs.length()
	while end > 0 and (bs[end - 1] == 32 or bs[end - 1] == 9 or bs[end - 1] == 13) {
		end -= 1
	}
	return fmt_slice(line, 0, end.to_int_wrapping())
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

export fn fmt_normalize_crlf(text &String) String {
	if not text.contains("\r") {
		return text.clone()
	}

	bs := text.view_bytes()
	var parts = List[String]()
	var seg_start = 0
	var i = 0
	n := bs.length()

	while i < n.to_int_wrapping() {
		if bs[i] == 13 and i + 1 < n.to_int_wrapping() and bs[i + 1] == 10 {
			if i > seg_start {
				parts.append(
					bs.view(
						seg_start.to_uint64_wrapping(), i.to_uint64_wrapping()
					).decode_utf8() or ""
				)
			}
			seg_start = i + 1
		}

		i += 1
	}

	if seg_start < n.to_int_wrapping() {
		parts.append(bs.view(seg_start.to_uint64_wrapping(), n).decode_utf8() or "")
	}
	return parts.join("")
}

export fn fmt_split_lines(text &String) List[String] {
	bs := text.view_bytes()
	var lines = List[String]()
	var start = 0
	var i = 0
	n := bs.length()

	while i <= n.to_int_wrapping() {
		if i == n.to_int_wrapping() or bs[i] == 10 {
			lines.append(
				bs.view(
					start.to_uint64_wrapping(), i.to_uint64_wrapping()
				).decode_utf8() or ""
			)
			start = i + 1
		}

		i += 1
	}

	return lines
}

export fn fmt_join_lines(lines &List[String]) String {
	return lines.join("\n")
}

export fn fmt_tabify(text &String) String {
	lines := fmt_split_lines(text)
	var out = List[String]()
	var i = 0

	while i < lines.length().to_int_wrapping() {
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

			prefix.append(fmt_slice(line, tabs * 4, line.length().to_int_wrapping()))
			out.append(prefix.join(""))
		}

		i += 1
	}

	return out.join("\n")
}

// --- Edit application ---

export fn fmt_apply_edits(src &String, edits &List[FmtEdit]) String {
	if edits.is_empty() {
		return src.clone()
	}

	// Stable sort by (start, end).
	sorted := edits.sorted(
		(a, b) => {
			by_start := a.start.compare(b.start)
			if by_start != 0 { return by_start } return a.end.compare(b.end)
		}
	)

	var out = List[String]()
	var copied = 0
	var idx = 0

	while idx < sorted.length().to_int_wrapping() {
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

	n := src.length()
	if copied < n.to_int_wrapping() {
		out.append(fmt_slice(src, copied, n.to_int_wrapping()))
	}
	return out.join("")
}

// --- Block comment scanner & formatter token adapter ---

fn is_ascii_ident_byte(b UInt8) Bool {
	return (
		(b >= 65 and b <= 90) or (b >= 97 and b <= 122) or (b >= 48 and b <= 57)
		or b == 95
	)
}

fn skip_fstr_interp(bs &Bytes, start Int) Int {
	n := bs.length()
	var i = start
	var depth = 1

	while i < n.to_int_wrapping() and depth > 0 {
		c := bs[i]

		if c == 123 {
			depth += 1
			i += 1
		} else if c == 125 {
			depth -= 1
			i += 1
		} else if c == 34 {
			i = skip_quoted_string(bs, i, false, false)
		} else if (
			(c == 114 or c == 102) and i + 1 < n.to_int_wrapping() and bs[i + 1] == 34
		) {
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

fn skip_quoted_string(bs &Bytes, start Int, is_raw, is_fstr Bool) Int {
	n := bs.length()
	var i = start

	// Check triple quote """
	if (
		i + 2 < n.to_int_wrapping() and bs[i] == 34 and bs[i + 1] == 34
		and bs[i + 2] == 34
	) {
		i += 3

		while i + 2 < n.to_int_wrapping() {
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

		return n.to_int_wrapping()
	}

	i += 1

	while i < n.to_int_wrapping() {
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

	return n.to_int_wrapping()
}

export fn fmt_scan_block_comments(src &String) List[ByteRange] {
	bs := src.view_bytes()
	n := bs.length()
	var blocks = List[ByteRange]()
	var i = 0

	while i < n.to_int_wrapping() {
		b := bs[i]

		if b == 34 {
			i = skip_quoted_string(bs, i, false, false)
			continue
		}

		if (b == 114 or b == 102) and i + 1 < n.to_int_wrapping() and bs[i + 1] == 34 {
			if i == 0 or not is_ascii_ident_byte(bs[i - 1]) {
				i = skip_quoted_string(bs, i + 1, b == 114, b == 102)
				continue
			}
		}

		if b == 47 and i + 1 < n.to_int_wrapping() and bs[i + 1] == 47 {
			i += 2
			while i < n.to_int_wrapping() and bs[i] != 10 {
				i += 1
			}
			continue
		}

		// Block comments do not nest (matches @syntax/lexer.ms).
		if b == 47 and i + 1 < n.to_int_wrapping() and bs[i + 1] == 42 {
			start := i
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
				i = n.to_int_wrapping()
			}
			blocks.append(ByteRange(start, i))
			continue
		}

		i += 1
	}

	return blocks
}

fn brace_is_map(last_kind UInt8) Bool {
	if last_kind == TK_LPAREN or last_kind == TK_LBRACKET or last_kind == TK_COMMA {
		return true
	}
	if last_kind == TK_EQ or last_kind == TK_COLON_EQ or last_kind == TK_COLON {
		return true
	}
	if last_kind == TK_RETURN or last_kind == TK_FOR or last_kind == TK_IN {
		return true
	}
	if (
		last_kind == TK_PLUS or last_kind == TK_MINUS or last_kind == TK_STAR
		or last_kind == TK_SLASH or last_kind == TK_PERCENT or last_kind == TK_CARET
		or last_kind == TK_SHL or last_kind == TK_SHR or last_kind == TK_USHR
	) {
		return true
	}
	if (
		last_kind == TK_EQ_EQ or last_kind == TK_BANG_EQ or last_kind == TK_LT
		or last_kind == TK_GT or last_kind == TK_LT_EQ or last_kind == TK_GT_EQ
	) {
		return true
	}
	if last_kind == TK_AND or last_kind == TK_OR or last_kind == TK_NOT {
		return true
	}
	if last_kind == TK_PIPE or last_kind == TK_AMP { return true }

	return false
}

fn next_line_continues(bs &Bytes, after_nl Int) Bool {
	n := bs.length()
	var i = after_nl

	while i < n.to_int_wrapping() {
		while i < n.to_int_wrapping() and (bs[i] == 32 or bs[i] == 9 or bs[i] == 13) {
			i += 1
		}
		if i >= n.to_int_wrapping() {
			return false
		}

		if bs[i] == 10 {
			i += 1
			continue
		}

		if bs[i] == 47 and i + 1 < n.to_int_wrapping() and bs[i + 1] == 47 {
			while i < n.to_int_wrapping() and bs[i] != 10 {
				i += 1
			}
			continue
		}

		return bs[i] == 46 or bs[i] == 124
	}

	return false
}

fn build_line_starts(bs &Bytes) List[Int] {
	var starts = List[Int]()
	starts.append(0)

	var i = 0
	n := bs.length()

	while i < n.to_int_wrapping() {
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

fn offset_line_col(starts &List[Int], bs &Bytes, offset Int) LineCol {
	// Binary search for line
	var lo = 0
	var hi = starts.length()

	while lo + 1 < hi.to_int_wrapping() {
		mid := (lo + hi.to_int_wrapping()) / 2

		if starts[mid] <= offset {
			lo = mid
		} else {
			hi = mid.to_uint64_wrapping()
		}
	}

	line_start := starts[lo]
	var col = 1
	var leading = true
	var i = line_start

	while i < offset and i < bs.length().to_int_wrapping() {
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
fn token_end_col(starts &List[Int], bs &Bytes, at &LineCol, lo, hi Int) LineCol {
	for i in lo..hi {
		if bs[i] == 10 { return offset_line_col(starts, bs, hi) }
	}
	return LineCol(at.line, at.col + ((hi - lo).to_uint32() or 0))
}

export fn build_fmt_tokens(src &String) FmtLexed {
	res := lex(0, src)
	if not res.diags.is_empty() {
		return FmtLexed(List[FmtTok](), List[ByteRange](), false)
	}

	bs := src.view_bytes()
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
			if out.length().to_int_wrapping() > line_start_count {
				is_stmt_level := delims.is_empty() or delims[delims.length() - 1] == 66
				in_var_group := (
					not var_groups.is_empty()
					and var_groups[
						var_groups.length() - 1
					] == delims.length().to_int_wrapping()
				)

				if is_stmt_level {
					if last_kind != FTK_BLOCK_CLOSE and not next_line_continues(bs, hi) {
						lc := offset_line_col(starts, bs, lo)
						out.append(FmtTok(
							TK_NEWLINE, lo.to_uint32() or 0, hi.to_uint32() or 0,
							lc.line, lc.col, lc.line, lc.col
						))
						last_kind = TK_NEWLINE
					}
				} else if in_var_group {
					lc := offset_line_col(starts, bs, lo)
					out.append(FmtTok(
						TK_NEWLINE, lo.to_uint32() or 0, hi.to_uint32() or 0, lc.line,
						lc.col, lc.line, lc.col
					))
					last_kind = TK_NEWLINE
				}
			}

			line_start_count = out.length().to_int_wrapping()
			i += 1
			continue
		}

		var out_kind = k

		if k == TK_LBRACE {
			is_blk := not brace_is_map(last_kind)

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
				var_groups.append(delims.length().to_int_wrapping())
			}
		} else if k == TK_RPAREN {
			if (
				not var_groups.is_empty()
				and var_groups[
					var_groups.length() - 1
				] == delims.length().to_int_wrapping()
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
		out.append(FmtTok(
			out_kind, lo.to_uint32() or 0, hi.to_uint32() or 0, s_lc.line, s_lc.col,
			e_lc.line, e_lc.col
		))
		if out_kind != TK_EOF {
			last_kind = out_kind
		}
		i += 1
	}

	return FmtLexed(out, blocks, true)
}
