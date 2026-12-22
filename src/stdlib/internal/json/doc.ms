// ms: allow_effect ffi

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	Ptr from "@std/c.ms",
	JsonValue from "@std/data/json.ms",
	is_digit from "@std/unicode.ms",

	msstd_sh_set_err from "@std/internal/abi/data.ms",
	MS_STATUS_INVALID_DATA, MS_STATUS_LIMIT_EXCEEDED,
	MS_STATUS_OK from "@std/internal/abi/status.ms",
	Scanner, number_scan, read_string, scan_number, skip_space, starts_with_bytes,
	unicode_valid from "@std/internal/json/lex.ms",
	JSON_DEPTH_CEILING from "@std/internal/json/shape.ms",
	byte_at, first_escape_candidate, hex4, hex_lower_char, is_line_separator,
	short_escape from "@std/internal/text/ascii.ms",
	utf8_width from "@std/internal/text/utf8.ms",
)

// Parses JSON text directly into `JsonValue` with an explicit frame stack, and reports
// syntax errors.

export type ParseResult {
	status Int
	value JsonValue = JsonValue.Null
}

type ParseFrame {
	arr Bool
	has_dup Bool = false
	items List[JsonValue] = []
	members Map[String, JsonValue] = Map[String, JsonValue]()
}

type ParseState {
	sc Scanner
	frames List[ParseFrame] = []
	keys List[String] = []
	root JsonValue = JsonValue.Null
}

// Returned by `scan_value` when it opened a non-empty container.
SCAN_OPENED := -1

fn frame_value(fr ParseFrame) JsonValue {
	if fr.arr { return JsonValue.ArrayValue(fr.items) }
	return JsonValue.ObjectValue(fr.members)
}

fn put_value(var ps &ParseState, val JsonValue) Void {
	n := ps.frames.length()

	if n == 0 {
		ps.root = val
		return
	}

	top := n - 1

	if ps.frames[top].arr {
		ps.frames[top].items.append(val)
		return
	}

	k := ps.keys.pop() or ""
	before := ps.frames[top].members.length()
	ps.frames[top].members.add_default(k, val)
	if ps.frames[top].members.length() == before {
		ps.frames[top].has_dup = true
	}
}

fn scan_member_key(text &String, raw &Bytes, var ps &ParseState) Int {
	skip_space(raw, ps.sc)
	if ps.sc.pos >= ps.sc.n or raw.get(ps.sc.pos) != b'"' {
		return MS_STATUS_INVALID_DATA
	}

	r := read_string(text, raw, ps.sc)
	if r == null { return MS_STATUS_INVALID_DATA }

	skip_space(raw, ps.sc)
	if ps.sc.pos >= ps.sc.n or raw.get(ps.sc.pos) != b':' {
		return MS_STATUS_INVALID_DATA
	}

	ps.sc.pos += 1
	ps.keys.append(r)
	return MS_STATUS_OK
}

// Opens the container whose opening byte `c` is at `ps.sc.pos`. An empty container is
// closed at once; otherwise `SCAN_OPENED` says its members follow.
fn scan_open(text &String, raw &Bytes, var ps &ParseState, c Int) Int {
	if ps.frames.length() + 1 > ps.sc.max_depth {
		ps.sc.limit_hit = true
		return MS_STATUS_LIMIT_EXCEEDED
	}

	ps.sc.pos += 1
	skip_space(raw, ps.sc)

	arr := c == 91
	closer := if arr { 93 } else { 125 }

	if byte_at(raw, ps.sc.pos) == closer {
		ps.sc.pos += 1
		put_value(
			ps,
			if arr {
				JsonValue.ArrayValue([])
			} else {
				JsonValue.ObjectValue(Map[String, JsonValue]())
			}
		)
		return MS_STATUS_OK
	}

	ps.frames.append(ParseFrame(arr: arr))

	if not arr {
		kst := scan_member_key(text, raw, ps)
		if kst != MS_STATUS_OK { return kst }
	}

	return SCAN_OPENED
}

fn scan_literal(raw &Bytes, var ps &ParseState, c Int) Int {
	lit := if c == 110 { "null" } else if c == 116 { "true" } else { "false" }
	if not starts_with_bytes(raw, ps.sc.n, ps.sc.pos, lit) {
		return MS_STATUS_INVALID_DATA
	}

	ps.sc.pos += lit.length()

	val := if c == 110 { JsonValue.Null } else { JsonValue.BoolValue(c == 116) }
	put_value(ps, val)
	return MS_STATUS_OK
}

fn scan_scalar(text &String, raw &Bytes, var ps &ParseState, c Int) Int {
	if c == 34 {
		rs := read_string(text, raw, ps.sc)
		if rs == null { return MS_STATUS_INVALID_DATA }

		put_value(ps, JsonValue.StringValue(rs))
		return MS_STATUS_OK
	}

	if c != 45 and not is_digit(c) { return MS_STATUS_INVALID_DATA }

	s := ps.sc.pos
	if not scan_number(raw, ps.sc) { return MS_STATUS_INVALID_DATA }

	put_value(ps, JsonValue.NumberValue(text.slice(s, ps.sc.pos)))
	return MS_STATUS_OK
}

