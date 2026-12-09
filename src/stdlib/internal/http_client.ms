// ms: allow_effect ffi

import (
	Bytes from "@std/bytes.ms",
	ClientResponse,
	HttpClientOptions,
	HttpHeaders,
	HttpResponseMetadata from "@std/net/http.ms",
	Duration from "@std/time.ms",

	NativeCurlTransfer,
	NativeHttpClient,
	msstd_curl_client_decompress,
	msstd_curl_client_detach,
	msstd_curl_client_host_allowed,
	msstd_curl_client_is_closed,
	msstd_curl_client_max_redirects,
	msstd_curl_client_open,
	msstd_curl_transfer_discard,
	msstd_curl_transfer_head,
	msstd_curl_transfer_start,
	msstd_http_client_close from "@std/internal/http.ms",
	CurlBody from "@std/internal/http_client_body.ms",
	ParsedHead,
	content_lengths_valid,
	decode_head,
	find_first_field,
	finish_headers,
	is_decodes_gzip from "@std/internal/http_client_head.ms",
	CurlHeaderPlan,
	add_referer,
	build_curl_header_lines,
	outgoing_headers_valid,
	redirect_hop_headers from "@std/internal/http_client_headers.ms",
	closed_error,
	denied_error,
	invalid_input,
	timed_out_error,
	valid_header_name from "@std/internal/http_client_util.ms",
	HttpUrl,
	http_url_clone,
	http_url_host,
	http_url_is_https,
	http_url_parse,
	http_url_resolve,
	http_url_text from "@std/internal/http_url.ms",
	NativeNetwork from "@std/internal/net.ms",
	fold_host, ip_normalize, ip_parse, pad_ip16 from "@std/internal/net_ip.ms",
)

extern fn ms_sys_monotonic_ns() Int

// The target and limits of one request: the method, the URL, the cap on the response
// body and the deadline.
export type CurlRequest {
	method, url String
	max_response_bytes Int?
	timeout Duration?
}

export fn http_client_open(
	net NativeNetwork,
	options HttpClientOptions,
) NativeHttpClient! {
	if not client_limits_valid(options) { return error(invalid_input()) }

	cert_empty := options.tls.certificate_pem.is_empty()
	key_empty := options.tls.private_key_pem.is_empty()
	if cert_empty != key_empty {
		return error(Error("http: invalid client options", kind: "EIO"))
	}

	mr := options.max_redirects
	mi := options.max_idle_connections
	it := options.idle_timeout
	return msstd_curl_client_open(
		net,
		mr != null,
		mr or 0,
		mi != null,
		mi or 0,
		options.max_header_bytes or 0,
		it != null,
		duration_ns_or_zero(it),
		options.decompress,
		options.cookies,
		options.tls.roots_pem,
		options.tls.certificate_pem,
		options.tls.private_key_pem,
	)
}

export fn http_client_send(
	client NativeHttpClient,
	request CurlRequest,
	fields HttpHeaders,
	body Bytes,
) CurlBody! {
	if msstd_curl_client_is_closed(client) { return error(closed_error()) }
	if not request_valid(request, fields) { return error(invalid_input()) }

	first_url := http_url_parse(request.url)
	if first_url == null { return error(invalid_input()) }
	if not curl_host_allowed(client, http_url_host(first_url)) {
		return error(denied_error())
	}

	deadline := deadline_of(request.timeout)
	var hop = HopState(
		current: http_url_clone(first_url),
		method: request.method.clone(),
		headers: fields.clone(),
		keep_body: true,
		followed: 0,
	)

	while true {
		if deadline_passed(deadline) { return error(timed_out_error()) }

		sent := send_hop(client, hop, body, deadline)?
		redirected := follow_redirect(client, hop, first_url, fields, sent)?
		if not redirected {
			return open_body(sent, hop.method, request.max_response_bytes)
		}
	}
}

type OneShotGuard {
	client NativeHttpClient
}

