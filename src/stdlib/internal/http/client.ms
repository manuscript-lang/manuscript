// ms: allow_effect ffi

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	ClientResponse, HttpClientOptions, HttpHeaders, HttpResponseMetadata,
	headers from "@std/net/http.ms",
	Duration from "@std/time.ms",

	msstd_curl_client_detach, msstd_curl_client_open, msstd_curl_transfer_start,
	msstd_http_client_close from "@std/internal/abi/net.ms",
	ZLIB_GZIP from "@std/internal/abi/types.ms",
	ZlibDecoder, zlib_decoder_inactive,
	zlib_decoder_new from "@std/internal/archive/compress.ms",
	HttpUrl, ParsedHead, content_lengths_valid, decode_head, find_first_field,
	finish_headers, header_eq_ci, header_valid_name, header_valid_text, http_url_clone,
	http_url_host, http_url_is_https, http_url_parse, http_url_resolve,
	http_url_same_origin, http_url_text, is_decodes_gzip,
	trim_blanks from "@std/internal/http/headers.ms",
	NativeCurlTransfer, NativeHttpClient, client_decompress, client_is_closed,
	client_max_redirects, curl_transfer_close, curl_transfer_discard,
	curl_transfer_head, curl_transfer_read from "@std/internal/http/serve_types.ms",
	ip_parse from "@std/internal/net/ip.ms",
	NativeNetwork from "@std/internal/net/net.ms",
	invalid_data, invalid_input, limit_exceeded, resource_closed,
	timed_out from "@std/internal/runtime/errors.ms",
	monotonic_ns from "@std/internal/time/clock.ms",
)

// Response bodies of the curl-backed HTTP client: the buffered read and the chunked
// reader, both undoing gzip when the client asked for it.

BODY_CHUNK UInt := 65536

export type CurlBody {
	transfer NativeCurlTransfer
	head HttpResponseMetadata
	gzip, closed Bool
	max_response_bytes UInt?
}

fn move CurlBody.close() Void! {
	self.closed = true
	curl_transfer_close(self.transfer)
}

fn CurlBody.metadata() HttpResponseMetadata {
	return self.head.clone()
}

fn CurlBody.read_all() Bytes! {
	if self.closed { return error(resource_closed()) }
	if self.gzip { return self.read_all_decoded() }

	return self.read_all_plain()
}

fn CurlBody.read_all_decoded() Bytes! {
	made := zlib_decoder_new(ZLIB_GZIP, self.max_response_bytes)

	if made.is_error() {
		curl_transfer_close(self.transfer)
		return error(made.into_err())
	}

	if dec := made {
		var d = dec
		res := self.read_all_gzip(d)
		if res.is_error() { curl_transfer_close(self.transfer) }
		return res
	}

	curl_transfer_close(self.transfer)
	return error(invalid_data())
}

fn CurlBody.read_all_gzip(var dec &ZlibDecoder) Bytes! {
	var out = BytesBuilder()

	while true {
		chunk := curl_transfer_read(self.transfer, BODY_CHUNK)?

		if chunk == null {
			out.append_bytes(dec.end()?)
			return ok(out.build())
		}

		out.append_bytes(dec.push(chunk)?)
	}
}

fn CurlBody.read_all_plain() Bytes! {
	max := self.max_response_bytes
	var out = BytesBuilder()
	var total UInt = 0

	while true {
		chunk := curl_transfer_read(self.transfer, BODY_CHUNK)?
		if chunk == null { return ok(out.build()) }

		if max != null and chunk.length() > max - total {
			curl_transfer_close(self.transfer)
			return error(limit_exceeded())
		}

		total += chunk.length()
		out.append_bytes(chunk)
	}
}

export type CurlBodyReader {
	body CurlBody
	decoder ZlibDecoder
	decoder_init Bool
	pending Bytes
	pending_pos, total UInt
	overflow, eof, closed Bool
}

fn var CurlBodyReader.emit_pending_slice() Bytes {
	n := self.pending.length()
	rem := n - self.pending_pos
	take := if rem < BODY_CHUNK { rem } else { BODY_CHUNK }
	end := self.pending_pos + take
	slice := self.pending.view(self.pending_pos, end).clone()
	self.pending_pos = end

	if self.pending_pos >= n {
		self.pending = Bytes([])
		self.pending_pos = 0
	}

	return slice
}

