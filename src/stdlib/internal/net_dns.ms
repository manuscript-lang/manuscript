// ms: allow_effect ffi

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	CInt, CSize, Ptr from "@std/c.ms",
	decode_first from "@std/data/utf8.ms",
	DnsKind, DnsRecord from "@std/net/ip.ms",
	Duration, nanoseconds from "@std/time.ms",

	msrt_bytes_from_ptr from "@std/internal/c_bytes.ms",
	dns_host_config_text from "@std/internal/dns_sys.ms",
	NativeConnection,
	NativeDatagramSocket,
	NativeNetwork,
	msstd_net_connection_close,
	msstd_net_connection_read,
	msstd_net_connection_write_bytes,
	msstd_net_datagram_close,
	msstd_net_datagram_receive,
	msstd_net_datagram_send_bytes,
	msstd_net_network,
	msstd_net_network_allows_host,
	msstd_net_network_allows_ip,
	msstd_net_network_bind_datagram,
	msstd_net_network_close,
	msstd_net_network_connect,
	msstd_net_network_is_open,
	msstd_net_network_lookup_family,
	msstd_net_network_resolver from "@std/internal/net.ms",
	ParsedIp,
	ip_normalize,
	ip_parse,
	ip_text,
	join_host_port,
	parse_port,
	split_host_port from "@std/internal/net_ip.ms",
)

DNS_HEADER := 12
DNS_MAX_HOPS := 32
DNS_NAME_LIMIT := 253
DNS_LABEL_LIMIT := 63
DNS_RCODE_NAME_ERROR := 3
DNS_ATTEMPT_NS := 2000000000
DNS_DEFAULT_TIMEOUT_NS := 5000000000
DNS_UDP_MAX := 4096
DNS_A := 1
DNS_NS := 2
DNS_CNAME := 5
DNS_PTR := 12
DNS_MX := 15
DNS_TXT := 16
DNS_AAAA := 28
DNS_SRV := 33

extern fn malloc(size CSize) Ptr[Void]?

extern fn free(ptr Ptr[Void]?) Void

extern fn RAND_bytes(buf Ptr[Void], num CInt) CInt

extern fn ms_sys_monotonic_ns() Int

fn to_cint(v Int) CInt {
	return v.to_int32() or 0
}

fn to_csize(v Int) CSize {
	return (if v > 0 { v } else { 0 }).to_uint64() or 0
}

type DnsNetGuard {
	net NativeNetwork
}

fn move DnsNetGuard.close() Void! {
	msstd_net_network_close(self.net)
}

type DnsUdpGuard {
	sock NativeDatagramSocket
}

fn move DnsUdpGuard.close() Void! {
	msstd_net_datagram_close(self.sock)
}

type DnsTcpGuard {
	conn NativeConnection
}

fn move DnsTcpGuard.close() Void! {
	msstd_net_connection_close(self.conn)
}

fn invalid_input() Error {
	return Error("invalid input", kind: "EINVAL")
}

fn closed_error() Error {
	return Error("resource is closed", kind: "EBADF")
}

fn permission_denied() Error {
	return Error("permission denied", kind: "EACCES")
}

fn unsupported_error() Error {
	return Error("operation not supported", kind: "ENOTSUP")
}

fn timed_out_error() Error {
	return Error("operation timed out", kind: "ETIMEDOUT")
}

fn io_error(msg String) Error {
	return Error(msg.clone(), kind: "EIO")
}

fn dns_type_of_kind(kind DnsKind) Int {
	if kind == DnsKind.A { return DNS_A }
	if kind == DnsKind.AAAA { return DNS_AAAA }
	if kind == DnsKind.CNAME { return DNS_CNAME }
	if kind == DnsKind.MX { return DNS_MX }
	if kind == DnsKind.NS { return DNS_NS }
	if kind == DnsKind.TXT { return DNS_TXT }
	if kind == DnsKind.PTR { return DNS_PTR }

	return DNS_SRV
}

