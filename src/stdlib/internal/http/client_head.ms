// Response heads of the curl-backed HTTP client: decoding the raw head curl records,
// checking its framing fields, and building the headers handed to the caller.

import (
	Bytes from "@std/bytes.ms",
	is_valid from "@std/data/utf8.ms",
	HttpHeaders, headers from "@std/net/http.ms",

	header_eq_ci, parse_status_code, trim_blanks from "@std/internal/http/headers.ms",
	NO_POS from "@std/internal/runtime/count.ms",
	invalid_data from "@std/internal/runtime/errors.ms",
	decimal_value from "@std/internal/text/ascii.ms",
)

// A header field of a response head, as sent.
type RawField {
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

export fn decode_head(raw &Bytes) ParsedHead! {
	records := head_records(raw)?
	status_line := parse_status_line(records[0])?
	fields := head_fields(records)?
	return ok(ParsedHead(
		status: status_line.status, protocol: status_line.protocol, fields: fields
	))
}

// Whether the Content-Length fields of a response are all well formed and agree.
export fn content_lengths_valid(fields &List[RawField]) Bool {
	var has_first = false
	var first = Bytes([])

	for f in fields {
		if not header_eq_ci(f.name, "Content-Length") { continue }
		if decimal_value(f.value, 0, f.value.length()) == NO_POS { return false }

		if has_first {
			if first != f.value { return false }
		} else {
			first = f.value.clone()
			has_first = true
		}
	}

	return true
}

export fn find_first_field(fields &List[RawField], target &String) Bytes? {
	for f in fields {
		if header_eq_ci(f.name, target) { return f.value.clone() }
	}
	return null
}

// Whether the client asked for gzip and the response is a body it decodes: a lone gzip
// Content-Encoding.
export fn is_decodes_gzip(add_gzip Bool, method &String, fields &List[RawField]) Bool {
	if not add_gzip or method == "HEAD" { return false }
	if count_field(fields, "Content-Encoding") != 1 { return false }

	coding := find_first_field(fields, "Content-Encoding")
	if coding == null { return false }

	return header_eq_ci(coding, "gzip") or header_eq_ci(coding, "x-gzip")
}

// The headers of the response handed to the caller, in wire order and spelling. A gzip
// body the client decodes loses its Content-Encoding and Content-Length.
export fn finish_headers(fields &List[RawField], strip_gzip Bool) HttpHeaders! {
	var out = headers()

	for f in fields {
		if strip_gzip and is_gzip_framing(f.name) { continue }
		if not is_valid(f.name) or not is_valid(f.value) {
			return error(invalid_data())
		}

		name := f.name.decode_utf8() or ""
		if out.append(name, f.value).is_error() { return error(invalid_data()) }
	}

	return ok(out)
}

fn invalid_status_line() Error {
	return Error("http: server sent an invalid status line; aborted", kind: "EIO")
}

// The length-prefixed records of a raw head: the status line, then one per header
// field.
fn head_records(raw &Bytes) List[Bytes]! {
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

fn parse_status_line(line &Bytes) StatusLine! {
	space := line.index_of_byte(32) or line.length()
	version := line.slice(0, space)?.decode_utf8() or ""
	protocol := if version == "HTTP/2" { "HTTP/2.0" } else { version }
	code := parse_status_code(line, space + 1)
	if code == null { return error(invalid_status_line()) }

	return ok(StatusLine(status: code, protocol: protocol))
}

// The header fields among `records` (all but the status line); a record without a name
// is skipped.
fn head_fields(records &List[Bytes]) List[RawField]! {
	var fields List[RawField] = []
	var i UInt = 1

	while i < records.length() {
		line := records[i]
		colon := line.index_of_byte(58, 0)

		if colon != null and colon > 0 {
			name := line.slice(0, colon)?
			val := trim_blanks(line.slice(colon + 1, line.length())?)
			fields.append(RawField(name: name, value: val))
		}

		i += 1
	}

	return ok(fields)
}

fn count_field(fields &List[RawField], target &String) UInt {
	var count UInt = 0
	for f in fields {
		if header_eq_ci(f.name, target) { count += 1 }
	}
	return count
}

fn is_gzip_framing(name &Bytes) Bool {
	return (
		header_eq_ci(name, "Content-Encoding") or header_eq_ci(name, "Content-Length")
	)
}