fn var CurlBodyReader.ensure_decoder() Void! {
	if not self.body.gzip or self.decoder_init { return ok() }

	made := zlib_decoder_new(ZLIB_GZIP, self.body.max_response_bytes)

	if made.is_error() {
		curl_transfer_close(self.body.transfer)
		return error(made.into_err())
	}

	if dec := made {
		old := self.decoder
		self.decoder = dec
		self.decoder_init = true
		void old.close()
	}
}

fn var CurlBodyReader.next_chunk() Bytes?! {
	if self.closed { return error(resource_closed()) }
	if self.pending_pos < self.pending.length() {
		return ok(self.emit_pending_slice())
	}
	if self.overflow { return error(limit_exceeded()) }
	if self.eof { return ok(null) }

	self.ensure_decoder()?
	return self.read_chunk()
}

// Reads from the transfer until there is a chunk to hand out or the stream ends.
fn var CurlBodyReader.read_chunk() Bytes?! {
	while true {
		chunk := curl_transfer_read(self.body.transfer, BODY_CHUNK)?
		if chunk == null { return self.finish_stream() }
		if not self.body.gzip {
			return self.plain_chunk(chunk)
		}

		decoded := self.decode_chunk(chunk)?
		if decoded != null { return ok(decoded) }
	}
}

// The end of the stream: the decoder's tail when it has one, else nothing.
fn var CurlBodyReader.finish_stream() Bytes?! {
	self.eof = true
	if not self.body.gzip { return ok(null) }

	tail_res := self.decoder.end()

	if tail_res.is_error() {
		curl_transfer_close(self.body.transfer)
		return error(tail_res.into_err())
	}

	if tail := tail_res {
		if tail.is_empty() { return ok(null) }
		return ok(stage_output_chunk(self, tail))
	}

	return ok(null)
}

// Decodes one gzip chunk: the first piece of its output, or null when it produced none
// yet.
fn var CurlBodyReader.decode_chunk(chunk Bytes) Bytes?! {
	push_res := self.decoder.push(chunk)

	if push_res.is_error() {
		curl_transfer_close(self.body.transfer)
		return error(push_res.into_err())
	}

	if decoded := push_res {
		if not decoded.is_empty() { return ok(stage_output_chunk(self, decoded)) }
	}
	return ok(null)
}

// Passes one plain chunk through, cut at the response limit.
fn var CurlBodyReader.plain_chunk(chunk Bytes) Bytes?! {
	max := self.body.max_response_bytes

	if max != null and chunk.length() > max - self.total {
		keep := max - self.total
		self.total = max
		self.overflow = true
		curl_transfer_close(self.body.transfer)
		if keep > 0 { return ok(chunk.slice(0, keep)?) }

		return error(limit_exceeded())
	}

	self.total += chunk.length()
	return ok(chunk)
}

fn move CurlBodyReader.close() Void! {
	self.closed = true
	void self.decoder.close()
	return self.body.close()
}

export fn curl_body_reader(body CurlBody) CurlBodyReader {
	return CurlBodyReader(
		body: body, decoder: zlib_decoder_inactive(), decoder_init: false,
		pending: Bytes([]), pending_pos: 0, total: 0, overflow: false, eof: false,
		closed: false
	)
}

fn stage_output_chunk(var r &CurlBodyReader, data Bytes) Bytes {
	if data.length() <= BODY_CHUNK { return data }

	head := data.view(0, BODY_CHUNK).clone()
	r.pending = data
	r.pending_pos = BODY_CHUNK
	return head
}

// The header lines handed to curl, and whether the client asked for gzip itself.
export type CurlHeaderPlan {
	lines List[String]
	add_gzip Bool
}

// Whether every header of `fields` has a valid name and valid values, and none is one
// curl sets itself.
export fn outgoing_headers_valid(fields &HttpHeaders) Bool {
	return header_fields_valid(
		fields, name => (header_valid_name(name) and not is_reserved_header(name))
	)
}

// Whether every header of `fields` has a name `name_ok` accepts and only values free of
// control bytes and valid as UTF-8.
export fn header_fields_valid(fields &HttpHeaders, name_ok fn(&Bytes) Bool) Bool {
	for name in fields.names() {
		if not name_ok(name.view_bytes()) { return false }

		values := fields.get_all_bytes(name) or []
		if not values.all(value => header_valid_text(value)) { return false }
	}

	return true
}