fn get_u16(b Bytes, at Int) Int {
	return b.get(at).to_int() * 256 + b.get(at + 1).to_int()
}

fn append_u16(var out BytesBuilder, v Int) Void {
	out.append(((v / 256) % 256).to_uint8() or 0)
	out.append((v % 256).to_uint8() or 0)
}

fn build_query(id Int, name String, qtype Int) Bytes? {
	raw := name.view_bytes()
	var length = raw.length()
	if length > 0 and raw.get(
		length - 1
	).to_int() == 46 { length -= 1 }
	if length > DNS_NAME_LIMIT { return null }

	var out = BytesBuilder()
	append_u16(out, id)
	out.append(0x01)
	out.append(0x00)
	append_u16(out, 1)
	append_u16(out, 0)
	append_u16(out, 0)
	append_u16(out, 0)

	var start = 0

	while length > 0 and start <= length {
		var end = start
		while end < length and raw.get(end).to_int() != 46 {
			end += 1
		}

		label := end - start
		if label == 0 or label > DNS_LABEL_LIMIT { return null }

		out.append(label.to_uint8() or 0)
		out.append_bytes(raw.view(start, end))
		start = end + 1
	}

	out.append(0)
	append_u16(out, qtype)
	append_u16(out, 1)
	return out.build()
}

type ReadNameResult {
	text String
	next Int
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
			if at + 1 >= n or hops > DNS_MAX_HOPS { return null }

			if end == 0 { end = at + 2 }
			at = (label % 64) * 256 + msg.get(at + 1).to_int()
			continue
		}

		if label >= 64 or at + 1 + label > n or used + label + 1 > DNS_NAME_LIMIT + 1 {
			return null
		}

		for i in 0..label {
			b := msg.get(at + 1 + i).to_int()
			out.append((if b > 0x20 and b < 0x7F { b } else { 63 }).to_uint8() or 0)
		}

		out.append(46)
		used += label + 1
		at += 1 + label
	}

	if used == 0 { out.append(46) }
	return ReadNameResult(
		text: out.drain_string() or "",
		next: if end != 0 { end } else { at },
	)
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

fn skip_record(kind DnsKind) ReadRecordOutcome {
	return ReadRecordOutcome(
		ok: true,
		keep: false,
		record: DnsRecord(
			kind: kind,
			value: "",
			priority: 0,
			weight: 0,
			port: 0,
		),
	)
}

fn bad_record(kind DnsKind) ReadRecordOutcome {
	return ReadRecordOutcome(
		ok: false,
		keep: false,
		record: DnsRecord(
			kind: kind,
			value: "",
			priority: 0,
			weight: 0,
			port: 0,
		),
	)
}

