// conform: tags=testing,tier-io
// conform: phase=test
import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	PromiseOptions, cancel_switch, promise from "@std/concurrency/promise.ms",
	DnsKind from "@std/net/ip.ms",
	Connection,
	Datagram,
	DatagramSocket,
	DnsOptions,
	Listener,
	bind_datagram,
	listen,
	with_resolver from "@std/net/net.ms",
	parse_certificates, verify_certificates from "@std/net/tls.ms",
	expect_equal, expect_error from "@std/test/test.ms",
	milliseconds, timestamp from "@std/time.ms",

	certificate from "./support/certificates.ms",
)

EDGE_PEM := (
	"-----BEGIN CERTIFICATE-----\n"
	+ "MIICVDCCAfugAwIBAgIUf4XB3e/GC3xOReJIN2U49O0cIjgwCgYIKoZIzj0EAwIw\n"
	+ "ezELMAkGA1UEBhMCVVMxETAPBgNVBAoMCE9yZywgSW5jMQwwCgYDVQQLDANEZXYx\n"
	+ "DDAKBgNVBAsMA1NlYzENMAsGA1UEDAwETGVhZDEWMBQGCSqGSIb3DQEJARYHaGlA\n"
	+ "dGVzdDEWMBQGA1UEAwwNI2VkZ2UrYSJcPD47IDAeFw0yNjEyMDgwNDM4MDVaFw0z\n"
	+ "NjEyMDUwNDM4MDVaMHsxCzAJBgNVBAYTAlVTMREwDwYDVQQKDAhPcmcsIEluYzEM\n"
	+ "MAoGA1UECwwDRGV2MQwwCgYDVQQLDANTZWMxDTALBgNVBAwMBExlYWQxFjAUBgkq\n"
	+ "hkiG9w0BCQEWB2hpQHRlc3QxFjAUBgNVBAMMDSNlZGdlK2EiXDw+OyAwWTATBgcq\n"
	+ "hkjOPQIBBggqhkjOPQMBBwNCAAS4s/NmjO99st5E0UhsPUIvi+iamx9tvPPAmJWQ\n"
	+ "+isqKpMBUQ2we184Av+H/YP/QbeEpvcV8AuckDR7sksK+pPZo10wWzAMBgNVHRME\n"
	+ "BTADAQH/MCwGA1UdEQQlMCOCCWVkZ2UudGVzdIcQAAAAAAAAAAAAAAAAAAAAAYcE\n"
	+ "fwAAATAdBgNVHQ4EFgQUYRrSrPEwu3QS9obmEYiDqQ26AY0wCgYIKoZIzj0EAwID\n"
	+ "RwAwRAIgK3wbGPzunJy/g4sVFZtZmHCQYpFk+TqDMdoYywaNwxACIEiYSPZ5B4y1\n"
	+ "GvGiORNtLJbCCXIXdzk8AlrOjCpwi0t/\n"
	+ "-----END CERTIFICATE-----\n"
)

fn u16(b Bytes, at Int) Int {
	return b.get(at).to_int() * 256 + b.get(at + 1).to_int()
}

fn put_u16(var out BytesBuilder, v Int) Void {
	out.append(((v / 256) % 256).to_uint8() or 0)
	out.append((v % 256).to_uint8() or 0)
}

fn put_u32(var out BytesBuilder, v Int) Void {
	out.append(((v / 16777216) % 256).to_uint8() or 0)
	out.append(((v / 65536) % 256).to_uint8() or 0)
	out.append(((v / 256) % 256).to_uint8() or 0)
	out.append((v % 256).to_uint8() or 0)
}

type ParsedQuestion {
	qname String
	qtype, qend Int
}

fn parse_question(req Bytes) ParsedQuestion {
	var pos = 12
	var parts List[String] = []
	n := req.length()

	while pos < n {
		len := req.get(pos).to_int()
		pos += 1
		if len == 0 { break }

		parts.append(req.view(pos, pos + len).clone().decode_utf8() or "")
		pos += len
	}

	qtype := u16(req, pos)
	return ParsedQuestion(qname: parts.join("."), qtype: qtype, qend: pos + 4)
}

