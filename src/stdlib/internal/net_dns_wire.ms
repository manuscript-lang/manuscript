import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	decode_first from "@std/data/utf8.ms",
	DnsKind, DnsRecord from "@std/net/ip.ms",

	ParsedIp, ip_normalize, ip_parse, ip_text from "@std/internal/net_ip.ms",
)

export DNS_RCODE_NAME_ERROR UInt := 3
export DNS_UDP_MAX UInt := 4096
DNS_HEADER UInt := 12
DNS_MAX_HOPS UInt := 32
DNS_NAME_LIMIT UInt := 253
DNS_LABEL_LIMIT UInt := 63
DNS_A UInt := 1
DNS_NS UInt := 2
DNS_CNAME UInt := 5
DNS_PTR UInt := 12
DNS_MX UInt := 15
DNS_TXT UInt := 16
DNS_AAAA UInt := 28
DNS_SRV UInt := 33
IPV4_LAST UInt := 3
IPV6_LAST UInt := 15

export fn dns_type_of_kind(kind DnsKind) UInt {
	if kind == DnsKind.A { return DNS_A }
	if kind == DnsKind.AAAA { return DNS_AAAA }
	if kind == DnsKind.CNAME { return DNS_CNAME }
	if kind == DnsKind.MX { return DNS_MX }
	if kind == DnsKind.NS { return DNS_NS }
	if kind == DnsKind.TXT { return DNS_TXT }
	if kind == DnsKind.PTR { return DNS_PTR }

	return DNS_SRV
}

export fn get_u16(b Bytes, at UInt) UInt {
	return b.uint16_be(at).get_or(0).to_uint64()
}

export fn append_u16(var out BytesBuilder, v UInt) Void {
	out.append_uint16_be((v.to_int() or 0).to_uint16() or 0)
}

fn query_name_length(raw Bytes) UInt {
	n := raw.length()
	if n > 0 and raw.get(n - 1).to_int() == 46 { return n - 1 }

	return n
}

fn append_labels(var out BytesBuilder, raw Bytes, length UInt) Bool {
	var start UInt = 0

	while length > 0 and start <= length {
		var end = start
		while end < length and raw.get(end).to_int() != 46 {
			end += 1
		}

		label := end - start
		if label == 0 or label > DNS_LABEL_LIMIT { return false }

		out.append(label.to_uint8() or 0)
		out.append_bytes(raw.view(start, end))
		start = end + 1
	}

	return true
}

export fn build_query(id UInt, name String, qtype UInt) Bytes? {
	raw := name.view_bytes()
	length := query_name_length(raw)
	if length > DNS_NAME_LIMIT { return null }

	var out = BytesBuilder()
	append_u16(out, id)
	out.append(0x01)
	out.append(0x00)
	append_u16(out, 1)
	append_u16(out, 0)
	append_u16(out, 0)
	append_u16(out, 0)
	if not append_labels(out, raw, length) { return null }

	out.append(0)
	append_u16(out, qtype)
	append_u16(out, 1)
	return out.build()
}

type ReadNameResult {
	text String
	next UInt
}

fn append_label_bytes(var out BytesBuilder, msg Bytes, at, label UInt) Void {
	for i in 0..label {
		b := msg.get(at + 1 + i)

		if b > 0x20 and b < 0x7F { out.append(b) } else { out.append(63) }
	}

	out.append(46)
}

fn label_fits(n, at, label, used UInt) Bool {
	return label < 64 and at + 1 + label <= n and used + label + 1 <= DNS_NAME_LIMIT + 1
}

fn pointer_ok(n, at, hops UInt) Bool {
	return at + 1 < n and hops <= DNS_MAX_HOPS
}

fn name_result(var out BytesBuilder, used, end, at UInt) ReadNameResult {
	if used == 0 { out.append(46) }
	return ReadNameResult(
		text: out.drain_string() or "", next: if end != 0 { end } else { at }
	)
}

