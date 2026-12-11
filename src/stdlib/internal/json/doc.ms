// ms: allow_effect ffi
// Parses JSON text into a flat node table (`JsonDoc`) and reports syntax errors.

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	Ptr from "@std/c.ms",

	KIND_ARRAY,
	KIND_BOOL,
	KIND_NULL,
	KIND_NUMBER,
	KIND_OBJECT,
	KIND_STRING,
	MS_STATUS_INVALID_DATA,
	MS_STATUS_LIMIT_EXCEEDED,
	MS_STATUS_OK,
	msstd_sh_set_err from "@std/internal/json/ffi.ms",
	Scanner,
	read_string,
	scan_number,
	skip_space,
	starts_with_bytes,
	unicode_valid from "@std/internal/json/lex.ms",
)

export type JsonNode {
	kind Int
	first, count UInt
	text String
}

export type JsonMember {
	key String
	val UInt
}

type JsonFrame {
	arr Bool
	start UInt
}

export type JsonDoc {
	nodes List[JsonNode]
	items List[UInt]
	members List[JsonMember]
	pending List[UInt]
	open_m List[JsonMember]
	frames List[JsonFrame]
	root UInt
	has_err Bool
	err_node UInt
	err_code Int
	err_text String
}

// Returned by `scan_value` when it opened a non-empty container.
SCAN_OPENED := -1
HEX_UPPER := "0123456789ABCDEF"

export fn empty_doc() JsonDoc {
	return JsonDoc(
		nodes: [], items: [], members: [], pending: [], open_m: [], frames: [], root: 0,
		has_err: false, err_node: 0, err_code: 0, err_text: ""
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
	if sc.pos >= sc.n or raw.get(sc.pos).to_int() != 34 {
		return MS_STATUS_INVALID_DATA
	}

	r := read_string(text, raw, sc)
	if not r.ok { return MS_STATUS_INVALID_DATA }

	skip_space(raw, sc)
	if sc.pos >= sc.n or raw.get(sc.pos).to_int() != 58 {
		return MS_STATUS_INVALID_DATA
	}

	sc.pos += 1
	d.open_m.append(JsonMember(key: r.value, val: 0))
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
	return c == 45 or (c >= 48 and c <= 57)
}

// Scans the value that starts at `sc.pos`, returning a status or `SCAN_OPENED`.
fn scan_value(text &String, raw &Bytes, var sc &Scanner, var d &JsonDoc) Int {
	c := raw.get(sc.pos).to_int()
	if c == 91 or c == 123 { return scan_open(text, raw, sc, d, c) }
	if is_literal_start(c) { return scan_literal(raw, sc, d, c) }

	if c == 34 {
		rs := read_string(text, raw, sc)
		if not rs.ok { return MS_STATUS_INVALID_DATA }

		return doc_add(
			d, JsonNode(kind: KIND_STRING, first: 0, count: 0, text: rs.value)
		)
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

fn hex4_upper(cp UInt) String {
	digits := HEX_UPPER.view_bytes()
	var out = BytesBuilder()
	out.append(digits.get((cp >> 12) & 15))
	out.append(digits.get((cp >> 8) & 15))
	out.append(digits.get((cp >> 4) & 15))
	out.append(digits.get(cp & 15))
	return out.drain().decode_utf8() or "0000"
}

fn is_continuation(raw &Bytes, i UInt) Bool {
	return (raw.get(i).to_int() & 0xC0) == 0x80
}

fn utf8_width(b0 Int) UInt {
	if b0 < 0x80 { return 1 }
	if b0 < 0xE0 { return 2 }
	if b0 < 0xF0 { return 3 }

	return 4
}

// A 1-based line and column (counted in characters) for byte offset `at`.
fn line_column(raw &Bytes, at UInt) String {
	var nl UInt = 0
	var ls UInt = 0
	var i UInt = 0

	while i < at {
		if raw.get(i).to_int() == 10 {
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
		return f"{pos}: unexpected character U+{hex4_upper(cp.to_uint64() or 0)}"
	}

	ch := text.slice(at, at + utf8_width(raw.get(at).to_int()))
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
