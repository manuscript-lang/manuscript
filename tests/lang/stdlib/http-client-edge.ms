// conform: tags=testing,tier-io
// conform: phase=test
import (
	Bytes from "@std/bytes.ms",
	Placement, PromiseOptions, promise from "@std/concurrency/promise.ms",
	CompressionFormat, compress from "@std/io/archive.ms",
	HttpClient,
	HttpClientOptions,
	HttpExchange,
	HttpHeaders,
	HttpMethod,
	StreamingResponse,
	headers,
	read_body from "@std/net/http.ms",
	Listener, http_client, listen, restrict, serve from "@std/net/net.ms",
	TlsOptions from "@std/net/tls.ms",
	expect_equal, expect_error, expect_ok, expect_true from "@std/test/test.ms",

	read_to_end, recv from "./support/conn.ms",
)

// ms: allow_effect std.net.connect
// ms: allow_effect std.net.listen

fn build_headers(pairs List[List[String]]) HttpHeaders! {
	var h = headers()
	for p in pairs {
		h.append(p[0], p[1])?
	}
	return ok(h)
}

fn redirect_handler(var exchange HttpExchange) Void! {
	p := exchange.path()

	if p == "/301" {
		h := build_headers([["Location", "/echo"]])?
		return exchange.send(301, h, "".to_bytes())
	}

	if p == "/302-head" {
		h := build_headers([["Location", "/head-target"]])?
		return exchange.send(302, h, "".to_bytes())
	}

	if p == "/308" {
		h := build_headers([["Location", "/echo"]])?
		return exchange.send(308, h, "".to_bytes())
	}

	if p == "/loop-a" {
		h := build_headers([["Location", "/loop-b"]])?
		return exchange.send(302, h, "".to_bytes())
	}

	if p == "/loop-b" {
		h := build_headers([["Location", "/loop-a"]])?
		return exchange.send(302, h, "".to_bytes())
	}

	if p == "/bad-loc" {
		h := build_headers([["Location", "http://[::1"]])?
		return exchange.send(302, h, "".to_bytes())
	}

	if p == "/same-ref" {
		h := build_headers([["Location", "/echo"]])?
		return exchange.send(302, h, "".to_bytes())
	}

	if p == "/head-target" {
		ct := exchange.headers().get("X-Method") or ""
		h := build_headers(
			[
				["X-Saw-Method", exchange.method().to_string()],
				["X-Extra", ct],
			]
		)?
		return exchange.send(200, h, "".to_bytes())
	}

	req_body := read_body(exchange)?
	in_hdrs := exchange.headers()
	ct := in_hdrs.get("Content-Type") or ""
	ce := in_hdrs.get("Content-Encoding") or ""
	auth := in_hdrs.get("Authorization") or ""
	cookie := in_hdrs.get("Cookie") or ""
	proxy_auth := in_hdrs.get("Proxy-Authorization") or ""
	referer := in_hdrs.get("Referer") or ""
	body_text := req_body.decode_utf8() or ""
	summary := f"{exchange.method().to_string()}|{ct}|{ce}|{auth}|{cookie}|{proxy_auth}|{referer}|{body_text}"
	return exchange.send(200, headers(), summary.to_bytes())
}

test "redirect policies handle 301/302 HEAD/308, limits, bad Location, and Referer" {
	srv := expect_ok(serve("127.0.0.1:0", redirect_handler))?
	base := f"http://{srv.address()}"
	client := expect_ok(http_client(HttpClientOptions()))?
	var post_h = build_headers(
		[
			["Content-Type", "text/plain"],
			["Content-Encoding", "identity"],
			["Content-Language", "en"],
			["Content-Location", "/src"],
			["Authorization", "Bearer tok"],
			["Cookie", "a=1"],
			["Proxy-Authorization", "Basic p"],
		]
	)?

	// 301 drops body and Content-* headers, keeps same-origin credentials, sets
	// Referer.
	var r301 = expect_ok(
		client.request(
			HttpMethod.Post,
			f"{base}/301",
			headers: post_h.clone(),
			body: "payload",
			max_response_bytes: null,
			timeout: 5.seconds(),
		)
	)?
	t301 := (expect_ok(read_to_end(r301.body))?).decode_utf8() or ""
	expect_equal(t301, f"GET|||Bearer tok|a=1|Basic p|{base}/301|")?
	r301.close()?

	// 302 on HEAD stays HEAD.
	var rhead = expect_ok(
		client.request(
			HttpMethod.Head,
			f"{base}/302-head",
			headers: headers(),
			body: "",
			max_response_bytes: null,
			timeout: 5.seconds(),
		)
	)?
	expect_equal(rhead.metadata.headers.get("X-Saw-Method"), "HEAD")?
	rhead.close()?

	// 308 preserves POST and body + Content-Type.
	var r308 = expect_ok(
		client.request(
			HttpMethod.Post,
			f"{base}/308",
			headers: post_h.clone(),
			body: "kept-body",
			max_response_bytes: null,
			timeout: 5.seconds(),
		)
	)?
	t308 := (expect_ok(read_to_end(r308.body))?).decode_utf8() or ""
	expect_equal(
		t308,
		f"POST|text/plain|identity|Bearer tok|a=1|Basic p|{base}/308|kept-body",
	)?
	r308.close()?

	// Explicit Referer is preserved on redirect.
	var ref_h = build_headers([["Referer", "http://custom.example/page"]])?
	var rref = expect_ok(
		client.request(
			HttpMethod.Get,
			f"{base}/same-ref",
			headers: ref_h,
			body: "",
			max_response_bytes: null,
			timeout: 5.seconds(),
		)
	)?
	tref := (expect_ok(read_to_end(rref.body))?).decode_utf8() or ""
	expect_equal(tref, "GET||||||http://custom.example/page|")?
	rref.close()?

	// max_redirects exceeded and malformed Location fail with EIO.
	capped := expect_ok(http_client(HttpClientOptions(max_redirects: 1)))?
	loop_err := expect_error(
		capped.request(
			HttpMethod.Get,
			f"{base}/loop-a",
			headers: headers(),
			body: "",
			max_response_bytes: null,
			timeout: 5.seconds(),
		)
	)?
	expect_equal(loop_err.kind, "EIO")?

	bad_loc_err := expect_error(
		client.request(
			HttpMethod.Get,
			f"{base}/bad-loc",
			headers: headers(),
			body: "",
			max_response_bytes: null,
			timeout: 5.seconds(),
		)
	)?
	expect_equal(bad_loc_err.kind, "EIO")?
}

