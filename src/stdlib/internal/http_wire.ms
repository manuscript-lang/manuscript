// Wire-level helpers for HTTP/1: content sniffing, request-target parsing and path
// cleaning.

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	is_valid from "@std/data/utf8.ms",

	to_u8 from "@std/internal/c_int.ms",
)

// A position that is absent.
NO_POS UInt := 18446744073709551615
SNIFF_LEN UInt := 512
HTML_TAGS List[String] := [
	"<!DOCTYPE HTML", "<HTML", "<HEAD", "<SCRIPT", "<IFRAME", "<H1", "<DIV", "<FONT",
	"<TABLE", "<A", "<STYLE", "<TITLE", "<B", "<BODY", "<BR", "<P"
]
CONTENT_TYPES List[String] := [
	"text/plain; charset=utf-8", "application/octet-stream", "text/xml; charset=utf-8",
	"text/html; charset=utf-8", "application/pdf", "application/postscript",
	"image/gif", "image/png", "image/jpeg", "image/bmp", "image/x-icon", "image/webp",
	"audio/wave", "video/avi", "audio/aiff", "audio/basic", "application/ogg",
	"audio/midi", "audio/mpeg", "audio/flac", "font/woff", "font/woff2", "font/ttf",
	"font/otf", "font/collection", "application/vnd.ms-fontobject",
	"application/x-rar-compressed", "application/zip", "application/x-gzip", "video/mp4"
]
// Each signature: record length, content type code, part count, then per part its
// offset, length and bytes.
SIGNATURES List[UInt8] := [
	10, 4, 1, 0, 5, 37, 80, 68, 70, 45, 16, 5, 1, 0, 11, 37, 33, 80, 83, 45, 65, 100,
	111, 98, 101, 45, 11, 6, 1, 0, 6, 71, 73, 70, 56, 55, 97, 11, 6, 1, 0, 6, 71, 73,
	70, 56, 57, 97, 13, 7, 1, 0, 8, 137, 80, 78, 71, 13, 10, 26, 10, 8, 8, 1, 0, 3, 255,
	216, 255, 7, 9, 1, 0, 2, 66, 77, 9, 10, 1, 0, 4, 0, 0, 1, 0, 15, 11, 2, 0, 4, 82,
	73, 70, 70, 8, 4, 87, 69, 66, 80, 15, 12, 2, 0, 4, 82, 73, 70, 70, 8, 4, 87, 65, 86,
	69, 15, 13, 2, 0, 4, 82, 73, 70, 70, 8, 4, 65, 86, 73, 32, 15, 14, 2, 0, 4, 70, 79,
	82, 77, 8, 4, 65, 73, 70, 70, 9, 15, 1, 0, 4, 46, 115, 110, 100, 10, 16, 1, 0, 5,
	79, 103, 103, 83, 0, 13, 17, 1, 0, 8, 77, 84, 104, 100, 0, 0, 0, 6, 8, 18, 1, 0, 3,
	73, 68, 51, 9, 19, 1, 0, 4, 102, 76, 97, 67, 9, 20, 1, 0, 4, 119, 79, 70, 70, 9, 21,
	1, 0, 4, 119, 79, 70, 50, 9, 22, 1, 0, 4, 0, 1, 0, 0, 9, 23, 1, 0, 4, 79, 84, 84,
	79, 9, 24, 1, 0, 4, 116, 116, 99, 102, 12, 26, 1, 0, 7, 82, 97, 114, 33, 26, 7, 0,
	9, 27, 1, 0, 4, 80, 75, 3, 4, 8, 28, 1, 0, 3, 31, 139, 8
]
AUTHORITY_OK List[UInt8] := [
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 1, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 1, 1, 1, 1, 1, 1, 1, 1,
	1, 1, 1, 1, 0, 1, 0, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
	1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 1, 0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
	1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0
]
SNIFF_PREFIX List[UInt8] := [
	1, 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 0, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 1, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 1, 0, 0, 0, 1, 1, 0, 1, 0, 0, 0, 1, 0, 1, 1, 0, 1, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 1, 1
]

