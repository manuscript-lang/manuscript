// ms: allow_effect ffi

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	ConstPtr, Ptr, bytes_ptr from "@std/c.ms",
	HttpHeaders, headers from "@std/net/http.ms",

	ms_serve_int_to_ptr, ms_serve_rt_conn_consume, ms_serve_rt_conn_get,
	ms_serve_rt_conn_write_ptr, msstd_net_handle_close, msstd_serve_rt_conn_hijack,
	msstd_serve_rt_conn_take_hijacked,
	msstd_serve_rt_conn_unread from "@std/internal/abi/net.ms",
	MS_STATUS_OK from "@std/internal/abi/status.ms",
	msrt_bytes_from_ptr from "@std/internal/c/memory.ms",
	H1_BODY_NONE from "@std/internal/http/h1_body.ms",
	h1_method_name from "@std/internal/http/h1_parse.ms",
	head_first_line, head_line, header_canonical_name, header_eq_ci_range,
	header_valid_value_range from "@std/internal/http/headers.ms",
	flush_h1_first, read_h1_body,
	write_h1_body from "@std/internal/http/serve_h1_io.ms",
	flush_h2_first, read_h2_body,
	write_h2_body from "@std/internal/http/serve_h2_io.ms",
	CONN_UNREAD_LEN, ServeEx, body_allowed, ex_slot_from_addr, ex_view, put_ex,
	serve_addr_to_int, status_to_error,
	take_ex from "@std/internal/http/serve_types.ms",
	http_detect_content_type from "@std/internal/http/wire.ms",
	NativeHandle from "@std/internal/net/net.ms",
	NO_POS, invalid_input, limit_exceeded,
	resource_closed from "@std/internal/runtime/errors.ms",
)

fn is_reserved_header_name(hold bv &Bytes, off, n UInt) Bool {
	return (
		header_eq_ci_range(bv, off, n, "Content-Length".view_bytes())
		or header_eq_ci_range(bv, off, n, "Transfer-Encoding".view_bytes())
		or header_eq_ci_range(bv, off, n, "Connection".view_bytes())
	)
}

// Checks response headers: 1 for a reserved name or an invalid value, 2 for more than
// `limit` bytes on the wire, else 0. Names are valid by construction.
fn check_response_headers(hold hdrs &HttpHeaders, limit UInt) Int {
	var bytes UInt = 0

	for name in hdrs.names() {
		nb := name.view_bytes()
		if is_reserved_header_name(nb, 0, nb.length()) { return 1 }

		for value in hdrs.get_all_bytes(name) or [] {
			bytes += nb.length() + value.length() + 4
			if bytes > limit { return 2 }
			if not header_valid_value_range(value, 0, value.length()) { return 1 }
		}
	}

	return 0
}

fn blob_at(addr Int) ConstPtr[UInt8] {
	p Ptr[UInt8] := ms_serve_int_to_ptr(addr)
	return p.as_const()
}

fn raw_blob_text(ex &ServeEx, off, len UInt) String {
	if len == 0 { return "" }
	return (
		msrt_bytes_from_ptr(
			blob_at(ex.req_blob_addr + (off.to_int() or 0)), len
		).decode_utf8()
		or ""
	)
}

export fn serve_exchange_method(addr Int) String {
	ex := ex_view(addr)
	if ex.method_code != 0 { return h1_method_name(ex.method_code) }

	return ex.method.clone()
}

export fn serve_exchange_path(addr Int) String {
	ex := ex_view(addr)
	if ex.use_raw_target { return raw_blob_text(ex, ex.raw_path_off, ex.raw_path_len) }

	return ex.path.clone()
}

export fn serve_exchange_query(addr Int) String {
	ex := ex_view(addr)
	if ex.use_raw_target {
		return raw_blob_text(ex, ex.raw_query_off, ex.raw_query_len)
	}

	return ex.query.clone()
}

export fn serve_exchange_protocol(addr Int) String {
	ex := ex_view(addr)
	if ex.is_h2 { return "HTTP/2.0" }
	if ex.minor == 0 { return "HTTP/1.0" }

	return "HTTP/1.1"
}

// The headers of the request head `head`, in arrival order with canonical names.
export fn headers_from_head(hold head &Bytes) HttpHeaders {
	var out = headers()
	var pos = head_first_line(head)

	while true {
		line := head_line(head, pos)
		if line == null { return out }

		void out.append(
			header_canonical_name(
				head.view(line.name_off, line.name_off + line.name_len)
			),
			head.view(line.value_off, line.value_off + line.value_len),
		)
		pos = line.next
	}
}