fn scan_value(text &String, raw &Bytes, var ps &ParseState) Int {
	c := raw.get(ps.sc.pos).to_int()
	if c == 91 or c == 123 { return scan_open(text, raw, ps, c) }
	if c == 110 or c == 116 or c == 102 { return scan_literal(raw, ps, c) }

	return scan_scalar(text, raw, ps, c)
}

fn close_top_frame(var ps &ParseState) Int {
	fr := ps.frames.pop()
	if fr == null { return MS_STATUS_INVALID_DATA }

	if fr.has_dup {
		ps.sc.duplicate = true
		return MS_STATUS_INVALID_DATA
	}

	put_value(ps, frame_value(fr))
	return MS_STATUS_OK
}

// Consumes `,` and `]`/`}` separators after a completed value until the next value
// starts or the outermost container closes.
fn scan_separators(text &String, raw &Bytes, var ps &ParseState) Int {
	while not ps.frames.is_empty() {
		arr := ps.frames[ps.frames.length() - 1].arr
		skip_space(raw, ps.sc)
		if ps.sc.pos >= ps.sc.n { return MS_STATUS_INVALID_DATA }

		sep := raw.get(ps.sc.pos).to_int()
		ps.sc.pos += 1

		if sep == (if arr { 93 } else { 125 }) {
			cst := close_top_frame(ps)
			if cst != MS_STATUS_OK { return cst }

			continue
		}

		if sep != 44 { return MS_STATUS_INVALID_DATA }
		if arr { return MS_STATUS_OK }

		return scan_member_key(text, raw, ps)
	}

	return MS_STATUS_OK
}

fn scan_doc(text &String, raw &Bytes, var ps &ParseState) Int {
	while true {
		ps.sc.count += 1

		if ps.sc.count > ps.sc.max_values {
			ps.sc.limit_hit = true
			return MS_STATUS_LIMIT_EXCEEDED
		}

		skip_space(raw, ps.sc)
		if ps.sc.pos >= ps.sc.n { return MS_STATUS_INVALID_DATA }

		var st = scan_value(text, raw, ps)
		if st == SCAN_OPENED { continue }

		if st == MS_STATUS_OK { st = scan_separators(text, raw, ps) }
		if st != MS_STATUS_OK { return st }
		if ps.frames.is_empty() { return MS_STATUS_OK }
	}
}

fn is_continuation(raw &Bytes, i UInt) Bool {
	return (raw.get(i) & 0xC0) == 0x80
}

// A 1-based line and column (counted in characters) for byte offset `at`.
fn line_column(raw &Bytes, at UInt) String {
	var nl UInt = 0
	var ls UInt = 0

	for i in 0..at {
		if raw.get(i) == b'\n' {
			nl += 1
			ls = i + 1
		}
	}

	var col UInt = 1
	for j in ls..at {
		if not is_continuation(raw, j) { col += 1 }
	}
	return f"line {nl + 1}, column {col}"
}

// `stop_at` clamped to the input, moved back to the start of the character it is inside.
fn char_start(raw &Bytes, stop_at UInt) UInt {
	n := raw.length()
	var at = stop_at.min(n)
	while at > 0 and at < n and is_continuation(raw, at) {
		at -= 1
	}
	return at
}

fn json_explain(text &String, raw &Bytes, stop_at UInt, duplicate Bool) String {
	n := raw.length()
	at := char_start(raw, stop_at)
	pos := line_column(raw, at)
	if duplicate { return f"{pos}: duplicate object key" }
	if at == n { return f"{pos}: unexpected end of input" }

	cp := text.scalar_at(at)
	if cp < 0x20 or (cp >= 0x7F and cp <= 0x9F) {
		return f"{pos}: unexpected character U+{hex4(cp, true)}"
	}

	ch := text.slice(at, at + utf8_width(cp))
	return f"{pos}: unexpected character `{ch}`"
}

fn take_root(ps ParseState) JsonValue {
	return ps.root
}

export fn parse_json_value(
	text &String,
	max_depth,
	max_values UInt,
	// ms: allow MSL143 the error cell belongs to the decoded value of the caller's own type
	err Ptr[Void]?
) ParseResult {
	raw := text.view_bytes()
	var ps = ParseState(
		sc: Scanner(
			n: raw.length(), max_depth: max_depth, max_values: max_values
		)
	)
	var st = scan_doc(text, raw, ps)

	if st == MS_STATUS_OK {
		skip_space(raw, ps.sc)
		if ps.sc.pos != ps.sc.n { st = MS_STATUS_INVALID_DATA }
	}

	if st == MS_STATUS_OK {
		return ParseResult(status: MS_STATUS_OK, value: take_root(ps))
	}

	limited := ps.sc.limit_hit or st == MS_STATUS_LIMIT_EXCEEDED
	if limited and unicode_valid(raw, ps.sc.n) {
		return ParseResult(status: MS_STATUS_LIMIT_EXCEEDED)
	}

	if err != null {
		msstd_sh_set_err(err, json_explain(text, raw, ps.sc.pos, ps.sc.duplicate))
	}
	return ParseResult(status: MS_STATUS_INVALID_DATA)
}