export fn build_curl_header_lines(
	fields &HttpHeaders, decompress, wants_body Bool
) CurlHeaderPlan {
	var lines = field_lines(fields)
	add_gzip := decompress and not has_header(fields, "Accept-Encoding")
	if add_gzip { lines.append("Accept-Encoding: gzip") }
	if not has_header(fields, "User-Agent") {
		lines.append("User-Agent: ms-http")
	}
	lines.append("Accept:")
	lines.append("Expect:")
	if wants_body and not has_header(fields, "Content-Type") {
		lines.append("Content-Type:")
	}
	return CurlHeaderPlan(lines: lines, add_gzip: add_gzip)
}

// The headers of the redirected request: `hop` without the ones that must not leave
// their scope. `first` is the URL of the original request and `current` the one that
// redirected to `next`.
export fn redirect_hop_headers(
	hop &HttpHeaders, first, current, next &HttpUrl, keep_body Bool
) HttpHeaders {
	sub := domain_or_subdomain(http_url_host(next), http_url_host(first))
	same := http_url_same_origin(next, current)
	var out = headers()

	for name in hop.names() {
		if redirect_drops(name, keep_body, sub, same) { continue }

		copy_values(out, hop, name)
	}

	return out
}

// Adds the Referer of a redirect to `out`: the one `initial` set, or else the
// redirecting URL when both URLs share an origin. An HTTPS to HTTP hop carries none.
export fn add_referer(
	var out &HttpHeaders, initial &HttpHeaders, current, next &HttpUrl
) Void {
	if http_url_is_https(current) and not http_url_is_https(next) { return }

	exp := initial.get_all_bytes("Referer")

	if exp != null and not exp.is_empty() and not exp[0].is_empty() {
		void out.append("Referer", exp[0])
	} else if http_url_same_origin(current, next) {
		void out.append("Referer", http_url_text(current))
	}
}

fn is_reserved_header(name &Bytes) Bool {
	return (
		header_eq_ci(name, "Host") or header_eq_ci(name, "Content-Length")
		or header_eq_ci(name, "Transfer-Encoding")
	)
}

fn has_header(fields &HttpHeaders, target &String) Bool {
	for name in fields.names() {
		if header_eq_ci(name.view_bytes(), target) { return true }
	}
	return false
}

fn field_lines(fields &HttpHeaders) List[String] {
	var lines List[String] = []
	for name in fields.names() {
		append_field_lines(lines, fields, name)
	}
	return lines
}

fn append_field_lines(var lines &List[String], fields &HttpHeaders, name &String) Void {
	vals := fields.get_all_bytes(name)
	if vals == null { return }

	for v in vals {
		trimmed := trim_blanks(v)

		if trimmed.is_empty() {
			lines.append(f"{name};")
		} else {
			lines.append(f"{name}: {trimmed.decode_utf8() or ""}")
		}
	}
}

fn copy_values(var out &HttpHeaders, hop &HttpHeaders, name &String) Void {
	vals := hop.get_all_bytes(name)
	if vals == null { return }

	for v in vals {
		void out.append(name, v)
	}
}

fn domain_or_subdomain(sub, parent &String) Bool {
	if header_eq_ci(sub.view_bytes(), parent) { return true }
	if ip_parse(sub.view_bytes()) != null or ip_parse(parent.view_bytes()) != null {
		return false
	}

	sn := sub.view_bytes().length()
	pn := parent.view_bytes().length()
	if sn <= pn or sub.view_bytes().get(sn - pn - 1) != b'.' { return false }

	tail := sub.view_bytes().view(sn - pn, sn)
	return header_eq_ci(tail, parent)
}

fn describes_body(name &String) Bool {
	return (
		header_eq_ci(name.view_bytes(), "Content-Type")
		or header_eq_ci(name.view_bytes(), "Content-Encoding")
		or header_eq_ci(name.view_bytes(), "Content-Language")
		or header_eq_ci(name.view_bytes(), "Content-Location")
	)
}