export type HttpTargetResult {
	ok, has_host Bool
	path, query, host, reason String
}

fn u8(hold data Bytes, i UInt) Int {
	return data[i].to_int()
}

fn lower(b Int) Int {
	if b >= 65 and b <= 90 { return b + 32 }
	return b
}

fn eq_lit_ci(hold data Bytes, off, end UInt, lit String) Bool {
	lb := lit.view_bytes()
	ln UInt := lb.length()
	if end > data.length() or off + ln > end { return false }

	var i UInt = 0

	while i < ln {
		if lower(u8(data, off + i)) != lower(lb[i].to_int()) { return false }

		i += 1
	}

	return true
}

fn eq_str_exact(hold data Bytes, off, end UInt, lit String) Bool {
	lb := lit.view_bytes()
	ln UInt := lb.length()
	if end > data.length() or off + ln > end { return false }

	var i UInt = 0

	while i < ln {
		if data[off + i] != lb[i] { return false }

		i += 1
	}

	return true
}

fn is_ws_sniff(b Int) Bool {
	return b == 9 or b == 10 or b == 12 or b == 13 or b == 32
}

fn is_html_tag(hold data Bytes, off, end UInt, tag String) Bool {
	if not eq_lit_ci(data, off, end, tag) { return false }

	tag_end UInt := off + tag.view_bytes().length()
	if tag_end >= end or end > data.length() { return false }

	b := u8(data, tag_end)
	return b == 62 or is_ws_sniff(b)
}

fn is_mp4(hold data Bytes, len UInt) Bool {
	if len < 12 or len > data.length() { return false }

	size := data.uint32_be(0).get_or(0).to_uint64()
	if size < 12 or size > len or (size % 4) != 0 { return false }
	if not eq_str_exact(data, 4, len, "ftyp") { return false }
	if eq_str_exact(data, 8, len, "mp4") { return true }

	var i UInt = 16

	while i + 3 <= size {
		if eq_str_exact(data, i, len, "mp4") { return true }

		i += 4
	}

	return false
}

// Returns 2 for XML, 3 for HTML, or -1 when the data does not start like either.
fn match_html_or_xml(hold data Bytes, len UInt) Int {
	if len > data.length() { return -1 }

	var i UInt = 0
	while i < len and is_ws_sniff(u8(data, i)) {
		i += 1
	}
	if i >= len or data[i] != 60 { return -1 }
	if eq_str_exact(data, i, len, "<?xml") { return 2 }
	if eq_str_exact(data, i, len, "<!--") { return 3 }

	for tag in HTML_TAGS {
		if is_html_tag(data, i, len, tag) { return 3 }
	}
	return -1
}

// Whether every part of the signature record at `at` matches the data.
fn signature_matches(hold data Bytes, len, at UInt) Bool {
	var p UInt = at + 3
	var k UInt = 0

	while k < SIGNATURES[at + 2].to_uint64() {
		off := SIGNATURES[p].to_uint64()
		n := SIGNATURES[p + 1].to_uint64()
		if off + n > len { return false }

		var i UInt = 0

		while i < n {
			if data[off + i] != SIGNATURES[p + 2 + i] { return false }

			i += 1
		}

		p += 2 + n
		k += 1
	}

	return true
}

// The content type code of the first matching signature, or -1.
fn match_signature(hold data Bytes, len UInt) Int {
	var at UInt = 0

	while at < SIGNATURES.length() {
		if signature_matches(data, len, at) { return SIGNATURES[at + 1].to_int() }

		at += SIGNATURES[at].to_uint64()
	}

	return -1
}

fn is_binary_byte(b Int) Bool {
	return b < 32 and b != 9 and b != 10 and b != 12 and b != 13 and b != 27
}

