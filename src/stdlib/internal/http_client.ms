// ms: allow_effect ffi

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	is_valid from "@std/data/utf8.ms",
	ClientResponse,
	HttpClientOptions,
	HttpHeaders,
	HttpResponseMetadata,
	headers from "@std/net/http.ms",
	Duration from "@std/time.ms",

	ZlibDecoder,
	zlib_decoder_inactive,
	zlib_decoder_new from "@std/internal/compress.ms",
	NativeCurlTransfer,
	NativeHttpClient,
	msstd_curl_client_decompress,
	msstd_curl_client_detach,
	msstd_curl_client_host_allowed,
	msstd_curl_client_is_closed,
	msstd_curl_client_max_redirects,
	msstd_curl_client_open,
	msstd_curl_transfer_close,
	msstd_curl_transfer_discard,
	msstd_curl_transfer_head,
	msstd_curl_transfer_read,
	msstd_curl_transfer_start,
	msstd_http_client_close from "@std/internal/http.ms",
	HttpUrl,
	http_url_clone,
	http_url_host,
	http_url_is_https,
	http_url_parse,
	http_url_resolve,
	http_url_same_origin,
	http_url_text from "@std/internal/http_url.ms",
	NativeNetwork from "@std/internal/net.ms",
	fold_host, ip_normalize, ip_parse, pad_ip16 from "@std/internal/net_ip.ms",
)

I64_MAX := 9223372036854775807
BODY_CHUNK := 65536

extern fn ms_sys_monotonic_ns() Int

fn invalid_input() Error {
	return Error("invalid input", kind: "EINVAL")
}

fn closed_error() Error {
	return Error("closed", kind: "EBADF")
}

fn denied_error() Error {
	return Error("permission denied", kind: "EACCES")
}

fn timed_out_error() Error {
	return Error("operation timed out", kind: "ETIMEDOUT")
}

fn overflow_error() Error {
	return Error("limit exceeded", kind: "EOVERFLOW")
}

fn bad_data_error() Error {
	return Error("invalid data", kind: "EBADMSG")
}

fn is_token_byte(b Int) Bool {
	if b >= 48 and b <= 57 { return true }
	if b >= 65 and b <= 90 { return true }
	if b >= 97 and b <= 122 { return true }

	return (
		b == 33
		or b == 35
		or b == 36
		or b == 37
		or b == 38
		or b == 39
		or b == 42
		or b == 43
		or b == 45
		or b == 46
		or b == 94
		or b == 95
		or b == 96
		or b == 124
		or b == 126
	)
}

fn valid_header_name(name String) Bool {
	b := name.view_bytes()
	if b.is_empty() { return false }

	for i in 0..b.length() {
		if not is_token_byte(b.get(i).to_int()) { return false }
	}
	return true
}

fn valid_header_value(value Bytes) Bool {
	for i in 0..value.length() {
		b := value.get(i).to_int()
		if (b < 32 and b != 9) or b == 127 { return false }
	}

	return is_valid(value)
}

fn lower_byte(b Int) Int {
	if b >= 65 and b <= 90 { return b + 32 }
	return b
}

fn ascii_eq_fold(a, b Bytes) Bool {
	n := a.length()
	if n != b.length() { return false }

	for i in 0..n {
		if lower_byte(a.get(i).to_int()) != lower_byte(b.get(i).to_int()) {
			return false
		}
	}
	return true
}

fn ascii_eq_fold_str(a Bytes, b String) Bool {
	return ascii_eq_fold(a, b.view_bytes())
}

fn ascii_str_eq_fold(a, b String) Bool {
	return ascii_eq_fold(a.view_bytes(), b.view_bytes())
}

fn canonical_header_name(raw Bytes) String {
	n := raw.length()
	if n == 0 { return "" }

	for i in 0..n {
		if not is_token_byte(raw.get(i).to_int()) {
			return raw.decode_utf8() or ""
		}
	}

	var out = BytesBuilder()
	out.reserve(n)

	var upper = true

	for i in 0..n {
		b := raw.get(i).to_int()
		out_b := if upper and b >= 97 and b <= 122 {
			b - 32
		} else if not upper and b >= 65 and b <= 90 {
			b + 32
		} else {
			b
		}
		out.append(out_b.to_uint8() or 0)
		upper = b == 45
	}

	return out.build().decode_utf8() or ""
}