fn encode_dns_name(name String) Bytes {
	var out = BytesBuilder()

	for label in name.split(".") {
		if label.is_empty() { continue }

		b := label.to_bytes()
		out.append(b.length().to_uint8() or 0)
		out.append_bytes(b)
	}

	out.append(0)
	return out.build()
}

fn append_rr(var out BytesBuilder, rtype Int, rdata Bytes) Void {
	// Compression pointer to question QNAME at byte 12 (0xC00C)
	out.append(0xC0)
	out.append(0x0C)
	put_u16(out, rtype)
	put_u16(out, 1)
	put_u32(out, 60)
	put_u16(out, rdata.length())
	out.append_bytes(rdata)
}

fn build_dns_reply(req Bytes, via_tcp Bool) Bytes {
	q := parse_question(req)
	id := u16(req, 0)
	var out = BytesBuilder()
	put_u16(out, id)

	if q.qname == "trunc.edge.test" and not via_tcp {
		// Response + Recursion Available + TC=1, ANCOUNT=0
		put_u16(out, 0x8380)
		put_u16(out, 1)
		put_u16(out, 0)
		put_u16(out, 0)
		put_u16(out, 0)
		out.append_bytes(req.view(12, q.qend))
		return out.build()
	}

	if q.qname == "missing.edge.test" {
		// NXDOMAIN (rcode = 3)
		put_u16(out, 0x8183)
		put_u16(out, 1)
		put_u16(out, 0)
		put_u16(out, 0)
		put_u16(out, 0)
		out.append_bytes(req.view(12, q.qend))
		return out.build()
	}

	if q.qname == "fail.edge.test" {
		// SERVFAIL (rcode = 2)
		put_u16(out, 0x8182)
		put_u16(out, 1)
		put_u16(out, 0)
		put_u16(out, 0)
		put_u16(out, 0)
		out.append_bytes(req.view(12, q.qend))
		return out.build()
	}

	if q.qname == "empty.edge.test" {
		// NOERROR with 0 answers
		put_u16(out, 0x8180)
		put_u16(out, 1)
		put_u16(out, 0)
		put_u16(out, 0)
		put_u16(out, 0)
		out.append_bytes(req.view(12, q.qend))
		return out.build()
	}

	var rr_list List[Bytes] = []

	if q.qname == "a.edge.test" and q.qtype == 1 {
		rr_list.append(Bytes([192, 0, 2, 1]))
		rr_list.append(Bytes([198, 51, 100, 1]))
	} else if q.qname == "trunc.edge.test" and q.qtype == 1 {
		rr_list.append(Bytes([203, 0, 113, 7]))
	} else if q.qname == "v6.edge.test" and q.qtype == 28 {
		rr_list.append(
			Bytes(
				[
					0x20, 0x01, 0x0d, 0xb8, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1
				]
			)
		)
	} else if q.qname == "cname.edge.test" and q.qtype == 5 {
		rr_list.append(encode_dns_name("target.edge.test"))
	} else if q.qname == "ns.edge.test" and q.qtype == 2 {
		rr_list.append(encode_dns_name("ns1.edge.test"))
	} else if q.qname == "mx.edge.test" and q.qtype == 15 {
		var mx = BytesBuilder()
		put_u16(mx, 10)
		mx.append_bytes(encode_dns_name("mail.edge.test"))
		rr_list.append(mx.build())
	} else if q.qname == "txt.edge.test" and q.qtype == 16 {
		var txt = BytesBuilder()
		p1 := "hi ".to_bytes()
		txt.append(p1.length().to_uint8() or 0)
		txt.append_bytes(p1)

		var p2 = BytesBuilder()
		p2.append_bytes("world".to_bytes())
		p2.append(255)
		p2.append(51)

		p2b := p2.build()
		txt.append(p2b.length().to_uint8() or 0)
		txt.append_bytes(p2b)
		rr_list.append(txt.build())
	} else if q.qname == "5.2.0.192.in-addr.arpa" and q.qtype == 12 {
		rr_list.append(encode_dns_name("ptr.edge.test"))
	} else if (
		q.qname == "1.0.0.0.0.0.0.0.0.0.0.0.0.0.0.0.0.0.0.0.0.0.0.0.0.0.0.0.0.0.0.0.ip6.arpa"
		and q.qtype == 12
	) {
		rr_list.append(encode_dns_name("v6ptr.edge.test"))
	} else if q.qname == "_svc._tcp.edge.test" and q.qtype == 33 {
		var srv = BytesBuilder()
		put_u16(srv, 5)
		put_u16(srv, 10)
		put_u16(srv, 8443)
		srv.append_bytes(encode_dns_name("srv.edge.test"))
		rr_list.append(srv.build())
	}

	put_u16(out, 0x8180)
	put_u16(out, 1)
	put_u16(out, rr_list.length())
	put_u16(out, 0)
	put_u16(out, 0)
	out.append_bytes(req.view(12, q.qend))
	for rdata in rr_list {
		append_rr(out, q.qtype, rdata)
	}
	return out.build()
}