// Whether the first `n` bytes include a control byte that text never has.
fn has_binary_byte(hold data Bytes, n UInt) Bool {
	var i UInt = 0
	while (
		i + 4 <= n and data[i] >= 32 and data[i + 1] >= 32 and data[i + 2] >= 32
		and data[i + 3] >= 32
	) {
		i += 4
	}

	while i < n {
		if is_binary_byte(u8(data, i)) { return true }

		i += 1
	}

	return false
}

fn is_byte_order_mark(hold data Bytes, len UInt) Bool {
	b0 := u8(data, 0)
	if len >= 2 and ((b0 == 254 and data[1] == 255) or (b0 == 255 and data[1] == 254)) {
		return true
	}

	return len >= 3 and b0 == 239 and data[1] == 187 and data[2] == 191
}

// The content type code of data whose first byte may start a signature, or -1.
fn sniff_signature(hold data Bytes, len UInt) Int {
	if is_byte_order_mark(data, len) { return 0 }

	html := match_html_or_xml(data, len)
	if html >= 0 { return html }

	code := match_signature(data, len)
	if code >= 0 { return code }
	if is_mp4(data, len) { return 29 }

	return -1
}

// The content type code of the data: 0 text, 1 binary, or a code from CONTENT_TYPES.
export fn http_detect_content_type_code(hold data Bytes) Int {
	total UInt := data.length()
	len UInt := if total > SNIFF_LEN { SNIFF_LEN } else { total }
	if len == 0 { return 0 }

	code := if SNIFF_PREFIX[u8(data, 0)] != 0 { sniff_signature(data, len) } else { -1 }
	if code >= 0 { return code }
	if len >= 36 and data[34] == 76 and data[35] == 80 { return 25 }
	if has_binary_byte(data, len) { return 1 }

	return 0
}

fn content_type_index(code Int) UInt {
	idx := code.to_uint64() or 1
	if idx >= CONTENT_TYPES.length() { return 1 }

	return idx
}

// Appends the media type of a content type code to `out`.
export fn http_content_type_append(code Int, var out BytesBuilder) Void {
	out.append_bytes(CONTENT_TYPES[content_type_index(code)].view_bytes())
}

export fn http_content_type_str(code Int) String {
	return CONTENT_TYPES[content_type_index(code)].clone()
}

export fn http_detect_content_type(data Bytes) String {
	return http_content_type_str(http_detect_content_type_code(data))
}

fn valid_port_digits_bytes(hold data Bytes, start, end UInt) Bool {
	if start >= end or end > data.length() { return false }

	var i UInt = start

	while i < end {
		if u8(data, i) < 48 or u8(data, i) > 57 { return false }

		i += 1
	}

	return true
}

// The index of the `]` closing the bracketed authority at `data[off]`, or `NO_POS` when
// none closes it before a byte that cannot appear inside.
fn bracket_close(hold data Bytes, off, end UInt) UInt {
	var i UInt = off + 1

	while i < end {
		b := u8(data, i)
		if b == 93 { return i }
		if b <= 32 or b >= 127 or b == 91 { return NO_POS }

		i += 1
	}

	return NO_POS
}

// An authority in brackets (`[::1]` or `[::1]:80`).
fn valid_bracket_authority(hold data Bytes, off, end UInt) Bool {
	close := bracket_close(data, off, end)
	if close == NO_POS or close <= off + 1 { return false }
	if close + 1 == end { return true }

	return data[close + 1] == 58 and valid_port_digits_bytes(data, close + 2, end)
}

// A `host` or `host:port` authority.
fn valid_plain_authority(hold data Bytes, off, end UInt) Bool {
	var colon UInt = NO_POS
	var i UInt = off

	while i < end {
		b := u8(data, i)

		if b == 58 {
			if colon != NO_POS { return false }

			colon = i
		} else if AUTHORITY_OK[b] == 0 {
			return false
		}

		i += 1
	}

	if colon == off { return false }
	if colon != NO_POS { return valid_port_digits_bytes(data, colon + 1, end) }

	return true
}

