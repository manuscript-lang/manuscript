// ms: allow_effect ffi

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	Ptr from "@std/c.ms",

	msstd_sh_set_err from "@std/internal/abi/data.ms",
	MS_STATUS_INVALID_DATA, MS_STATUS_LIMIT_EXCEEDED,
	MS_STATUS_OK from "@std/internal/abi/status.ms",
	Scanner, number_scan, read_string, scan_number, skip_space, starts_with_bytes,
	unicode_valid from "@std/internal/json/lex.ms",
	JSON_DEPTH_CEILING, KIND_ARRAY, KIND_BOOL, KIND_NULL, KIND_NUMBER, KIND_OBJECT,
	KIND_STRING from "@std/internal/json/shape.ms",
	ascii_digit, first_escape_candidate, hex4,
	hex_lower_char from "@std/internal/text/ascii.ms",
	utf8_width from "@std/internal/text/utf8.ms",
)

// Parses JSON text into a flat node table (`JsonDoc`) and reports syntax errors.

export type JsonNode {
	kind Int
	first, count UInt
	text String
}

type JsonMember {
	key String
	val UInt
}

type JsonFrame {
	arr Bool
	start UInt
}

// Why a value did not fit what the program asked for.
export enum Why {
	Type(name String)
	Kind(expected String)
	Missing(field String)
	Unknown
	Variant
}

// The first node that did not fit, and why.
export type Mismatch {
	node UInt
	why Why
}

export type JsonDoc {
	nodes List[JsonNode]
	items List[UInt]
	members List[JsonMember]
	pending List[UInt]
	open_m List[JsonMember]
	frames List[JsonFrame]
	root UInt
	mismatch Mismatch?
}

// Returned by `scan_value` when it opened a non-empty container.
SCAN_OPENED := -1

export fn empty_doc() JsonDoc {
	return JsonDoc(
		nodes: [], items: [], members: [], pending: [], open_m: [], frames: [], root: 0
	)
}

fn doc_add(var d &JsonDoc, node JsonNode) Int {
	if d.nodes.length() >= 2147483647 { return MS_STATUS_LIMIT_EXCEEDED }

	id := d.nodes.length()
	d.nodes.append(node)

	fn_len := d.frames.length()

	if fn_len == 0 {
		d.root = id
		return MS_STATUS_OK
	}

	if d.frames[fn_len - 1].arr {
		d.pending.append(id)
		return MS_STATUS_OK
	}

	prev := d.open_m.pop()
	if prev != null {
		d.open_m.append(JsonMember(key: prev.key, val: id))
	}
	return MS_STATUS_OK
}

fn dup_keys_small(d &JsonDoc, start, cnt UInt) Bool {
	var i UInt = 1

	while i < cnt {
		var j UInt = 0

		while j < i {
			if d.open_m[start + i].key == d.open_m[start + j].key { return true }

			j += 1
		}

		i += 1
	}

	return false
}

fn dup_keys_set(d &JsonDoc, start, cnt UInt) Bool {
	var seen = Set[String]()
	var i UInt = 0

	while i < cnt {
		k := d.open_m[start + i].key
		if seen.contains(k) { return true }

		seen.add(k.clone())
		i += 1
	}

	return false
}

fn has_dup_keys(d &JsonDoc, start, cnt UInt) Bool {
	if cnt <= 8 { return dup_keys_small(d, start, cnt) }
	return dup_keys_set(d, start, cnt)
}

fn doc_open(var d &JsonDoc, arr Bool) Void {
	st := if arr { d.pending.length() } else { d.open_m.length() }
	d.frames.append(JsonFrame(arr: arr, start: st))
}

fn close_array(var d &JsonDoc, fr &JsonFrame) Int {
	n := d.pending.length() - fr.start
	first := d.items.length()
	var i UInt = 0

	while i < n {
		d.items.append(d.pending[fr.start + i])
		i += 1
	}

	d.pending.truncate(fr.start)
	return doc_add(d, JsonNode(kind: KIND_ARRAY, first: first, count: n, text: ""))
}

fn close_object(var d &JsonDoc, fr &JsonFrame) Int {
	n := d.open_m.length() - fr.start
	if has_dup_keys(d, fr.start, n) { return MS_STATUS_INVALID_DATA }

	first := d.members.length()
	drained := d.open_m.drain(fr.start, d.open_m.length())
	d.members.append_all(drained)
	return doc_add(d, JsonNode(kind: KIND_OBJECT, first: first, count: n, text: ""))
}