// ms: allow_effect std.clock.read
fn serve_udp_until_quit(var udp DatagramSocket) Void! {
	while true {
		dgram := udp.input.next()?
		if dgram == null { break }

		q := parse_question(dgram.data)
		reply := build_dns_reply(dgram.data, false)
		udp.output.write(Datagram(address: dgram.address, data: reply))?
		if q.qname == "quit.edge.test" { break }
	}
}

// ms: allow_effect std.clock.read
fn read_exact_tcp(var conn Connection, var buf BytesBuilder, need Int) Bytes?! {
	while buf.length() < need {
		chunk := conn.input.next()?
		if chunk == null { return ok(null) }

		buf.append_bytes(chunk)
	}

	all := buf.drain()
	head := all.view(0, need).clone()
	if all.length() > need {
		buf.append_bytes(all.view(need, all.length()))
	}
	return ok(head)
}

// ms: allow_effect std.clock.read
fn serve_tcp_loop(listener Listener) Void! {
	while true {
		var conn = listener.accept(null).wait()?
		var buf = BytesBuilder()
		head := read_exact_tcp(conn, buf, 2)?
		if head == null { continue }

		qlen := u16(head, 0)
		req := read_exact_tcp(conn, buf, qlen)?
		if req == null { continue }

		reply := build_dns_reply(req, true)
		var out = BytesBuilder()
		put_u16(out, reply.length())
		out.append_bytes(reply)
		conn.output.write(out.build())?
		conn.output.flush()?
	}
}

