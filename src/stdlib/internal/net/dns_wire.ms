import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	DnsKind, DnsRecord from "@std/net/ip.ms",

	lossy_utf8 from "@std/internal/fs/fs.ms",
	ParsedIp, ip_normalize, ip_parse, ip_text,
	join_host_port from "@std/internal/net/ip.ms",
	hex_lower_char from "@std/internal/text/ascii.ms",
)

export type DnsConfig {
	servers, search List[String] = []
	ndots UInt = 1
}

fn is_blank(b UInt8) Bool {
	return b == b' ' or b == b'\t' or b == b'\r'
}

type WordResult {
	word Bytes
	next UInt
}

fn next_word(line &Bytes, start UInt) WordResult? {
	var at UInt = start
	n := line.length()
	while at < n and is_blank(line[at]) { at += 1 }
	if at >= n { return null }

	wstart := at
	while at < n and not is_blank(line[at]) { at += 1 }
	return WordResult(word: line.view(wstart, at).clone(), next: at)
}

fn add_server(var servers &List[String], address &Bytes) Void {
	zone := address.index_of_byte(b'%') or address.length()
	host := address.view(0, zone)
	if ip_parse(host) == null { return }

	host_str := host.decode_utf8() or ""
	servers.append(join_host_port(host_str, 53))
}

// Parses the digits after `ndots:`, capped like the system resolver.
fn ndots_value(word &Bytes, from UInt) UInt {
	var value UInt = 0

	for i in from..word.length() {
		b := word.get(i)
		if b < b'0' or b > b'9' { break }

		value = value * 10 + (b - b'0').to_uint64()
		if value >= 15 { return 15 }
	}

	return value
}

fn read_options_ndots(line &Bytes, start, cur_ndots UInt) UInt {
	var ndots = cur_ndots
	var at UInt = start
	prefix := "ndots:".view_bytes()

	while true {
		w := next_word(line, at)
		if w == null { break }

		at = w.next

		word := w.word
		if word.length() > prefix.length() and word.view(0, prefix.length()) == prefix {
			ndots = ndots_value(word, prefix.length())
		}
	}

	return ndots
}

fn trimmed_dot_len(raw &Bytes) UInt {
	n := raw.length()
	return if n > 0 and raw.get(n - 1) == b'.' { n - 1 } else { n }
}

fn read_search(line &Bytes, start UInt) List[String] {
	var search List[String] = []
	var at UInt = start

	while true {
		w := next_word(line, at)
		if w == null { break }

		at = w.next

		len := trimmed_dot_len(w.word)
		if len > 0 { search.append(w.word.view(0, len).decode_utf8() or "") }
	}

	return search
}

fn apply_line(var config &DnsConfig, raw &Bytes) Void {
	n := raw.length()
	hash := raw.index_of_byte(b'#', 0) or n
	semi := raw.index_of_byte(b';', 0) or n
	line := raw.view(0, if hash < semi { hash } else { semi })
	k := next_word(line, 0)
	if k == null { return }

	key := k.word

	if key == "nameserver".view_bytes() {
		w := next_word(line, k.next)
		if w != null { add_server(config.servers, w.word) }
	} else if key == "search".view_bytes() or key == "domain".view_bytes() {
		config.search = read_search(line, k.next)
	} else if key == "options".view_bytes() {
		config.ndots = read_options_ndots(line, k.next, config.ndots)
	}
}

export fn parse_resolv_conf(text &Bytes) DnsConfig {
	var config = DnsConfig()
	n := text.length()
	var line_start UInt = 0

	while line_start < n {
		end := text.index_of_byte(b'\n', line_start) or text.length()
		apply_line(config, text.view(line_start, end))
		line_start = end + 1
	}

	return config
}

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
	return match kind {
		A => DNS_A
		AAAA => DNS_AAAA
		CNAME => DNS_CNAME
		MX => DNS_MX
		NS => DNS_NS
		TXT => DNS_TXT
		PTR => DNS_PTR
		SRV => DNS_SRV
	}
}

