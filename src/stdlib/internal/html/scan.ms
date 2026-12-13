import (
	Bytes from "@std/bytes.ms",

	Parser from "@std/internal/html/parser.ms",
	RAW_NONE, RAW_SCRIPT, RAW_TEXTAREA, RAW_TITLE, SC_DATA, SC_DOUBLE_ESCAPED,
	SC_DOUBLE_ESCAPED_DASH, SC_DOUBLE_ESCAPED_DASH_DASH, SC_DOUBLE_ESCAPED_LESS_THAN,
	SC_DOUBLE_ESCAPE_END, SC_DOUBLE_ESCAPE_START, SC_END_TAG_OPEN, SC_ESCAPED,
	SC_ESCAPED_DASH, SC_ESCAPED_DASH_DASH, SC_ESCAPED_END_TAG_OPEN,
	SC_ESCAPED_LESS_THAN, SC_ESCAPE_START, SC_ESCAPE_START_DASH, SC_LESS_THAN,
	T_COMMENT, T_DOCTYPE, T_TEXT, is_space from "@std/internal/html/text.ms",
	ascii_letter from "@std/internal/text/ascii.ms",
)

export fn read_byte(var p &Parser) Int {
	if p.raw_end >= p.size {
		p.eof = true
		return 0
	}

	x := p.src.get(p.raw_end).to_int()
	p.raw_end += 1
	return x
}

export fn skip_white_space(var p &Parser) Void {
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
export RAW_NAMES := [
	"", "iframe", "noembed", "noframes", "noscript", "plaintext", "script", "style",
	"textarea", "title", "xmp"
]

// Records the raw-text element `tag` and the end-tag name that closes it.
export fn set_raw_tag(var p &Parser, tag Int) Void {
	p.raw_tag = tag

	idx := tag.to_uint64() or 0

	if idx == 0 or idx >= RAW_NAMES.length() {
		p.raw_name = Bytes(values: [])
		return
	}

	p.raw_name = RAW_NAMES[idx].to_bytes()
}

export fn read_raw_end_tag(var p &Parser) Bool {
	length := p.raw_name.length()

	for i in 0..length {
		c := read_byte(p)
		if p.eof { return false }

		t := p.raw_name.get(i).to_int()

		if c != t and c != t - 32 {
			p.raw_end -= 1
			return false
		}
	}

	c := read_byte(p)
	if p.eof { return false }

	if is_space(c) or c == 47 or c == 62 {
		p.raw_end -= 3 + length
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
	last := byte_at(p, p.raw_end - 1)
	prior := byte_at(p, p.raw_end - 2)
	before := byte_at(p, p.raw_end - 3)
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

export fn byte_at(p &Parser, pos UInt) Int {
	if pos >= p.size { return -1 }
	return p.src.get(pos).to_int()
}

export fn read_until_close_angle(var p &Parser) Void {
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

export fn read_markup_declaration(var p &Parser) Int {
	p.data_start = p.raw_end

	var first = 0
	var second = 0
	first = read_byte(p)

	if p.eof {
		p.data_end = p.raw_end
		return T_COMMENT
	}

	second = read_byte(p)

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
	word := "DOCTYPE".view_bytes()

	for i in 0..word.length() {
		c := read_byte(p)

		if p.eof {
			p.data_end = p.raw_end
			return false
		}

		s := word.get(i).to_int()

		if c != s and c != s + 32 {
			p.raw_end = p.data_start
			return false
		}
	}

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
	word := "[CDATA[".view_bytes()

	for i in 0..word.length() {
		c := read_byte(p)

		if p.eof {
			p.data_end = p.raw_end
			return false
		}

		if c != word.get(i).to_int() {
			p.raw_end = p.data_start
			return false
		}
	}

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

export fn read_raw_or_rcdata(var p &Parser) Void {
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

// Shared dash and less-than transitions of the escaped and double-escaped states.
fn sc_dashes(c, on_dash, on_lt, plain Int, gt_ends Bool) Int {
	if c == 45 { return on_dash }
	if c == 60 { return on_lt }
	if c == 62 and gt_ends { return SC_DATA }

	return plain
}

// Steps the escaped states.
fn sc_byte_escaped(var p &Parser, st, c Int) Int {
	if st == SC_ESCAPED {
		return sc_dashes(c, SC_ESCAPED_DASH, SC_ESCAPED_LESS_THAN, SC_ESCAPED, false)
	}
	if st == SC_ESCAPED_DASH {
		return sc_dashes(
			c, SC_ESCAPED_DASH_DASH, SC_ESCAPED_LESS_THAN, SC_ESCAPED, false
		)
	}
	if st == SC_ESCAPED_DASH_DASH {
		return sc_dashes(
			c, SC_ESCAPED_DASH_DASH, SC_ESCAPED_LESS_THAN, SC_ESCAPED, true
		)
	}
	if c == 47 { return SC_ESCAPED_END_TAG_OPEN }
	if ascii_letter(c) { return SC_DOUBLE_ESCAPE_START }

	return sc_unread(p, SC_DATA)
}

// Steps the double-escaped states.
fn sc_byte_double(var p &Parser, st, c Int) Int {
	if st == SC_DOUBLE_ESCAPED {
		return sc_dashes(
			c, SC_DOUBLE_ESCAPED_DASH, SC_DOUBLE_ESCAPED_LESS_THAN, SC_DOUBLE_ESCAPED,
			false
		)
	}
	if st == SC_DOUBLE_ESCAPED_DASH {
		return sc_dashes(
			c, SC_DOUBLE_ESCAPED_DASH_DASH, SC_DOUBLE_ESCAPED_LESS_THAN,
			SC_DOUBLE_ESCAPED, false
		)
	}
	if st == SC_DOUBLE_ESCAPED_DASH_DASH {
		return sc_dashes(
			c, SC_DOUBLE_ESCAPED_DASH_DASH, SC_DOUBLE_ESCAPED_LESS_THAN,
			SC_DOUBLE_ESCAPED, true
		)
	}
	if c == 47 { return SC_DOUBLE_ESCAPE_END }

	return sc_unread(p, SC_DOUBLE_ESCAPED)
}

// Matches "script" case-insensitively; false means a mismatch (the byte is given back),
// eof stops the scan.
fn sc_match_script(var p &Parser) Bool {
	script := "script".view_bytes()

	for i in 0..script.length() {
		c := read_byte(p)
		if p.eof { return true }

		t := script.get(i).to_int()

		if c != t and c != t - 32 {
			p.raw_end -= 1
			return false
		}
	}

	return true
}

// Steps the double-escape-start state: the tag name must be "script" followed by a
// delimiter.
fn sc_double_escape_start(var p &Parser) Int {
	p.raw_end -= 1
	if not sc_match_script(p) { return SC_ESCAPED }
	if p.eof { return SC_STOP }

	c := read_byte(p)
	if p.eof { return SC_STOP }
	if is_space(c) or c == 47 or c == 62 { return SC_DOUBLE_ESCAPED }

	return sc_unread(p, SC_ESCAPED)
}
