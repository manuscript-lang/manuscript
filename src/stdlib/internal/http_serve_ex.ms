// ms: allow_effect ffi

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	bytes_ptr from "@std/c.ms",
	Error from "@std/core.ms",

	invalid_input, limit_exceeded from "@std/internal/errors.ms",
	ms_serve_int_to_ptr,
	ms_serve_rt_conn_consume,
	ms_serve_rt_conn_get,
	ms_serve_rt_conn_write_ptr,
	msstd_serve_copy_bb,
	msstd_serve_copy_ints,
	msstd_serve_copy_str,
	msstd_serve_rt_conn_hijack,
	msstd_serve_rt_conn_take_hijacked,
	msstd_serve_rt_conn_unread,
	msstd_serve_slot_clone_bb,
	msstd_serve_slot_clone_ints,
	msstd_serve_slot_clone_str,
	msstd_serve_slot_swap_bb from "@std/internal/http.ms",
	H1_BODY_NONE from "@std/internal/http_h1_body.ms",
	FastSpec,
	h1_format_fast_response,
	h1_write_chunk from "@std/internal/http_h1_resp.ms",
	HeaderStore,
	header_eq_ci_range,
	header_store_clone,
	header_store_contains,
	header_store_new,
	header_store_set,
	header_valid_name_range,
	header_valid_value_range from "@std/internal/http_headers.ms",
	flush_h1_first, read_h1_body from "@std/internal/http_serve_h1_io.ms",
	flush_h2_first,
	read_h2_body,
	write_h2_body from "@std/internal/http_serve_h2_io.ms",
	CONN_UNREAD_LEN,
	MS_STATUS_OK,
	SLOT_DCACHE_BUF,
	SLOT_LEFTOVER,
	SLOT_METHOD,
	SLOT_OUT_BUF,
	SLOT_PATH,
	SLOT_QUERY,
	SLOT_REQ_BLOB,
	SLOT_REQ_GROUPS,
	SLOT_REQ_VALS,
	SLOT_STAGED_BLOB,
	SLOT_STAGED_GROUPS,
	SLOT_STAGED_VALS,
	body_allowed,
	box_from_addr,
	method_name_from_code,
	refresh_dcache,
	serve_addr_to_int,
	status_to_error,
	swap_hdrs from "@std/internal/http_serve_types.ms",
	http_detect_content_type,
	http_detect_content_type_code from "@std/internal/http_wire.ms",
	NativeConnection, msstd_net_connection_close from "@std/internal/net.ms",
)