fn slice_bytes(data Bytes, start UInt, end UInt) Bytes {
	if sliced := data.slice(start, end) { return sliced }
	return Bytes([])
}

fn trim_ows(data Bytes) Bytes {
	n := data.length()
	var start UInt = 0

	while start < n {
		b := data.get(start).to_int()
		if b != 32 and b != 9 { break }

		start += 1
	}

	var end = n

	while end > start {
		b := data.get(end - 1).to_int()
		if b != 32 and b != 9 and b != 13 and b != 10 { break }

		end -= 1
	}

	if start == 0 and end == n { return data.clone() }

	return slice_bytes(data, start, end)
}

fn outgoing_headers_valid(fields HttpHeaders) Bool {
	for name in fields.names() {
		if not valid_header_name(name) { return false }

		nb := name.view_bytes()
		if (
			ascii_eq_fold_str(nb, "Host")
			or ascii_eq_fold_str(nb, "Content-Length")
			or ascii_eq_fold_str(nb, "Transfer-Encoding")
		) {
			return false
		}

		vals := fields.get_all_bytes(name)
		if vals != null {
			for v in vals {
				if not valid_header_value(v) { return false }
			}
		}
	}

	return true
}

type CurlHeaderPlan {
	lines List[String]
	add_gzip Bool
}

fn build_curl_header_lines(
	fields HttpHeaders,
	decompress,
	wants_body Bool,
) CurlHeaderPlan {
	var lines List[String] = []
	var seen_agent = false
	var seen_type = false
	var seen_encoding = false

	for name in fields.names() {
		nb := name.view_bytes()
		if ascii_eq_fold_str(nb, "User-Agent") { seen_agent = true }
		if ascii_eq_fold_str(nb, "Content-Type") { seen_type = true }
		if ascii_eq_fold_str(nb, "Accept-Encoding") { seen_encoding = true }

		vals := fields.get_all_bytes(name)

		if vals != null {
			for v in vals {
				trimmed := trim_ows(v)

				if trimmed.is_empty() {
					lines.append(f"{name};")
				} else {
					val_str := trimmed.decode_utf8() or ""
					lines.append(f"{name}: {val_str}")
				}
			}
		}
	}

	add_gzip := decompress and not seen_encoding
	if add_gzip {
		lines.append("Accept-Encoding: gzip")
	}
	if not seen_agent { lines.append("User-Agent: ms-http") }
	lines.append("Accept:")
	lines.append("Expect:")
	if wants_body and not seen_type {
		lines.append("Content-Type:")
	}
	return CurlHeaderPlan(lines: lines, add_gzip: add_gzip)
}

type RawField {
	name, value Bytes
}

type ParsedHead {
	status Int
	protocol String
	fields List[RawField]
}

fn decode_u32_be(b Bytes, at UInt) UInt {
	return (
		(b.get(at).to_int() * 16777216)
		+ (b.get(at + 1).to_int() * 65536)
		+ (b.get(at + 2).to_int() * 256)
		+ b.get(at + 3).to_int()
	)
}

fn decode_head(raw Bytes) ParsedHead! {
	var records List[Bytes] = []
	n := raw.length()
	var at UInt = 0

	while at + 4 <= n {
		rlen UInt := decode_u32_be(raw, at)
		at += 4
		if at + rlen > n { return error(Error("malformed response head", kind: "EIO")) }

		records.append(raw.slice(at, at + rlen)?)
		at += rlen
	}

	if records.is_empty() {
		return error(
			Error(
				"http: server sent an invalid status line; aborted",
				kind: "EIO",
			)
		)
	}

	status_line := records[0]
	sn := status_line.length()
	var space UInt = 0
	while space < sn and status_line.get(space).to_int() != 32 {
		space += 1
	}

	ver_bytes := status_line.slice(0, space)?
	ver_text := ver_bytes.decode_utf8() or ""
	protocol := if ver_text == "HTTP/2" { "HTTP/2.0" } else { ver_text }
	var status = 0
	var digits UInt = 0

	while space + 1 + digits < sn {
		d := status_line.get(space + 1 + digits).to_int()
		if d < 48 or d > 57 { break }

		status = status * 10 + (d - 48)
		digits += 1
	}

	bad_trailing := (
		space + 1 + digits < sn
		and status_line.get(space + 1 + digits).to_int() != 32
	)
	if digits != 3 or bad_trailing {
		return error(
			Error(
				"http: server sent an invalid status line; aborted",
				kind: "EIO",
			)
		)
	}

	var fields List[RawField] = []
	var i UInt = 1

	while i < records.length() {
		line := records[i]
		colon := line.index_of_byte(58, 0)

		if colon != null and colon > 0 {
			name := line.slice(0, colon)?
			val := trim_ows(line.slice(colon + 1, line.length())?)
			fields.append(RawField(name: name, value: val))
		}

		i += 1
	}

	return ok(ParsedHead(status: status, protocol: protocol, fields: fields))
}