fn is_credential(name &String) Bool {
	return (
		header_eq_ci(name.view_bytes(), "Authorization")
		or header_eq_ci(name.view_bytes(), "Www-Authenticate")
		or header_eq_ci(name.view_bytes(), "Cookie")
		or header_eq_ci(name.view_bytes(), "Cookie2")
	)
}

fn is_origin_credential(name &String) Bool {
	return (
		header_eq_ci(name.view_bytes(), "Authorization")
		or header_eq_ci(name.view_bytes(), "Cookie")
		or header_eq_ci(name.view_bytes(), "Proxy-Authorization")
	)
}

fn redirect_drops(name &String, keep_body, sub, same Bool) Bool {
	if header_eq_ci(name.view_bytes(), "Referer") { return true }
	return (
		(not keep_body and describes_body(name)) or (not sub and is_credential(name))
		or (not same and is_origin_credential(name))
	)
}

// The method and limits of one request: the method, the cap on the response body and
// the deadline.
export type CurlRequest {
	method String
	max_response_bytes UInt?
	timeout Duration?
}

export fn http_client_open(
	net &NativeNetwork, options &HttpClientOptions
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
	return ok(NativeHttpClient(
		raw: msstd_curl_client_open(
			net.raw, mr != null, mr or 0, mi != null, mi or 0,
			options.max_header_bytes or 0, it != null, duration_ns_or_zero(it),
			options.decompress, options.cookies, options.tls.roots_pem,
			options.tls.certificate_pem, options.tls.private_key_pem
		)?
	))
}