fn read_record(msg Bytes, qtype Int, kind DnsKind, data, length Int) ReadRecordOutcome {
	if qtype == DNS_A or qtype == DNS_AAAA {
		v6 := qtype == DNS_AAAA
		want := if v6 { 16 } else { 4 }
		if length != want { return skip_record(kind) }

		addr := ip_text(ParsedIp(v6: v6, bytes: msg.view(data, data + length).clone()))
		return ReadRecordOutcome(
			ok: true,
			keep: true,
			record: DnsRecord(
				kind: kind,
				value: addr,
				priority: 0,
				weight: 0,
				port: 0,
			),
		)
	}

	if qtype == DNS_NS or qtype == DNS_CNAME or qtype == DNS_PTR {
		rn := read_name(msg, data)
		if rn == null { return bad_record(kind) }

		return ReadRecordOutcome(
			ok: true,
			keep: true,
			record: DnsRecord(
				kind: kind,
				value: rn.text,
				priority: 0,
				weight: 0,
				port: 0,
			),
		)
	}

	if qtype == DNS_MX {
		if length < 3 { return skip_record(kind) }

		prio := get_u16(msg, data)
		rn := read_name(msg, data + 2)
		if rn == null { return bad_record(kind) }

		return ReadRecordOutcome(
			ok: true,
			keep: true,
			record: DnsRecord(
				kind: kind,
				value: rn.text,
				priority: prio,
				weight: 0,
				port: 0,
			),
		)
	}

	if qtype == DNS_SRV {
		if length < 7 { return skip_record(kind) }

		prio := get_u16(msg, data)
		weight := get_u16(msg, data + 2)
		port := get_u16(msg, data + 4)
		rn := read_name(msg, data + 6)
		if rn == null { return bad_record(kind) }

		return ReadRecordOutcome(
			ok: true,
			keep: true,
			record: DnsRecord(
				kind: kind,
				value: rn.text,
				priority: prio,
				weight: weight,
				port: port,
			),
		)
	}

	// TXT: length-prefixed chunks, joined then decoded as lossy UTF-8.
	var joined = BytesBuilder()
	var i = 0

	while i < length {
		piece := msg.get(data + i).to_int()
		if i + 1 + piece > length { return bad_record(kind) }

		joined.append_bytes(msg.view(data + i + 1, data + i + 1 + piece))
		i += 1 + piece
	}

	return ReadRecordOutcome(
		ok: true,
		keep: true,
		record: DnsRecord(
			kind: kind,
			value: lossy_utf8(joined.build()),
			priority: 0,
			weight: 0,
			port: 0,
		),
	)
}

type DnsAnswer {
	id Int
	truncated Bool
	rcode Int
	records List[DnsRecord]
}

fn parse_response(msg Bytes, qtype Int, kind DnsKind) DnsAnswer? {
	n := msg.length()
	if n < DNS_HEADER { return null }

	flags := get_u16(msg, 2)
	if (flags / 32768) % 2 == 0 { return null }

	id := get_u16(msg, 0)
	truncated := (flags / 512) % 2 == 1
	rcode := flags % 16
	questions := get_u16(msg, 4)
	answers := get_u16(msg, 6)
	var at = DNS_HEADER

	for _q in 0..questions {
		skipped := read_name(msg, at)
		if skipped == null { return null }

		at = skipped.next + 4
	}

	var records List[DnsRecord] = []

	for _a in 0..answers {
		named := read_name(msg, at)
		if named == null or named.next + 10 > n { return null }

		next := named.next
		record_type := get_u16(msg, next)
		length := get_u16(msg, next + 8)
		data := next + 10
		if data + length > n { return null }

		at = data + length

		if record_type == qtype {
			rec := read_record(msg, qtype, kind, data, length)
			if not rec.ok { return null }

			if rec.keep { records.append(rec.record) }
		}
	}

	return DnsAnswer(id: id, truncated: truncated, rcode: rcode, records: records)
}

fn reverse_name(text String) String? {
	parsed := ip_parse(text.view_bytes())
	if parsed == null { return null }

	ip := ip_normalize(parsed)
	var out = BytesBuilder()

	if not ip.v6 {
		var i = 3

		while i >= 0 {
			out.append_bytes(f"{ip.bytes.get(i)}.".view_bytes())
			i -= 1
		}

		out.append_bytes("in-addr.arpa".view_bytes())
		return out.drain_string() or ""
	}

	var i = 15

	while i >= 0 {
		v := ip.bytes.get(i).to_int()
		lo := v % 16
		hi := v / 16
		out.append((if lo < 10 { 48 + lo } else { 87 + lo }).to_uint8() or 0)
		out.append(46)
		out.append((if hi < 10 { 48 + hi } else { 87 + hi }).to_uint8() or 0)
		out.append(46)
		i -= 1
	}

	out.append_bytes("ip6.arpa".view_bytes())
	return out.drain_string() or ""
}

// ---- resolv.conf ----

type DnsConfig {
	servers, search List[String]
	ndots Int
}

fn is_blank(b Int) Bool {
	return b == 32 or b == 9 or b == 13
}

type WordResult {
	word Bytes
	next Int
}

