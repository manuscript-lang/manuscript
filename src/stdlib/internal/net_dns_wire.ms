import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	decode_first from "@std/data/utf8.ms",
	DnsKind, DnsRecord from "@std/net/ip.ms",

	ParsedIp, ip_normalize, ip_parse, ip_text from "@std/internal/net_ip.ms",
)

export DNS_RCODE_NAME_ERROR := 3
export DNS_UDP_MAX := 4096
DNS_HEADER := 12
DNS_MAX_HOPS := 32
DNS_NAME_LIMIT := 253
DNS_LABEL_LIMIT := 63
DNS_A := 1
DNS_NS := 2
DNS_CNAME := 5
DNS_PTR := 12
DNS_MX := 15
DNS_TXT := 16
DNS_AAAA := 28
DNS_SRV := 33

export fn dns_type_of_kind(kind DnsKind) Int {
	if kind == DnsKind.A { return DNS_A }
	if kind == DnsKind.AAAA { return DNS_AAAA }
	if kind == DnsKind.CNAME { return DNS_CNAME }
	if kind == DnsKind.MX { return DNS_MX }
	if kind == DnsKind.NS { return DNS_NS }
	if kind == DnsKind.TXT { return DNS_TXT }
	if kind == DnsKind.PTR { return DNS_PTR }

	return DNS_SRV
}

export fn get_u16(b Bytes, at Int) Int {
	return b.uint16_be(at).get_or(0).to_int()
}

export fn append_u16(var out BytesBuilder, v Int) Void {
	out.append_uint16_be(v.to_uint16() or 0)
}

fn query_name_length(raw Bytes) Int {
	n := raw.length()
	if n > 0 and raw.get(n - 1).to_int() == 46 { return n - 1 }

	return n
}