export fn append_u16(var out &BytesBuilder, v UInt) Void {
	out.append_uint16_be(v.to_uint16_wrapping())
}

fn append_labels(var out &BytesBuilder, raw &Bytes, length UInt) Bool {
	var start UInt = 0

	while length > 0 and start <= length {
		end := raw.view(0, length).index_of_byte(b'.', start) or length
		label := end - start
		if label == 0 or label > DNS_LABEL_LIMIT { return false }

		out.append(label.to_uint8_wrapping())
		out.append_bytes(raw.view(start, end))
		start = end + 1
	}

	return true
}

export fn build_query(id UInt, name &String, qtype UInt) Bytes? {
	raw := name.view_bytes()
	length := trimmed_dot_len(raw)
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

fn append_label_bytes(var out &BytesBuilder, msg &Bytes, at, label UInt) Void {
	for i in 0..label {
		b := msg.get(at + 1 + i)

		if b > 0x20 and b < 0x7F { out.append(b) } else { out.append(b'?') }
	}

	out.append(b'.')
}

fn label_fits(n, at, label, used UInt) Bool {
	return label < 64 and at + 1 + label <= n and used + label + 1 <= DNS_NAME_LIMIT + 1
}

fn pointer_ok(n, at, hops UInt) Bool {
	return at + 1 < n and hops <= DNS_MAX_HOPS
}

fn name_result(var out &BytesBuilder, used, end, at UInt) ReadNameResult {
	if used == 0 { out.append(b'.') }
	return ReadNameResult(
		text: out.drain().decode_utf8() or "", next: if end != 0 { end } else { at }
	)
}

fn read_name(msg &Bytes, start UInt) ReadNameResult? {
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

enum RecordRead {
	Keep(record DnsRecord)
	Skip
	Bad
}

fn plain_record(kind DnsKind, value String) DnsRecord {
	return DnsRecord(kind: kind, value: value, priority: 0, weight: 0, port: 0)
}

fn read_address(msg &Bytes, qtype UInt, kind DnsKind, data, length UInt) RecordRead {
	v6 := qtype == DNS_AAAA
	want UInt := if v6 { 16 } else { 4 }
	if length != want { return RecordRead.Skip }

	addr := ip_text(ParsedIp(v6: v6, bytes: msg.view(data, data + length).clone()))
	return RecordRead.Keep(plain_record(kind, addr))
}

fn read_target(msg &Bytes, kind DnsKind, data, length UInt) RecordRead {
	rn := read_name(msg, data)
	if rn == null or rn.next > data + length { return RecordRead.Bad }

	return RecordRead.Keep(plain_record(kind, rn.text))
}

fn read_mx(msg &Bytes, kind DnsKind, data, length UInt) RecordRead {
	if length < 3 { return RecordRead.Skip }

	prio := msg.uint16_be(data).get_or(0)
	rn := read_name(msg, data + 2)
	if rn == null or rn.next > data + length { return RecordRead.Bad }

	return RecordRead.Keep(
		DnsRecord(
			kind: kind, value: rn.text, priority: prio, weight: 0, port: 0
		)
	)
}

fn read_srv(msg &Bytes, kind DnsKind, data, length UInt) RecordRead {
	if length < 7 { return RecordRead.Skip }

	prio := msg.uint16_be(data).get_or(0)
	weight := msg.uint16_be(data + 2).get_or(0)
	port := msg.uint16_be(data + 4).get_or(0)
	rn := read_name(msg, data + 6)
	if rn == null or rn.next > data + length { return RecordRead.Bad }

	return RecordRead.Keep(DnsRecord(
		kind: kind, value: rn.text, priority: prio, weight: weight, port: port
	))
}

// TXT: length-prefixed chunks, joined then decoded as lossy UTF-8.
fn read_txt(msg &Bytes, kind DnsKind, data, length UInt) RecordRead {
	var joined = BytesBuilder()
	var i UInt = 0

	while i < length {
		piece := msg.get(data + i).to_uint64()
		if i + 1 + piece > length { return RecordRead.Bad }

		joined.append_bytes(msg.view(data + i + 1, data + i + 1 + piece))
		i += 1 + piece
	}

	return RecordRead.Keep(plain_record(kind, lossy_utf8(joined.build())))
}

fn read_record(msg &Bytes, qtype UInt, kind DnsKind, data, length UInt) RecordRead {
	if qtype == DNS_A or qtype == DNS_AAAA {
		return read_address(msg, qtype, kind, data, length)
	}
	if qtype == DNS_NS or qtype == DNS_CNAME or qtype == DNS_PTR {
		return read_target(msg, kind, data, length)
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

fn skip_questions(msg &Bytes, count, start UInt) UInt? {
	var at = start

	for _q in 0..count {
		skipped := read_name(msg, at)
		if skipped == null or skipped.next + 4 > msg.length() { return null }

		at = skipped.next + 4
	}

	return at
}

// Reads one answer starting at `at`; returns the offset after it, or null when
// the message is malformed.
fn read_answer(
	msg &Bytes, qtype UInt, kind DnsKind, at UInt, var records &List[DnsRecord]
) UInt? {
	n := msg.length()
	named := read_name(msg, at)
	if named == null or named.next + 10 > n { return null }

	next := named.next
	record_type := msg.uint16_be(next).to_optional()?.to_uint64()
	length := msg.uint16_be(next + 8).to_optional()?.to_uint64()
	data := next + 10
	if data + length > n { return null }
	if record_type != qtype { return data + length }

	match read_record(msg, qtype, kind, data, length) {
		Keep(record) => records.append(record)
		Skip => void
		Bad => return null
	}

	return data + length
}

export fn parse_response(msg &Bytes, qtype UInt, kind DnsKind) DnsAnswer? {
	if msg.length() < DNS_HEADER { return null }

	flags := msg.uint16_be(2).to_optional()?.to_uint64()
	if (flags / 32768) % 2 == 0 { return null }

	skipped := skip_questions(
		msg, msg.uint16_be(4).to_optional()?.to_uint64(), DNS_HEADER
	)
	if skipped == null { return null }

	var at UInt = skipped
	var records List[DnsRecord] = []

	for _a in 0..msg.uint16_be(6).to_optional()?.to_uint64() {
		after := read_answer(msg, qtype, kind, at, records)
		if after == null { return null }

		at = after
	}

	return DnsAnswer(
		id: msg.uint16_be(0).to_optional()?.to_uint64(),
		truncated: (flags / 512) % 2 == 1, rcode: flags % 16, records: records
	)
}

fn reverse_v4(ip &ParsedIp) String {
	var out = BytesBuilder()
	for k in 0..IPV4_LAST + 1 {
		out.append_bytes(f"{ip.bytes.get(IPV4_LAST - k)}.".view_bytes())
	}
	out.append_bytes("in-addr.arpa".view_bytes())
	return out.drain().decode_utf8() or ""
}

fn reverse_v6(ip &ParsedIp) String {
	var out = BytesBuilder()
	out.reserve(IPV6_LAST + 1)

	for k in 0..IPV6_LAST + 1 {
		v := ip.bytes.get(IPV6_LAST - k).to_int()
		out.append(hex_lower_char(v % 16))
		out.append(b'.')
		out.append(hex_lower_char(v / 16))
		out.append(b'.')
	}

	out.append_bytes("ip6.arpa".view_bytes())
	return out.drain().decode_utf8() or ""
}

export fn reverse_name(text &String) String? {
	parsed := ip_parse(text.view_bytes())
	if parsed == null { return null }

	ip := ip_normalize(parsed)
	if not ip.v6 { return reverse_v4(ip) }

	return reverse_v6(ip)
}