fn next_word(line Bytes, start Int) WordResult? {
	var at = start
	n := line.length()
	while at < n and is_blank(line.get(at).to_int()) { at += 1 }
	if at >= n { return null }

	wstart := at
	while at < n and not is_blank(line.get(at).to_int()) { at += 1 }
	return WordResult(word: line.view(wstart, at).clone(), next: at)
}

fn add_server(var servers List[String], address Bytes) Void {
	var zone = 0
	n := address.length()
	while zone < n and address.get(
		zone
	).to_int() != 37 { zone += 1 }

	host := address.view(0, zone)
	if ip_parse(host) == null { return }

	host_str := host.decode_utf8() or ""
	servers.append(join_host_port(host_str, 53))
}

fn read_options_ndots(line Bytes, start, cur_ndots Int) Int {
	var ndots = cur_ndots
	var at = start
	prefix := "ndots:".view_bytes()

	while true {
		w := next_word(line, at)
		if w == null { break }

		at = w.next

		word := w.word

		if word.length() > prefix.length() and word.view(0, prefix.length()) == prefix {
			var value = 0
			var i = prefix.length()

			while i < word.length() and value < 15 {
				b := word.get(i).to_int()
				if b < 48 or b > 57 { break }

				value = value * 10 + (b - 48)
				i += 1
			}

			ndots = value
		}
	}

	return ndots
}

fn parse_resolv_conf(text Bytes) DnsConfig {
	var servers List[String] = []
	var search List[String] = []
	var ndots = 1
	n := text.length()
	var line_start = 0

	while line_start < n {
		var line_end = line_start
		while line_end < n and text.get(
			line_end
		).to_int() != 10 { line_end += 1 }

		line := text.view(line_start, line_end)
		line_start = line_end + 1

		k := next_word(line, 0)
		if k == null { continue }

		key := k.word

		if key == "nameserver".view_bytes() {
			w := next_word(line, k.next)
			if w != null { add_server(servers, w.word) }
		} else if key == "search".view_bytes() or key == "domain".view_bytes() {
			search = []

			var at = k.next

			while true {
				w := next_word(line, at)
				if w == null { break }

				at = w.next

				word := w.word
				len := (
					if word.length() > 0 and word.get(
						word.length() - 1
					).to_int() == 46 {
						word.length() - 1
					} else {
						word.length()
					}
				)
				if len > 0 {
					search.append(word.view(0, len).clone().decode_utf8() or "")
				}
			}
		} else if key == "options".view_bytes() {
			ndots = read_options_ndots(line, k.next, ndots)
		}
	}

	return DnsConfig(servers: servers, search: search, ndots: ndots)
}

// ---- DNS client ----

fn remaining_ns(deadline Int) Int {
	now := ms_sys_monotonic_ns()
	if now >= deadline { return 0 }

	return deadline - now
}

fn turn_ns(deadline Int) Int {
	left := remaining_ns(deadline)
	if left < DNS_ATTEMPT_NS { return left }

	return DNS_ATTEMPT_NS
}

fn random_u16() Int {
	raw := malloc(to_csize(2))
	if raw == null { return 0 }

	if RAND_bytes(raw, to_cint(2)) != to_cint(1) {
		free(raw)
		return 0
	}

	u8 Ptr[UInt8] := raw
	b := msrt_bytes_from_ptr(u8.as_const(), 2)
	free(raw)
	return get_u16(b, 0)
}

fn same_peer(sender, server String) Bool {
	sa := split_host_port(sender)
	sb := split_host_port(server)
	if sa == null or sb == null { return false }

	pa := parse_port(sa.port)
	pb := parse_port(sb.port)
	if pa == null or pb == null or pa != pb { return false }

	ia := ip_parse(sa.host.view_bytes())
	ib := ip_parse(sb.host.view_bytes())
	if ia == null or ib == null { return false }

	return ia.v6 == ib.v6 and ia.bytes == ib.bytes
}

