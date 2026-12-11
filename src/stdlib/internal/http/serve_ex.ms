// ms: allow_effect ffi

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	ConstPtr, Ptr, bytes_ptr from "@std/c.ms",
	HttpHeaders, headers from "@std/net/http.ms",

	H1_BODY_NONE from "@std/internal/http/h1_body.ms",
	FastSpec, h1_format_fast_response from "@std/internal/http/h1_resp.ms",
	head_first_line,
	head_line,
	header_canonical_name,
	header_eq_ci_range,
	header_valid_value_range from "@std/internal/http/headers.ms",
	ms_serve_int_to_ptr,
	ms_serve_rt_conn_consume,
	ms_serve_rt_conn_get,
	ms_serve_rt_conn_write_ptr,
	msrt_serve_slot_swap,
	msstd_serve_copy_bb,
	msstd_serve_copy_str,
	msstd_serve_rt_conn_hijack,
	msstd_serve_rt_conn_take_hijacked,
	ServeSlots from "@std/internal/http/http.ms",
	msstd_serve_rt_conn_unread from "@std/internal/http/http.ms",
	flush_h1_first,
	read_h1_body,
	write_h1_body from "@std/internal/http/serve_h1_io.ms",
	flush_h2_first,
	read_h2_body,
	write_h2_body from "@std/internal/http/serve_h2_io.ms",
	CONN_UNREAD_LEN,
	MS_STATUS_OK,
	SLOT_DCACHE_BUF,
	SLOT_LEFTOVER,
	SLOT_METHOD,
	SLOT_OUT_BUF,
	SLOT_PATH,
	SLOT_QUERY,
	SLOT_REQ_HDRS,
	ServeEx,
	body_allowed,
	box_from_addr,
	method_name_from_code,
	refresh_dcache,
	serve_addr_to_int,
	slot_clone_headers,
	slot_clone_str,
	status_to_error,
	swap_staged,
	write_out from "@std/internal/http/serve_types.ms",
	http_detect_content_type,
	http_detect_content_type_code from "@std/internal/http/wire.ms",
	NativeHandle, msstd_net_handle_close from "@std/internal/net/net.ms",
	invalid_input, limit_exceeded from "@std/internal/runtime/errors.ms",
)

// A position that is absent; as a limit, no limit.
NO_POS UInt := 18446744073709551615

export fn is_reserved_header_name(hold bv &Bytes, off, n UInt) Bool {
	if header_eq_ci_range(bv, off, n, "Content-Length".view_bytes()) {
		return true
	}
	if header_eq_ci_range(bv, off, n, "Transfer-Encoding".view_bytes()) {
		return true
	}
	if header_eq_ci_range(bv, off, n, "Connection".view_bytes()) {
		return true
	}

	return false
}

