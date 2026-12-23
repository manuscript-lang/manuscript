import (
	Bytes from "@std/bytes.ms",
	is_ascii_letter from "@std/unicode.ms",

	decode_references from "@std/internal/html/entities.ms",
	Attr, AttrSpan, Parser from "@std/internal/html/parser.ms",
	A_IFRAME, A_NOEMBED, A_NOFRAMES, A_NOSCRIPT, A_PLAINTEXT, A_SCRIPT, A_STYLE,
	A_TEXTAREA, A_TITLE, A_XMP, RAW_NONE, RAW_PLAINTEXT, RAW_SCRIPT, RAW_TEXTAREA,
	RAW_TITLE, SC_DATA, SC_DOUBLE_ESCAPED, SC_DOUBLE_ESCAPE_END, SC_DOUBLE_ESCAPE_START,
	SC_END_TAG_OPEN, SC_ESCAPED, SC_ESCAPED_DASH_DASH, SC_ESCAPED_END_TAG_OPEN,
	SC_ESCAPED_LESS_THAN, SC_ESCAPE_START, SC_ESCAPE_START_DASH, SC_LESS_THAN,
	T_COMMENT, T_DOCTYPE, T_END, T_ERROR, T_SELF_CLOSING, T_START, T_TEXT,
	atom_of_range, convert_newlines, is_space,
	lowered_text from "@std/internal/html/text.ms",
	ascii_lower, byte_at from "@std/internal/text/ascii.ms",
)

// The atom of each raw-text element, indexed by `RAW_*` id.
RAW_ATOMS := [
	0, A_IFRAME, A_NOEMBED, A_NOFRAMES, A_NOSCRIPT, A_PLAINTEXT, A_SCRIPT, A_STYLE,
	A_TEXTAREA, A_TITLE, A_XMP
]

// The raw-text element with the tag name's atom, or `RAW_NONE`.
fn raw_text_tag(atom Int) Int {
	if atom == 0 { return RAW_NONE }

	for id in 1..RAW_ATOMS.length() {
		if RAW_ATOMS[id] == atom { return id.to_int() or RAW_NONE }
	}
	return RAW_NONE
}

fn read_start_tag(var p &Parser) Int {
	read_tag(p, true)
	if p.eof { return T_ERROR }

	p.tag_atom = atom_of_range(p.src, p.data_start, p.data_end)

	raw := raw_text_tag(p.tag_atom)
	if raw != RAW_NONE { set_raw_tag(p, raw) }

	n := p.attr_n
	if byte_at(p.src, p.raw_end - 2) == 47 {
		if n == 0 or p.raw_end - 2 != p.attr_spans[n - 1].value_end - 1 {
			return T_SELF_CLOSING
		}
	}
	return T_START
}

// Records the pending attribute spans as the next attribute of the tag.
fn push_attr(var p &Parser) Void {
	n := p.attr_n
	span := AttrSpan(
		key_start: p.pk_s, key_end: p.pk_e, value_start: p.pv_s, value_end: p.pv_e
	)

	if n < p.attr_spans.length() {
		p.attr_spans[n] = span
	} else {
		p.attr_spans.append(span)
	}

	p.attr_n = n + 1
}

fn read_tag(var p &Parser, save_attr Bool) Void {
	p.attr_n = 0
	read_tag_name(p)
	skip_white_space(p)
	if p.eof { return }

	while true {
		c := read_byte(p)
		if p.eof or c == 62 { break }

		p.raw_end -= 1
		read_tag_attr_key(p)
		read_tag_attr_val(p)
		if save_attr and p.pk_s != p.pk_e { push_attr(p) }
		skip_white_space(p)
		if p.eof { break }
	}
}

// Scans from the already-consumed first byte until whitespace, `>`, or (when
// `stop_slash`) `/`; returns the end offset of the token.
fn read_delimited(var p &Parser, stop_slash Bool) UInt {
	while true {
		c := read_byte(p)
		if p.eof { return p.raw_end }
		if is_space(c) { return p.raw_end - 1 }

		if c == 62 or (stop_slash and c == 47) {
			p.raw_end -= 1
			return p.raw_end
		}
	}
}

fn read_tag_name(var p &Parser) Void {
	p.data_start = p.raw_end - 1
	p.data_end = read_delimited(p, true)
}

fn read_tag_attr_key(var p &Parser) Void {
	p.pk_s = p.raw_end

	while true {
		c := read_byte(p)

		if p.eof {
			p.pk_e = p.raw_end
			return
		}

		if c == 61 and p.pk_s + 1 == p.raw_end { continue }

		if c == 61 or is_space(c) or c == 47 or c == 62 {
			p.raw_end -= 1
			p.pk_e = p.raw_end
			return
		}
	}
}