export fn http_valid_authority(hold data Bytes, off, len UInt) Bool {
	if len == 0 or off + len > data.length() { return false }
	if data[off] == 91 { return valid_bracket_authority(data, off, off + len) }

	return valid_plain_authority(data, off, off + len)
}

fn hex_val(b Int) Int {
	if b >= 48 and b <= 57 { return b - 48 }
	if b >= 65 and b <= 70 { return b - 55 }
	if b >= 97 and b <= 102 { return b - 87 }

	return -1
}

// Whether `data[start..stop]` is the path segment `.` or `..`.
fn is_dot_segment(hold data Bytes, start, stop UInt) Bool {
	n := stop - start
	if n == 1 { return data[start] == 46 }

	return n == 2 and data[start] == 46 and data[start + 1] == 46
}

// Whether byte `b` at `i`, in the segment starting at `seg`, keeps a path plain: no
// percent escapes and no empty or dot segment before a slash.
fn path_byte_ok(hold data Bytes, b Int, seg, i UInt) Bool {
	if b == 37 { return false }
	if b != 47 { return true }

	return i > seg and not is_dot_segment(data, seg, i)
}

// Whether a path needs no decoding or cleaning: it starts with `/`, has no percent
// escapes, and no empty or dot segments (a trailing slash is fine).
fn is_plain_clean_path(hold data Bytes, off, len UInt) Bool {
	if len == 0 or off + len > data.length() or data[off] != 47 {
		return false
	}

	end UInt := off + len
	var seg UInt = off + 1
	var i = seg

	while i < end {
		b := u8(data, i)
		if not path_byte_ok(data, b, seg, i) { return false }

		if b == 47 { seg = i + 1 }
		i += 1
	}

	return not is_dot_segment(data, seg, end)
}

// The segments of a path being cleaned: `.` is dropped and `..` pops the segment
// before it.
type PathSegs {
	starts, ends List[UInt]
	rooted Bool
}

fn var PathSegs.ends_in_dotdot(hold raw Bytes) Bool {
	last := self.starts.length() - 1
	return (
		is_dot_segment(raw, self.starts[last], self.ends[last])
		and self.ends[last] - self.starts[last] == 2
	)
}

fn var PathSegs.add(hold raw Bytes, s, e UInt) Void {
	if e - s == 1 and u8(raw, s) == 46 { return }

	if is_dot_segment(raw, s, e) {
		if not self.starts.is_empty() and not self.ends_in_dotdot(raw) {
			void self.starts.pop()
			void self.ends.pop()
		} else if not self.rooted {
			self.starts.append(s)
			self.ends.append(e)
		}

		return
	}

	self.starts.append(s)
	self.ends.append(e)
}

fn var PathSegs.join(hold raw Bytes) BytesBuilder {
	var out = BytesBuilder()
	if self.rooted { out.append(47) }

	var k UInt = 0

	while k < self.starts.length() {
		if k > 0 { out.append(47) }
		out.append_bytes(raw.view(self.starts[k], self.ends[k]))
		k += 1
	}

	if not self.rooted and self.starts.is_empty() { out.append(46) }
	return out
}

fn var PathSegs.render(hold raw Bytes, trailing Bool) String {
	var out = self.join(raw)
	if trailing and not (out.length() == 1 and out.get(0) == 47) { out.append(47) }
	if out.length() == 0 { return "/" }

	return out.drain_string() or "/"
}

fn clean_posix_path(raw Bytes) String {
	len UInt := raw.length()
	if len == 0 { return "/" }

	var segs = PathSegs(starts: [], ends: [], rooted: u8(raw, 0) == 47)
	var i UInt = 0

	while i < len {
		while i < len and u8(raw, i) == 47 {
			i += 1
		}

		start := i
		while i < len and u8(raw, i) != 47 {
			i += 1
		}
		if i > start { segs.add(raw, start, i) }
	}

	return segs.render(raw, u8(raw, len - 1) == 47)
}

