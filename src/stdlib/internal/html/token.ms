import (
	atom_of_range from "@std/internal/html/atoms.ms",
	RAW_NONE,
	RAW_PLAINTEXT,
	T_COMMENT,
	T_DOCTYPE,
	T_END,
	T_ERROR,
	T_START,
	T_TEXT from "@std/internal/html/consts.ms",
	decode_references from "@std/internal/html/entities.ms",
	Attr, Parser from "@std/internal/html/parser.ms",
	read_byte,
	read_markup_declaration,
	read_until_close_angle from "@std/internal/html/scan.ms",
	read_raw_or_rcdata from "@std/internal/html/script.ms",
	read_start_tag, read_tag from "@std/internal/html/tag.ms",
	convert_newlines, lowered_text from "@std/internal/html/text.ms",
	ascii_letter from "@std/internal/text/ascii.ms",
)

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
	if ascii_letter(c) { return T_START }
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

	if ascii_letter(d) {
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
export fn token_text(var p &Parser) String {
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