// Positions after the `=` of an attribute, or returns false when the attribute has no
// value.
fn attr_has_value(var p &Parser) Bool {
	skip_white_space(p)
	if p.eof { return false }

	c := read_byte(p)
	if p.eof or c == 47 { return false }

	if c != 61 {
		p.raw_end -= 1
		return false
	}

	skip_white_space(p)
	return not p.eof
}

// Reads a quoted attribute value; the opening quote is already consumed.
fn read_quoted_attr_val(var p &Parser, quote UInt8) Void {
	p.pv_s = p.raw_end

	idx := p.src.index_of_byte(quote, p.raw_end)

	if idx == null {
		p.raw_end = p.size
		p.eof = true
		p.pv_e = p.raw_end
		return
	}

	p.raw_end = (idx) + 1
	p.pv_e = p.raw_end - 1
}

fn read_tag_attr_val(var p &Parser) Void {
	p.pv_s = p.raw_end
	p.pv_e = p.raw_end
	if not attr_has_value(p) { return }

	quote := read_byte(p)
	if p.eof { return }

	if quote == 62 {
		p.raw_end -= 1
	} else if quote == 39 or quote == 34 {
		read_quoted_attr_val(p, quote.to_uint8_wrapping())
	} else {
		p.pv_s = p.raw_end - 1
		p.pv_e = read_delimited(p, false)
	}
}

// Marks that the scan stopped at end of input without producing a markup token.
NO_MARKUP := -1

// Reads the text of a raw-text element; true when it produced a text token.
fn read_raw_text_token(var p &Parser) Bool {
	if p.raw_tag == RAW_PLAINTEXT {
		p.raw_end = p.size
		p.eof = true
		p.data_end = p.raw_end
		p.text_is_raw = true
	} else {
		read_raw_or_rcdata(p)
	}

	if p.data_end <= p.data_start { return false }

	p.tt = T_TEXT
	p.convert_nul = true
	return true
}

// Advances to the next token and sets `tt`.
export fn next_token(var p &Parser) Int {
	p.raw_start = p.raw_end
	p.data_start = p.raw_end
	p.data_end = p.raw_end

	if p.eof {
		p.tt = T_ERROR
		return p.tt
	}

	if p.raw_tag != RAW_NONE and read_raw_text_token(p) { return p.tt }

	p.text_is_raw = false
	p.convert_nul = false
	p.tt = scan_token(p)
	return p.tt
}

// The token type a `<` followed by `c` opens, or `T_ERROR` when it is plain text.
fn markup_type(c Int) Int {
	if is_ascii_letter(c) { return T_START }
	if c == 47 { return T_END }
	if c == 33 or c == 63 { return T_COMMENT }

	return T_ERROR
}

// Finds the next token: text before a `<`, or the markup that follows it.
fn scan_token(var p &Parser) Int {
	while true {
		// Skip to the next `<`; the bytes before it are text.
		idx := p.src.index_of_byte(60, p.raw_end)

		if idx == null {
			p.raw_end = p.size
			p.eof = true
			break
		}

		p.raw_end = idx + 1

		c := read_byte(p)
		if p.eof { break }

		kind := markup_type(c)

		if kind == T_ERROR {
			p.raw_end -= 1
			continue
		}

		x := p.raw_end - 2

		if p.raw_start < x {
			p.raw_end = x
			p.data_end = x
			return T_TEXT
		}

		tt := read_markup(p, kind, c)
		if tt != NO_MARKUP { return tt }

		break
	}

	if p.raw_start < p.raw_end {
		p.data_end = p.raw_end
		return T_TEXT
	}

	return T_ERROR
}

// Reads the markup opened by `<` and `c` (already known to be a start tag, end tag or
// comment).
fn read_markup(var p &Parser, kind, c Int) Int {
	if kind == T_START { return read_start_tag(p) }
	if kind == T_END { return read_end_tag(p) }
	if c == 33 { return read_markup_declaration(p) }

	p.raw_end -= 1
	read_until_close_angle(p)
	return T_COMMENT
}

// Reads an end tag after `</`; returns `NO_MARKUP` at end of input.
fn read_end_tag(var p &Parser) Int {
	d := read_byte(p)
	if p.eof { return NO_MARKUP }
	if d == 62 { return T_COMMENT }

	if is_ascii_letter(d) {
		read_tag(p, false)
		if p.eof { return T_ERROR }

		return T_END
	}

	p.raw_end -= 1
	read_until_close_angle(p)
	return T_COMMENT
}

