// Response heads of the curl-backed HTTP client: decoding the raw head curl records,
// checking its framing fields, and building the headers handed to the caller.

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	is_valid from "@std/data/utf8.ms",
	HttpHeaders, headers from "@std/net/http.ms",

	invalid_data from "@std/internal/errors.ms",
	ascii_eq_fold_str, is_token_byte, trim_ows from "@std/internal/http_client_util.ms",
)

I64_MAX := 9223372036854775807

// A header field of a response head, as sent.
export type RawField {
	name, value Bytes
}

export type ParsedHead {
	status Int
	protocol String
	fields List[RawField]
}

type StatusLine {
	status Int
	protocol String
}

type DigitRun {
	value Int
	digits UInt
}

type HeaderGroup {
	name String
	values List[Bytes]
}

export fn decode_head(raw Bytes) ParsedHead! {
	records := head_records(raw)?
	status_line := parse_status_line(records[0])?
	fields := head_fields(records)?
	return ok(ParsedHead(
		status: status_line.status, protocol: status_line.protocol, fields: fields
	))
}

// Whether the Content-Length fields of a response are all well formed and agree.
export fn content_lengths_valid(fields List[RawField]) Bool {
	var has_first = false
	var first = Bytes([])

	for f in fields {
		if not ascii_eq_fold_str(f.name, "Content-Length") { continue }
		if not valid_content_length(f.value) { return false }

		if has_first {
			if first != f.value { return false }
		} else {
			first = f.value.clone()
			has_first = true
		}
	}

	return true
}

export fn find_first_field(fields List[RawField], target String) Bytes? {
	for f in fields {
		if ascii_eq_fold_str(f.name, target) { return f.value.clone() }
	}
	return null
}

// Whether the client asked for gzip and the response is a body it decodes: a lone gzip
// Content-Encoding.
export fn is_decodes_gzip(add_gzip Bool, method String, fields List[RawField]) Bool {
	if not add_gzip or method == "HEAD" { return false }
	if count_field(fields, "Content-Encoding") != 1 { return false }

	coding := find_first_field(fields, "Content-Encoding")
	if coding == null { return false }

	return ascii_eq_fold_str(coding, "gzip") or ascii_eq_fold_str(coding, "x-gzip")
}

// The headers of the response handed to the caller, grouped by canonical name and
// sorted. A gzip body the client decodes loses its Content-Encoding and Content-Length.
export fn finish_headers(fields List[RawField], strip_gzip Bool) HttpHeaders! {
	var groups List[HeaderGroup] = []

	for f in fields {
		if strip_gzip and is_gzip_framing(f.name) { continue }
		if not is_valid(f.name) or not is_valid(f.value) {
			return error(invalid_data())
		}

		add_to_group(groups, canonical_header_name(f.name), f.value)
	}

	groups.sort((a, b) => a.name.compare(b.name))
	return grouped_headers(groups)
}

fn invalid_status_line() Error {
	return Error("http: server sent an invalid status line; aborted", kind: "EIO")
}

// The length-prefixed records of a raw head: the status line, then one per header
// field.
fn head_records(raw Bytes) List[Bytes]! {
	var records List[Bytes] = []
	n UInt := raw.length()
	var at UInt = 0

	while at + 4 <= n {
		rlen := raw.uint32_be(at).get_or(0).to_uint64()
		at += 4
		if at + rlen > n { return error(Error("malformed response head", kind: "EIO")) }

		records.append(raw.slice(at, at + rlen)?)
		at += rlen
	}

	if records.is_empty() { return error(invalid_status_line()) }

	return ok(records)
}

fn first_space(line Bytes) UInt {
	var space UInt = 0
	while space < line.length() and line.get(space).to_int() != 32 {
		space += 1
	}
	return space
}

fn read_digits(line Bytes, from UInt) DigitRun {
	var value = 0
	var digits UInt = 0

	while from + digits < line.length() {
		d := line.get(from + digits).to_int()
		if d < 48 or d > 57 { break }

		value = value * 10 + (d - 48)
		digits += 1
	}

	return DigitRun(value: value, digits: digits)
}

fn parse_status_line(line Bytes) StatusLine! {
	space := first_space(line)
	version := line.slice(0, space)?.decode_utf8() or ""
	protocol := if version == "HTTP/2" { "HTTP/2.0" } else { version }
	code := read_digits(line, space + 1)
	end := space + 1 + code.digits
	bad_trailing := end < line.length() and line.get(end).to_int() != 32
	if code.digits != 3 or bad_trailing { return error(invalid_status_line()) }

	return ok(StatusLine(status: code.value, protocol: protocol))
}

// The header fields among `records` (all but the status line); a record without a name
// is skipped.
fn head_fields(records List[Bytes]) List[RawField]! {
	var fields List[RawField] = []
	var i UInt = 1

	while i < records.length() {
		line := records[i]
		colon := line.index_of_byte(58, 0)

		if colon != null and colon > 0 {
			name := line.slice(0, colon)?
			val := trim_ows(line.slice(colon + 1, line.length())?)
			fields.append(RawField(name: name, value: val))
		}

		i += 1
	}

	return ok(fields)
}

fn valid_content_length(val Bytes) Bool {
	if val.is_empty() { return false }

	var size = 0

	for i in 0..val.length() {
		d := val.get(i).to_int() - 48
		if d < 0 or d > 9 or size > (I64_MAX - d) / 10 { return false }

		size = size * 10 + d
	}

	return true
}

fn count_field(fields List[RawField], target String) UInt {
	var count UInt = 0
	for f in fields {
		if ascii_eq_fold_str(f.name, target) { count += 1 }
	}
	return count
}

fn is_gzip_framing(name Bytes) Bool {
	return (
		ascii_eq_fold_str(name, "Content-Encoding")
		or ascii_eq_fold_str(name, "Content-Length")
	)
}

fn all_token_bytes(raw Bytes) Bool {
	for i in 0..raw.length() {
		if not is_token_byte(raw.get(i).to_int()) { return false }
	}
	return true
}

// `b` with its case set for its place in a canonical name: upper after a start or a hyphen, lower elsewhere.
fn canonical_byte(b Int, upper Bool) Int {
	if upper and b >= 97 and b <= 122 { return b - 32 }
	if not upper and b >= 65 and b <= 90 { return b + 32 }

	return b
}

fn canonical_header_name(raw Bytes) String {
	n := raw.length()
	if n == 0 { return "" }
	if not all_token_bytes(raw) { return raw.decode_utf8() or "" }

	var out = BytesBuilder()
	out.reserve(n)

	var upper = true

	for i in 0..n {
		b := raw.get(i).to_int()
		out.append(canonical_byte(b, upper).to_uint8() or 0)
		upper = b == 45
	}

	return out.build().decode_utf8() or ""
}

fn add_to_group(var groups List[HeaderGroup], canon String, value Bytes) Void {
	var gi UInt = 0

	while gi < groups.length() {
		if groups[gi].name == canon {
			var g = groups[gi].clone()
			g.values.append(value.clone())
			groups[gi] = g
			return
		}

		gi += 1
	}

	groups.append(HeaderGroup(name: canon.clone(), values: [value.clone()]))
}

fn grouped_headers(groups List[HeaderGroup]) HttpHeaders! {
	var out = headers()

	for g in groups {
		for v in g.values {
			added := out.append_bytes(g.name, v.clone())
			if added.is_error() { return error(invalid_data()) }
		}
	}

	return ok(out)
}