test "cross-origin redirect drops credentials and restricted network denies target" {
	target_srv := expect_ok(serve("127.0.0.1:0", redirect_handler))?
	target_base := f"http://{target_srv.address()}"

	fn cross_handler(var exchange HttpExchange) Void! {
		h := build_headers([["Location", f"{target_base}/echo"]])?
		return exchange.send(302, h, "".to_bytes())
	}

	origin_srv := expect_ok(serve("127.0.0.1:0", cross_handler))?
	origin_base := f"http://{origin_srv.address()}"
	client := expect_ok(http_client(HttpClientOptions()))?
	cred_h := build_headers(
		[
			["Authorization", "Secret"],
			["Cookie", "sid=9"],
			["Proxy-Authorization", "ProxySec"],
		]
	)?
	var res = expect_ok(
		client.request(
			HttpMethod.Get,
			f"{origin_base}/go",
			headers: cred_h,
			body: "",
			max_response_bytes: null,
			timeout: 5.seconds(),
		)
	)?
	body := (expect_ok(read_to_end(res.body))?).decode_utf8() or ""
	expect_equal(body, "GET|||||||")?
	res.close()?

	host_port := origin_srv.address().split(":")[1]
	net := expect_ok(restrict(["localhost"], [], allow_listen: false))?
	rclient := expect_ok(net.http_client(HttpClientOptions()))?
	denied := expect_error(
		rclient.request(
			HttpMethod.Get,
			f"http://localhost:{host_port}/go",
			headers: headers(),
			body: "",
			max_response_bytes: null,
			timeout: 5.seconds(),
		)
	)?
	expect_equal(denied.kind, "EIO")?
}

// ms: allow_effect std.clock.read
fn raw_reply_once(var listener Listener, move raw Bytes) Void! {
	var conn = listener.accept(5.seconds()).wait()?
	_req := recv(conn, 2.seconds())?
	conn.output.write(raw)?
	conn.output.flush()?
	return conn.close()
}

// ms: allow_effect std.clock.read
// ms: allow_effect std.net.listen
fn send_raw_and_request(
	client HttpClient,
	raw Bytes,
	method HttpMethod = HttpMethod.Get,
	req_headers HttpHeaders = headers(),
	max_bytes Int? = null,
) StreamingResponse! {
	var listener = listen("127.0.0.1:0")?
	url := f"http://{listener.address()}/"
	answered := promise(
		() => raw_reply_once(listener, raw.clone()),
		options: PromiseOptions(placement: Placement.Here),
	)
	res := client.request(
		method,
		url,
		headers: req_headers,
		body: "",
		max_response_bytes: max_bytes,
		timeout: 5.seconds(),
	)
	void answered.wait()
	return res
}