fn read_name(msg Bytes, start UInt) ReadNameResult? {
	var out = BytesBuilder()
	var at = start
	var end UInt = 0
	var used UInt = 0
	var hops UInt = 0
	n := msg.length()

	while true {
		if at >= n { return null }

		label := msg.get(at).to_uint64()

		if label == 0 {
			at += 1
			break
		}

		if (label / 64) == 3 {
			hops += 1
			if not pointer_ok(n, at, hops) { return null }

			if end == 0 { end = at + 2 }
			at = (label % 64) * 256 + msg.get(at + 1).to_uint64()
			continue
		}

		if not label_fits(n, at, label, used) { return null }

		append_label_bytes(out, msg, at, label)
		used += label + 1
		at += 1 + label
	}

	return name_result(out, used, end, at)
}

fn lossy_utf8(raw Bytes) String {
	valid := raw.decode_utf8()
	if valid != null { return valid }

	var out = BytesBuilder()
	var at UInt = 0
	n := raw.length()

	while at < n {
		scalar := decode_first(raw, at).scalar()

		if scalar != null {
			out.append_bytes(raw.view(at, at + scalar.width))
			at += scalar.width
		} else {
			out.append(239)
			out.append(191)
			out.append(189)
			at += 1
		}
	}

	return out.drain_string() or ""
}

type ReadRecordOutcome {
	ok, keep Bool
	record DnsRecord
}

fn outcome(ok, keep Bool, move record DnsRecord) ReadRecordOutcome {
	return ReadRecordOutcome(ok: ok, keep: keep, record: record)
}

fn plain_record(kind DnsKind, move value String) DnsRecord {
	return DnsRecord(kind: kind, value: value, priority: 0, weight: 0, port: 0)
}

fn skip_record(kind DnsKind) ReadRecordOutcome {
	return outcome(true, false, plain_record(kind, ""))
}

fn bad_record(kind DnsKind) ReadRecordOutcome {
	return outcome(false, false, plain_record(kind, ""))
}

fn kept_record(move record DnsRecord) ReadRecordOutcome {
	return outcome(true, true, record)
}

fn read_address(
	msg Bytes, qtype UInt, kind DnsKind, data, length UInt
) ReadRecordOutcome {
	v6 := qtype == DNS_AAAA
	want UInt := if v6 { 16 } else { 4 }
	if length != want { return skip_record(kind) }

	addr := ip_text(ParsedIp(v6: v6, bytes: msg.view(data, data + length).clone()))
	return kept_record(plain_record(kind, addr))
}

fn read_target(msg Bytes, kind DnsKind, data UInt) ReadRecordOutcome {
	rn := read_name(msg, data)
	if rn == null { return bad_record(kind) }

	return kept_record(plain_record(kind, rn.text))
}

fn read_mx(msg Bytes, kind DnsKind, data, length UInt) ReadRecordOutcome {
	if length < 3 { return skip_record(kind) }

	prio := get_u16(msg, data)
	rn := read_name(msg, data + 2)
	if rn == null { return bad_record(kind) }

	return kept_record(DnsRecord(
		kind: kind, value: rn.text, priority: prio.to_int() or 0, weight: 0, port: 0
	))
}

fn read_srv(msg Bytes, kind DnsKind, data, length UInt) ReadRecordOutcome {
	if length < 7 { return skip_record(kind) }

	prio := get_u16(msg, data)
	weight := get_u16(msg, data + 2)
	port := get_u16(msg, data + 4)
	rn := read_name(msg, data + 6)
	if rn == null { return bad_record(kind) }

	return kept_record(DnsRecord(
		kind: kind, value: rn.text, priority: prio.to_int() or 0,
		weight: weight.to_int() or 0, port: port.to_int() or 0
	))
}