export fn is_reserved_header_name(hold bv Bytes, off, n Int) Bool {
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

export fn check_response_headers(hold store HeaderStore, limit Int) Int {
	gcount := store.groups.length() / 4
	if gcount == 0 { return 0 }

	bv := store.blob.view(0, store.blob.length())
	var bytes = 0
	var g = 0

	while g < gcount {
		base := g * 4
		noff := store.groups[base]
		nlen := store.groups[base + 1]
		if (
			not header_valid_name_range(bv, noff, nlen)
			or is_reserved_header_name(bv, noff, nlen)
		) {
			return 1
		}

		vf := store.groups[base + 2]
		vc := store.groups[base + 3]
		var v = 0

		while v < vc {
			vi := (vf + v) * 2
			voff := store.vals[vi]
			vlen := store.vals[vi + 1]
			bytes += nlen + vlen + 4
			if limit >= 0 and bytes > limit { return 2 }
			if not header_valid_value_range(bv, voff, vlen) { return 1 }

			v += 1
		}

		g += 1
	}

	return 0
}

export fn serve_exchange_method(addr Int) String {
	box := box_from_addr(addr).read()
	if box.method_code != 0 { return method_name_from_code(box.method_code) }

	slots := box.slots
	if slots != null { return msstd_serve_slot_clone_str(slots, SLOT_METHOD) }

	return ""
}

export fn serve_exchange_path(addr Int) String {
	box := box_from_addr(addr).read()
	if box.use_raw_target != 0 {
		return if box.raw_path_len > 0 {
			msstd_serve_copy_str(
				ms_serve_int_to_ptr(box.req_blob_addr + box.raw_path_off),
				box.raw_path_len
			)
		} else {
			""
		}
	}

	slots := box.slots
	if slots != null { return msstd_serve_slot_clone_str(slots, SLOT_PATH) }

	return ""
}

export fn serve_exchange_query(addr Int) String {
	box := box_from_addr(addr).read()
	if box.use_raw_target != 0 {
		return if box.raw_query_len > 0 {
			msstd_serve_copy_str(
				ms_serve_int_to_ptr(box.req_blob_addr + box.raw_query_off),
				box.raw_query_len
			)
		} else {
			""
		}
	}

	slots := box.slots
	if slots != null { return msstd_serve_slot_clone_str(slots, SLOT_QUERY) }

	return ""
}

export fn serve_exchange_protocol(addr Int) String {
	box := box_from_addr(addr).read()
	if box.is_h2 != 0 { return "HTTP/2.0" }
	if box.minor == 0 { return "HTTP/1.0" }

	return "HTTP/1.1"
}

export fn serve_exchange_headers(addr Int) HeaderStore {
	box := box_from_addr(addr).read()
	slots := box.slots
	if slots == null { return header_store_new() }

	if box.use_raw_req_hdrs != 0 {
		blob := msstd_serve_copy_bb(
			ms_serve_int_to_ptr(box.req_blob_addr), box.req_blob_len
		)
		groups := msstd_serve_copy_ints(
			ms_serve_int_to_ptr(box.req_groups_addr), box.req_groups_len
		)
		vals := msstd_serve_copy_ints(
			ms_serve_int_to_ptr(box.req_vals_addr), box.req_vals_len
		)
		return HeaderStore(blob: blob, groups: groups, vals: vals)
	}

	blob := msstd_serve_slot_clone_bb(slots, SLOT_REQ_BLOB)
	groups := msstd_serve_slot_clone_ints(slots, SLOT_REQ_GROUPS)
	vals := msstd_serve_slot_clone_ints(slots, SLOT_REQ_VALS)
	return HeaderStore(blob: blob, groups: groups, vals: vals)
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
			if hc != null { msstd_net_connection_close(hc) }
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

export fn serve_exchange_reject_upgrade(addr Int, response Bytes) Void {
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

export fn serve_exchange_hijack(addr Int, response Bytes) NativeConnection! {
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
		msstd_serve_slot_swap_bb(slots, SLOT_LEFTOVER, lb)
		lb.clear()
		lb.append_bytes(unread)
		msstd_serve_slot_swap_bb(slots, SLOT_LEFTOVER, lb)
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

export fn serve_exchange_hijacked(addr Int) NativeConnection?! {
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
	msstd_serve_slot_swap_bb(slots, SLOT_LEFTOVER, lb)
	return lb.build()
}

export fn serve_exchange_read(addr Int, max_bytes Int?) Bytes?! {
	if max_bytes != null and max_bytes <= 0 {
		return error(invalid_input())
	}

	box := box_from_addr(addr).read()
	if box.upgraded != 0 or box.response_closed != 0 {
		return error(Error("closed", kind: "EBADF"))
	}
	if box.is_h2 != 0 {
		return read_h2_body(box_from_addr(addr), max_bytes != null, max_bytes or 0)
	}
	if (
		box.dec_mode == H1_BODY_NONE and box.expect_continue == 0
		and box.decoded_pos == 0
	) {
		return ok(null)
	}

	return read_h1_body(box_from_addr(addr), max_bytes != null, max_bytes or 0)
}

export fn serve_exchange_send_headers(addr, status Int, headers HeaderStore) Void! {
	if status < 200 or status > 599 {
		return error(invalid_input())
	}

	box_ptr := box_from_addr(addr)
	var box = box_ptr.read()
	slots := box.slots
	if (
		box.response_closed != 0 or box.headers_sent != 0 or box.upgraded != 0
		or slots == null
	) {
		return error(Error("closed", kind: "EBADF"))
	}

	chk := check_response_headers(headers, box.max_header)
	if chk == 1 { return error(invalid_input()) }
	if chk == 2 { return error(limit_exceeded()) }

	box.status = status
	box.headers_sent = 1

	var cloned = header_store_clone(headers)
	swap_hdrs(slots, SLOT_STAGED_BLOB, SLOT_STAGED_GROUPS, SLOT_STAGED_VALS, cloned)
}

export fn serve_exchange_write_bytes(addr Int, data Bytes) Void! {
	box_ptr := box_from_addr(addr)
	var box = box_ptr.read()
	slots := box.slots
	if box.response_closed != 0 or box.upgraded != 0 or slots == null {
		return error(Error("closed", kind: "EBADF"))
	}
	if box.headers_sent == 0 or box.response_complete != 0 {
		return error(invalid_input())
	}

	dlen := data.length()

	if (
		dlen > 0 and box.max_response >= 0
		and (box.resp_written + dlen) > box.max_response
	) {
		box.response_oversized = 1
		return error(Error("response too large", kind: "EOVERFLOW"))
	}

	if not body_allowed(box.status) {
		return error(invalid_input())
	}
	if box.is_head != 0 { return ok() }

	if box.is_h2 != 0 {
		if box.response_started == 0 {
			return flush_h2_first(box_ptr, data, dlen, -1, false)
		}
		return write_h2_body(box_ptr, data, dlen, false)
	}

	if box.response_started == 0 { return flush_h1_first(box_ptr, data, dlen, -1) }
	if dlen == 0 { return ok() }

	var out_buf = BytesBuilder()
	msstd_serve_slot_swap_bb(slots, SLOT_OUT_BUF, out_buf)
	out_buf.clear()

	if box.chunked_out != 0 {
		h1_write_chunk(out_buf, data)
	} else {
		out_buf.append_bytes(data)
	}

	box.resp_written += dlen

	var write_err = MS_STATUS_OK
	rc := box.rt_conn
	if rc != null {
		write_err = ms_serve_rt_conn_write_ptr(
			rc, bytes_ptr(out_buf.view(0, out_buf.length())), out_buf.length(),
			box.deadline_ns
		).to_int()
	}
	msstd_serve_slot_swap_bb(slots, SLOT_OUT_BUF, out_buf)
	if write_err != MS_STATUS_OK { return error(status_to_error(write_err)) }
}

export fn serve_exchange_send(addr, status Int, headers HeaderStore, body Bytes) Void! {
	if status < 200 or status > 599 {
		return error(invalid_input())
	}

	fast_ptr := box_from_addr(addr)
	var fast = fast_ptr.read()
	slots := fast.slots
	if (
		fast.response_closed != 0 or fast.headers_sent != 0 or fast.upgraded != 0
		or slots == null
	) {
		return error(Error("closed", kind: "EBADF"))
	}

	blen := body.length()

	if fast.is_h2 == 0 and headers.groups.is_empty() and blen <= 1073741824 {
		if blen > 0 and fast.max_response >= 0 and blen > fast.max_response {
			fast.response_oversized = 1
			return error(Error("response too large", kind: "EOVERFLOW"))
		}

		allowed := body_allowed(status)
		is_head := fast.is_head != 0
		keep_alive := fast.keep_alive != 0
		var dcache = BytesBuilder()
		refresh_dcache(slots, fast.dcache_sec, dcache)

		var out_buf = BytesBuilder()
		msstd_serve_slot_swap_bb(slots, SLOT_OUT_BUF, out_buf)
		out_buf.clear()

		ct_code := if allowed and blen > 0 {
			http_detect_content_type_code(body)
		} else {
			0
		}
		spec := FastSpec(
			status: status, ct_code: ct_code, allowed: allowed, is_head: is_head,
			keep_alive: keep_alive
		)
		h1_format_fast_response(out_buf, spec, dcache.view(0, dcache.length()), body)

		pos := out_buf.length()
		msstd_serve_slot_swap_bb(slots, SLOT_DCACHE_BUF, dcache)
		fast.status = status
		fast.headers_sent = 1
		fast.response_started = 1
		fast.response_complete = 1
		fast.response_closed = 1
		if allowed and blen > 0 and not is_head { fast.resp_written += blen }

		var write_err = MS_STATUS_OK
		rc := fast.rt_conn
		if rc != null and pos > 0 {
			write_err = ms_serve_rt_conn_write_ptr(
				rc, bytes_ptr(out_buf.view(0, pos)), pos, fast.deadline_ns
			).to_int()
		}
		msstd_serve_slot_swap_bb(slots, SLOT_OUT_BUF, out_buf)
		if write_err != MS_STATUS_OK { return error(status_to_error(write_err)) }

		return ok()
	}

	box_ptr := box_from_addr(addr)
	var box = box_ptr.read()
	chk := check_response_headers(headers, box.max_header)
	if chk == 1 { return error(invalid_input()) }
	if chk == 2 { return error(limit_exceeded()) }

	if blen > 0 and box.max_response >= 0 and blen > box.max_response {
		box.response_oversized = 1
		return error(Error("response too large", kind: "EOVERFLOW"))
	}

	box.status = status
	box.headers_sent = 1

	var cloned = header_store_clone(headers)
	allowed := body_allowed(status)

	if blen == 0 or box.is_head != 0 or not allowed {
		if box.is_head != 0 and allowed and blen > 0 {
			header_store_set(cloned, "Content-Length", f"{blen}")
			if not header_store_contains(cloned, "Content-Type") {
				header_store_set(cloned, "Content-Type", http_detect_content_type(body))
			}
		}

		swap_hdrs(slots, SLOT_STAGED_BLOB, SLOT_STAGED_GROUPS, SLOT_STAGED_VALS, cloned)

		head_len := if box.is_head != 0 and allowed and blen > 0 { blen } else { 0 }

		if box.is_h2 != 0 {
			flush_h2_first(box_ptr, Bytes(), 0, head_len, true)?
		} else {
			flush_h1_first(box_ptr, Bytes(), 0, head_len)?
		}

		var b2 = box_ptr.read()
		b2.response_complete = 1
		b2.response_closed = 1
		return ok()
	}

	swap_hdrs(slots, SLOT_STAGED_BLOB, SLOT_STAGED_GROUPS, SLOT_STAGED_VALS, cloned)

	if box.is_h2 != 0 {
		flush_h2_first(box_ptr, body, blen, blen, true)?
	} else {
		flush_h1_first(box_ptr, body, blen, blen)?
	}

	var b2 = box_ptr.read()
	b2.response_complete = 1
	b2.response_closed = 1
}