test "gzip decompression handles single, multi-member, overflow, corrupt, HEAD, and explicit Accept-Encoding" {
	gz1 := expect_ok(compress("hello ".to_bytes(), CompressionFormat.Gzip))?
	gz2 := expect_ok(compress("world".to_bytes(), CompressionFormat.Gzip))?
	multi := gz1.clone().concat(gz2)
	client := expect_ok(http_client(HttpClientOptions(decompress: true)))?
	single_head := f"HTTP/1.1 200 OK\r\nContent-Encoding: gzip\r\nContent-Length: {gz1.length()}\r\n\r\n".to_bytes()
	single_raw := single_head.concat(gz1.clone())
	var r1 = expect_ok(send_raw_and_request(client, single_raw))?
	expect_true(not r1.metadata.headers.contains("Content-Encoding"))?
	expect_true(not r1.metadata.headers.contains("Content-Length"))?
	expect_equal(expect_ok(read_to_end(r1.body))?, "hello ".to_bytes())?
	r1.close()?

	multi_head := f"HTTP/1.1 200 OK\r\nContent-Encoding: x-gzip\r\nContent-Length: {multi.length()}\r\n\r\n".to_bytes()
	multi_raw := multi_head.concat(multi)
	var r2 = expect_ok(send_raw_and_request(client, multi_raw, max_bytes: 11))?
	expect_equal(expect_ok(read_to_end(r2.body))?, "hello world".to_bytes())?
	r2.close()?

	var over = expect_ok(send_raw_and_request(client, multi_raw, max_bytes: 10))?
	over_err := expect_error(read_to_end(over.body))?
	expect_equal(over_err.kind, "EOVERFLOW")?
	over.close()?

	bad_gzip := "HTTP/1.1 200 OK\r\nContent-Encoding: gzip\r\nContent-Length: 4\r\n\r\njunk".to_bytes()
	var rbad = expect_ok(send_raw_and_request(client, bad_gzip))?
	bad_err := expect_error(read_to_end(rbad.body))?
	expect_equal(bad_err.kind, "EBADMSG")?
	rbad.close()?

	head_gzip := "HTTP/1.1 200 OK\r\nContent-Encoding: gzip\r\nContent-Length: 99\r\n\r\n".to_bytes()
	var rhead = expect_ok(
		send_raw_and_request(client, head_gzip, method: HttpMethod.Head)
	)?
	expect_equal(rhead.metadata.headers.get("Content-Encoding"), "gzip")?
	expect_equal(rhead.metadata.headers.get("Content-Length"), "99")?
	rhead.close()?

	exp_h := build_headers([["Accept-Encoding", "identity"]])?
	var rexp = expect_ok(send_raw_and_request(client, single_raw, req_headers: exp_h))?
	expect_equal(rexp.metadata.headers.get("Content-Encoding"), "gzip")?
	expect_equal(expect_ok(read_to_end(rexp.body))?, gz1)?
	rexp.close()?
}

test "client rejects closed client/network, invalid options, forbidden headers, bad Content-Length, non-UTF8 header" {
	neg_r := expect_error(http_client(HttpClientOptions(max_redirects: -1)))?
	expect_equal(neg_r.kind, "EINVAL")?

	neg_i := expect_error(http_client(HttpClientOptions(max_idle_connections: -1)))?
	expect_equal(neg_i.kind, "EINVAL")?

	zero_h := expect_error(http_client(HttpClientOptions(max_header_bytes: 0)))?
	expect_equal(zero_h.kind, "EINVAL")?

	neg_t := expect_error(
		http_client(
			HttpClientOptions(
				idle_timeout: 0.seconds().subtract(1.seconds())
			)
		)
	)?
	expect_equal(neg_t.kind, "EINVAL")?

	cert_err := expect_error(
		http_client(HttpClientOptions(tls: TlsOptions(certificate_pem: "cert")))
	)?
	expect_equal(cert_err.kind, "EIO")?

	var client = expect_ok(http_client(HttpClientOptions()))?

	for forbidden in ["Host", "Content-Length", "Transfer-Encoding"] {
		fh := build_headers([[forbidden, "x"]])?
		err := expect_error(
			client.request(
				HttpMethod.Get,
				"http://127.0.0.1:1/",
				headers: fh,
				body: "",
				max_response_bytes: null,
				timeout: 1.seconds(),
			)
		)?
		expect_equal(err.kind, "EINVAL")?
	}

	dup_cl := "HTTP/1.1 200 OK\r\nContent-Length: 2\r\nContent-Length: 3\r\n\r\nok".to_bytes()
	cl_err := expect_error(send_raw_and_request(client, dup_cl))?
	expect_equal(cl_err.kind, "EIO")?

	bad_hdr := "HTTP/1.1 200 OK\r\nX-Raw: ".to_bytes().concat(Bytes([255, 254])).concat(
		"\r\nContent-Length: 0\r\n\r\n".to_bytes()
	)
	hdr_err := expect_error(send_raw_and_request(client, bad_hdr))?
	expect_equal(hdr_err.kind, "EBADMSG")?
	client.close()?

	net := expect_ok(restrict(["127.0.0.1"], ["127.0.0.0/8"], allow_listen: false))?
	net_client := expect_ok(net.http_client(HttpClientOptions()))?
	net.close()

	closed_err := expect_error(
		net_client.request(
			HttpMethod.Get,
			"http://127.0.0.1:1/",
			headers: headers(),
			body: "",
			max_response_bytes: null,
			timeout: 1.seconds(),
		)
	)?
	expect_equal(closed_err.kind, "EBADF")?

	net_err := expect_error(net.http_client(HttpClientOptions()))?
	expect_equal(net_err.kind, "EBADF")?
}
// expect-exit: 0
// expect-tests: passed=4 failed=0