fn exchange_udp(
	dns_net NativeNetwork,
	server String,
	query Bytes,
	id,
	deadline Int,
) Bytes! {
	hp := split_host_port(server)
	if hp == null { return error(invalid_input()) }

	ip := ip_parse(hp.host.view_bytes())
	if ip == null { return error(invalid_input()) }

	bind_addr := if ip.v6 { "[::]:0" } else { "0.0.0.0:0" }
	udp := DnsUdpGuard(sock: msstd_net_network_bind_datagram(dns_net, bind_addr)?)
	msstd_net_datagram_send_bytes(
		udp.sock,
		query,
		server,
		nanoseconds(turn_ns(deadline)),
	)?

	while true {
		wire := msstd_net_datagram_receive(
			udp.sock,
			DNS_UDP_MAX,
			nanoseconds(turn_ns(deadline)),
		)?
		if (
			wire.data.length() >= 2
			and same_peer(wire.address, server)
			and get_u16(wire.data, 0) == id
		) {
			return ok(wire.data)
		}
	}
}

fn read_exact(conn NativeConnection, count, deadline Int) Bytes! {
	var out = BytesBuilder()

	while out.length() < count {
		need := count - out.length()
		chunk := msstd_net_connection_read(
			conn,
			need,
			nanoseconds(remaining_ns(deadline)),
		)?
		if chunk == null or chunk.is_empty() { return error(closed_error()) }

		out.append_bytes(chunk)
	}

	return ok(out.build())
}

fn exchange_tcp(
	dns_net NativeNetwork,
	server String,
	query Bytes,
	deadline Int,
) Bytes! {
	tcp := DnsTcpGuard(
		conn: msstd_net_network_connect(
			dns_net,
			server,
			nanoseconds(remaining_ns(deadline)),
		)?
	)
	var framed = BytesBuilder()
	append_u16(framed, query.length())
	framed.append_bytes(query)
	msstd_net_connection_write_bytes(
		tcp.conn,
		framed.build(),
		nanoseconds(remaining_ns(deadline)),
	)?

	head := read_exact(tcp.conn, 2, deadline)?
	rlen := get_u16(head, 0)
	return read_exact(tcp.conn, rlen, deadline)
}

fn ask_server(
	dns_net NativeNetwork,
	server,
	name String,
	qtype Int,
	kind DnsKind,
	deadline Int,
) DnsAnswer! {
	id := random_u16()
	query := build_query(id, name, qtype)
	if query == null { return error(invalid_input()) }

	reply := exchange_udp(dns_net, server, query, id, deadline)?
	parsed := parse_response(reply, qtype, kind)
	if parsed != null and not parsed.truncated { return ok(parsed) }

	if parsed != null and parsed.truncated {
		tcp_reply := exchange_tcp(dns_net, server, query, deadline)?
		tcp_parsed := parse_response(tcp_reply, qtype, kind)
		if tcp_parsed == null { return error(io_error("malformed DNS response")) }

		return ok(tcp_parsed)
	}

	return error(io_error("malformed DNS response"))
}

type AskServersOutcome {
	exists Bool
	records List[DnsRecord]
}

fn ask_servers(
	dns_net NativeNetwork,
	servers List[String],
	name String,
	qtype Int,
	kind DnsKind,
	deadline Int,
) AskServersOutcome! {
	var last_err = io_error("DNS query failed")

	for server in servers {
		if remaining_ns(deadline) <= 0 { break }

		ans_res := ask_server(dns_net, server, name, qtype, kind, deadline)

		if ans_res.is_ok() {
			ans := ans_res.get()

			if ans.rcode != 0 and ans.rcode != DNS_RCODE_NAME_ERROR {
				last_err = io_error("DNS server refused the query")
				continue
			}

			return ok(AskServersOutcome(exists: ans.rcode == 0, records: ans.records))
		}

		last_err = ans_res.err().clone()

		ek := last_err.kind.clone() or ""
		if ek == "EINVAL" or ek == "EBADF" { break }
	}

	ek := last_err.kind.clone() or ""
	if remaining_ns(deadline) == 0 and ek != "EINVAL" {
		return error(timed_out_error())
	}

	return error(last_err)
}