fn append_labels(var out BytesBuilder, raw Bytes, length Int) Bool {
	var start = 0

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

export fn build_query(id Int, name String, qtype Int) Bytes? {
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
	next Int
}

fn append_label_bytes(var out BytesBuilder, msg Bytes, at, label Int) Void {
	for i in 0..label {
		b := msg.get(at + 1 + i).to_int()
		out.append((if b > 0x20 and b < 0x7F { b } else { 63 }).to_uint8() or 0)
	}

	out.append(46)
}

fn label_fits(n, at, label, used Int) Bool {
	return label < 64 and at + 1 + label <= n and used + label + 1 <= DNS_NAME_LIMIT + 1
}

fn pointer_ok(n, at, hops Int) Bool {
	return at + 1 < n and hops <= DNS_MAX_HOPS
}

fn name_result(var out BytesBuilder, used, end, at Int) ReadNameResult {
	if used == 0 { out.append(46) }
	return ReadNameResult(
		text: out.drain_string() or "",
		next: if end != 0 { end } else { at },
	)
}

fn read_name(msg Bytes, start Int) ReadNameResult? {
	var out = BytesBuilder()
	var at = start
	var end = 0
	var used = 0
	var hops = 0
	n := msg.length()

	while true {
		if at >= n { return null }

		label := msg.get(at).to_int()

		if label == 0 {
			at += 1
			break
		}

		if (label / 64) == 3 {
			hops += 1
			if not pointer_ok(n, at, hops) { return null }

			if end == 0 { end = at + 2 }
			at = (label % 64) * 256 + msg.get(at + 1).to_int()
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
	var at = 0
	n := raw.length()

	while at < n {
		dec := decode_first(raw, at)

		if scalar := dec {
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
	msg Bytes,
	qtype Int,
	kind DnsKind,
	data,
	length Int,
) ReadRecordOutcome {
	v6 := qtype == DNS_AAAA
	want := if v6 { 16 } else { 4 }
	if length != want { return skip_record(kind) }

	addr := ip_text(ParsedIp(v6: v6, bytes: msg.view(data, data + length).clone()))
	return kept_record(plain_record(kind, addr))
}

fn read_target(msg Bytes, kind DnsKind, data Int) ReadRecordOutcome {
	rn := read_name(msg, data)
	if rn == null { return bad_record(kind) }

	return kept_record(plain_record(kind, rn.text))
}

fn read_mx(msg Bytes, kind DnsKind, data, length Int) ReadRecordOutcome {
	if length < 3 { return skip_record(kind) }

	prio := get_u16(msg, data)
	rn := read_name(msg, data + 2)
	if rn == null { return bad_record(kind) }

	return kept_record(
		DnsRecord(
			kind: kind,
			value: rn.text,
			priority: prio,
			weight: 0,
			port: 0,
		)
	)
}

fn read_srv(msg Bytes, kind DnsKind, data, length Int) ReadRecordOutcome {
	if length < 7 { return skip_record(kind) }

	prio := get_u16(msg, data)
	weight := get_u16(msg, data + 2)
	port := get_u16(msg, data + 4)
	rn := read_name(msg, data + 6)
	if rn == null { return bad_record(kind) }

	return kept_record(
		DnsRecord(
			kind: kind,
			value: rn.text,
			priority: prio,
			weight: weight,
			port: port,
		)
	)
}

// TXT: length-prefixed chunks, joined then decoded as lossy UTF-8.
fn read_txt(msg Bytes, kind DnsKind, data, length Int) ReadRecordOutcome {
	var joined = BytesBuilder()
	var i = 0

	while i < length {
		piece := msg.get(data + i).to_int()
		if i + 1 + piece > length { return bad_record(kind) }

		joined.append_bytes(msg.view(data + i + 1, data + i + 1 + piece))
		i += 1 + piece
	}

	return kept_record(plain_record(kind, lossy_utf8(joined.build())))
}

fn read_record(msg Bytes, qtype Int, kind DnsKind, data, length Int) ReadRecordOutcome {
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
	id Int
	truncated Bool
	rcode Int
	records List[DnsRecord]
}

fn skip_questions(msg Bytes, count, start Int) Int {
	var at = start

	for _q in 0..count {
		skipped := read_name(msg, at)
		if skipped == null { return -1 }

		at = skipped.next + 4
	}

	return at
}

// Reads one answer starting at `at`; returns the offset after it, or -1 when
// the message is malformed.
fn read_answer(
	msg Bytes,
	qtype Int,
	kind DnsKind,
	at Int,
	var records List[DnsRecord],
) Int {
	n := msg.length()
	named := read_name(msg, at)
	if named == null or named.next + 10 > n { return -1 }

	next := named.next
	record_type := get_u16(msg, next)
	length := get_u16(msg, next + 8)
	data := next + 10
	if data + length > n { return -1 }
	if record_type != qtype { return data + length }

	rec := read_record(msg, qtype, kind, data, length)
	if not rec.ok { return -1 }

	if rec.keep { records.append(rec.record) }
	return data + length
}

export fn parse_response(msg Bytes, qtype Int, kind DnsKind) DnsAnswer? {
	if msg.length() < DNS_HEADER { return null }

	flags := get_u16(msg, 2)
	if (flags / 32768) % 2 == 0 { return null }

	var at = skip_questions(msg, get_u16(msg, 4), DNS_HEADER)
	if at < 0 { return null }

	var records List[DnsRecord] = []

	for _a in 0..get_u16(msg, 6) {
		at = read_answer(msg, qtype, kind, at, records)
		if at < 0 { return null }
	}

	return DnsAnswer(
		id: get_u16(msg, 0),
		truncated: (flags / 512) % 2 == 1,
		rcode: flags % 16,
		records: records,
	)
}

fn hex_digit(v Int) Int {
	return if v < 10 { 48 + v } else { 87 + v }
}

fn reverse_v4(ip ParsedIp) String {
	var out = BytesBuilder()
	var i = 3

	while i >= 0 {
		out.append_bytes(f"{ip.bytes.get(i)}.".view_bytes())
		i -= 1
	}

	out.append_bytes("in-addr.arpa".view_bytes())
	return out.drain_string() or ""
}

fn reverse_v6(ip ParsedIp) String {
	var out = BytesBuilder()
	var i = 15

	while i >= 0 {
		v := ip.bytes.get(i).to_int()
		out.append(hex_digit(v % 16).to_uint8() or 0)
		out.append(46)
		out.append(hex_digit(v / 16).to_uint8() or 0)
		out.append(46)
		i -= 1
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