fn valid_content_length(val Bytes) Bool {
	if val.is_empty() { return false }

	var size = 0

	for i in 0..val.length() {
		d := val.get(i).to_int() - 48
		if d < 0 or d > 9 or size > (I64_MAX - d) / 10 { return false }

		size = size * 10 + d
	}

	return true
}

fn content_lengths_valid(fields List[RawField]) Bool {
	var has_first = false
	var first = Bytes([])

	for f in fields {
		if not ascii_eq_fold_str(f.name, "Content-Length") { continue }
		if not valid_content_length(f.value) { return false }

		if has_first {
			if first != f.value { return false }
		} else {
			first = f.value.clone()
			has_first = true
		}
	}

	return true
}

fn find_first_field(fields List[RawField], target String) Bytes? {
	for f in fields {
		if ascii_eq_fold_str(f.name, target) { return f.value.clone() }
	}
	return null
}

fn count_field(fields List[RawField], target String) Int {
	var count = 0
	for f in fields {
		if ascii_eq_fold_str(f.name, target) { count += 1 }
	}
	return count
}

fn is_decodes_gzip(add_gzip Bool, method String, fields List[RawField]) Bool {
	if not add_gzip or method == "HEAD" { return false }
	if count_field(fields, "Content-Encoding") != 1 { return false }

	coding := find_first_field(fields, "Content-Encoding")
	if coding == null { return false }

	return ascii_eq_fold_str(coding, "gzip") or ascii_eq_fold_str(coding, "x-gzip")
}

type HeaderGroup {
	name String
	values List[Bytes]
}

fn finish_headers(fields List[RawField], strip_gzip Bool) HttpHeaders! {
	var groups List[HeaderGroup] = []

	for f in fields {
		if (
			strip_gzip
			and (
				ascii_eq_fold_str(f.name, "Content-Encoding")
				or ascii_eq_fold_str(f.name, "Content-Length")
			)
		) {
			continue
		}
		if not is_valid(f.name) or not is_valid(f.value) {
			return error(bad_data_error())
		}

		canon := canonical_header_name(f.name)
		var found = false
		var gi UInt = 0

		while gi < groups.length() {
			if groups[gi].name == canon {
				var g = groups[gi].clone()
				g.values.append(f.value.clone())
				groups[gi] = g
				found = true
				break
			}

			gi += 1
		}

		if not found {
			groups.append(HeaderGroup(name: canon, values: [f.value.clone()]))
		}
	}

	groups.sort((a, b) => a.name.compare(b.name))

	var out = headers()

	for g in groups {
		for v in g.values {
			added := out.append_bytes(g.name, v.clone())
			if added.is_error() { return error(bad_data_error()) }
		}
	}

	return ok(out)
}