fn doc_close(var d &JsonDoc, arr Bool) Int {
	fr := d.frames.pop()
	if fr == null { return MS_STATUS_INVALID_DATA }
	if arr { return close_array(d, fr) }

	return close_object(d, fr)
}

fn byte_at(raw &Bytes, sc &Scanner) Int {
	if sc.pos >= sc.n { return -1 }
	return raw.get(sc.pos).to_int()
}

fn scan_member_key(text &String, raw &Bytes, var sc &Scanner, var d &JsonDoc) Int {
	skip_space(raw, sc)
	if sc.pos >= sc.n or raw.get(sc.pos) != b'"' {
		return MS_STATUS_INVALID_DATA
	}

	r := read_string(text, raw, sc)
	if r == null { return MS_STATUS_INVALID_DATA }

	skip_space(raw, sc)
	if sc.pos >= sc.n or raw.get(sc.pos) != b':' {
		return MS_STATUS_INVALID_DATA
	}

	sc.pos += 1
	d.open_m.append(JsonMember(key: r, val: 0))
	return MS_STATUS_OK
}

// Opens the container whose opening byte `c` is at `sc.pos`. An empty container is
// closed at once; otherwise `SCAN_OPENED` says its members follow.
fn scan_open(text &String, raw &Bytes, var sc &Scanner, var d &JsonDoc, c Int) Int {
	if sc.open.length() + 1 > sc.max_depth {
		sc.limit_hit = true
		return MS_STATUS_LIMIT_EXCEEDED
	}

	sc.pos += 1
	skip_space(raw, sc)

	arr := c == 91
	doc_open(d, arr)

	closer := if arr { 93 } else { 125 }

	if byte_at(raw, sc) == closer {
		sc.pos += 1
		return doc_close(d, arr)
	}

	if not arr {
		kst := scan_member_key(text, raw, sc, d)
		if kst != MS_STATUS_OK { return kst }
	}

	sc.open.append(c)
	return SCAN_OPENED
}

fn scan_literal(raw &Bytes, var sc &Scanner, var d &JsonDoc, c Int) Int {
	lit := if c == 110 { "null" } else if c == 116 { "true" } else { "false" }
	if not starts_with_bytes(raw, sc.n, sc.pos, lit) { return MS_STATUS_INVALID_DATA }

	sc.pos += lit.length()
	if c == 110 {
		return doc_add(d, JsonNode(kind: KIND_NULL, first: 0, count: 0, text: ""))
	}

	flag UInt := if c == 116 { 1 } else { 0 }
	return doc_add(d, JsonNode(kind: KIND_BOOL, first: flag, count: 0, text: ""))
}

fn is_literal_start(c Int) Bool {
	return c == 110 or c == 116 or c == 102
}

fn is_number_start(c Int) Bool {
	return c == 45 or ascii_digit(c)
}

// Scans the value that starts at `sc.pos`, returning a status or `SCAN_OPENED`.
fn scan_value(text &String, raw &Bytes, var sc &Scanner, var d &JsonDoc) Int {
	c := raw.get(sc.pos).to_int()
	if c == 91 or c == 123 { return scan_open(text, raw, sc, d, c) }
	if is_literal_start(c) { return scan_literal(raw, sc, d, c) }

	if c == 34 {
		rs := read_string(text, raw, sc)
		if rs == null { return MS_STATUS_INVALID_DATA }

		return doc_add(d, JsonNode(kind: KIND_STRING, first: 0, count: 0, text: rs))
	}

	if not is_number_start(c) { return MS_STATUS_INVALID_DATA }

	s := sc.pos
	if not scan_number(raw, sc) { return MS_STATUS_INVALID_DATA }

	return doc_add(
		d, JsonNode(kind: KIND_NUMBER, first: 0, count: 0, text: text.slice(s, sc.pos))
	)
}

fn closer_of(opener Int) Int {
	return if opener == 91 { 93 } else { 125 }
}

// Pops the innermost container and closes it in the document.
fn close_top(var sc &Scanner, var d &JsonDoc, opener Int) Int {
	void sc.open.pop()

	cst := doc_close(d, opener == 91)
	if cst == MS_STATUS_INVALID_DATA { sc.duplicate = true }
	return cst
}