// TXT: length-prefixed chunks, joined then decoded as lossy UTF-8.
fn read_txt(msg Bytes, kind DnsKind, data, length UInt) ReadRecordOutcome {
	var joined = BytesBuilder()
	var i UInt = 0

	while i < length {
		piece := msg.get(data + i).to_uint64()
		if i + 1 + piece > length { return bad_record(kind) }

		joined.append_bytes(msg.view(data + i + 1, data + i + 1 + piece))
		i += 1 + piece
	}

	return kept_record(plain_record(kind, lossy_utf8(joined.build())))
}

fn read_record(
	msg Bytes, qtype UInt, kind DnsKind, data, length UInt
) ReadRecordOutcome {
	if qtype == DNS_A or qtype == DNS_AAAA {
		return read_address(msg, qtype, kind, data, length)
	}
	if qtype == DNS_NS or qtype == DNS_CNAME or qtype == DNS_PTR {
		return read_target(msg, kind, data)
	}
	if qtype == DNS_MX { return read_mx(msg, kind, data, length) }
	if qtype == DNS_SRV { return read_srv(msg, kind, data, length) }

	return read_txt(msg, kind, data, length)
}

export type DnsAnswer {
	id UInt
	truncated Bool
	rcode UInt
	records List[DnsRecord]
}

fn skip_questions(msg Bytes, count, start UInt) UInt? {
	var at = start

	for _q in 0..count {
		skipped := read_name(msg, at)
		if skipped == null { return null }

		at = skipped.next + 4
	}

	return at
}

// Reads one answer starting at `at`; returns the offset after it, or null when
// the message is malformed.
fn read_answer(
	msg Bytes, qtype UInt, kind DnsKind, at UInt, var records List[DnsRecord]
) UInt? {
	n := msg.length()
	named := read_name(msg, at)
	if named == null or named.next + 10 > n { return null }

	next := named.next
	record_type := get_u16(msg, next)
	length := get_u16(msg, next + 8)
	data := next + 10
	if data + length > n { return null }
	if record_type != qtype { return data + length }

	rec := read_record(msg, qtype, kind, data, length)
	if not rec.ok { return null }

	if rec.keep { records.append(rec.record) }
	return data + length
}

export fn parse_response(msg Bytes, qtype UInt, kind DnsKind) DnsAnswer? {
	if msg.length() < DNS_HEADER { return null }

	flags := get_u16(msg, 2)
	if (flags / 32768) % 2 == 0 { return null }

	skipped := skip_questions(msg, get_u16(msg, 4), DNS_HEADER)
	if skipped == null { return null }

	var at UInt = skipped
	var records List[DnsRecord] = []

	for _a in 0..get_u16(msg, 6) {
		after := read_answer(msg, qtype, kind, at, records)
		if after == null { return null }

		at = after
	}

	return DnsAnswer(
		id: get_u16(msg, 0), truncated: (flags / 512) % 2 == 1, rcode: flags % 16,
		records: records
	)
}

fn hex_digit(v UInt) UInt8 {
	if v < 10 { return (48 + v).to_uint8() or 0 }
	return (87 + v).to_uint8() or 0
}

fn reverse_v4(ip ParsedIp) String {
	var out = BytesBuilder()
	for k in 0..IPV4_LAST + 1 {
		out.append_bytes(f"{ip.bytes.get(IPV4_LAST - k)}.".view_bytes())
	}
	out.append_bytes("in-addr.arpa".view_bytes())
	return out.drain_string() or ""
}

fn reverse_v6(ip ParsedIp) String {
	var out = BytesBuilder()

	for k in 0..IPV6_LAST + 1 {
		v := ip.bytes.get(IPV6_LAST - k).to_uint64()
		out.append(hex_digit(v % 16))
		out.append(46)
		out.append(hex_digit(v / 16))
		out.append(46)
	}

	out.append_bytes("ip6.arpa".view_bytes())
	return out.drain_string() or ""
}

export fn reverse_name(text String) String? {
	parsed := ip_parse(text.view_bytes())
	if parsed == null { return null }

	ip := ip_normalize(parsed)
	if not ip.v6 { return reverse_v4(ip) }

	return reverse_v6(ip)
}