fn move OneShotGuard.close() Void! {
	msstd_http_client_close(self.client)
}

export fn http_one_shot_request(
	net NativeNetwork,
	request CurlRequest,
	fields HttpHeaders,
	body Bytes,
) ClientResponse! {
	client := msstd_curl_client_open(
		net,
		true,
		10,
		false,
		0,
		0,
		false,
		0,
		false,
		false,
		"",
		"",
		"",
	)?
	guard := OneShotGuard(client: client)
	res := one_shot_exchange(guard.client, request, fields, body)
	msstd_http_client_close(guard.client)
	msstd_curl_client_detach(net, guard.client)
	return res
}

// Where a request stands between hops: the URL being fetched, the method and headers it
// carries, whether the body still goes along, and how many redirects were followed.
type HopState {
	current HttpUrl
	method String
	headers HttpHeaders
	keep_body Bool
	followed Int
}

// One answered hop: its transfer, the decoded head, and the header lines that were
// sent.
type SentHop {
	transfer NativeCurlTransfer
	head ParsedHead
	plan CurlHeaderPlan
}

type RedirectAction {
	method String
	keep_body Bool
}

// A redirect to follow: the method and body rule of its next hop, and the Location it
// leads to.
type Redirect {
	method String
	keep_body Bool
	location Bytes
}

fn nonneg(value Int?) Bool {
	return value == null or value >= 0
}

fn client_limits_valid(options HttpClientOptions) Bool {
	if not nonneg(options.max_redirects) or not nonneg(options.max_idle_connections) {
		return false
	}

	mh := options.max_header_bytes
	it := options.idle_timeout
	if mh != null and mh <= 0 { return false }

	return it == null or it.to_nanoseconds() >= 0
}

fn duration_ns_or_zero(d Duration?) Int {
	if d != null { return d.to_nanoseconds() }
	return 0
}

fn request_valid(request CurlRequest, fields HttpHeaders) Bool {
	max := request.max_response_bytes
	timeout := request.timeout
	if max != null and max < 0 { return false }
	if timeout != null and timeout.to_nanoseconds() < 0 { return false }

	return valid_header_name(request.method) and outgoing_headers_valid(fields)
}

fn curl_host_allowed(client NativeHttpClient, host String) Bool {
	folded := fold_host(host)
	parsed := ip_parse(folded.view_bytes())

	if parsed != null {
		norm := ip_normalize(parsed)
		return msstd_curl_client_host_allowed(
			client,
			folded,
			true,
			norm.v6,
			pad_ip16(norm),
		)
	}

	return msstd_curl_client_host_allowed(client, folded, false, false, Bytes())
}

// The monotonic time, in nanoseconds, by which a request with `timeout` must be
// answered.
fn deadline_of(timeout Duration?) Int? {
	if timeout == null { return null }
	return ms_sys_monotonic_ns() + timeout.to_nanoseconds()
}

fn deadline_passed(deadline Int?) Bool {
	return deadline != null and ms_sys_monotonic_ns() >= deadline
}

fn redirect_action(status Int, method String) RedirectAction? {
	if status >= 301 and status <= 303 {
		next := if method == "HEAD" { "HEAD" } else { "GET" }
		return RedirectAction(method: next.clone(), keep_body: false)
	}

	if status == 307 or status == 308 {
		return RedirectAction(method: method.clone(), keep_body: true)
	}

	return null
}

fn hop_sends_body(hop HopState, body Bytes) Bool {
	if hop.followed != 0 and not hop.keep_body { return false }
	return (
		not body.is_empty()
		or hop.method == "POST"
		or hop.method == "PUT"
		or hop.method == "PATCH"
	)
}

