// The JSON text sink: a bounded byte builder with indentation, nesting levels and
// string escaping, shared by the shape-driven encoder in json/write.ms.

import Bytes, BytesBuilder from "@std/bytes.ms"

export MS_STATUS_OK := 0
export MS_STATUS_INVALID_INPUT := 1
export MS_STATUS_LIMIT_EXCEEDED := 3
export MS_STATUS_INVALID_DATA := 4
export JSON_DEPTH_CEILING UInt := 100000
export STRING_MAX_LENGTH UInt := 2147483647
HEX_DIGITS := "0123456789abcdef"
// Marks a missing position; compared only with `==` and `!=`.
NO_POS UInt := 18446744073709551615
SPACES := "                                                                "

export type JsonLevel {
	count, undo_length, undo_count UInt
}

export type JsonWriter {
	out BytesBuilder
	levels List[JsonLevel]
	limit, width, base_depth UInt
	status Int
	html_safe, lost Bool
}

export fn w_fail(var w &JsonWriter, code Int) Void {
	if w.status == MS_STATUS_OK { w.status = code }
}

export fn w_put_bytes(var w &JsonWriter, data &Bytes) Void {
	if w.status != MS_STATUS_OK { return }

	n := data.length()

	if n > w.limit - w.out.length() {
		w_fail(w, MS_STATUS_LIMIT_EXCEEDED)
		return
	}

	if n > 0 { w.out.append_bytes(data) }
}

export fn w_put(var w &JsonWriter, text &String) Void {
	w_put_bytes(w, text.view_bytes())
}

export fn w_byte(var w &JsonWriter, b Int) Void {
	if w.status != MS_STATUS_OK { return }

	if 1 > w.limit - w.out.length() {
		w_fail(w, MS_STATUS_LIMIT_EXCEEDED)
		return
	}

	w.out.append(b.to_uint8() or 0)
}

export fn w_newline(var w &JsonWriter, level UInt) Void {
	if w.width == 0 or w.status != MS_STATUS_OK { return }

	w_byte(w, 10)
	if w.status != MS_STATUS_OK { return }

	var spaces = w.width * level

	if spaces > w.limit - w.out.length() {
		w_fail(w, MS_STATUS_LIMIT_EXCEEDED)
		return
	}

	sp := SPACES.view_bytes()

	while spaces > 0 and w.status == MS_STATUS_OK {
		chunk := spaces.min(64)
		w.out.append_bytes(sp.view(0, chunk))
		spaces -= chunk
	}
}

export fn w_open(var w &JsonWriter, opener Int) Void {
	if w.status != MS_STATUS_OK { return }

	if w.base_depth + w.levels.length() >= JSON_DEPTH_CEILING {
		w_fail(w, MS_STATUS_INVALID_DATA)
		return
	}

	w_byte(w, opener)
	w.levels.append(JsonLevel(count: 0, undo_length: 0, undo_count: 0))
}

export fn w_close(var w &JsonWriter, closer Int) Void {
	if w.status != MS_STATUS_OK { return }

	top := w.levels.pop()

	if top == null {
		w_fail(w, MS_STATUS_INVALID_DATA)
		return
	}

	if top.count > 0 { w_newline(w, w.base_depth + w.levels.length()) }
	w_byte(w, closer)
}

export fn w_separate(var w &JsonWriter) Void {
	n := w.levels.length()
	if w.status != MS_STATUS_OK or n == 0 { return }

	top := w.levels[n - 1]
	prev := top.count
	w.levels[n - 1] = JsonLevel(
		count: prev + 1, undo_length: w.out.length(), undo_count: prev
	)
	if prev > 0 { w_byte(w, 44) }
	w_newline(w, w.base_depth + n)
}

export fn w_undo(var w &JsonWriter) Void {
	n := w.levels.length()
	if w.status != MS_STATUS_OK or n == 0 { return }

	top := w.levels[n - 1]

	if top.undo_length < w.out.length() {
		kept := w.out.view(0, top.undo_length).clone()
		w.out.clear()
		w.out.append_bytes(kept)
	}

	w.levels[n - 1] = JsonLevel(
		count: top.undo_count, undo_length: top.undo_length, undo_count: top.undo_count
	)
}

fn is_line_separator(raw &Bytes, n, i UInt) Bool {
	if raw.get(i).to_int() != 0xE2 or i + 2 >= n { return false }
	if raw.get(i + 1).to_int() != 0x80 { return false }

	b2 := raw.get(i + 2).to_int()
	return b2 == 0xA8 or b2 == 0xA9
}

fn is_html_special(raw &Bytes, n, i UInt, c Int) Bool {
	if c == 60 or c == 62 or c == 38 { return true }
	return is_line_separator(raw, n, i)
}

fn is_special_byte(raw &Bytes, n, i UInt, html_safe Bool) Bool {
	c := raw.get(i).to_int()
	if c < 32 or c == 34 or c == 92 { return true }
	if not html_safe { return false }

	return is_html_special(raw, n, i, c)
}

