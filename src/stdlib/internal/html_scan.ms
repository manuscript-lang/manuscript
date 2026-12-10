import (
	Bytes from "@std/bytes.ms",

	T_COMMENT, T_DOCTYPE, T_TEXT from "@std/internal/html_consts.ms",
	Parser from "@std/internal/html_parser.ms",
	is_space from "@std/internal/html_text.ms",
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

export fn read_comment(var p &Parser) Void {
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

export fn abrupt_comment_data_end(p &Parser) UInt {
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

	idx := p.src.index_of_byte(62, p.raw_end)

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

export fn read_doctype(var p &Parser) Bool {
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

export fn read_cdata(var p &Parser) Bool {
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
