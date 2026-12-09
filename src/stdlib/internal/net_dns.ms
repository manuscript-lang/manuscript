// ms: allow_effect ffi

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	CInt, CSize, Ptr from "@std/c.ms",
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
	msstd_net_network,
	msstd_net_network_close,
	msstd_net_network_is_open,
	msstd_net_network_resolver from "@std/internal/net.ms",
	DnsConfig, parse_resolv_conf from "@std/internal/net_dns_conf.ms",
	DNS_RCODE_NAME_ERROR,
	DNS_UDP_MAX,
	DnsAnswer,
	append_u16,
	build_query,
	dns_type_of_kind,
	get_u16,
	parse_response,
	reverse_name from "@std/internal/net_dns_wire.ms",
	ip_parse, parse_port, split_host_port from "@std/internal/net_ip.ms",
	net_allows_host,
	net_allows_ip_str,
	net_bind_datagram,
	net_connect,
	net_datagram_send,
	net_lookup_family from "@std/internal/net_rt.ms",
)

DNS_ATTEMPT_NS := 2000000000
DNS_DEFAULT_TIMEOUT_NS := 5000000000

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

fn is_reply(data Bytes, sender, server String, id Int) Bool {
	return data.length() >= 2 and same_peer(sender, server) and get_u16(data, 0) == id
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
	udp := DnsUdpGuard(sock: net_bind_datagram(dns_net, bind_addr)?)
	net_datagram_send(udp.sock, query, server, nanoseconds(turn_ns(deadline)))?

	while true {
		wire := msstd_net_datagram_receive(
			udp.sock,
			DNS_UDP_MAX,
			nanoseconds(turn_ns(deadline)),
		)?
		if is_reply(wire.data, wire.address, server, id) { return ok(wire.data) }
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
		conn: net_connect(dns_net, server, nanoseconds(remaining_ns(deadline)))?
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

type DnsQuestion {
	qtype Int
	kind DnsKind
}

fn malformed_response() Error {
	return io_error("malformed DNS response")
}

fn ask_server(
	dns_net NativeNetwork,
	server,
	name String,
	question DnsQuestion,
	deadline Int,
) DnsAnswer! {
	id := random_u16()
	query := build_query(id, name, question.qtype)
	if query == null { return error(invalid_input()) }

	reply := exchange_udp(dns_net, server, query, id, deadline)?
	parsed := parse_response(reply, question.qtype, question.kind)
	if parsed == null { return error(malformed_response()) }
	if not parsed.truncated { return ok(parsed) }

	tcp_reply := exchange_tcp(dns_net, server, query, deadline)?
	tcp_parsed := parse_response(tcp_reply, question.qtype, question.kind)
	if tcp_parsed == null { return error(malformed_response()) }

	return ok(tcp_parsed)
}

type AskServersOutcome {
	exists Bool
	records List[DnsRecord]
}

fn usable_rcode(rcode Int) Bool {
	return rcode == 0 or rcode == DNS_RCODE_NAME_ERROR
}

fn error_kind(err Error) String {
	return err.kind.clone() or ""
}

fn stops_asking(err Error) Bool {
	ek := error_kind(err)
	return ek == "EINVAL" or ek == "EBADF"
}

fn ask_failure(move last_err Error, deadline Int) Error {
	if remaining_ns(deadline) == 0 and error_kind(last_err) != "EINVAL" {
		return timed_out_error()
	}
	return last_err
}

fn ask_servers(
	dns_net NativeNetwork,
	servers List[String],
	name String,
	question DnsQuestion,
	deadline Int,
) AskServersOutcome! {
	var last_err = io_error("DNS query failed")

	for server in servers {
		if remaining_ns(deadline) <= 0 { break }

		ans_res := ask_server(dns_net, server, name, question, deadline)

		if ans_res.is_ok() {
			ans := ans_res.get()
			if usable_rcode(ans.rcode) {
				return ok(
					AskServersOutcome(
						exists: ans.rcode == 0,
						records: ans.records,
					)
				)
			}

			last_err = io_error("DNS server refused the query")
			continue
		}

		last_err = ans_res.err().clone()
		if stops_asking(last_err) { break }
	}

	return error(ask_failure(last_err, deadline))
}

fn count_dots(raw Bytes) Int {
	var dots = 0
	for i in 0..raw.length() {
		if raw.get(i).to_int() == 46 { dots += 1 }
	}
	return dots
}

fn candidate_names(name String, config DnsConfig) List[String] {
	raw := name.view_bytes()
	rooted := raw.length() > 0 and raw.get(raw.length() - 1).to_int() == 46
	first := rooted or count_dots(raw) >= config.ndots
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

fn load_config(server String) DnsConfig {
	if server.is_empty() { return parse_resolv_conf(dns_host_config_text()) }
	return DnsConfig(servers: [server.clone()], search: [], ndots: 0)
}

fn query_names(name String, kind DnsKind, config DnsConfig) List[String] {
	if kind == DnsKind.PTR {
		arpa := reverse_name(name)
		if arpa != null { return [arpa] }
	}

	return candidate_names(name, config)
}

fn query_all(
	dns_net NativeNetwork,
	servers,
	names List[String],
	question DnsQuestion,
	deadline Int,
) List[DnsRecord]! {
	var found = false

	for i in 0..names.length() {
		outcome := ask_servers(dns_net, servers, names[i], question, deadline)?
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

fn dns_resolve(server, name String, kind DnsKind, timeout_ns Int) List[DnsRecord]! {
	budget := if timeout_ns < 0 { DNS_DEFAULT_TIMEOUT_NS } else { timeout_ns }
	deadline := ms_sys_monotonic_ns() + budget
	config := load_config(server)
	if config.servers.is_empty() { return error(unsupported_error()) }

	names := query_names(name, kind, config)
	question := DnsQuestion(qtype: dns_type_of_kind(kind), kind: kind)
	dns_net := DnsNetGuard(net: msstd_net_network())
	return query_all(dns_net.net, config.servers, names, question, deadline)
}

fn invalid_request(name String, max_records Int?) Bool {
	return (
		name.is_empty()
		or name.view_bytes().index_of_byte(0) != null
		or (max_records != null and max_records < 0)
	)
}

fn request_error(
	net NativeNetwork,
	name String,
	kind DnsKind,
	max_records Int?,
) Error? {
	if not msstd_net_network_is_open(net) { return closed_error() }
	if invalid_request(name, max_records) { return invalid_input() }
	if kind != DnsKind.PTR and not net_allows_host(net, name) {
		return permission_denied()
	}

	return null
}

fn address_records(addrs List[String], kind DnsKind) List[DnsRecord] {
	return addrs.map(
		addr => DnsRecord(
			kind: kind,
			value: addr.clone(),
			priority: 0,
			weight: 0,
			port: 0,
		)
	)
}

fn timeout_to_ns(timeout Duration?) Int {
	if timeout == null { return -1 }

	tns := timeout.to_nanoseconds()
	return if tns >= 0 { tns } else { -1 }
}

fn is_address_kind(kind DnsKind) Bool {
	return kind == DnsKind.A or kind == DnsKind.AAAA
}

fn keep_record(net NativeNetwork, rec DnsRecord) Bool {
	return not is_address_kind(rec.kind) or net_allows_ip_str(net, rec.value)
}

fn filter_records(
	net NativeNetwork,
	move found List[DnsRecord],
	max_records Int?,
) List[DnsRecord] {
	var kept List[DnsRecord] = []

	for rec in found {
		if max_records != null and kept.length() >= max_records { break }

		if keep_record(net, rec) { kept.append(rec) }
	}

	return kept
}

export fn net_resolve_dns(
	net NativeNetwork,
	name String,
	kind DnsKind,
	max_records Int?,
	timeout Duration?,
) List[DnsRecord]! {
	failure := request_error(net, name, kind, max_records)
	if failure != null { return error(failure) }

	resolver := msstd_net_network_resolver(net)

	if is_address_kind(kind) and resolver.is_empty() {
		family := if kind == DnsKind.A { 4 } else { 6 }
		addrs := net_lookup_family(net, name, family, max_records, timeout)?
		return ok(address_records(addrs, kind))
	}

	found := dns_resolve(resolver, name, kind, timeout_to_ns(timeout))?
	return ok(filter_records(net, found, max_records))
}