export fn http_client_send(
	client &NativeHttpClient, url &String, request &CurlRequest, fields &HttpHeaders,
	body &Bytes
) CurlBody! {
	if client_is_closed(client) { return error(resource_closed()) }
	if not request_valid(request, fields) { return error(invalid_input()) }

	first_url := http_url_parse(url)
	if first_url == null { return error(invalid_input()) }

	deadline := deadline_of(request.timeout)
	var hop = HopState(
		current: http_url_clone(first_url), method: request.method.clone(),
		headers: fields.clone(), keep_body: true, followed: 0
	)

	while true {
		if deadline_passed(deadline) { return error(timed_out()) }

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
	msstd_http_client_close(self.client.raw)
}

export fn http_one_shot_request(
	net &NativeNetwork, url &String, request &CurlRequest, fields &HttpHeaders,
	body &Bytes
) ClientResponse! {
	client := NativeHttpClient(
		raw: msstd_curl_client_open(
			net.raw, true, 10, false, 0, 0, false, 0, false, false, "", "", ""
		)?
	)
	guard := OneShotGuard(client: client)
	res := one_shot_exchange(guard.client, url, request, fields, body)
	msstd_http_client_close(guard.client.raw)
	msstd_curl_client_detach(net.raw, guard.client.raw)
	return res
}

// Where a request stands between hops: the URL being fetched, the method and headers it
// carries, whether the body still goes along, and how many redirects were followed.
type HopState {
	current HttpUrl
	method String
	headers HttpHeaders
	keep_body Bool
	followed UInt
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

fn client_limits_valid(options &HttpClientOptions) Bool {
	mh := options.max_header_bytes
	it := options.idle_timeout
	if mh != null and mh == 0 { return false }

	return it == null or it.nanos >= 0
}

fn duration_ns_or_zero(d &Duration?) Int {
	if d != null { return d.nanos }
	return 0
}

fn request_valid(request &CurlRequest, fields &HttpHeaders) Bool {
	timeout := request.timeout
	if timeout != null and timeout.nanos < 0 { return false }

	return (
		header_valid_name(request.method.view_bytes())
		and outgoing_headers_valid(fields)
	)
}

// The monotonic time, in nanoseconds, by which a request with `timeout` must be
// answered.
fn deadline_of(timeout &Duration?) UInt? {
	if timeout == null { return null }
	return monotonic_ns() + (timeout.nanos.to_uint64() or 0)
}

fn deadline_passed(deadline UInt?) Bool {
	return deadline != null and monotonic_ns() >= deadline
}

fn redirect_action(status Int, method &String) RedirectAction? {
	if status >= 301 and status <= 303 {
		next := if method == "HEAD" { "HEAD" } else { "GET" }
		return RedirectAction(method: next.clone(), keep_body: false)
	}

	if status == 307 or status == 308 {
		return RedirectAction(method: method.clone(), keep_body: true)
	}

	return null
}

fn hop_sends_body(hop &HopState, body &Bytes) Bool {
	if hop.followed != 0 and not hop.keep_body { return false }
	return (
		not body.is_empty() or hop.method == "POST" or hop.method == "PUT"
		or hop.method == "PATCH"
	)
}

// Starts the transfer for the current hop and reads its head.
fn send_hop(
	client &NativeHttpClient, hop &HopState, body &Bytes, deadline UInt?
) SentHop! {
	send_body := hop_sends_body(hop, body)
	plan := build_curl_header_lines(hop.headers, client_decompress(client), send_body)
	transfer := NativeCurlTransfer(
		raw: msstd_curl_transfer_start(
			client.raw, hop.method, http_url_text(hop.current),
			http_url_host(hop.current), plan.lines, body, send_body, deadline != null,
			deadline or 0
		)?
	)
	head := decode_head(curl_transfer_head(transfer))?
	if not content_lengths_valid(head.fields) {
		return error(
			Error(
				"http: server sent an invalid Content-Length; aborted", kind: "EIO"
			)
		)
	}

	return ok(SentHop(transfer: transfer, head: head, plan: plan))
}

// The URL a redirect to `loc` leads to from the current hop, or the error that stops
// it.
fn redirect_target(hop &HopState, loc &Bytes, max_redirects UInt?) HttpUrl! {
	target := http_url_resolve(hop.current, loc)

	if target == null {
		loc_text := loc.decode_utf8() or ""
		return error(Error(
			f"failed to parse Location header \"{loc_text}\": invalid redirect target",
			kind: "EIO"
		))
	}

	if max_redirects != null and hop.followed >= max_redirects {
		return error(Error("redirect limit exceeded", kind: "EIO"))
	}
	if http_url_is_https(hop.current) and not http_url_is_https(target) {
		return error(Error("TLS downgrade redirect rejected", kind: "EIO"))
	}

	return ok(target)
}

// The redirect an answered hop asks for: the method and body rule of its next hop, and
// where it leads.
fn redirect_of(sent &SentHop, method &String) Redirect? {
	action := redirect_action(sent.head.status, method)
	if action == null { return null }

	loc := find_first_field(sent.head.fields, "Location")
	if loc == null { return null }

	return Redirect(
		method: action.method.clone(), keep_body: action.keep_body, location: loc
	)
}

// Moves `hop` to the redirect the answered hop asked for. False, with `hop` unchanged,
// when it is a final answer.
fn follow_redirect(
	client &NativeHttpClient, var hop &HopState, first_url &HttpUrl,
	fields &HttpHeaders, sent &SentHop
) Bool! {
	max_redirects := client_max_redirects(client).to_uint64()
	if max_redirects == 0 { return ok(false) }

	redirect := redirect_of(sent, hop.method)
	if redirect == null { return ok(false) }

	hop.keep_body = hop.keep_body and redirect.keep_body

	target := redirect_target(hop, redirect.location, max_redirects)?
	curl_transfer_discard(sent.transfer)

	var next_headers = redirect_hop_headers(
		hop.headers, first_url, hop.current, target, hop.keep_body
	)
	add_referer(next_headers, fields, hop.current, target)
	hop.headers = next_headers
	hop.method = redirect.method.clone()
	hop.current = target
	hop.followed += 1
	return ok(true)
}

// The body of a final answer, with the headers handed to the caller.
fn open_body(sent SentHop, method &String, max_response_bytes UInt?) CurlBody! {
	gzip := is_decodes_gzip(sent.plan.add_gzip, method, sent.head.fields)
	delivered_headers := finish_headers(sent.head.fields, gzip)?
	meta := HttpResponseMetadata(
		status: sent.head.status, headers: delivered_headers,
		protocol: sent.head.protocol.clone()
	)
	return ok(CurlBody(
		transfer: sent.transfer, head: meta, gzip: gzip, closed: false,
		max_response_bytes: max_response_bytes
	))
}

fn one_shot_exchange(
	client &NativeHttpClient, url &String, request &CurlRequest, fields &HttpHeaders,
	body &Bytes
) ClientResponse! {
	response := http_client_send(client, url, request, fields, body)?
	meta := response.metadata()
	data := response.read_all()?
	return ok(ClientResponse(head: meta, body: data))
}