export fn serve_exchange_headers(addr Int) HttpHeaders {
	ex := ex_view(addr)
	if not ex.use_raw_req_hdrs { return ex.req_hdrs.clone() }

	head := msrt_bytes_from_ptr(blob_at(ex.req_blob_addr), ex.req_blob_len)
	return headers_from_head(head)
}

type HeldEx {
	slot Ptr[ServeEx]
	ex ServeEx
}

fn move HeldEx.close() Void! {
	put_ex(self.slot, self.ex)
}

fn hold_ex(addr Int) HeldEx {
	slot := ex_slot_from_addr(addr)
	return HeldEx(slot: slot, ex: take_ex(slot))
}

export fn serve_exchange_set_ws_shared(addr, sh Int) Void {
	var h = hold_ex(addr)
	h.ex.ws_shared = sh
}

export fn serve_exchange_ws_shared(addr Int) Int {
	return ex_view(addr).ws_shared
}

export fn serve_exchange_close(addr Int) Void {
	var h = hold_ex(addr)
	h.ex.response_closed = true

	rc := h.ex.rt_conn
	if rc == null { return }

	hij := msstd_serve_rt_conn_take_hijacked(serve_addr_to_int(rc.address()))

	if hij.is_ok() {
		hc := hij.get()

		if hc != null {
			nh := NativeHandle(raw: hc)
			msstd_net_handle_close(nh.raw)
		}
	}
}

export fn serve_exchange_upgrade_flags(addr Int) Int {
	ex := ex_view(addr)
	if (
		ex.response_closed or ex.headers_sent or ex.response_started or ex.upgraded
		or ex.upgrade_rejected or ex.is_h2 or ex.rt_conn == null
	) {
		return 0
	}

	var flags = 1
	if ex.has_tls { flags += 2 }
	if ex.minor == 1 { flags += 4 }
	return flags
}

export fn serve_exchange_reject_upgrade(addr Int, response &Bytes) Void {
	var h = hold_ex(addr)
	if (h.ex.upgraded or h.ex.upgrade_rejected or h.ex.is_h2 or h.ex.headers_sent) {
		return
	}

	h.ex.upgrade_rejected = true
	h.ex.response_started = true
	h.ex.headers_sent = true
	h.ex.response_closed = true
	h.ex.response_complete = true
	h.ex.keep_alive = false

	rc := h.ex.rt_conn
	if rc != null and response.length() > 0 {
		void ms_serve_rt_conn_write_ptr(
			rc, bytes_ptr(response), response.length(), h.ex.deadline_ns
		)
	}
}

export fn serve_exchange_hijack(addr Int, response &Bytes) NativeHandle! {
	var h = hold_ex(addr)
	rc := h.ex.rt_conn
	if (
		h.ex.is_h2 or h.ex.upgraded or h.ex.response_closed or h.ex.headers_sent
		or rc == null
	) {
		return error(invalid_input())
	}

	if response.length() > 0 {
		st := ms_serve_rt_conn_write_ptr(
			rc, bytes_ptr(response), response.length(), h.ex.deadline_ns
		).to_int()
		if st != MS_STATUS_OK { return error(status_to_error(st)) }
	}

	if ms_serve_rt_conn_get(rc, CONN_UNREAD_LEN) > 0 {
		unread := msstd_serve_rt_conn_unread(rc)
		h.ex.leftover.clear()
		h.ex.leftover.append_bytes(unread)
		ms_serve_rt_conn_consume(rc, unread.length())
	}

	h.ex.upgraded = true
	h.ex.keep_alive = false
	h.ex.response_started = true
	h.ex.headers_sent = true
	h.ex.response_complete = true
	h.ex.deadline_ns = -1
	return ok(
		NativeHandle(
			raw: msstd_serve_rt_conn_hijack(serve_addr_to_int(rc.address()))
		)
	)
}

export fn serve_exchange_hijacked(addr Int) NativeHandle?! {
	rc := ex_view(addr).rt_conn
	if rc == null { return ok(null) }

	hc := msstd_serve_rt_conn_take_hijacked(serve_addr_to_int(rc.address()))?
	if hc == null { return ok(null) }

	return ok(NativeHandle(raw: hc))
}

export fn serve_exchange_take_leftover(addr Int) Bytes {
	var h = hold_ex(addr)
	lb := h.ex.leftover
	h.ex.leftover = BytesBuilder()
	return lb.build()
}