fn candidate_names(name String, config DnsConfig) List[String] {
	raw := name.view_bytes()
	var dots = 0
	for i in 0..raw.length() {
		if raw.get(
			i
		).to_int() == 46 { dots += 1 }
	}

	rooted := raw.length() > 0 and raw.get(raw.length() - 1).to_int() == 46
	first := rooted or dots >= config.ndots
	var out List[String] = []
	if first { out.append(name.clone()) }
	if not rooted {
		for suffix in config.search {
			out.append(f"{name}.{suffix}")
		}
	}
	if not first { out.append(name.clone()) }
	return out
}

fn dns_resolve(server, name String, kind DnsKind, timeout_ns Int) List[DnsRecord]! {
	qtype := dns_type_of_kind(kind)
	budget := if timeout_ns < 0 { DNS_DEFAULT_TIMEOUT_NS } else { timeout_ns }
	deadline := ms_sys_monotonic_ns() + budget
	var config = DnsConfig(servers: [], search: [], ndots: 1)

	if not server.is_empty() {
		config.servers.append(server.clone())
		config.ndots = 0
	} else {
		config = parse_resolv_conf(dns_host_config_text())
	}

	if config.servers.is_empty() { return error(unsupported_error()) }

	var names List[String] = []

	if kind == DnsKind.PTR {
		arpa := reverse_name(name)

		if arpa != null {
			names.append(arpa)
		} else {
			names = candidate_names(name, config)
		}
	} else {
		names = candidate_names(name, config)
	}

	dns_net := DnsNetGuard(net: msstd_net_network())
	var found = false

	for i in 0..names.length() {
		outcome := ask_servers(
			dns_net.net,
			config.servers,
			names[i],
			qtype,
			kind,
			deadline,
		)?
		if outcome.exists { found = true }
		if (
			not outcome.records.is_empty()
			or (outcome.exists and i + 1 == names.length())
		) {
			return ok(outcome.records)
		}
	}

	if found { return ok([]) }

	return error(io_error("cannot resolve host"))
}

export fn net_resolve_dns(
	net NativeNetwork,
	name String,
	kind DnsKind,
	max_records Int?,
	timeout Duration?,
) List[DnsRecord]! {
	if not msstd_net_network_is_open(net) { return error(closed_error()) }
	if (
		name.is_empty()
		or name.view_bytes().index_of_byte(0) != null
		or (max_records != null and max_records < 0)
	) {
		return error(invalid_input())
	}
	if kind != DnsKind.PTR and not msstd_net_network_allows_host(net, name) {
		return error(permission_denied())
	}

	resolver := msstd_net_network_resolver(net)
	addresses := kind == DnsKind.A or kind == DnsKind.AAAA

	if addresses and resolver.is_empty() {
		family := if kind == DnsKind.A { 4 } else { 6 }
		addrs := msstd_net_network_lookup_family(
			net,
			name,
			family,
			max_records,
			timeout,
		)?
		return ok(
			addrs.map(
				addr => DnsRecord(
					kind: kind,
					value: addr.clone(),
					priority: 0,
					weight: 0,
					port: 0,
				)
			)
		)
	}

	var timeout_ns = -1

	if timeout != null {
		tns := timeout.to_nanoseconds()
		if tns >= 0 { timeout_ns = tns }
	}

	found := dns_resolve(resolver, name, kind, timeout_ns)?
	var kept List[DnsRecord] = []

	for rec in found {
		if max_records != null and kept.length() >= max_records { break }
		if (
			(rec.kind == DnsKind.A or rec.kind == DnsKind.AAAA)
			and not msstd_net_network_allows_ip(
				net,
				rec.value,
				rec.kind == DnsKind.AAAA,
			)
		) {
			continue
		}

		kept.append(rec)
	}

	return ok(kept)
}