// Starts the transfer for the current hop and reads its head.
fn send_hop(client NativeHttpClient, hop HopState, body Bytes, deadline Int?) SentHop! {
	send_body := hop_sends_body(hop, body)
	plan := build_curl_header_lines(
		hop.headers,
		msstd_curl_client_decompress(client),
		send_body,
	)
	transfer := msstd_curl_transfer_start(
		client,
		hop.method,
		http_url_text(hop.current),
		http_url_host(hop.current),
		plan.lines,
		body,
		send_body,
		deadline != null,
		deadline or 0,
	)?
	head := decode_head(msstd_curl_transfer_head(transfer))?
	if not content_lengths_valid(head.fields) {
		return error(
			Error(
				"http: server sent an invalid Content-Length; aborted",
				kind: "EIO",
			)
		)
	}

	return ok(SentHop(transfer: transfer, head: head, plan: plan))
}

// The URL a redirect to `loc` leads to from the current hop, or the error that stops
// it.
fn redirect_target(
	client NativeHttpClient,
	hop HopState,
	loc Bytes,
	max_redirects Int,
) HttpUrl! {
	target := http_url_resolve(hop.current, loc)

	if target == null {
		loc_text := loc.decode_utf8() or ""
		return error(
			Error(
				f"failed to parse Location header \"{loc_text}\": invalid redirect target",
				kind: "EIO",
			)
		)
	}

	if max_redirects >= 0 and hop.followed >= max_redirects {
		return error(Error("redirect limit exceeded", kind: "EIO"))
	}
	if http_url_is_https(hop.current) and not http_url_is_https(target) {
		return error(Error("TLS downgrade redirect rejected", kind: "EIO"))
	}
	if not curl_host_allowed(client, http_url_host(target)) {
		return error(Error("network policy denied redirect", kind: "EIO"))
	}

	return ok(target)
}

// The redirect an answered hop asks for: the method and body rule of its next hop, and
// where it leads.
fn redirect_of(sent SentHop, method String) Redirect? {
	action := redirect_action(sent.head.status, method)
	if action == null { return null }

	loc := find_first_field(sent.head.fields, "Location")
	if loc == null { return null }

	return Redirect(
		method: action.method.clone(),
		keep_body: action.keep_body,
		location: loc,
	)
}

// Moves `hop` to the redirect the answered hop asked for. False, with `hop` unchanged,
// when it is a final answer.
fn follow_redirect(
	client NativeHttpClient,
	var hop HopState,
	first_url HttpUrl,
	fields HttpHeaders,
	sent SentHop,
) Bool! {
	max_redirects := msstd_curl_client_max_redirects(client)
	if max_redirects == 0 { return ok(false) }

	redirect := redirect_of(sent, hop.method)
	if redirect == null { return ok(false) }

	hop.keep_body = hop.keep_body and redirect.keep_body

	target := redirect_target(client, hop, redirect.location, max_redirects)?
	msstd_curl_transfer_discard(sent.transfer)

	var next_headers = redirect_hop_headers(
		hop.headers,
		first_url,
		hop.current,
		target,
		hop.keep_body,
	)
	add_referer(next_headers, fields, hop.current, target)
	hop.headers = next_headers
	hop.method = redirect.method.clone()
	hop.current = target
	hop.followed += 1
	return ok(true)
}

// The body of a final answer, with the headers handed to the caller.
fn open_body(move sent SentHop, method String, max_response_bytes Int?) CurlBody! {
	gzip := is_decodes_gzip(sent.plan.add_gzip, method, sent.head.fields)
	delivered_headers := finish_headers(sent.head.fields, gzip)?
	meta := HttpResponseMetadata(
		status: sent.head.status,
		headers: delivered_headers,
		protocol: sent.head.protocol.clone(),
	)
	return ok(
		CurlBody(
			transfer: sent.transfer,
			head: meta,
			gzip: gzip,
			closed: false,
			max_response_bytes: max_response_bytes,
		)
	)
}

fn one_shot_exchange(
	client NativeHttpClient,
	request CurlRequest,
	fields HttpHeaders,
	body Bytes,
) ClientResponse! {
	response := http_client_send(client, request, fields, body)?
	meta := response.metadata()
	data := response.read_all()?
	return ok(ClientResponse(head: meta, body: data))
}
