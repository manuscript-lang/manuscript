import (
	A_IFRAME,
	A_NOEMBED,
	A_NOFRAMES,
	A_NOSCRIPT,
	A_PLAINTEXT,
	A_SCRIPT,
	A_STYLE,
	A_TEXTAREA,
	A_TITLE,
	A_XMP,
	atom_of_range from "@std/internal/html_atoms.ms",
	RAW_NONE, T_ERROR, T_SELF_CLOSING, T_START from "@std/internal/html_consts.ms",
	Parser from "@std/internal/html_parser.ms",
	byte_at, read_byte, set_raw_tag, skip_white_space from "@std/internal/html_scan.ms",
	is_space from "@std/internal/html_text.ms",
)

// The atom of each raw-text element, indexed by `RAW_*` id.
RAW_ATOMS := [
	0, A_IFRAME, A_NOEMBED, A_NOFRAMES, A_NOSCRIPT, A_PLAINTEXT, A_SCRIPT, A_STYLE,
	A_TEXTAREA, A_TITLE, A_XMP
]

// The raw-text element with the tag name's atom, or `RAW_NONE`.
export fn raw_text_tag(atom Int) Int {
	if atom == 0 { return RAW_NONE }

	for id in 1..RAW_ATOMS.length() {
		if RAW_ATOMS[id] == atom { return id.to_int() or RAW_NONE }
	}
	return RAW_NONE
}

export fn read_start_tag(var p &Parser) Int {
	read_tag(p, true)
	if p.eof { return T_ERROR }

	p.tag_atom = atom_of_range(p.src, p.data_start, p.data_end)

	raw := raw_text_tag(p.tag_atom)
	if raw != RAW_NONE { set_raw_tag(p, raw) }

	n := p.attr_n
	if byte_at(p, p.raw_end - 2) == 47 {
		if n == 0 or p.raw_end - 2 != p.attr_ve[n - 1] - 1 {
			return T_SELF_CLOSING
		}
	}
	return T_START
}

// Records the pending attribute spans as the next attribute of the tag.
export fn push_attr(var p &Parser) Void {
	n := p.attr_n

	if n < p.attr_ks.length() {
		p.attr_ks[n] = p.pk_s
		p.attr_ke[n] = p.pk_e
		p.attr_vs[n] = p.pv_s
		p.attr_ve[n] = p.pv_e
	} else {
		p.attr_ks.append(p.pk_s)
		p.attr_ke.append(p.pk_e)
		p.attr_vs.append(p.pv_s)
		p.attr_ve.append(p.pv_e)
	}

	p.attr_n = n + 1
}

export fn read_tag(var p &Parser, save_attr Bool) Void {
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

export fn read_tag_name(var p &Parser) Void {
	p.data_start = p.raw_end - 1

	while true {
		c := read_byte(p)

		if p.eof {
			p.data_end = p.raw_end
			return
		}

		if is_space(c) {
			p.data_end = p.raw_end - 1
			return
		}

		if c == 47 or c == 62 {
			p.raw_end -= 1
			p.data_end = p.raw_end
			return
		}
	}
}

export fn read_tag_attr_key(var p &Parser) Void {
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

// Reads an unquoted attribute value; its first byte is already consumed.
fn read_unquoted_attr_val(var p &Parser) Void {
	p.pv_s = p.raw_end - 1

	while true {
		d := read_byte(p)

		if p.eof {
			p.pv_e = p.raw_end
			return
		}

		if is_space(d) {
			p.pv_e = p.raw_end - 1
			return
		}

		if d == 62 {
			p.raw_end -= 1
			p.pv_e = p.raw_end
			return
		}
	}
}

export fn read_tag_attr_val(var p &Parser) Void {
	p.pv_s = p.raw_end
	p.pv_e = p.raw_end
	if not attr_has_value(p) { return }

	quote := read_byte(p)
	if p.eof { return }

	if quote == 62 {
		p.raw_end -= 1
	} else if quote == 39 {
		read_quoted_attr_val(p, 39)
	} else if quote == 34 {
		read_quoted_attr_val(p, 34)
	} else {
		read_unquoted_attr_val(p)
	}
}