type RedirectAction {
	method String
	keep_body Bool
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

fn domain_or_subdomain(sub, parent String) Bool {
	if ascii_str_eq_fold(sub, parent) { return true }
	if ip_parse(sub.view_bytes()) != null or ip_parse(parent.view_bytes()) != null {
		return false
	}

	sn := sub.view_bytes().length()
	pn := parent.view_bytes().length()
	if sn <= pn or sub.view_bytes().get(
		sn - pn - 1
	).to_int() != 46 { return false }

	tail := slice_bytes(sub.view_bytes(), sn - pn, sn)
	return ascii_eq_fold(tail, parent.view_bytes())
}

fn describes_body(name String) Bool {
	nb := name.view_bytes()
	return (
		ascii_eq_fold_str(nb, "Content-Type")
		or ascii_eq_fold_str(nb, "Content-Encoding")
		or ascii_eq_fold_str(nb, "Content-Language")
		or ascii_eq_fold_str(nb, "Content-Location")
	)
}

fn is_credential(name String) Bool {
	nb := name.view_bytes()
	return (
		ascii_eq_fold_str(nb, "Authorization")
		or ascii_eq_fold_str(nb, "Www-Authenticate")
		or ascii_eq_fold_str(nb, "Cookie")
		or ascii_eq_fold_str(nb, "Cookie2")
	)
}

fn is_origin_credential(name String) Bool {
	nb := name.view_bytes()
	return (
		ascii_eq_fold_str(nb, "Authorization")
		or ascii_eq_fold_str(nb, "Cookie")
		or ascii_eq_fold_str(nb, "Proxy-Authorization")
	)
}

fn build_redirect_headers(
	hop HttpHeaders,
	first,
	current,
	next HttpUrl,
	keep_body Bool,
	initial HttpHeaders,
) HttpHeaders {
	first_host := http_url_host(first)
	next_host := http_url_host(next)
	sub := domain_or_subdomain(next_host, first_host)
	same := http_url_same_origin(next, current)
	var out = headers()

	for name in hop.names() {
		if ascii_str_eq_fold(name, "Referer") { continue }

		dropped := (
			(not keep_body and describes_body(name))
			or (not sub and is_credential(name))
			or (not same and is_origin_credential(name))
		)
		if dropped { continue }

		vals := hop.get_all_bytes(name)
		if vals != null {
			for v in vals {
				_ignored := out.append_bytes(name, v.clone())
			}
		}
	}

	if not (http_url_is_https(current) and not http_url_is_https(next)) {
		exp := initial.get_all_bytes("Referer")

		if exp != null and not exp.is_empty() and not exp[0].is_empty() {
			_ignored := out.append_bytes("Referer", exp[0].clone())
		} else if http_url_same_origin(current, next) {
			_ignored := out.append("Referer", http_url_text(current))
		}
	}

	return out
}

export type CurlBody {
	transfer NativeCurlTransfer
	head HttpResponseMetadata
	gzip, closed Bool
	max_response_bytes Int?
}

fn move CurlBody.close() Void! {
	self.closed = true
	msstd_curl_transfer_close(self.transfer)
}

fn CurlBody.metadata() HttpResponseMetadata {
	return self.head.clone()
}

fn CurlBody.read_all_gzip(var dec ZlibDecoder) Bytes! {
	var out = BytesBuilder()

	while true {
		chunk := msstd_curl_transfer_read(self.transfer, BODY_CHUNK)?

		if chunk == null {
			out.append_bytes(dec.end()?)
			return ok(out.build())
		}

		out.append_bytes(dec.push(chunk)?)
	}
}

fn CurlBody.read_all() Bytes! {
	if self.closed { return error(closed_error()) }

	max UInt := self.max_response_bytes

	if self.gzip {
		made := zlib_decoder_new(0, max)

		if made.is_error() {
			msstd_curl_transfer_close(self.transfer)
			return error(made.err().clone())
		}

		if dec := made {
			var d = dec
			res := self.read_all_gzip(d)
			if res.is_error() { msstd_curl_transfer_close(self.transfer) }
			return res
		}

		msstd_curl_transfer_close(self.transfer)
		return error(bad_data_error())
	}

	var out = BytesBuilder()
	var total UInt = 0

	while true {
		chunk := msstd_curl_transfer_read(self.transfer, BODY_CHUNK)?
		if chunk == null { return ok(out.build()) }

		if max != null and chunk.length() > max - total {
			msstd_curl_transfer_close(self.transfer)
			return error(overflow_error())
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
	pending_pos, total Int
	overflow, eof, closed Bool
}

fn var CurlBodyReader.emit_pending_slice() Bytes {
	n := self.pending.length()
	rem := n - self.pending_pos
	take := if rem < BODY_CHUNK { rem } else { BODY_CHUNK }
	end UInt := self.pending_pos + take
	slice := slice_bytes(self.pending, self.pending_pos, end)
	self.pending_pos = end

	if self.pending_pos >= n {
		self.pending = Bytes([])
		self.pending_pos = 0
	}

	return slice
}

fn var CurlBodyReader.ensure_decoder() Void! {
	if not self.body.gzip or self.decoder_init { return ok() }

	made := zlib_decoder_new(0, self.body.max_response_bytes)

	if made.is_error() {
		msstd_curl_transfer_close(self.body.transfer)
		return error(made.err().clone())
	}

	if dec := made {
		old := self.decoder
		self.decoder = dec
		self.decoder_init = true
		void old.close()
	}
}

fn var CurlBodyReader.next_chunk() Bytes?! {
	if self.closed { return error(closed_error()) }
	if self.pending_pos < self.pending.length() {
		return ok(self.emit_pending_slice())
	}
	if self.overflow { return error(overflow_error()) }
	if self.eof { return ok(null) }

	self.ensure_decoder()?

	while true {
		chunk := msstd_curl_transfer_read(self.body.transfer, BODY_CHUNK)?

		if chunk == null {
			self.eof = true

			if self.body.gzip {
				tail_res := self.decoder.end()

				if tail_res.is_error() {
					msstd_curl_transfer_close(self.body.transfer)
					return error(tail_res.err().clone())
				}

				if tail := tail_res {
					if tail.is_empty() { return ok(null) }
					return ok(stage_output_chunk(self, tail))
				}
			}

			return ok(null)
		}

		if self.body.gzip {
			push_res := self.decoder.push(chunk)

			if push_res.is_error() {
				msstd_curl_transfer_close(self.body.transfer)
				return error(push_res.err().clone())
			}

			if decoded := push_res {
				if not decoded.is_empty() { return ok(stage_output_chunk(self, decoded)) }
			}
			continue
		}

		max UInt := self.body.max_response_bytes

		if max != null and chunk.length() > max - self.total {
			keep UInt := max - self.total
			self.total = max
			self.overflow = true
			msstd_curl_transfer_close(self.body.transfer)
			if keep > 0 { return ok(chunk.slice(0, keep)?) }

			return error(overflow_error())
		}

		self.total += chunk.length()
		return ok(chunk)
	}
}

fn move CurlBodyReader.close() Void! {
	self.closed = true
	void self.decoder.close()
	return self.body.close()
}

fn stage_output_chunk(var r CurlBodyReader, move data Bytes) Bytes {
	if data.length() <= BODY_CHUNK { return data }

	head := slice_bytes(data, 0, BODY_CHUNK)
	r.pending = data
	r.pending_pos = BODY_CHUNK
	return head
}

export fn curl_body_reader(move body CurlBody) CurlBodyReader {
	return CurlBodyReader(
		body: body,
		decoder: zlib_decoder_inactive(),
		decoder_init: false,
		pending: Bytes([]),
		pending_pos: 0,
		total: 0,
		overflow: false,
		eof: false,
		closed: false,
	)
}

fn duration_ns_or_zero(d Duration?) Int {
	if d != null { return d.to_nanoseconds() }
	return 0
}

export fn http_client_open(
	net NativeNetwork,
	options HttpClientOptions,
) NativeHttpClient! {
	mr := options.max_redirects
	mi := options.max_idle_connections
	mh := options.max_header_bytes
	it := options.idle_timeout
	if (
		(mr != null and mr < 0)
		or (mi != null and mi < 0)
		or (mh != null and mh <= 0)
		or (it != null and it.to_nanoseconds() < 0)
	) {
		return error(invalid_input())
	}

	cert_empty := options.tls.certificate_pem.is_empty()
	key_empty := options.tls.private_key_pem.is_empty()
	if cert_empty != key_empty {
		return error(Error("http: invalid client options", kind: "EIO"))
	}

	return msstd_curl_client_open(
		net,
		mr != null,
		mr or 0,
		mi != null,
		mi or 0,
		mh or 0,
		it != null,
		duration_ns_or_zero(it),
		options.decompress,
		options.cookies,
		options.tls.roots_pem,
		options.tls.certificate_pem,
		options.tls.private_key_pem,
	)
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

export fn http_client_send(
	client NativeHttpClient,
	method,
	url String,
	fields HttpHeaders,
	body Bytes,
	max_response_bytes Int?,
	timeout Duration?,
) CurlBody! {
	if msstd_curl_client_is_closed(client) { return error(closed_error()) }
	if (
		(max_response_bytes != null and max_response_bytes < 0)
		or (timeout != null and timeout.to_nanoseconds() < 0)
		or not valid_header_name(method)
		or not outgoing_headers_valid(fields)
	) {
		return error(invalid_input())
	}

	parsed_first := http_url_parse(url)
	if parsed_first == null { return error(invalid_input()) }

	first_url := parsed_first
	first_host := http_url_host(first_url)
	if not curl_host_allowed(client, first_host) {
		return error(denied_error())
	}

	has_deadline := timeout != null
	deadline_ns := if has_deadline {
		ms_sys_monotonic_ns() + duration_ns_or_zero(timeout)
	} else {
		0
	}
	decompress := msstd_curl_client_decompress(client)
	max_redirects := msstd_curl_client_max_redirects(client)
	var current = http_url_clone(first_url)
	var hop_method = method.clone()
	var hop_headers = fields.clone()
	var keep_body = true
	var followed = 0

	while true {
		if has_deadline and ms_sys_monotonic_ns() >= deadline_ns {
			return error(timed_out_error())
		}

		hop_url := http_url_text(current)
		hop_host := http_url_host(current)
		send_body := (
			(followed == 0 or keep_body)
			and (
				not body.is_empty()
				or hop_method == "POST"
				or hop_method == "PUT"
				or hop_method == "PATCH"
			)
		)
		plan := build_curl_header_lines(hop_headers, decompress, send_body)
		transfer := msstd_curl_transfer_start(
			client,
			hop_method,
			hop_url,
			hop_host,
			plan.lines,
			body,
			send_body,
			has_deadline,
			deadline_ns,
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

		action := redirect_action(head.status, hop_method)
		loc := find_first_field(head.fields, "Location")

		if action != null and loc != null and max_redirects != 0 {
			keep_body = keep_body and action.keep_body

			target := http_url_resolve(current, loc)

			if target == null {
				loc_text := loc.decode_utf8() or ""
				return error(
					Error(
						f"failed to parse Location header \"{loc_text}\": invalid redirect target",
						kind: "EIO",
					)
				)
			}

			if max_redirects >= 0 and followed >= max_redirects {
				return error(Error("redirect limit exceeded", kind: "EIO"))
			}
			if http_url_is_https(current) and not http_url_is_https(target) {
				return error(Error("TLS downgrade redirect rejected", kind: "EIO"))
			}

			target_host := http_url_host(target)
			if not curl_host_allowed(client, target_host) {
				return error(Error("network policy denied redirect", kind: "EIO"))
			}

			msstd_curl_transfer_discard(transfer)
			hop_headers = build_redirect_headers(
				hop_headers,
				first_url,
				current,
				target,
				keep_body,
				fields,
			)
			hop_method = action.method
			current = target
			followed += 1
			continue
		}

		gzip := is_decodes_gzip(plan.add_gzip, hop_method, head.fields)
		delivered_headers := finish_headers(head.fields, gzip)?
		meta := HttpResponseMetadata(
			status: head.status,
			headers: delivered_headers,
			protocol: head.protocol,
		)
		return ok(
			CurlBody(
				transfer: transfer,
				head: meta,
				gzip: gzip,
				closed: false,
				max_response_bytes: max_response_bytes,
			)
		)
	}
}

type OneShotGuard {
	client NativeHttpClient
}

fn move OneShotGuard.close() Void! {
	msstd_http_client_close(self.client)
}

fn one_shot_exchange(
	client NativeHttpClient,
	method,
	url String,
	fields HttpHeaders,
	body Bytes,
	max_response_bytes Int?,
	timeout Duration?,
) ClientResponse! {
	response := http_client_send(
		client,
		method,
		url,
		fields,
		body,
		max_response_bytes,
		timeout,
	)?
	meta := response.metadata()
	data := response.read_all()?
	return ok(ClientResponse(head: meta, body: data))
}

export fn http_one_shot_request(
	net NativeNetwork,
	method,
	url String,
	fields HttpHeaders,
	body Bytes,
	max_response_bytes Int?,
	timeout Duration?,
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
	res := one_shot_exchange(
		guard.client,
		method,
		url,
		fields,
		body,
		max_response_bytes,
		timeout,
	)
	msstd_http_client_close(guard.client)
	msstd_curl_client_detach(net, guard.client)
	return res
}