// Checks response headers: 1 for a reserved name or an invalid value, 2 for more than
// `limit` bytes on the wire, else 0. Names are valid by construction.
export fn check_response_headers(hold hdrs &HttpHeaders, limit UInt) Int {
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

export fn serve_exchange_method(addr Int) String {
	box := box_from_addr(addr).read()
	if box.method_code != 0 { return method_name_from_code(box.method_code) }

	slots := box.slots
	if slots != null { return slot_clone_str(slots, SLOT_METHOD) }

	return ""
}

// The request bytes the box points at, `addr` being an address inside `req_blob_addr`.
fn blob_at(addr Int) ConstPtr[UInt8] {
	p Ptr[UInt8] := ms_serve_int_to_ptr(addr)
	return p.as_const()
}

export fn serve_exchange_path(addr Int) String {
	box := box_from_addr(addr).read()
	if box.use_raw_target != 0 {
		return if box.raw_path_len > 0 {
			msstd_serve_copy_str(
				blob_at(
					box.req_blob_addr + (
						box.raw_path_off.to_int() or 0
					)
				),
				box.raw_path_len,
			)
		} else {
			""
		}
	}

	slots := box.slots
	if slots != null { return slot_clone_str(slots, SLOT_PATH) }

	return ""
}

export fn serve_exchange_query(addr Int) String {
	box := box_from_addr(addr).read()
	if box.use_raw_target != 0 {
		return if box.raw_query_len > 0 {
			msstd_serve_copy_str(
				blob_at(
					box.req_blob_addr + (
						box.raw_query_off.to_int() or 0
					)
				),
				box.raw_query_len,
			)
		} else {
			""
		}
	}

	slots := box.slots
	if slots != null { return slot_clone_str(slots, SLOT_QUERY) }

	return ""
}

export fn serve_exchange_protocol(addr Int) String {
	box := box_from_addr(addr).read()
	if box.is_h2 != 0 { return "HTTP/2.0" }
	if box.minor == 0 { return "HTTP/1.0" }

	return "HTTP/1.1"
}

// The headers of the request head `head`, in arrival order with canonical names.
export fn headers_from_head(hold head &Bytes) HttpHeaders {
	var out = headers()
	var pos = head_first_line(head)

	while true {
		line := head_line(head, pos)
		if line == null { return out }

		void out.append_bytes(
			header_canonical_name(
				head.view(line.name_off, line.name_off + line.name_len)
			),
			head.view(line.value_off, line.value_off + line.value_len),
		)
		pos = line.next
	}
}

export fn serve_exchange_headers(addr Int) HttpHeaders {
	box := box_from_addr(addr).read()
	slots := box.slots
	if slots == null { return headers() }
	if box.use_raw_req_hdrs == 0 { return slot_clone_headers(slots, SLOT_REQ_HDRS) }

	head := msstd_serve_copy_bb(
		blob_at(box.req_blob_addr), box.req_blob_len
	)
	return headers_from_head(head.view(0, head.length()))
}

export fn serve_exchange_set_ws_shared(addr, sh Int) Void {
	p := box_from_addr(addr)
	var box = p.read()
	box.ws_shared = sh
}

export fn serve_exchange_ws_shared(addr Int) Int {
	return box_from_addr(addr).read().ws_shared
}

export fn serve_exchange_close(addr Int) Void {
	p := box_from_addr(addr)
	var box = p.read()
	box.response_closed = 1

	rc := box.rt_conn

	if rc != null {
		hij := msstd_serve_rt_conn_take_hijacked(serve_addr_to_int(rc.address()))

		if hij.is_ok() {
			hc := hij.get()
			if hc != null { msstd_net_handle_close(hc) }
		}
	}
}

export fn serve_exchange_upgrade_flags(addr Int) Int {
	box := box_from_addr(addr).read()
	if (
		box.response_closed != 0 or box.headers_sent != 0 or box.response_started != 0
		or box.upgraded != 0 or box.upgrade_rejected != 0 or box.is_h2 != 0
		or box.rt_conn == null
	) {
		return 0
	}

	var flags = 1
	if box.has_tls != 0 { flags += 2 }
	if box.minor == 1 { flags += 4 }
	return flags
}

export fn serve_exchange_reject_upgrade(addr Int, response &Bytes) Void {
	p := box_from_addr(addr)
	var box = p.read()
	if (
		box.upgraded != 0 or box.upgrade_rejected != 0 or box.is_h2 != 0
		or box.headers_sent != 0
	) {
		return
	}

	box.upgrade_rejected = 1
	box.response_started = 1
	box.headers_sent = 1
	box.response_closed = 1
	box.response_complete = 1
	box.keep_alive = 0

	rc := box.rt_conn
	if rc != null and response.length() > 0 {
		void ms_serve_rt_conn_write_ptr(
			rc, bytes_ptr(response), response.length(), box.deadline_ns
		)
	}
}

export fn serve_exchange_hijack(addr Int, response &Bytes) NativeHandle! {
	p := box_from_addr(addr)
	var box = p.read()
	rc := box.rt_conn
	slots := box.slots
	if (
		box.is_h2 != 0 or box.upgraded != 0 or box.response_closed != 0
		or box.headers_sent != 0 or rc == null or slots == null
	) {
		return error(invalid_input())
	}

	if response.length() > 0 {
		st := ms_serve_rt_conn_write_ptr(
			rc, bytes_ptr(response), response.length(), box.deadline_ns
		).to_int()
		if st != MS_STATUS_OK { return error(status_to_error(st)) }
	}

	ulen := ms_serve_rt_conn_get(rc, CONN_UNREAD_LEN)

	if ulen > 0 {
		unread := msstd_serve_rt_conn_unread(rc)
		var lb = BytesBuilder()
		msrt_serve_slot_swap(slots, SLOT_LEFTOVER, lb)
		lb.clear()
		lb.append_bytes(unread)
		msrt_serve_slot_swap(slots, SLOT_LEFTOVER, lb)
		ms_serve_rt_conn_consume(rc, unread.length())
	}

	box.upgraded = 1
	box.keep_alive = 0
	box.response_started = 1
	box.headers_sent = 1
	box.response_complete = 1
	box.deadline_ns = -1
	return ok(msstd_serve_rt_conn_hijack(serve_addr_to_int(rc.address())))
}

export fn serve_exchange_hijacked(addr Int) NativeHandle?! {
	box := box_from_addr(addr).read()
	rc := box.rt_conn
	if rc == null { return ok(null) }

	return msstd_serve_rt_conn_take_hijacked(serve_addr_to_int(rc.address()))
}

export fn serve_exchange_take_leftover(addr Int) Bytes {
	p := box_from_addr(addr)
	box := p.read()
	slots := box.slots
	if slots == null { return Bytes() }

	var lb = BytesBuilder()
	msrt_serve_slot_swap(slots, SLOT_LEFTOVER, lb)
	return lb.build()
}

// Whether `max_bytes` is absent or positive.
fn valid_read_max(max_bytes UInt?) Bool {
	return max_bytes == null or max_bytes > 0
}

// Whether the request has no body bytes to read.
fn has_no_body(box &ServeEx) Bool {
	return (
		box.dec_mode == H1_BODY_NONE and box.expect_continue == 0
		and box.decoded_pos == 0
	)
}

export fn serve_exchange_read(addr Int, max_bytes UInt?) Bytes?! {
	if not valid_read_max(max_bytes) { return error(invalid_input()) }

	box_ptr := box_from_addr(addr)
	box := box_ptr.read()
	if box.upgraded != 0 or box.response_closed != 0 {
		return error(Error("closed", kind: "EBADF"))
	}
	if box.is_h2 != 0 {
		return read_h2_body(box_ptr, max_bytes != null, max_bytes or 0)
	}
	if has_no_body(box) { return ok(null) }

	return read_h1_body(box_ptr, max_bytes != null, max_bytes or 0)
}

// The header limit of the exchange; a negative value means no limit.
fn header_limit(box &ServeEx) UInt {
	return box.max_header.to_uint64() or NO_POS
}

// Checks the response headers against the exchange's header limit.
fn validate_headers(hold fields &HttpHeaders, limit UInt) Void! {
	chk := check_response_headers(fields, limit)
	if chk == 1 { return error(invalid_input()) }
	if chk == 2 { return error(limit_exceeded()) }
}

fn exchange_writable(box &ServeEx) Bool {
	return (
		box.response_closed == 0 and box.headers_sent == 0 and box.upgraded == 0
		and box.slots != null
	)
}

export fn serve_exchange_send_headers(addr, status Int, fields &HttpHeaders) Void! {
	if status < 200 or status > 599 { return error(invalid_input()) }

	box_ptr := box_from_addr(addr)
	var box = box_ptr.read()
	slots := box.slots
	if not exchange_writable(box) or slots == null {
		return error(Error("closed", kind: "EBADF"))
	}

	validate_headers(fields, header_limit(box))?
	box.status = status
	box.headers_sent = 1

	var cloned = fields.clone()
	swap_staged(slots, cloned)
}

// Checks that `dlen` more body bytes may be written to the response.
fn check_body_write(box_ptr Ptr[ServeEx], dlen UInt) Void! {
	var box = box_ptr.read()
	if box.response_closed != 0 or box.upgraded != 0 or box.slots == null {
		return error(Error("closed", kind: "EBADF"))
	}
	if box.headers_sent == 0 or box.response_complete != 0 {
		return error(invalid_input())
	}

	max_response := box.max_response.to_uint64()

	if (dlen > 0 and max_response != null and (box.resp_written + dlen) > max_response) {
		box.response_oversized = 1
		return error(Error("response too large", kind: "EOVERFLOW"))
	}

	if not body_allowed(box.status) { return error(invalid_input()) }
}

export fn serve_exchange_write_bytes(addr Int, data &Bytes) Void! {
	box_ptr := box_from_addr(addr)
	check_body_write(box_ptr, data.length())?

	box := box_ptr.read()
	if box.is_head != 0 { return ok() }
	if box.is_h2 == 0 { return write_h1_body(box_ptr, data) }
	if box.response_started == 0 { return flush_h2_first(box_ptr, data, null, false) }

	return write_h2_body(box_ptr, data, false)
}

// Starts the response with `first` as the start of its body, `length` bytes in all
// (null when unknown).
fn flush_first(
	box_ptr Ptr[ServeEx], hold first &Bytes, length UInt?, end_now Bool
) Void! {
	if box_ptr.read().is_h2 != 0 {
		return flush_h2_first(box_ptr, first, length, end_now)
	}
	return flush_h1_first(box_ptr, first, length)
}

// Sends a response with no extra headers in one write.
fn send_fast_h1(
	box_ptr Ptr[ServeEx], slots Ptr[ServeSlots], status Int, hold body &Bytes
) Void! {
	var fast = box_ptr.read()
	blen UInt := body.length()
	max_response := fast.max_response.to_uint64()

	if blen > 0 and max_response != null and blen > max_response {
		fast.response_oversized = 1
		return error(Error("response too large", kind: "EOVERFLOW"))
	}

	allowed := body_allowed(status)
	is_head := fast.is_head != 0
	var dcache = BytesBuilder()
	refresh_dcache(slots, fast.dcache_sec, dcache)

	var out_buf = BytesBuilder()
	msrt_serve_slot_swap(slots, SLOT_OUT_BUF, out_buf)
	out_buf.clear()

	ct_code := if allowed and blen > 0 { http_detect_content_type_code(body) } else { 0 }
	spec := FastSpec(
		status: status, ct_code: ct_code, allowed: allowed, is_head: is_head,
		keep_alive: fast.keep_alive != 0
	)
	h1_format_fast_response(out_buf, spec, dcache.view(0, dcache.length()), body)
	msrt_serve_slot_swap(slots, SLOT_DCACHE_BUF, dcache)
	fast.status = status
	fast.headers_sent = 1
	fast.response_started = 1
	fast.response_complete = 1
	fast.response_closed = 1
	if allowed and blen > 0 and not is_head { fast.resp_written += blen }

	write_err := write_out(fast.rt_conn, out_buf, fast.deadline_ns)
	msrt_serve_slot_swap(slots, SLOT_OUT_BUF, out_buf)
	if write_err != MS_STATUS_OK { return error(status_to_error(write_err)) }
}

// Records and reports a response body over the exchange's limit.
fn note_oversized(box_ptr Ptr[ServeEx], blen UInt) Bool {
	var box = box_ptr.read()
	max_response := box.max_response.to_uint64()
	if blen == 0 or max_response == null or blen <= max_response { return false }

	box.response_oversized = 1
	return true
}

// The length a HEAD-style response advertises; fills Content-Length and
// Content-Type when it advertises a body that is not sent.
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

// Sends a response whose status, headers and body are all given.
fn send_staged(
	box_ptr Ptr[ServeEx], slots Ptr[ServeSlots], status Int, fields &HttpHeaders,
	hold body &Bytes
) Void! {
	blen UInt := body.length()
	validate_headers(fields, header_limit(box_ptr.read()))?
	if note_oversized(box_ptr, blen) {
		return error(Error("response too large", kind: "EOVERFLOW"))
	}

	var box = box_ptr.read()
	box.status = status
	box.headers_sent = 1

	var cloned = fields.clone()
	allowed := body_allowed(status)

	if blen == 0 or box.is_head != 0 or not allowed {
		head_len := head_only_length(box.is_head != 0 and allowed, body, cloned)
		swap_staged(slots, cloned)
		flush_first(box_ptr, Bytes(), head_len, true)?
	} else {
		swap_staged(slots, cloned)
		flush_first(box_ptr, body, blen, true)?
	}

	var done = box_ptr.read()
	done.response_complete = 1
	done.response_closed = 1
}

export fn serve_exchange_send(
	addr, status Int, fields &HttpHeaders, body &Bytes
) Void! {
	if status < 200 or status > 599 { return error(invalid_input()) }

	box_ptr := box_from_addr(addr)
	box := box_ptr.read()
	slots := box.slots
	if not exchange_writable(box) or slots == null {
		return error(Error("closed", kind: "EBADF"))
	}
	if box.is_h2 == 0 and fields.names().is_empty() and body.length() <= 1073741824 {
		return send_fast_h1(box_ptr, slots, status, body)
	}

	return send_staged(box_ptr, slots, status, fields, body)
}