// The text of the current token range after newline, NUL and character-reference
// handling.
fn token_text(var p &Parser) String {
	var s = convert_newlines(p.src.view(p.data_start, p.data_end).decode_utf8() or "")
	if (p.convert_nul or p.tt == T_COMMENT) and s.contains("\u{0}") {
		s = s.replace("\u{0}", "\u{FFFD}")
	}
	if not p.text_is_raw and s.contains("&") {
		s = decode_references(s, false, false)
	}
	return s
}

// Fills the current token fields from the tokenizer's last token.
// The atom of the tag name, reusing the one the tokenizer found for a start tag.
fn token_atom(p &Parser, known Int) Int {
	if known >= 0 { return known }
	return atom_of_range(p.src, p.data_start, p.data_end)
}

export fn load_token(var p &Parser) Void {
	known := p.tag_atom
	p.tag_atom = -1
	p.tok_ty = p.tt
	p.tok_atom = 0
	p.tok_data = ""
	p.tok_n = 0

	if p.tt == T_TEXT or p.tt == T_COMMENT or p.tt == T_DOCTYPE {
		p.tok_data = token_text(p)
		return
	}

	if p.tt == T_ERROR { return }

	if p.data_start < p.data_end {
		p.tok_atom = token_atom(p, known)
		if p.tok_atom == 0 {
			p.tok_data = lowered_text(p.src, p.data_start, p.data_end)
		}
	}

	if p.tt == T_END { return }

	load_attrs(p)
}

// Copies attribute `i` into the token's key, value and namespace slots.
fn load_attr(var p &Parser, i UInt) Void {
	span := p.attr_spans[i]
	key := lowered_text(p.src, span.key_start, span.key_end)
	var value = convert_newlines(
		p.src.view(span.value_start, span.value_end).decode_utf8() or ""
	)
	if value.contains("&") { value = decode_references(value, true, false) }

	attr := Attr(key: key, value: value, ns: "")

	if i < p.tok_attrs.length() {
		p.tok_attrs[i] = attr
		return
	}

	p.tok_attrs.append(attr)
}

// Fills the token's attribute slots from the tag's recorded attributes.
fn load_attrs(var p &Parser) Void {
	for i in 0..p.attr_n {
		load_attr(p, i)
	}
	p.tok_n = p.attr_n
}

fn read_byte(var p &Parser) Int {
	if p.raw_end >= p.size {
		p.eof = true
		return 0
	}

	x := p.src.get(p.raw_end).to_int()
	p.raw_end += 1
	return x
}

fn skip_white_space(var p &Parser) Void {
	if p.eof { return }

	while true {
		c := read_byte(p)
		if p.eof { return }

		if not is_space(c) {
			p.raw_end -= 1
			return
		}
	}
}

// Raw-text element names indexed by their `RAW_*` id (id 0 is `RAW_NONE`).
RAW_NAMES := [
	"", "iframe", "noembed", "noframes", "noscript", "plaintext", "script", "style",
	"textarea", "title", "xmp"
]

// Records the raw-text element `tag` and the end-tag name that closes it.
fn set_raw_tag(var p &Parser, tag Int) Void {
	p.raw_tag = tag

	idx := tag.to_uint64() or 0

	if idx == 0 or idx >= RAW_NAMES.length() {
		p.raw_name = Bytes(values: [])
		return
	}

	p.raw_name = RAW_NAMES[idx].to_bytes()
}

// Matches `word` (lowercase when `caseless`); on mismatch resets to `data_start` when
// `decl` is true or gives back the last byte otherwise.
fn match_word(var p &Parser, word &Bytes, caseless, decl Bool) Bool {
	for i in 0..word.length() {
		c := read_byte(p)

		if p.eof {
			if decl { p.data_end = p.raw_end }
			return false
		}

		b := c.to_uint8_wrapping()

		if (if caseless { ascii_lower(b) } else { b }) != word[i] {
			if decl { p.raw_end = p.data_start } else { p.raw_end -= 1 }

			return false
		}
	}

	return true
}

fn read_raw_end_tag(var p &Parser) Bool {
	word := p.raw_name.clone()
	if not match_word(p, word, true, false) { return false }

	c := read_byte(p)
	if p.eof { return false }

	if is_space(c) or c == 47 or c == 62 {
		p.raw_end -= 3 + p.raw_name.length()
		return true
	}

	p.raw_end -= 1
	return false
}

// Whether byte `c` closes a comment: `>` after `--`, or an empty comment such as
// `<!-->`.
fn comment_closes(c, dash_count Int, beginning Bool) Bool {
	return c == 62 and (dash_count >= 2 or beginning)
}