// Consumes `,` and `]`/`}` separators after a completed value until the next value
// starts or the outermost container closes.
fn scan_separators(text &String, raw &Bytes, var sc &Scanner, var d &JsonDoc) Int {
	while not sc.open.is_empty() {
		opener := sc.open[sc.open.length() - 1]
		skip_space(raw, sc)
		if sc.pos >= sc.n { return MS_STATUS_INVALID_DATA }

		sep := raw.get(sc.pos).to_int()
		sc.pos += 1

		if sep == closer_of(opener) {
			cst := close_top(sc, d, opener)
			if cst != MS_STATUS_OK { return cst }

			continue
		}

		if sep != 44 { return MS_STATUS_INVALID_DATA }
		if opener != 123 { return MS_STATUS_OK }

		return scan_member_key(text, raw, sc, d)
	}

	return MS_STATUS_OK
}

fn scan_doc(text &String, raw &Bytes, var sc &Scanner, var d &JsonDoc) Int {
	while true {
		sc.count += 1

		if sc.count > sc.max_values {
			sc.limit_hit = true
			return MS_STATUS_LIMIT_EXCEEDED
		}

		skip_space(raw, sc)
		if sc.pos >= sc.n { return MS_STATUS_INVALID_DATA }

		var st = scan_value(text, raw, sc, d)
		if st == SCAN_OPENED { continue }

		if st == MS_STATUS_OK { st = scan_separators(text, raw, sc, d) }
		if st != MS_STATUS_OK { return st }
		if sc.open.is_empty() { return MS_STATUS_OK }
	}
}

fn is_continuation(raw &Bytes, i UInt) Bool {
	return (raw.get(i).to_int() & 0xC0) == 0x80
}

// A 1-based line and column (counted in characters) for byte offset `at`.
fn line_column(raw &Bytes, at UInt) String {
	var nl UInt = 0
	var ls UInt = 0
	var i UInt = 0

	while i < at {
		if raw.get(i) == b'\n' {
			nl += 1
			ls = i + 1
		}

		i += 1
	}

	var col UInt = 1
	var j = ls

	while j < at {
		if not is_continuation(raw, j) { col += 1 }
		j += 1
	}

	return f"line {nl + 1}, column {col}"
}

// `stop_at` clamped to the input, moved back to the start of the character it is inside.
fn char_start(raw &Bytes, stop_at UInt) UInt {
	n := raw.length()
	var at = if stop_at < n { stop_at } else { n }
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

export fn scan_into_doc(
	text &String,
	max_depth,
	max_values UInt,
	var d &JsonDoc,
	// ms: allow MSL143 the error cell belongs to the decoded value of the caller's own type
	err Ptr[Void]?
) Int {
	raw := text.view_bytes()
	var sc = Scanner(
		n: raw.length(), pos: 0, count: 0, max_depth: max_depth, max_values: max_values,
		limit_hit: false, duplicate: false, open: []
	)
	var st = scan_doc(text, raw, sc, d)

	if st == MS_STATUS_OK {
		skip_space(raw, sc)
		if sc.pos != sc.n { st = MS_STATUS_INVALID_DATA }
	}

	if st == MS_STATUS_OK { return MS_STATUS_OK }

	limited := sc.limit_hit or st == MS_STATUS_LIMIT_EXCEEDED
	if limited and unicode_valid(raw, sc.n) { return MS_STATUS_LIMIT_EXCEEDED }

	if err != null {
		msstd_sh_set_err(err, json_explain(text, raw, sc.pos, sc.duplicate))
	}
	return MS_STATUS_INVALID_DATA
}

export fn doc_child(d &JsonDoc, id, idx UInt) UInt {
	if d.nodes[id].kind == KIND_ARRAY { return d.items[d.nodes[id].first + idx] }
	return d.members[d.nodes[id].first + idx].val
}

export fn doc_key(d &JsonDoc, id, idx UInt) String {
	return d.members[d.nodes[id].first + idx].key.clone()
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

fn w_put_bytes(var w &JsonWriter, data &Bytes) Void {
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

fn w_byte(var w &JsonWriter, b Int) Void {
	if w.status != MS_STATUS_OK { return }

	if 1 > w.limit - w.out.length() {
		w_fail(w, MS_STATUS_LIMIT_EXCEEDED)
		return
	}

	w.out.append(b.to_uint8_wrapping())
}

fn w_newline(var w &JsonWriter, level UInt) Void {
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
		i = first_escape_candidate(raw, n, i, html_safe)
		if i >= n or is_special_byte(raw, n, i, html_safe) { return i }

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
	if w.status != MS_STATUS_OK { return }

	n := raw.length()
	var total = n + 2
	if with_colon { total += 1 }

	if total > w.limit - w.out.length() {
		w_fail(w, MS_STATUS_LIMIT_EXCEEDED)
		return
	}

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