fn bad_target(move reason String) HttpTargetResult {
	return HttpTargetResult(
		ok: false, has_host: false, path: "", query: "", host: "", reason: reason
	)
}

fn good_target(move path, query, host String, has_host Bool) HttpTargetResult {
	return HttpTargetResult(
		ok: true, has_host: has_host, path: path, query: query, host: host, reason: ""
	)
}

// Decodes percent escapes of the path into `out`. Returns null for a malformed escape,
// 1 when an escape (or a raw byte) is NUL or `/`, else 0.
fn percent_decode_path(hold data Bytes, off, len UInt, var out BytesBuilder) UInt? {
	var reserved UInt = 0
	var i UInt = 0

	while i < len {
		b := u8(data, off + i)
		var dv = b
		var step UInt = 1

		if b == 37 {
			if i + 2 >= len { return null }

			h1 := hex_val(u8(data, off + i + 1))
			h2 := hex_val(u8(data, off + i + 2))
			if h1 < 0 or h2 < 0 { return null }

			dv = (h1 * 16) + h2
			step = 3
			if dv == 47 { reserved = 1 }
		}

		if dv == 0 { reserved = 1 }
		out.append(to_u8(dv))
		i += step
	}

	return reserved
}

// The cleaned, decoded path of the target; `ok` is false with a reason otherwise.
fn decode_target_path(hold data Bytes, off, len UInt) HttpTargetResult {
	if len == 1 and u8(data, off) == 42 { return good_target("*", "", "", false) }

	if is_plain_clean_path(data, off, len) {
		ptext := data.decode_utf8_range(off, off + len)
		if ptext == null { return bad_target("invalid UTF-8 URL") }

		return good_target(ptext, "", "", false)
	}

	return decode_escaped_path(data, off, len)
}

// Decodes and cleans a path that has escapes or dot segments.
fn decode_escaped_path(hold data Bytes, off, len UInt) HttpTargetResult {
	var decoded = BytesBuilder()
	decoded.reserve(len)

	reserved0 := percent_decode_path(data, off, len, decoded)
	if reserved0 == null { return bad_target("invalid percent-encoding") }

	reserved UInt := reserved0
	raw_dec := decoded.build()
	if not is_valid(raw_dec) { return bad_target("invalid UTF-8 URL") }
	if reserved > 0 { return bad_target("invalid request path") }
	if raw_dec.is_empty() { return good_target("", "", "", false) }
	if u8(raw_dec, 0) == 47 {
		return good_target(clean_posix_path(raw_dec), "", "", false)
	}

	return good_target(raw_dec.decode_utf8() or "", "", "", false)
}

// The index of the first `byte` in `data[from..to]`, or null.
fn find_byte(hold data Bytes, byte UInt8, from, to UInt) UInt? {
	var i = from

	while i < to {
		if data[i] == byte { return i }

		i += 1
	}

	return null
}

// Parses the path and query of the target part `data[from..end]` (a fragment is
// dropped).
fn parse_path_query(hold data Bytes, from, end UInt, has_host Bool, move host String) HttpTargetResult {
	frag := find_byte(data, 35, from, end)
	rest_end UInt := frag or end
	q := find_byte(data, 63, from, rest_end)
	path_end UInt := q or rest_end
	var query = ""

	if q != null and rest_end - q > 1 {
		qtext := data.decode_utf8_range(q + 1, rest_end)
		if qtext == null { return bad_target("invalid UTF-8 URL") }

		query = qtext
	}

	if path_end == from and has_host { return good_target("/", query, host, true) }

	var pr = decode_target_path(data, from, path_end - from)
	if not pr.ok { return pr }

	pr.query = query
	pr.host = host
	pr.has_host = has_host
	return pr
}