// Handles `--!` followed by a byte: returns -1 when the comment ended, else the new
// dash count.
fn comment_bang(var p &Parser) Int {
	c := read_byte(p)

	if p.eof {
		p.data_end = abrupt_comment_data_end(p)
		return -1
	}

	if c == 62 {
		p.data_end = p.raw_end - 4
		return -1
	}

	if c == 45 { return 1 }

	return 0
}

fn read_comment(var p &Parser) Void {
	p.data_start = p.raw_end

	var dash_count = 0
	var beginning = true

	while true {
		c := read_byte(p)

		if p.eof {
			p.data_end = abrupt_comment_data_end(p)
			break
		}

		if c == 45 {
			dash_count += 1
			continue
		}

		if comment_closes(c, dash_count, beginning) {
			p.data_end = p.raw_end - 3
			break
		}

		if c == 33 and dash_count >= 2 {
			dash_count = comment_bang(p)
			if dash_count < 0 { break }
		} else {
			dash_count = 0
		}

		beginning = false
	}

	if p.data_end < p.data_start {
		p.data_end = p.data_start
	}
}

// How many trailing bytes of an unterminated comment body (`-`, `--` or `--!`) are not
// data.
fn abrupt_trailer_len(p &Parser, body UInt) UInt {
	last := byte_at(p.src, p.raw_end - 1)
	prior := byte_at(p.src, p.raw_end - 2)
	before := byte_at(p.src, p.raw_end - 3)
	if body >= 3 and before == 45 and prior == 45 and last == 33 { return 3 }
	if body >= 2 and prior == 45 and last == 45 { return 2 }
	if body >= 1 and last == 45 { return 1 }

	return 0
}

fn abrupt_comment_data_end(p &Parser) UInt {
	length := p.raw_end - p.raw_start

	// A comment cut off by the end of input drops a trailing `-`, `--` or `--!`
	// from its data, as long as that trailing run lies after the four-byte `<!--`
	// opener.
	if length < 4 { return p.raw_end }

	return p.raw_end - abrupt_trailer_len(p, length - 4)
}

fn read_until_close_angle(var p &Parser) Void {
	p.data_start = p.raw_end

	idx := p.src.index_of_byte(b'>', p.raw_end)

	if idx == null {
		p.raw_end = p.size
		p.eof = true
		p.data_end = p.raw_end
		return
	}

	p.raw_end = (idx) + 1
	p.data_end = p.raw_end - 1
}

fn read_markup_declaration(var p &Parser) Int {
	p.data_start = p.raw_end

	first := read_byte(p)

	if p.eof {
		p.data_end = p.raw_end
		return T_COMMENT
	}

	second := read_byte(p)

	if p.eof {
		p.data_end = p.raw_end
		return T_COMMENT
	}

	if first == 45 and second == 45 {
		read_comment(p)
		return T_COMMENT
	}

	p.raw_end -= 2
	if read_doctype(p) { return T_DOCTYPE }

	if p.allow_cdata and read_cdata(p) {
		p.convert_nul = true
		return T_TEXT
	}

	read_until_close_angle(p)
	return T_COMMENT
}

fn read_doctype(var p &Parser) Bool {
	if not match_word(p, "doctype".view_bytes(), true, true) { return false }

	skip_white_space(p)

	if p.eof {
		p.data_start = p.raw_end
		p.data_end = p.raw_end
		return true
	}

	read_until_close_angle(p)
	return true
}

fn read_cdata(var p &Parser) Bool {
	if not match_word(p, "[CDATA[".view_bytes(), false, true) { return false }

	p.data_start = p.raw_end

	var brackets = 0

	while true {
		c := read_byte(p)

		if p.eof {
			p.data_end = p.raw_end
			return true
		}

		if c == 93 {
			brackets += 1
		} else if c == 62 {
			if brackets >= 2 {
				p.data_end = p.raw_end - 3
				return true
			}

			brackets = 0
		} else {
			brackets = 0
		}
	}
}

fn read_raw_or_rcdata(var p &Parser) Void {
	if p.raw_tag == RAW_SCRIPT {
		read_script(p)
		p.text_is_raw = true
		p.raw_tag = RAW_NONE
		return
	}

	while true {
		c := read_byte(p)
		if p.eof { break }
		if c != 60 { continue }

		c2 := read_byte(p)
		if p.eof { break }

		if c2 != 47 {
			p.raw_end -= 1
			continue
		}

		if read_raw_end_tag(p) or p.eof { break }
	}

	p.data_end = p.raw_end
	p.text_is_raw = p.raw_tag != RAW_TEXTAREA and p.raw_tag != RAW_TITLE
	p.raw_tag = RAW_NONE
}

