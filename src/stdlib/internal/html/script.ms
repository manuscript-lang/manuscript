import (
	RAW_NONE,
	RAW_SCRIPT,
	RAW_TEXTAREA,
	RAW_TITLE,
	SC_DATA,
	SC_DOUBLE_ESCAPED,
	SC_DOUBLE_ESCAPED_DASH,
	SC_DOUBLE_ESCAPED_DASH_DASH,
	SC_DOUBLE_ESCAPED_LESS_THAN,
	SC_DOUBLE_ESCAPE_END,
	SC_DOUBLE_ESCAPE_START,
	SC_END_TAG_OPEN,
	SC_ESCAPED,
	SC_ESCAPED_DASH,
	SC_ESCAPED_DASH_DASH,
	SC_ESCAPED_END_TAG_OPEN,
	SC_ESCAPED_LESS_THAN,
	SC_ESCAPE_START,
	SC_ESCAPE_START_DASH,
	SC_LESS_THAN from "@std/internal/html/consts.ms",
	Parser from "@std/internal/html/parser.ms",
	read_byte, read_raw_end_tag from "@std/internal/html/scan.ms",
	is_space from "@std/internal/html/text.ms",
	ascii_letter from "@std/internal/text/ascii.ms",
)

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
export fn read_script(var p &Parser) Void {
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