export type HttpTargetScan {
	clean Bool
	path_off, path_len, query_off, query_len UInt
}

fn unclean_scan() HttpTargetScan {
	return HttpTargetScan(
		clean: false, path_off: 0, path_len: 0, query_off: 0, query_len: 0
	)
}

fn is_unscannable_byte(b Int) Bool {
	return b <= 32 or b >= 127 or b == 35
}

// Checks the path part of an origin-form target, which ends at `?` or `end`. Returns
// where it ends, or null when the path is not plain printable ASCII.
fn scan_path_part(hold data Bytes, off, end UInt) UInt? {
	var seg UInt = off + 1
	var i = seg

	while i < end {
		b := u8(data, i)
		if is_unscannable_byte(b) or not path_byte_ok(data, b, seg, i) { return null }
		if b == 63 { return if is_dot_segment(data, seg, i) { null } else { i } }

		if b == 47 { seg = i + 1 }
		i += 1
	}

	return if is_dot_segment(data, seg, end) { null } else { end }
}

fn is_scannable_query(hold data Bytes, from, end UInt) Bool {
	var i = from

	while i < end {
		if is_unscannable_byte(u8(data, i)) { return false }

		i += 1
	}

	return true
}

// Scans an origin-form target: clean when it is printable ASCII with a plain path (see
// `is_plain_clean_path`) and no fragment.
export fn http_target_scan_fast(hold data Bytes, off, len UInt) HttpTargetScan {
	if len == 0 or off + len > data.length() or data[off] != 47 {
		return unclean_scan()
	}

	end UInt := off + len
	q0 := scan_path_part(data, off, end)
	if q0 == null { return unclean_scan() }

	q UInt := q0
	if q == end {
		return HttpTargetScan(
			clean: true, path_off: off, path_len: len, query_off: 0, query_len: 0
		)
	}
	if not is_scannable_query(data, q + 1, end) { return unclean_scan() }

	return HttpTargetScan(
		clean: true, path_off: off, path_len: q - off, query_off: q + 1,
		query_len: end - q - 1
	)
}

// The length of an `http://` or `https://` prefix, or null.
fn scheme_len(hold data Bytes, off, end UInt) UInt? {
	if eq_str_exact(data, off, end, "http://") { return 7 }
	if eq_str_exact(data, off, end, "https://") { return 8 }

	return null
}

fn has_control_byte(hold data Bytes, off, end UInt) Bool {
	var i = off

	while i < end {
		if u8(data, i) <= 32 or u8(data, i) == 127 { return true }

		i += 1
	}

	return false
}

// The index of the byte ending the authority: `/`, `?`, `#`, or `end`.
fn authority_end(hold data Bytes, from, end UInt) UInt {
	var i = from
	while i < end and data[i] != 47 and data[i] != 63 and data[i] != 35 {
		i += 1
	}
	return i
}

// Parses an absolute-form target (`http://host/path?query`).
fn parse_absolute_target(hold data Bytes, off, end UInt) HttpTargetResult {
	slen0 := scheme_len(data, off, end)
	if slen0 == null { return bad_target("invalid request target") }

	slen UInt := slen0
	auth_end := authority_end(data, off + slen, end)
	if not http_valid_authority(data, off + slen, auth_end - off - slen) {
		return bad_target("invalid Host")
	}

	host := data.decode_utf8_range(off + slen, auth_end) or ""
	return parse_path_query(data, auth_end, end, true, host)
}

export fn http_target_parse(hold data Bytes, off, len UInt) HttpTargetResult {
	if len == 0 or off + len > data.length() {
		return bad_target("invalid request target")
	}

	end UInt := off + len
	if has_control_byte(data, off, end) { return bad_target("Bad Request") }

	b0 := u8(data, off)
	if b0 == 47 or (len == 1 and b0 == 42) {
		return parse_path_query(data, off, end, false, "")
	}

	return parse_absolute_target(data, off, end)
}