SPACES := "                                                                "

type JsonLevel {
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

fn w_reserve(var w &JsonWriter, need UInt) Bool {
	if w.status != MS_STATUS_OK { return false }

	if need > w.limit - w.out.length() {
		w_fail(w, MS_STATUS_LIMIT_EXCEEDED)
		return false
	}

	return true
}

fn w_put_bytes(var w &JsonWriter, data &Bytes) Void {
	n := data.length()
	if not w_reserve(w, n) { return }

	if n > 0 { w.out.append_bytes(data) }
}

export fn w_put(var w &JsonWriter, text &String) Void {
	w_put_bytes(w, text.view_bytes())
}

fn w_byte(var w &JsonWriter, b Int) Void {
	if w_reserve(w, 1) { w.out.append(b.to_uint8_wrapping()) }
}

fn w_newline(var w &JsonWriter, level UInt) Void {
	if w.width == 0 or w.status != MS_STATUS_OK { return }

	w_byte(w, 10)

	var spaces = w.width * level
	if not w_reserve(w, spaces) { return }

	sp := SPACES.view_bytes()

	while spaces > 0 {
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

	if top.count > 0 and w.width > 0 {
		w_newline(w, w.base_depth + w.levels.length())
	}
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
	if w.width > 0 { w_newline(w, w.base_depth + n) }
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
		i = first_escape_candidate(raw, n, i, html_safe)
		if i >= n or is_special_byte(raw, n, i, html_safe) { return i }

		i += 1
	}

	return n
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

	if c == 0xE2 {
		w_put(w, "\\u202")
		w_byte(w, hex_lower_char(raw.get(at + 2).to_int() & 15).to_int())
		return at + 3
	}

	w_put(w, "\\u00")
	w_byte(w, hex_lower_char((c >>> 4) & 15).to_int())
	w_byte(w, hex_lower_char(c & 15).to_int())
	return at + 1
}

// A string with nothing to escape is copied whole.
fn w_quote_plain(var w &JsonWriter, raw &Bytes, with_colon Bool) Void {
	n := raw.length()
	pad UInt := if with_colon { 3 } else { 2 }
	if not w_reserve(w, n + pad) { return }

	w.out.append(b'"')
	if n > 0 { w.out.append_bytes(raw) }
	w.out.append(b'"')
	if with_colon { w.out.append(b':') }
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

fn valid_json_number(text &String) Bool {
	raw := text.view_bytes()
	scan := number_scan(raw, raw.length(), 0)
	return scan.ok and scan.end == raw.length()
}

export fn w_number_text(var w &JsonWriter, s &String) Void {
	if not valid_json_number(s) {
		w_fail(w, MS_STATUS_INVALID_DATA)
		return
	}

	w_put(w, s)
}

fn w_json_array(var w &JsonWriter, items &List[JsonValue], depth UInt) Bool {
	if depth >= 64 { return false }

	w_byte(w, 91)

	var first = true

	for item in items {
		if not first { w_byte(w, 44) }
		first = false
		if not w_json_value(w, item, depth + 1) { return false }
		if w.status != MS_STATUS_OK { return true }
	}

	w_byte(w, 93)
	return true
}

fn w_json_object(var w &JsonWriter, members &Map[String, JsonValue], depth UInt) Bool {
	if depth >= 64 { return false }

	w_byte(w, 123)

	var first = true

	for entry in members {
		if not first { w_byte(w, 44) }
		first = false
		w_quoted(w, entry.key, true)
		if not w_json_value(w, entry.value, depth + 1) { return false }
		if w.status != MS_STATUS_OK { return true }
	}

	w_byte(w, 125)
	return true
}

// Writes a compact (`w.width == 0`) `JsonValue` directly without shape-table frame
// dispatch. Returns false only if nesting exceeds the recursion cap so the caller can
// fall back to the iterative frame stack.
export fn w_json_value(var w &JsonWriter, val &JsonValue, depth UInt) Bool {
	if w.status != MS_STATUS_OK { return true }

	match val {
		Null => w_put(w, "null")
		BoolValue(b) => w_put(w, if b { "true" } else { "false" })
		NumberValue(t) => w_number_text(w, t)
		StringValue(s) => w_quoted(w, s, false)
		ArrayValue(items) => return w_json_array(w, items, depth)
		ObjectValue(members) => return w_json_object(w, members, depth)
	}

	return true
}