test "TLS certificate parsing and verification edge cases" {
	neg_err := expect_error(
		parse_certificates(pem: certificate(), max_certificates: -1)
	)?
	expect_equal(neg_err.kind, "EINVAL")?

	hdr_pem := "-----BEGIN CERTIFICATE-----\nHeader: value\nAQID\n-----END CERTIFICATE-----\n"
	hdr_err := expect_error(parse_certificates(pem: hdr_pem))?
	expect_equal(hdr_err.kind, "EBADMSG")?

	bad_der_pem := "-----BEGIN CERTIFICATE-----\nAQID\n-----END CERTIFICATE-----\n"
	der_err := expect_error(parse_certificates(pem: bad_der_pem))?
	expect_equal(der_err.kind, "EBADMSG")?

	empty_ok := parse_certificates(pem: "   \r\n\t ", max_certificates: 0)?
	expect_equal(empty_ok.length(), 0)?

	two_pem := certificate() + "\n" + certificate()
	two := parse_certificates(pem: two_pem)?
	expect_equal(two.length(), 2)?

	over_err := expect_error(parse_certificates(pem: two_pem, max_certificates: 1))?
	expect_equal(over_err.kind, "EOVERFLOW")?

	// DN escaping (+, quotes, backslash, <, >, ;, leading #, trailing space),
	// multi-value RDN (+), and unknown OID (#13 vs #0c hex DER encoding).
	parsed_edge := parse_certificates(pem: EDGE_PEM)?
	expect_equal(parsed_edge.length(), 1)?
	expect_equal(
		parsed_edge[0].subject,
		"CN=\\#edge\\+a\\\"\\\\\\<\\>\\;\\ ,OU=Dev+OU=Sec,O=Org\\, Inc,C=US,1.2.840.113549.1.9.1=#0c0768694074657374,2.5.4.12=#13044c656164",
	)?
	expect_equal(parsed_edge[0].dns_names, ["edge.test"])?

	now := timestamp(seconds: 1893456000, nanoseconds: 0)?

	// Valid DNS SAN + valid bracketed IPv6 SAN + non-matching IPv6 SAN -> EAUTH
	void verify_certificates(EDGE_PEM, EDGE_PEM, "edge.test", now)?
	void verify_certificates(EDGE_PEM, EDGE_PEM, "[::1]", now)?

	wrong_ip := expect_error(verify_certificates(EDGE_PEM, EDGE_PEM, "[::2]", now))?
	expect_equal(wrong_ip.kind, "EAUTH")?

	empty_name := expect_error(verify_certificates(EDGE_PEM, EDGE_PEM, "", now))?
	expect_equal(empty_name.kind, "EINVAL")?

	empty_chain := expect_error(verify_certificates("  \n", EDGE_PEM, "edge.test", now))?
	expect_equal(empty_chain.kind, "EBADMSG")?

	bad_der_v := expect_error(
		verify_certificates(bad_der_pem, EDGE_PEM, "edge.test", now)
	)?
	expect_equal(bad_der_v.kind, "EAUTH")?
}