// Marks that the script-data scan ended at end of input or at a raw end tag.
SC_STOP := -1

// Runs the script-data tokenizer states until an end tag or end of input.
fn read_script(var p &Parser) Void {
	var st = SC_DATA
	while st != SC_STOP {
		st = script_step(p, st)
	}
	p.data_end = p.raw_end
}

// Advances one script-data state and returns the next state, or SC_STOP.
fn script_step(var p &Parser, st Int) Int {
	if (
		st == SC_END_TAG_OPEN or st == SC_ESCAPED_END_TAG_OPEN
		or st == SC_DOUBLE_ESCAPE_START or st == SC_DOUBLE_ESCAPE_END
	) {
		return script_step_tag(p, st)
	}

	c := read_byte(p)
	if p.eof { return SC_STOP }

	return script_step_byte(p, st, c)
}

// Routes a byte-reading state to its family; the ids are grouped by family in
// html/consts.ms.
fn script_step_byte(var p &Parser, st, c Int) Int {
	if st <= SC_ESCAPE_START_DASH { return sc_byte_open(p, st, c) }
	if st <= SC_ESCAPED_LESS_THAN { return sc_byte_escaped(p, st, c) }

	return sc_byte_double(p, st, c)
}

// Steps the states that do not consume a byte themselves.
fn script_step_tag(var p &Parser, st Int) Int {
	if st == SC_DOUBLE_ESCAPE_START { return sc_double_escape_start(p) }

	if st == SC_DOUBLE_ESCAPE_END {
		if read_raw_end_tag(p) {
			p.raw_end += 9
			return SC_ESCAPED
		}

		if p.eof { return SC_STOP }

		return SC_DOUBLE_ESCAPED
	}

	if read_raw_end_tag(p) or p.eof { return SC_STOP }
	if st == SC_END_TAG_OPEN { return SC_DATA }

	return SC_ESCAPED
}

// Gives back the byte just read and returns the target state.
fn sc_unread(var p &Parser, target Int) Int {
	p.raw_end -= 1
	return target
}

// Steps the data, less-than and comment-start states.
fn sc_byte_open(var p &Parser, st, c Int) Int {
	if st == SC_DATA {
		if c == 60 { return SC_LESS_THAN }
		return SC_DATA
	}

	if st == SC_LESS_THAN {
		if c == 47 { return SC_END_TAG_OPEN }
		if c == 33 { return SC_ESCAPE_START }

		return sc_unread(p, SC_DATA)
	}

	if st == SC_ESCAPE_START {
		if c == 45 { return SC_ESCAPE_START_DASH }
		return sc_unread(p, SC_DATA)
	}

	if c == 45 { return SC_ESCAPED_DASH_DASH }

	return sc_unread(p, SC_DATA)
}

// Shared dash and less-than transitions of the escaped (`base=SC_ESCAPED`) and
// double-escaped (`base=SC_DOUBLE_ESCAPED`) 3-state families.
fn sc_dashes_family(st, base, c Int) Int? {
	if st < base or st > base + 2 { return null }
	if c == 45 { return if st == base { base + 1 } else { base + 2 } }
	if c == 60 { return base + 3 }
	if c == 62 and st == base + 2 { return SC_DATA }

	return base
}

// Steps the escaped states.
fn sc_byte_escaped(var p &Parser, st, c Int) Int {
	next := sc_dashes_family(st, SC_ESCAPED, c)
	if next != null { return next }
	if c == 47 { return SC_ESCAPED_END_TAG_OPEN }
	if is_ascii_letter(c) { return SC_DOUBLE_ESCAPE_START }

	return sc_unread(p, SC_ESCAPED)
}

// Steps the double-escaped states.
fn sc_byte_double(var p &Parser, st, c Int) Int {
	next := sc_dashes_family(st, SC_DOUBLE_ESCAPED, c)
	if next != null { return next }
	if c == 47 { return SC_DOUBLE_ESCAPE_END }

	return sc_unread(p, SC_DOUBLE_ESCAPED)
}

// Steps the double-escape-start state: the tag name must be "script" followed by a
// delimiter.
fn sc_double_escape_start(var p &Parser) Int {
	p.raw_end -= 1

	matched := match_word(p, "script".view_bytes(), true, false)
	if p.eof { return SC_STOP }
	if not matched { return SC_ESCAPED }

	c := read_byte(p)
	if p.eof { return SC_STOP }
	if is_space(c) or c == 47 or c == 62 { return SC_DOUBLE_ESCAPED }

	return sc_unread(p, SC_ESCAPED)
}