fn find_special(raw &Bytes, n, start UInt, html_safe Bool) UInt {
	var i = start

	while i < n {
		if is_special_byte(raw, n, i, html_safe) { return i }

		i += 1
	}

	return n
}

// The two-character escape of a control or quote byte, or "" when it has none.
fn short_escape(c Int) String {
	return match c {
		34 => "\\\""
		92 => "\\\\"
		8 => "\\b"
		12 => "\\f"
		10 => "\\n"
		13 => "\\r"
		9 => "\\t"
		_ => ""
	}
}

// Writes the escape for the special byte at `at` and returns where the next plain run
// starts.
fn w_escape(var w &JsonWriter, raw &Bytes, at UInt) UInt {
	c := raw.get(at).to_int()
	short := short_escape(c)

	if not short.is_empty() {
		w_put(w, short)
		return at + 1
	}

	hex := HEX_DIGITS.view_bytes()

	if c == 0xE2 {
		w_put(w, "\\u202")
		w_byte(w, hex.get(raw.get(at + 2).to_uint64() & 15).to_int())
		return at + 3
	}

	w_put(w, "\\u00")
	w_byte(w, hex.get(((c >>> 4) & 15).to_uint64() or 0).to_int())
	w_byte(w, hex.get((c & 15).to_uint64() or 0).to_int())
	return at + 1
}

// A string with nothing to escape is copied whole.
fn w_quote_plain(var w &JsonWriter, raw &Bytes, with_colon Bool) Void {
	if w.status != MS_STATUS_OK { return }

	n := raw.length()
	var total = n + 2
	if with_colon { total += 1 }

	if total > w.limit - w.out.length() {
		w_fail(w, MS_STATUS_LIMIT_EXCEEDED)
		return
	}

	w.out.append(34)
	if n > 0 { w.out.append_bytes(raw) }
	w.out.append(34)
	if with_colon { w.out.append(58) }
}

fn w_quote_escaped(var w &JsonWriter, raw &Bytes, first UInt, with_colon Bool) Void {
	n := raw.length()
	w_byte(w, 34)

	var run UInt = 0
	var at = first

	while at < n and w.status == MS_STATUS_OK {
		if at > run { w_put_bytes(w, raw.view(run, at)) }
		run = w_escape(w, raw, at)
		at = find_special(raw, n, run, w.html_safe)
	}

	if run < n { w_put_bytes(w, raw.view(run, n)) }
	w_byte(w, 34)
	if with_colon { w_byte(w, 58) }
}

export fn w_quoted(var w &JsonWriter, text &String, with_colon Bool) Void {
	raw := text.view_bytes()
	first := find_special(raw, raw.length(), 0, w.html_safe)

	if first == raw.length() {
		w_quote_plain(w, raw, with_colon)
		return
	}

	w_quote_escaped(w, raw, first, with_colon)
}

export fn w_key(var w &JsonWriter, key &String) Void {
	if w.status != MS_STATUS_OK { return }

	w_separate(w)
	w_quoted(w, key, true)
	if w.width > 0 { w_byte(w, 32) }
}

// The end of the run of ASCII digits starting at `i`.
fn digits_end(raw &Bytes, n, i UInt) UInt {
	var j = i
	while j < n and raw.get(j).to_int() >= 48 and raw.get(j).to_int() <= 57 {
		j += 1
	}
	return j
}

// The end of the integer part, or `NO_POS` when there is none.
fn number_int_end(raw &Bytes, n, i UInt) UInt {
	if i >= n { return NO_POS }
	if raw.get(i).to_int() == 48 { return i + 1 }

	end := digits_end(raw, n, i)
	return if end == i { NO_POS } else { end }
}

// The end of the optional `.digits` part, or `NO_POS` when the dot has no digits.
fn number_frac_end(raw &Bytes, n, i UInt) UInt {
	if i >= n or raw.get(i).to_int() != 46 { return i }

	end := digits_end(raw, n, i + 1)
	return if end == i + 1 { NO_POS } else { end }
}

// The end of the optional exponent, or `NO_POS` when it has no digits.
fn number_exp_end(raw &Bytes, n, i UInt) UInt {
	if i >= n { return i }

	e := raw.get(i).to_int()
	if e != 101 and e != 69 { return i }

	var start = i + 1

	if start < n {
		sign := raw.get(start).to_int()
		if sign == 43 or sign == 45 { start += 1 }
	}

	end := digits_end(raw, n, start)
	return if end == start { NO_POS } else { end }
}

fn valid_json_number(text &String) Bool {
	raw := text.view_bytes()
	n := raw.length()
	var i UInt = 0
	if n > 0 and raw.get(0).to_int() == 45 { i = 1 }
	i = number_int_end(raw, n, i)
	if i == NO_POS { return false }

	i = number_frac_end(raw, n, i)
	if i == NO_POS { return false }

	i = number_exp_end(raw, n, i)
	return i == n
}

export fn w_number_text(var w &JsonWriter, s &String) Void {
	if not valid_json_number(s) {
		w_fail(w, MS_STATUS_INVALID_DATA)
		return
	}

	w_put(w, s)
}