// ms: allow_effect std.net.resolve
// ms: allow_effect std.net.connect
// ms: allow_effect std.clock.read
fn run_dns_queries_inner(server_addr String) Void! {
	var net = with_resolver(server_addr)?

	// A, AAAA, CNAME, NS, MX, TXT, PTR (v4 + v6), SRV
	a_recs := net.resolve_dns("a.edge.test", DnsKind.A)?
	expect_equal(a_recs.length(), 2)?
	expect_equal(a_recs[0].value, "192.0.2.1")?
	expect_equal(a_recs[1].value, "198.51.100.1")?

	a_max := net.resolve_dns("a.edge.test", DnsKind.A, DnsOptions(max_records: 1))?
	expect_equal(a_max.length(), 1)?
	expect_equal(a_max[0].value, "192.0.2.1")?

	v6_recs := net.resolve_dns("v6.edge.test", DnsKind.AAAA)?
	expect_equal(v6_recs.length(), 1)?
	expect_equal(v6_recs[0].value, "2001:db8::1")?

	cn_recs := net.resolve_dns("cname.edge.test", DnsKind.CNAME)?
	expect_equal(cn_recs[0].value, "target.edge.test.")?

	ns_recs := net.resolve_dns("ns.edge.test", DnsKind.NS)?
	expect_equal(ns_recs[0].value, "ns1.edge.test.")?

	mx_recs := net.resolve_dns("mx.edge.test", DnsKind.MX)?
	expect_equal(mx_recs[0].priority, 10)?
	expect_equal(mx_recs[0].value, "mail.edge.test.")?

	txt_recs := net.resolve_dns("txt.edge.test", DnsKind.TXT)?
	expect_equal(txt_recs[0].value, "hi world\u{fffd}3")?

	ptr_v4 := net.resolve_dns("192.0.2.5", DnsKind.PTR)?
	expect_equal(ptr_v4[0].value, "ptr.edge.test.")?

	ptr_v6 := net.resolve_dns("::1", DnsKind.PTR)?
	expect_equal(ptr_v6[0].value, "v6ptr.edge.test.")?

	srv_recs := net.resolve_dns("_svc._tcp.edge.test", DnsKind.SRV)?
	expect_equal(srv_recs[0].priority, 5)?
	expect_equal(srv_recs[0].weight, 10)?
	expect_equal(srv_recs[0].port, 8443)?
	expect_equal(srv_recs[0].value, "srv.edge.test.")?

	// UDP TC=1 truncation -> TCP fallback
	trunc_recs := net.resolve_dns("trunc.edge.test", DnsKind.A)?
	expect_equal(trunc_recs.length(), 1)?
	expect_equal(trunc_recs[0].value, "203.0.113.7")?

	// NXDOMAIN, NOERROR empty, SERVFAIL
	nxd := expect_error(net.resolve_dns("missing.edge.test", DnsKind.A))?
	expect_equal(nxd.kind, "EIO")?
	expect_equal(nxd.message, "cannot resolve host")?

	emp := net.resolve_dns("empty.edge.test", DnsKind.A)?
	expect_equal(emp.length(), 0)?

	srv_fail := expect_error(
		net.resolve_dns(
			"fail.edge.test",
			DnsKind.A,
			DnsOptions(timeout: milliseconds(500)),
		)
	)?
	expect_equal(srv_fail.kind, "EIO")?
	expect_equal(srv_fail.message, "DNS server refused the query")?

	// Network restriction: EACCES + CIDR filtering + EINVAL + EBADF
	rnet := net.restrict(hosts: ["a.edge.test"], cidrs: ["192.0.2.0/24"])?
	denied := expect_error(rnet.resolve_dns("other.edge.test", DnsKind.A))?
	expect_equal(denied.kind, "EACCES")?

	filtered := rnet.resolve_dns("a.edge.test", DnsKind.A)?
	expect_equal(filtered.length(), 1)?
	expect_equal(filtered[0].value, "192.0.2.1")?

	e_empty := expect_error(net.resolve_dns("", DnsKind.A))?
	expect_equal(e_empty.kind, "EINVAL")?

	e_nul := expect_error(net.resolve_dns("bad\u{0000}name", DnsKind.A))?
	expect_equal(e_nul.kind, "EINVAL")?

	e_neg := expect_error(
		net.resolve_dns("a.edge.test", DnsKind.A, DnsOptions(max_records: -1))
	)?
	expect_equal(e_neg.kind, "EINVAL")?
	void net.close()

	e_closed := expect_error(rnet.resolve_dns("a.edge.test", DnsKind.A))?
	expect_equal(e_closed.kind, "EBADF")?
}

// ms: allow_effect std.net.resolve
// ms: allow_effect std.net.connect
// ms: allow_effect std.clock.read
fn run_dns_queries(server_addr String) Void! {
	res := run_dns_queries_inner(server_addr)
	stopper := with_resolver(server_addr)

	if stopper.is_ok() {
		s := stopper.get()
		void s.resolve_dns(
			"quit.edge.test",
			DnsKind.TXT,
			DnsOptions(timeout: milliseconds(500)),
		)
	}

	return res
}

test "DNS client record types, TCP fallback, rcodes, and network filter" {
	tcp := listen("127.0.0.1:0")?
	server_addr := tcp.address()
	var udp = bind_datagram(server_addr)?
	stop := cancel_switch()
	tcp_task := promise(
		() => serve_tcp_loop(tcp),
		options: PromiseOptions(cancel: stop.signal()),
	)
	client_task := promise(
		() => run_dns_queries(server_addr),
		options: PromiseOptions(cancel: stop.signal()),
	)
	serve_udp_until_quit(udp)?
	client_task.wait()?
	stop.cancel()
	void tcp_task.wait()
}
// expect-exit: 0
// expect-tests: passed=2 failed=0