export fn serve_exchange_read(addr Int, max_bytes UInt?) Bytes?! {
	if max_bytes != null and max_bytes == 0 { return error(invalid_input()) }

	var h = hold_ex(addr)
	if h.ex.upgraded or h.ex.response_closed { return error(resource_closed()) }
	if h.ex.is_h2 { return read_h2_body(h.ex, max_bytes) }
	if (
		h.ex.dec.mode == H1_BODY_NONE and not h.ex.expect_continue
		and h.ex.decoded_pos == 0
	) {
		return ok(null)
	}

	return read_h1_body(h.ex, max_bytes)
}

fn validate_headers(hold fields &HttpHeaders, ex &ServeEx) Void! {
	chk := check_response_headers(fields, ex.max_header.to_uint64() or NO_POS)
	if chk == 1 { return error(invalid_input()) }
	if chk == 2 { return error(limit_exceeded()) }
}

fn exchange_writable(ex &ServeEx) Bool {
	return not (ex.response_closed or ex.headers_sent or ex.upgraded)
}

export fn serve_exchange_send_headers(addr, status Int, fields &HttpHeaders) Void! {
	if status < 200 or status > 599 { return error(invalid_input()) }

	var h = hold_ex(addr)
	if not exchange_writable(h.ex) { return error(resource_closed()) }

	validate_headers(fields, h.ex)?
	h.ex.status = status
	h.ex.headers_sent = true
	h.ex.staged_hdrs = fields.clone()
}

fn check_body_write(var ex &ServeEx, dlen UInt) Void! {
	if ex.response_closed or ex.upgraded { return error(resource_closed()) }
	if not ex.headers_sent or ex.response_complete { return error(invalid_input()) }

	max_response := ex.max_response.to_uint64()

	if dlen > 0 and max_response != null and (ex.resp_written + dlen) > max_response {
		ex.response_oversized = true
		return error(Error("response too large", kind: "EOVERFLOW"))
	}

	if not body_allowed(ex.status) { return error(invalid_input()) }
}

export fn serve_exchange_write_bytes(addr Int, data &Bytes) Void! {
	var h = hold_ex(addr)
	check_body_write(h.ex, data.length())?
	if h.ex.is_head { return ok() }
	if not h.ex.is_h2 { return write_h1_body(h.ex, data) }
	if not h.ex.response_started { return flush_h2_first(h.ex, data, null, false) }

	return write_h2_body(h.ex, data, false)
}

fn flush_first(var ex &ServeEx, hold first &Bytes, length UInt?, end_now Bool) Void! {
	if ex.is_h2 { return flush_h2_first(ex, first, length, end_now) }
	return flush_h1_first(ex, first, length)
}

fn head_only_length(advertises Bool, hold body &Bytes, var fields &HttpHeaders) UInt {
	blen UInt := body.length()
	if not advertises or blen == 0 { return 0 }

	fields.remove("Content-Length")
	void fields.append("Content-Length", f"{blen}")
	if not fields.contains("Content-Type") {
		void fields.append("Content-Type", http_detect_content_type(body))
	}
	return blen
}

fn note_oversized(var ex &ServeEx, blen UInt) Bool {
	max_response := ex.max_response.to_uint64()
	if blen == 0 or max_response == null or blen <= max_response { return false }

	ex.response_oversized = true
	return true
}

fn send_staged(var ex &ServeEx, status Int, fields &HttpHeaders, body &Bytes) Void! {
	blen UInt := body.length()
	var cloned = fields.clone()
	allowed := body_allowed(status)

	if blen == 0 or ex.is_head or not allowed {
		head_len := head_only_length(ex.is_head and allowed, body, cloned)
		ex.staged_hdrs = cloned
		return flush_first(ex, Bytes(), head_len, true)
	}

	ex.staged_hdrs = cloned
	return flush_first(ex, body, blen, true)
}

export fn serve_exchange_send(
	addr, status Int, fields &HttpHeaders, body &Bytes
) Void! {
	if status < 200 or status > 599 { return error(invalid_input()) }

	var h = hold_ex(addr)
	if not exchange_writable(h.ex) { return error(resource_closed()) }

	validate_headers(fields, h.ex)?
	if note_oversized(h.ex, body.length()) {
		return error(Error("response too large", kind: "EOVERFLOW"))
	}

	h.ex.status = status
	h.ex.headers_sent = true
	send_staged(h.ex, status, fields, body)?
	h.ex.response_complete = true
	h.ex.response_closed = true
}
