// ms: allow_effect ffi

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	CSize,
	ConstPtr,
	Ptr,
	bytes_ptr,
	c_fn,
	c_size,
	const_pointer_to,
	list_ptr from "@std/c.ms",
	Error from "@std/core.ms",
	TlsOptions from "@std/net/tls.ms",
	Duration from "@std/time.ms",

	msrt_bytes_from_ptr from "@std/internal/c_bytes.ms",
	NativeServing,
	ms_sched_now,
	ms_serve_int_to_ptr,
	ms_serve_ptr_to_int,
	ms_serve_realtime_seconds,
	ms_serve_rt_call_handler,
	ms_serve_rt_conn_admit,
	ms_serve_rt_conn_close,
	ms_serve_rt_conn_consume,
	ms_serve_rt_conn_fill,
	ms_serve_rt_conn_get,
	ms_serve_rt_conn_handshake,
	ms_serve_rt_conn_idle_list,
	ms_serve_rt_conn_idle_unlist,
	ms_serve_rt_conn_set,
	ms_serve_rt_conn_set_h2_state,
	ms_serve_rt_conn_shutdown_write,
	ms_serve_rt_conn_take_h2,
	ms_serve_rt_conn_unadmit,
	ms_serve_rt_conn_write_ptr,
	ms_serve_rt_spawn,
	ms_serve_rt_task_join,
	ms_serve_rt_token_park_at,
	ms_serve_slots_free,
	ms_serve_slots_new,
	ms_task_cancel,
	ms_token_free,
	ms_token_new,
	ms_token_post,
	msrt_shield_enter,
	msrt_shield_exit,
	msstd_serve_copy_bb,
	msstd_serve_copy_ints,
	msstd_serve_copy_str,
	msstd_serve_rt_conn_hijack,
	msstd_serve_rt_conn_take_hijacked,
	msstd_serve_rt_conn_unread,
	msstd_serve_rt_new,
	msstd_serve_slot_clone_bb,
	msstd_serve_slot_clone_ints,
	msstd_serve_slot_clone_str,
	msstd_serve_slot_swap_bb,
	msstd_serve_slot_swap_ints,
	msstd_serve_slot_swap_str from "@std/internal/http.ms",
	B_HOST_HDR,
	B_TE_HDR,
	H1BodyDecoder,
	H1RawHdrs,
	H1_BODY_CHUNKED,
	H1_BODY_LENGTH,
	H1_BODY_NONE,
	H1_DEC_DONE,
	h1_body_feed,
	h1_body_is_done,
	h1_body_new,
	h1_format_date,
	h1_format_fast_response,
	h1_make_ints,
	h1_parse_request_raw,
	h1_raw_hdrs_remove,
	h1_raw_hdrs_set,
	h1_request_framing_raw,
	h1_scan,
	h1_write_chunk,
	h1_write_header_line,
	h1_write_header_number,
	h1_write_header_str,
	h1_write_status_line from "@std/internal/http_h1.ms",
	H2ChunkNode,
	H2EventNode,
	H2NvNode,
	H2_CANCEL,
	H2_EV_DATA,
	H2_EV_END_STREAM,
	H2_EV_GOAWAY,
	H2_EV_HEAD,
	H2_EV_RST_STREAM,
	H2_EV_WINDOW,
	H2_INTERNAL_ERROR,
	H2_NO_ERROR,
	NgH2State,
	h2_chunk_free,
	h2_chunk_free_all,
	h2_chunk_set_next,
	h2_chunk_wrap,
	h2_consume,
	h2_drop_cb,
	h2_ev_take_all,
	h2_event_free_node,
	h2_finish_out,
	h2_free_fields_list,
	h2_ng_ptr,
	h2_recv,
	h2_send_next,
	h2_session_free,
	h2_session_new,
	h2_submit_goaway,
	h2_submit_head,
	h2_submit_rst,
	h2_want_write,
	h2_window_available,
	h2_write_data from "@std/internal/http_h2.ms",
	HeaderStore,
	header_ascii_lower,
	header_ascii_upper,
	header_eq_ci_range,
	header_store_clone,
	header_store_contains,
	header_store_from_spans,
	header_store_new,
	header_store_reset,
	header_store_set,
	header_valid_name_range,
	header_valid_value_range from "@std/internal/http_headers.ms",
	http_detect_content_type,
	http_detect_content_type_code,
	http_target_parse,
	http_target_scan_fast,
	http_valid_authority from "@std/internal/http_wire.ms",
	NativeConnection, msstd_net_connection_close from "@std/internal/net.ms",
	net_listen_plain from "@std/internal/net_rt.ms",
	TlsCtxGuard, tls_build_ctx from "@std/internal/net_tls.ms",
)

DEFAULT_HEADER_BYTES := 1048576
DRAIN_LIMIT := 262144
MS_STATUS_OK := 0
MS_STATUS_CLOSED := 10
MS_STATUS_TIMED_OUT := 13
MS_STATUS_CANCELLED := 25
CONN_MAX_BODY := 1
CONN_MAX_RESPONSE := 2
CONN_MAX_HEADER := 3
CONN_TIMEOUT_NS := 4
CONN_HAS_TLS := 6
CONN_IS_H2 := 7
CONN_IS_RESUMED := 8
CONN_IS_CLOSING := 9
CONN_EOF := 10
CONN_CANCELLED := 11
CONN_H2_HANDED := 13
CONN_UNREAD_LEN := 14
CONN_SET_IDLE := 0
CONN_SET_H2_WRITER_PARKED := 1
CONN_SET_H2_ACTIVE_STREAMS := 2
I64_MAX := 9223372036854775807
SLOT_REQ_BLOB := 0
SLOT_STAGED_BLOB := 1
SLOT_OUT_BUF := 2
SLOT_DECODED := 3
SLOT_DEC_LINE := 4
SLOT_LEFTOVER := 6
SLOT_REQ_GROUPS := 0
SLOT_REQ_VALS := 1
SLOT_STAGED_GROUPS := 2
SLOT_STAGED_VALS := 3
SLOT_DCACHE_BUF := 5
SLOT_METHOD := 0
SLOT_PATH := 1
SLOT_QUERY := 2

extern fn calloc(count, size CSize) Ptr[Void]?

extern fn free(ptr Ptr[Void]?) Void

extern fn memcpy(dst Ptr[Void], src ConstPtr[Void], size CSize) Ptr[Void]?

extern type H2Stream {
	conn Ptr[H2Conn]?
	rt_conn Ptr[Void]?
	stream_id Int64
	token, task UInt64
	inbox_head, inbox_tail Ptr[H2ChunkNode]?
	inbox_pos, end_in, reset, end_stream_init, deadline_ns Int64
	fields Ptr[H2NvNode]?
	next Ptr[H2Stream]?
}

extern type H2Conn {
	rt_conn Ptr[Void]?
	ng Ptr[NgH2State]?
	out_token, settle_token, writer_task UInt64
	pump_dead, writer_done, goaway_sent, last_stream_id, stream_count, write_timeout_ns, max_body, max_header, handler_timeout_ns Int64
	streams Ptr[H2Stream]?
}

extern type ServeExFast {
	slots Ptr[Void]?
	rt_conn Ptr[Void]?
	method_code, minor, dec_mode, decoded_pos Int64
	dcache_sec, deadline_ns, max_response, resp_written, status Int64
	is_h2, is_head, keep_alive, expect_continue, headers_sent, response_started, response_complete, response_closed UInt8
	chunked_out, upgraded, upgrade_rejected, body_bad, body_oversized, response_oversized, use_raw_req_hdrs, use_raw_target UInt8
}

extern type ServeExTarget {
	slots Ptr[Void]?
	rt_conn Ptr[Void]?
	method_code, minor, dec_mode, decoded_pos Int64
	dcache_sec, deadline_ns, max_response, resp_written, status Int64
	is_h2, is_head, keep_alive, expect_continue, headers_sent, response_started, response_complete, response_closed UInt8
	chunked_out, upgraded, upgrade_rejected, body_bad, body_oversized, response_oversized, use_raw_req_hdrs, use_raw_target UInt8
	req_blob_addr, raw_path_off, raw_path_len, raw_query_off, raw_query_len Int64
}

extern type ServeExHdrs {
	slots Ptr[Void]?
	rt_conn Ptr[Void]?
	method_code, minor, dec_mode, decoded_pos Int64
	dcache_sec, deadline_ns, max_response, resp_written, status Int64
	is_h2, is_head, keep_alive, expect_continue, headers_sent, response_started, response_complete, response_closed UInt8
	chunked_out, upgraded, upgrade_rejected, body_bad, body_oversized, response_oversized, use_raw_req_hdrs, use_raw_target UInt8
	req_blob_addr, raw_path_off, raw_path_len, raw_query_off, raw_query_len Int64
	req_blob_len, req_groups_addr, req_groups_len, req_vals_addr, req_vals_len Int64
}

extern type ServeEx {
	slots Ptr[Void]?
	rt_conn Ptr[Void]?
	method_code, minor, dec_mode, decoded_pos Int64
	dcache_sec, deadline_ns, max_response, resp_written, status Int64
	is_h2, is_head, keep_alive, expect_continue, headers_sent, response_started, response_complete, response_closed UInt8
	chunked_out, upgraded, upgrade_rejected, body_bad, body_oversized, response_oversized, use_raw_req_hdrs, use_raw_target UInt8
	req_blob_addr, raw_path_off, raw_path_len, raw_query_off, raw_query_len Int64
	req_blob_len, req_groups_addr, req_groups_len, req_vals_addr, req_vals_len Int64
	h2_stream Ptr[H2Stream]?
	ws_shared, dec_state, dec_remaining, dec_size_len, dec_trailer_len, has_tls, continue_sent, max_body, max_header, body_read Int64
}

export fn serve_addr_to_int(a UInt64) Int {
	if a >= 9223372036854775808 {
		return ((a - 9223372036854775808).to_int() or 0) + (-9223372036854775807 - 1)
	}
	return a.to_int() or 0
}

fn serve_deadline_after(t Int) Int {
	if t < 0 { return -1 }

	now := ms_sched_now()
	if t >= 9223372036854775807 - now { return 9223372036854775807 }

	return now + t
}

fn serve_drain_peer(c Ptr[Void]) Void {
	if ms_serve_rt_conn_get(c, CONN_CANCELLED) != 0 { return }

	ms_serve_rt_conn_shutdown_write(c)

	pre := ms_serve_rt_conn_get(c, CONN_UNREAD_LEN)
	if pre > 0 { ms_serve_rt_conn_consume(c, pre) }

	dl := serve_deadline_after(50000000)
	var d = 0

	while d < 4096 and ms_serve_rt_conn_get(c, CONN_EOF) == 0 {
		if ms_serve_rt_conn_fill(c, dl).to_int() != 0 { break }

		n := ms_serve_rt_conn_get(c, CONN_UNREAD_LEN)
		d += n
		if n > 0 { ms_serve_rt_conn_consume(c, n) }
	}
}

fn serve_token_post(token UInt64) Void {
	if token != 0 { ms_token_post(token, 0) }
}

fn serve_token_free(token UInt64) Void {
	if token != 0 { void ms_token_free(token) }
}

fn csize(v Int) CSize {
	p := if v > 0 { v } else { 0 }
	return p.to_uint64() or 0
}

fn store_ex(dst Ptr[ServeEx], hold value ServeEx) Void {
	void memcpy(dst, const_pointer_to(value), csize(c_size[ServeEx]()))
}

fn store_fast(dst Ptr[ServeExFast], hold value ServeExFast) Void {
	void memcpy(dst, const_pointer_to(value), csize(c_size[ServeExFast]()))
}

fn store_h2_conn(dst Ptr[H2Conn], value H2Conn) Void {
	void memcpy(dst, const_pointer_to(value), csize(c_size[H2Conn]()))
}

fn store_h2_stream(dst Ptr[H2Stream], value H2Stream) Void {
	void memcpy(dst, const_pointer_to(value), csize(c_size[H2Stream]()))
}

fn box_from_addr(addr Int) Ptr[ServeEx] {
	return ms_serve_int_to_ptr(addr)
}

fn fast_from_addr(addr Int) Ptr[ServeExFast] {
	return ms_serve_int_to_ptr(addr)
}

fn target_from_addr(addr Int) Ptr[ServeExTarget] {
	return ms_serve_int_to_ptr(addr)
}

fn hdrs_from_addr(addr Int) Ptr[ServeExHdrs] {
	return ms_serve_int_to_ptr(addr)
}

fn swap_hdrs(slots Ptr[Void], bidx, gidx, vidx Int, var h HeaderStore) Void {
	msstd_serve_slot_swap_bb(slots, bidx, h.blob)
	msstd_serve_slot_swap_ints(slots, gidx, h.groups)
	msstd_serve_slot_swap_ints(slots, vidx, h.vals)
}

fn swap_dec(var box ServeEx, slots Ptr[Void], var dec H1BodyDecoder) Void {
	box.dec_mode = dec.mode
	box.dec_state = dec.state
	box.dec_remaining = dec.remaining
	box.dec_size_len = dec.size_len
	box.dec_trailer_len = dec.trailer_len
	msstd_serve_slot_swap_bb(slots, SLOT_DEC_LINE, dec.line)
}

fn load_dec(box ServeEx, slots Ptr[Void]) H1BodyDecoder {
	var dec = H1BodyDecoder(
		mode: box.dec_mode,
		state: box.dec_state,
		remaining: box.dec_remaining,
		size_len: box.dec_size_len,
		trailer_len: box.dec_trailer_len,
		line: BytesBuilder(),
	)
	msstd_serve_slot_swap_bb(slots, SLOT_DEC_LINE, dec.line)
	return dec
}

fn refresh_dcache(slots Ptr[Void], var dcache_sec Int64, var dcache BytesBuilder) Void {
	now := ms_serve_realtime_seconds()
	msstd_serve_slot_swap_bb(slots, SLOT_DCACHE_BUF, dcache)

	if dcache_sec != now or dcache.length() != 70 {
		dcache.clear()
		dcache.append_bytes("HTTP/1.1 200 OK\r\n".view_bytes())
		dcache.append_bytes(h1_format_date(now))
		dcache.append_bytes("Content-Length: ".view_bytes())
		dcache_sec = now
	}
}

fn append_cached_date(
	slots Ptr[Void],
	var dcache_sec Int64,
	var out BytesBuilder,
) Void {
	var db = BytesBuilder()
	refresh_dcache(slots, dcache_sec, db)
	if db.length() == 70 { out.append_bytes(db.view(17, 54)) }
	msstd_serve_slot_swap_bb(slots, SLOT_DCACHE_BUF, db)
}

fn date_value_str(slots Ptr[Void], var dcache_sec Int64) String {
	var db = BytesBuilder()
	refresh_dcache(slots, dcache_sec, db)

	res := if db.length() == 70 {
		db.view(23, 52).decode_utf8() or ""
	} else {
		""
	}
	msstd_serve_slot_swap_bb(slots, SLOT_DCACHE_BUF, db)
	return res
}

fn h2_date_value_str(var sec Int64, var cached String) String {
	now := ms_serve_realtime_seconds()

	if sec != now or cached.is_empty() {
		cached = h1_format_date(now).view(6, 35).decode_utf8() or ""
		sec = now
	}

	return cached.clone()
}

fn status_to_error(st Int) Error {
	if st == MS_STATUS_TIMED_OUT {
		return Error("operation timed out", kind: "ETIMEDOUT")
	}
	if st == MS_STATUS_CANCELLED { return Error("cancelled", kind: "ECANCELED") }
	if st == MS_STATUS_CLOSED { return Error("closed", kind: "EBADF") }

	return Error("I/O failed", kind: "EIO")
}

fn body_allowed(status Int) Bool {
	return status >= 200 and status != 204 and status != 304
}

fn method_name_from_code(code Int) String {
	if code == 1 { return "GET" }
	if code == 2 { return "HEAD" }
	if code == 3 { return "POST" }
	if code == 4 { return "PUT" }
	if code == 5 { return "PATCH" }
	if code == 6 { return "DELETE" }
	if code == 7 { return "OPTIONS" }
	if code == 8 { return "CONNECT" }
	if code == 9 { return "TRACE" }

	return ""
}

fn is_reserved_header_name(hold bv Bytes, off, n Int) Bool {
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

fn check_response_headers(hold store HeaderStore, limit Int) Int {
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

fn cmp_canonical(hold bv Bytes, aoff, alen, boff, blen Int) Int {
	n := if alen < blen { alen } else { blen }
	var a_up = true
	var b_up = true
	var k = 0

	while k < n {
		ab := bv[aoff + k].to_int()
		bb := bv[boff + k].to_int()
		ca := if a_up { header_ascii_upper(ab) } else { header_ascii_lower(ab) }
		cb := if b_up { header_ascii_upper(bb) } else { header_ascii_lower(bb) }
		if ca != cb { return ca - cb }

		a_up = ab == 45
		b_up = bb == 45
		k += 1
	}

	return alen - blen
}

fn write_sorted_h1_headers(var out BytesBuilder, hold hdrs HeaderStore) Void {
	gcount := hdrs.groups.length() / 4
	if gcount == 0 { return }

	bv := hdrs.blob.view(0, hdrs.blob.length())
	var order List[Int] = []
	var g = 0

	while g < gcount {
		order.append(g)
		g += 1
	}

	var i = 1

	while i < gcount {
		cur := order[i]
		aoff := hdrs.groups[cur * 4]
		alen := hdrs.groups[(cur * 4) + 1]
		var j = i - 1

		while j >= 0 {
			other := order[j]
			boff := hdrs.groups[other * 4]
			blen := hdrs.groups[(other * 4) + 1]
			if cmp_canonical(bv, aoff, alen, boff, blen) >= 0 { break }

			order[j + 1] = other
			j -= 1
		}

		order[j + 1] = cur
		i += 1
	}

	var k = 0

	while k < gcount {
		og := order[k]
		base := og * 4
		noff := hdrs.groups[base]
		nlen := hdrs.groups[base + 1]
		vf := hdrs.groups[base + 2]
		vc := hdrs.groups[base + 3]
		var v = 0

		while v < vc {
			vi := (vf + v) * 2
			voff := hdrs.vals[vi]
			vlen := hdrs.vals[vi + 1]
			h1_write_header_line(out, bv, noff, nlen, voff, vlen)
			v += 1
		}

		k += 1
	}
}

fn send_100_continue(box_ptr Ptr[ServeEx]) Void! {
	var box = box_ptr.read()
	if (box.expect_continue == 0 or box.continue_sent != 0 or box.response_started != 0) {
		return ok()
	}

	box.continue_sent = 1
	store_ex(box_ptr, box)

	rc := box.rt_conn

	if rc != null {
		msg := "HTTP/1.1 100 Continue\r\n\r\n".view_bytes()
		st := ms_serve_rt_conn_write_ptr(
			rc,
			bytes_ptr(msg),
			msg.length(),
			box.deadline_ns,
		).to_int()
		if st != MS_STATUS_OK { return error(status_to_error(st)) }
	}
}

fn feed_h1_input(box_ptr Ptr[ServeEx]) Bool {
	var box = box_ptr.read()
	rc := box.rt_conn
	slots := box.slots
	if rc == null or slots == null { return false }

	in_len := ms_serve_rt_conn_get(rc, CONN_UNREAD_LEN)
	if in_len <= 0 { return true }

	var dec = load_dec(box, slots)
	var decoded = BytesBuilder()
	msstd_serve_slot_swap_bb(slots, SLOT_DECODED, decoded)

	unread := msstd_serve_rt_conn_unread(rc)
	res := h1_body_feed(dec, unread, decoded)
	ms_serve_rt_conn_consume(rc, res.used)

	avail := decoded.length() - box.decoded_pos
	msstd_serve_slot_swap_bb(slots, SLOT_DECODED, decoded)
	swap_dec(box, slots, dec)

	if not res.ok {
		box.body_bad = 1
		store_ex(box_ptr, box)
		return false
	}

	if box.max_body >= 0 and (box.body_read + avail) > box.max_body {
		box.body_oversized = 1
		store_ex(box_ptr, box)
		return false
	}

	store_ex(box_ptr, box)
	return true
}

fn pop_decoded(box_ptr Ptr[ServeEx], has_max Bool, max Int) Bytes {
	var box = box_ptr.read()
	slots := box.slots
	if slots == null { return Bytes() }

	var decoded = BytesBuilder()
	msstd_serve_slot_swap_bb(slots, SLOT_DECODED, decoded)

	dlen := decoded.length()
	avail := dlen - box.decoded_pos
	take := if has_max and max < avail { max } else { avail }
	out := if take > 0 {
		decoded.view(box.decoded_pos, box.decoded_pos + take).clone()
	} else {
		Bytes()
	}
	box.decoded_pos += take
	box.body_read += take

	if box.decoded_pos >= dlen {
		decoded.clear()
		box.decoded_pos = 0
	}

	msstd_serve_slot_swap_bb(slots, SLOT_DECODED, decoded)
	store_ex(box_ptr, box)
	return out
}

fn read_h1_body(box_ptr Ptr[ServeEx], has_max Bool, max Int) Bytes?! {
	send_100_continue(box_ptr)?

	while true {
		box := box_ptr.read()
		slots := box.slots
		if slots == null { return ok(null) }

		var decoded = BytesBuilder()
		msstd_serve_slot_swap_bb(slots, SLOT_DECODED, decoded)

		has_avail := box.decoded_pos < decoded.length()
		msstd_serve_slot_swap_bb(slots, SLOT_DECODED, decoded)
		if has_avail { return ok(pop_decoded(box_ptr, has_max, max)) }

		var dec = load_dec(box, slots)
		done := h1_body_is_done(dec)
		msstd_serve_slot_swap_bb(slots, SLOT_DEC_LINE, dec.line)
		if done { return ok(null) }

		if not feed_h1_input(box_ptr) {
			after := box_ptr.read()
			if after.body_oversized != 0 {
				return error(Error("request body too large", kind: "EOVERFLOW"))
			}

			return error(Error("malformed request body", kind: "EINVAL"))
		}

		after := box_ptr.read()
		msstd_serve_slot_swap_bb(slots, SLOT_DECODED, decoded)

		has_avail2 := after.decoded_pos < decoded.length()
		msstd_serve_slot_swap_bb(slots, SLOT_DECODED, decoded)
		if has_avail2 { return ok(pop_decoded(box_ptr, has_max, max)) }

		var dec2 = load_dec(after, slots)
		done2 := h1_body_is_done(dec2)
		msstd_serve_slot_swap_bb(slots, SLOT_DEC_LINE, dec2.line)
		if done2 { return ok(null) }

		rc := after.rt_conn

		if rc != null {
			st := ms_serve_rt_conn_fill(rc, after.deadline_ns).to_int()

			if st != MS_STATUS_OK {
				var b3 = box_ptr.read()
				var dec3 = load_dec(b3, slots)

				if st == 16 {
					if b3.dec_mode == H1_BODY_LENGTH or b3.dec_mode == 2 {
						if not h1_body_is_done(dec3) {
							msstd_serve_slot_swap_bb(slots, SLOT_DEC_LINE, dec3.line)
							return error(Error("unexpected EOF", kind: "EINVAL"))
						}
					}

					msstd_serve_slot_swap_bb(slots, SLOT_DEC_LINE, dec3.line)
					return ok(null)
				}

				msstd_serve_slot_swap_bb(slots, SLOT_DEC_LINE, dec3.line)
				return error(status_to_error(st))
			}
		} else {
			return ok(null)
		}
	}
}

fn flush_h1_first(box_ptr Ptr[ServeEx], hold first Bytes, first_len, length Int) Void! {
	var box = box_ptr.read()
	slots := box.slots
	if box.response_started != 0 or slots == null { return ok() }

	var out_buf = BytesBuilder()
	msstd_serve_slot_swap_bb(slots, SLOT_OUT_BUF, out_buf)
	out_buf.clear()

	var staged = header_store_new()
	swap_hdrs(slots, SLOT_STAGED_BLOB, SLOT_STAGED_GROUPS, SLOT_STAGED_VALS, staged)
	h1_write_status_line(out_buf, box.status)
	if not header_store_contains(staged, "Date") {
		append_cached_date(slots, box.dcache_sec, out_buf)
	}

	allowed := body_allowed(box.status)
	if (allowed and length >= 0 and not header_store_contains(staged, "Content-Length")) {
		h1_write_header_number(out_buf, "Content-Length", length)
	}
	if (allowed and first_len > 0 and not header_store_contains(staged, "Content-Type")) {
		h1_write_header_str(out_buf, "Content-Type", http_detect_content_type(first))
	}
	if box.keep_alive == 0 { h1_write_header_str(out_buf, "Connection", "close") }

	var chunked = false

	if allowed and length < 0 and box.is_head == 0 {
		chunked = true
		h1_write_header_str(out_buf, "Transfer-Encoding", "chunked")
	}

	if not staged.groups.is_empty() { write_sorted_h1_headers(out_buf, staged) }
	out_buf.append_bytes("\r\n".view_bytes())

	if allowed and first_len > 0 and box.is_head == 0 {
		if chunked {
			h1_write_chunk(out_buf, first)
		} else {
			out_buf.append_bytes(first)
		}

		box.resp_written += first_len
	}

	swap_hdrs(slots, SLOT_STAGED_BLOB, SLOT_STAGED_GROUPS, SLOT_STAGED_VALS, staged)
	box.response_started = 1
	box.chunked_out = if chunked { 1 } else { 0 }

	var write_err = MS_STATUS_OK
	rc := box.rt_conn
	if rc != null {
		write_err = ms_serve_rt_conn_write_ptr(
			rc,
			bytes_ptr(out_buf.view(0, out_buf.length())),
			out_buf.length(),
			box.deadline_ns,
		).to_int()
	}
	msstd_serve_slot_swap_bb(slots, SLOT_OUT_BUF, out_buf)
	store_ex(box_ptr, box)
	if write_err != MS_STATUS_OK { return error(status_to_error(write_err)) }
}

export fn serve_exchange_method(addr Int) String {
	box := fast_from_addr(addr).read()
	if box.method_code != 0 { return method_name_from_code(box.method_code) }

	slots := box.slots
	if slots != null { return msstd_serve_slot_clone_str(slots, SLOT_METHOD) }

	return ""
}

export fn serve_exchange_path(addr Int) String {
	box := target_from_addr(addr).read()
	if box.use_raw_target != 0 {
		return if box.raw_path_len > 0 {
			msstd_serve_copy_str(
				ms_serve_int_to_ptr(
					box.req_blob_addr + box.raw_path_off
				),
				box.raw_path_len,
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
	box := target_from_addr(addr).read()
	if box.use_raw_target != 0 {
		return if box.raw_query_len > 0 {
			msstd_serve_copy_str(
				ms_serve_int_to_ptr(
					box.req_blob_addr + box.raw_query_off
				),
				box.raw_query_len,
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
	box := fast_from_addr(addr).read()
	if box.is_h2 != 0 { return "HTTP/2.0" }
	if box.minor == 0 { return "HTTP/1.0" }

	return "HTTP/1.1"
}

export fn serve_exchange_headers(addr Int) HeaderStore {
	box := hdrs_from_addr(addr).read()
	slots := box.slots
	if slots == null { return header_store_new() }

	if box.use_raw_req_hdrs != 0 {
		blob := msstd_serve_copy_bb(
			ms_serve_int_to_ptr(box.req_blob_addr),
			box.req_blob_len,
		)
		groups := msstd_serve_copy_ints(
			ms_serve_int_to_ptr(box.req_groups_addr),
			box.req_groups_len,
		)
		vals := msstd_serve_copy_ints(
			ms_serve_int_to_ptr(box.req_vals_addr),
			box.req_vals_len,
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
	store_ex(p, box)
}

export fn serve_exchange_ws_shared(addr Int) Int {
	return box_from_addr(addr).read().ws_shared
}

export fn serve_exchange_close(addr Int) Void {
	p := box_from_addr(addr)
	var box = p.read()
	box.response_closed = 1
	store_ex(p, box)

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
		box.response_closed != 0
		or box.headers_sent != 0
		or box.response_started != 0
		or box.upgraded != 0
		or box.upgrade_rejected != 0
		or box.is_h2 != 0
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
		box.upgraded != 0
		or box.upgrade_rejected != 0
		or box.is_h2 != 0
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
	store_ex(p, box)

	rc := box.rt_conn
	if rc != null and response.length() > 0 {
		void ms_serve_rt_conn_write_ptr(
			rc,
			bytes_ptr(response),
			response.length(),
			box.deadline_ns,
		)
	}
}

export fn serve_exchange_hijack(addr Int, response Bytes) NativeConnection! {
	p := box_from_addr(addr)
	var box = p.read()
	rc := box.rt_conn
	slots := box.slots
	if (
		box.is_h2 != 0
		or box.upgraded != 0
		or box.response_closed != 0
		or box.headers_sent != 0
		or rc == null
		or slots == null
	) {
		return error(Error("invalid input", kind: "EINVAL"))
	}

	if response.length() > 0 {
		st := ms_serve_rt_conn_write_ptr(
			rc,
			bytes_ptr(response),
			response.length(),
			box.deadline_ns,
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
	store_ex(p, box)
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
		return error(Error("invalid input", kind: "EINVAL"))
	}

	box := fast_from_addr(addr).read()
	if box.upgraded != 0 or box.response_closed != 0 {
		return error(Error("closed", kind: "EBADF"))
	}
	if box.is_h2 != 0 {
		return read_h2_body(box_from_addr(addr), max_bytes != null, max_bytes or 0)
	}
	if (
		box.dec_mode == H1_BODY_NONE
		and box.expect_continue == 0
		and box.decoded_pos == 0
	) {
		return ok(null)
	}

	return read_h1_body(box_from_addr(addr), max_bytes != null, max_bytes or 0)
}

export fn serve_exchange_send_headers(addr, status Int, headers HeaderStore) Void! {
	if status < 200 or status > 599 {
		return error(Error("invalid input", kind: "EINVAL"))
	}

	box_ptr := box_from_addr(addr)
	var box = box_ptr.read()
	slots := box.slots
	if (
		box.response_closed != 0
		or box.headers_sent != 0
		or box.upgraded != 0
		or slots == null
	) {
		return error(Error("closed", kind: "EBADF"))
	}

	chk := check_response_headers(headers, box.max_header)
	if chk == 1 { return error(Error("invalid input", kind: "EINVAL")) }
	if chk == 2 { return error(Error("limit exceeded", kind: "EOVERFLOW")) }

	box.status = status
	box.headers_sent = 1

	var cloned = header_store_clone(headers)
	swap_hdrs(slots, SLOT_STAGED_BLOB, SLOT_STAGED_GROUPS, SLOT_STAGED_VALS, cloned)
	store_ex(box_ptr, box)
}

export fn serve_exchange_write_bytes(addr Int, data Bytes) Void! {
	box_ptr := box_from_addr(addr)
	var box = box_ptr.read()
	slots := box.slots
	if box.response_closed != 0 or box.upgraded != 0 or slots == null {
		return error(Error("closed", kind: "EBADF"))
	}
	if box.headers_sent == 0 or box.response_complete != 0 {
		return error(Error("invalid input", kind: "EINVAL"))
	}

	dlen := data.length()

	if (
		dlen > 0
		and box.max_response >= 0
		and (box.resp_written + dlen) > box.max_response
	) {
		box.response_oversized = 1
		store_ex(box_ptr, box)
		return error(Error("response too large", kind: "EOVERFLOW"))
	}

	if not body_allowed(box.status) {
		return error(Error("invalid input", kind: "EINVAL"))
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
			rc,
			bytes_ptr(out_buf.view(0, out_buf.length())),
			out_buf.length(),
			box.deadline_ns,
		).to_int()
	}
	msstd_serve_slot_swap_bb(slots, SLOT_OUT_BUF, out_buf)
	store_ex(box_ptr, box)
	if write_err != MS_STATUS_OK { return error(status_to_error(write_err)) }
}

export fn serve_exchange_send(addr, status Int, headers HeaderStore, body Bytes) Void! {
	if status < 200 or status > 599 {
		return error(Error("invalid input", kind: "EINVAL"))
	}

	fast_ptr := fast_from_addr(addr)
	var fast = fast_ptr.read()
	slots := fast.slots
	if (
		fast.response_closed != 0
		or fast.headers_sent != 0
		or fast.upgraded != 0
		or slots == null
	) {
		return error(Error("closed", kind: "EBADF"))
	}

	blen := body.length()

	if fast.is_h2 == 0 and headers.groups.is_empty() and blen <= 1073741824 {
		if blen > 0 and fast.max_response >= 0 and blen > fast.max_response {
			fast.response_oversized = 1
			store_fast(fast_ptr, fast)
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
		h1_format_fast_response(
			out_buf,
			status,
			allowed,
			is_head,
			keep_alive,
			dcache.view(0, dcache.length()),
			body,
			ct_code,
		)

		pos := out_buf.length()
		msstd_serve_slot_swap_bb(slots, SLOT_DCACHE_BUF, dcache)
		fast.status = status
		fast.headers_sent = 1
		fast.response_started = 1
		fast.response_complete = 1
		fast.response_closed = 1
		if allowed and blen > 0 and not is_head { fast.resp_written += blen }
		store_fast(fast_ptr, fast)

		var write_err = MS_STATUS_OK
		rc := fast.rt_conn
		if rc != null and pos > 0 {
			write_err = ms_serve_rt_conn_write_ptr(
				rc,
				bytes_ptr(out_buf.view(0, pos)),
				pos,
				fast.deadline_ns,
			).to_int()
		}
		msstd_serve_slot_swap_bb(slots, SLOT_OUT_BUF, out_buf)
		if write_err != MS_STATUS_OK { return error(status_to_error(write_err)) }

		return ok()
	}

	box_ptr := box_from_addr(addr)
	var box = box_ptr.read()
	chk := check_response_headers(headers, box.max_header)
	if chk == 1 { return error(Error("invalid input", kind: "EINVAL")) }
	if chk == 2 { return error(Error("limit exceeded", kind: "EOVERFLOW")) }

	if blen > 0 and box.max_response >= 0 and blen > box.max_response {
		box.response_oversized = 1
		store_ex(box_ptr, box)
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
		store_ex(box_ptr, box)

		head_len := if box.is_head != 0 and allowed and blen > 0 { blen } else { 0 }

		if box.is_h2 != 0 {
			flush_h2_first(box_ptr, Bytes(), 0, head_len, true)?
		} else {
			flush_h1_first(box_ptr, Bytes(), 0, head_len)?
		}

		var b2 = box_ptr.read()
		b2.response_complete = 1
		b2.response_closed = 1
		store_ex(box_ptr, b2)
		return ok()
	}

	swap_hdrs(slots, SLOT_STAGED_BLOB, SLOT_STAGED_GROUPS, SLOT_STAGED_VALS, cloned)
	store_ex(box_ptr, box)

	if box.is_h2 != 0 {
		flush_h2_first(box_ptr, body, blen, blen, true)?
	} else {
		flush_h1_first(box_ptr, body, blen, blen)?
	}

	var b2 = box_ptr.read()
	b2.response_complete = 1
	b2.response_closed = 1
	store_ex(box_ptr, b2)
}

fn try_write_h1_error(
	rt_conn,
	slots Ptr[Void],
	var dcache_sec Int64,
	status Int,
	reason String,
	close Bool,
) Bool {
	rb := reason.view_bytes()
	var out_buf = BytesBuilder()
	msstd_serve_slot_swap_bb(slots, SLOT_OUT_BUF, out_buf)
	out_buf.clear()
	h1_write_status_line(out_buf, status)
	append_cached_date(slots, dcache_sec, out_buf)
	h1_write_header_number(out_buf, "Content-Length", rb.length() + 1)
	h1_write_header_str(out_buf, "Content-Type", "text/plain; charset=utf-8")
	h1_write_header_str(out_buf, "X-Content-Type-Options", "nosniff")
	if close { h1_write_header_str(out_buf, "Connection", "close") }
	out_buf.append_bytes("\r\n".view_bytes())
	out_buf.append_bytes(rb)
	out_buf.append(10)

	st := ms_serve_rt_conn_write_ptr(
		rt_conn,
		bytes_ptr(out_buf.view(0, out_buf.length())),
		out_buf.length(),
		-1,
	).to_int()
	msstd_serve_slot_swap_bb(slots, SLOT_OUT_BUF, out_buf)
	return st == MS_STATUS_OK
}

fn write_h1_error(
	rt_conn,
	slots Ptr[Void],
	var dcache_sec Int64,
	status Int,
	reason String,
	close Bool,
) Void {
	void try_write_h1_error(rt_conn, slots, dcache_sec, status, reason, close)
}

fn drain_h1_body(box_ptr Ptr[ServeEx], conn, slots Ptr[Void]) Bool {
	var box = box_ptr.read()
	if box.body_bad != 0 { return false }

	mode := box.dec_mode
	if mode == H1_BODY_NONE { return true }

	if (
		(mode == H1_BODY_LENGTH and box.dec_remaining == 0)
		or (mode == H1_BODY_CHUNKED and box.dec_state == H1_DEC_DONE)
	) {
		if box.decoded_pos != 0 {
			var leftover_dec = BytesBuilder()
			msstd_serve_slot_swap_bb(slots, SLOT_DECODED, leftover_dec)
			leftover_dec.clear()
			msstd_serve_slot_swap_bb(slots, SLOT_DECODED, leftover_dec)
		}

		return true
	}

	var dec = load_dec(box, slots)
	var done = h1_body_is_done(dec)

	if not done {
		var drained = 0
		var decoded = BytesBuilder()
		msstd_serve_slot_swap_bb(slots, SLOT_DECODED, decoded)
		decoded.clear()
		box.decoded_pos = 0

		while not done and drained < DRAIN_LIMIT {
			in_len := ms_serve_rt_conn_get(conn, CONN_UNREAD_LEN)

			if in_len > 0 {
				unread := msstd_serve_rt_conn_unread(conn)
				fres := h1_body_feed(dec, unread, decoded)
				ms_serve_rt_conn_consume(conn, fres.used)
				drained += decoded.length()
				decoded.clear()
				done = h1_body_is_done(dec)

				if not fres.ok {
					msstd_serve_slot_swap_bb(slots, SLOT_DECODED, decoded)
					swap_dec(box, slots, dec)
					store_ex(box_ptr, box)
					return false
				}

				if done { break }
			}

			fst := ms_serve_rt_conn_fill(conn, box.deadline_ns).to_int()

			if fst != MS_STATUS_OK {
				msstd_serve_slot_swap_bb(slots, SLOT_DECODED, decoded)
				swap_dec(box, slots, dec)
				store_ex(box_ptr, box)
				return false
			}
		}

		msstd_serve_slot_swap_bb(slots, SLOT_DECODED, decoded)
		swap_dec(box, slots, dec)
		store_ex(box_ptr, box)
		return done
	}

	var leftover_dec = BytesBuilder()
	msstd_serve_slot_swap_bb(slots, SLOT_DECODED, leftover_dec)
	leftover_dec.clear()
	msstd_serve_slot_swap_bb(slots, SLOT_DECODED, leftover_dec)
	msstd_serve_slot_swap_bb(slots, SLOT_DEC_LINE, dec.line)
	return true
}

fn finish_h1_request(
	box_ptr Ptr[ServeEx],
	fast_ptr Ptr[ServeExFast],
	failure Int,
) Bool {
	fast := fast_ptr.read()
	conn := fast.rt_conn
	slots := fast.slots
	if conn == null or slots == null { return false }

	if fast.upgraded != 0 {
		hij := msstd_serve_rt_conn_take_hijacked(serve_addr_to_int(conn.address()))

		if hij.is_ok() {
			hc := hij.get()
			if hc != null { msstd_net_connection_close(hc) }
		}

		return false
	}

	if fast.upgrade_rejected != 0 {
		ms_serve_rt_conn_shutdown_write(conn)
		return false
	}

	late := fast.deadline_ns >= 0 and serve_deadline_after(0) > fast.deadline_ns

	if (
		failure == 0
		and not late
		and fast.response_started != 0
		and fast.chunked_out == 0
	) {
		drained := if fast.body_bad != 0 {
			false
		} else if fast.dec_mode == H1_BODY_NONE {
			true
		} else {
			drain_h1_body(box_ptr, conn, slots)
		}

		if not drained {
			serve_drain_peer(conn)
			return false
		}

		if (fast.keep_alive == 0 or ms_serve_rt_conn_get(conn, CONN_IS_CLOSING) != 0) {
			ms_serve_rt_conn_shutdown_write(conn)
			return false
		}

		return true
	}

	var box = box_ptr.read()
	failed := failure != 0 or late
	timed := late or failure == 3

	if failed {
		if box.response_started != 0 {
			ms_serve_rt_conn_shutdown_write(conn)
			return false
		}

		var err_st = 500
		var err_msg = "request failed"
		var force_close = false

		if box.body_bad != 0 and not timed {
			err_st = 400
			err_msg = "malformed request body"
			force_close = true
		} else if box.body_oversized != 0 and not timed {
			err_st = 413
			err_msg = "invalid or oversized request body"
		} else if timed {
			err_st = 504
		}

		drained := if force_close { false } else { drain_h1_body(box_ptr, conn, slots) }
		var close_conn = (
			force_close
			or not drained
			or box.keep_alive == 0
			or ms_serve_rt_conn_get(conn, CONN_IS_CLOSING) != 0
		)
		box = box_ptr.read()

		wrote := try_write_h1_error(
			conn,
			slots,
			box.dcache_sec,
			err_st,
			err_msg,
			close_conn,
		)
		store_ex(box_ptr, box)
		if ms_serve_rt_conn_get(conn, CONN_IS_CLOSING) != 0 { close_conn = true }
		if not wrote { return false }

		if close_conn {
			if not drained {
				serve_drain_peer(conn)
			} else {
				ms_serve_rt_conn_shutdown_write(conn)
			}

			return false
		}

		return true
	}

	var ok_open = true

	if box.response_started == 0 {
		var flush_len = 0

		if box.headers_sent == 0 {
			box.status = 204
			box.headers_sent = 1

			var staged = header_store_new()
			swap_hdrs(
				slots,
				SLOT_STAGED_BLOB,
				SLOT_STAGED_GROUPS,
				SLOT_STAGED_VALS,
				staged,
			)
			header_store_reset(staged)
			swap_hdrs(
				slots,
				SLOT_STAGED_BLOB,
				SLOT_STAGED_GROUPS,
				SLOT_STAGED_VALS,
				staged,
			)
			flush_len = -1
		}

		store_ex(box_ptr, box)

		wres := flush_h1_first(box_ptr, Bytes(), 0, flush_len)
		box = box_ptr.read()
		ok_open = not wres.is_error()
	} else if box.chunked_out != 0 {
		end_chunk := "0\r\n\r\n".view_bytes()
		wst := ms_serve_rt_conn_write_ptr(
			conn,
			bytes_ptr(end_chunk),
			end_chunk.length(),
			box.deadline_ns,
		).to_int()
		ok_open = wst == MS_STATUS_OK
	}

	drained := drain_h1_body(box_ptr, conn, slots)
	close_conn := (
		not ok_open
		or not drained
		or box.keep_alive == 0
		or ms_serve_rt_conn_get(conn, CONN_IS_CLOSING) != 0
	)

	if close_conn {
		if ok_open and not drained {
			serve_drain_peer(conn)
		} else if ok_open {
			ms_serve_rt_conn_shutdown_write(conn)
		}

		return false
	}

	return true
}

type H1TryResult {
	state Int
	stay Bool
}

fn reject_h1_unread(
	rt_conn Ptr[Void],
	ex_ptr Ptr[ServeEx],
	slots Ptr[Void],
	consume_n,
	status Int,
	reason String,
) H1TryResult {
	if consume_n > 0 { ms_serve_rt_conn_consume(rt_conn, consume_n) }

	var bx = ex_ptr.read()
	write_h1_error(rt_conn, slots, bx.dcache_sec, status, reason, true)
	store_ex(ex_ptr, bx)
	return H1TryResult(state: 2, stay: false)
}

fn try_h1_unread(
	rt_conn Ptr[Void],
	ex_ptr Ptr[ServeEx],
	fast_ptr Ptr[ServeExFast],
	slots Ptr[Void],
	max_hdr,
	max_body,
	timeout_ns Int,
	var rh H1RawHdrs,
) H1TryResult {
	unread := msstd_serve_rt_conn_unread(rt_conn)
	pres := h1_parse_request_raw(unread, max_hdr, rh)
	if pres.state == 0 { return H1TryResult(state: 0, stay: true) }

	ms_serve_rt_conn_set(rt_conn, CONN_SET_IDLE, 0)
	if pres.state == 2 {
		return reject_h1_unread(
			rt_conn,
			ex_ptr,
			slots,
			0,
			pres.bad_status,
			pres.bad_reason,
		)
	}

	req_deadline := serve_deadline_after(timeout_ns)

	if pres.minor == 1 and pres.hosts == 0 {
		return reject_h1_unread(
			rt_conn,
			ex_ptr,
			slots,
			pres.used,
			400,
			"missing required Host header",
		)
	} else if pres.hosts > 1 {
		return reject_h1_unread(
			rt_conn,
			ex_ptr,
			slots,
			pres.used,
			400,
			"too many Host headers",
		)
	} else if pres.hosts == 1 {
		if not http_valid_authority(unread, pres.host_off, pres.host_len) {
			return reject_h1_unread(
				rt_conn,
				ex_ptr,
				slots,
				pres.used,
				400,
				"invalid Host header",
			)
		}
	}

	var framing_has_te = false
	var framing_kind = H1_BODY_NONE
	var framing_length = 0

	if pres.has_te or pres.has_cl {
		fr := h1_request_framing_raw(pres.minor, rh)
		if not fr.ok {
			return reject_h1_unread(
				rt_conn,
				ex_ptr,
				slots,
				pres.used,
				fr.bad_status,
				fr.bad_reason.clone(),
			)
		}

		framing_has_te = fr.has_te
		framing_kind = fr.kind
		framing_length = fr.length
	}

	if pres.method_code == 0 {
		var mcustom = unread.decode_utf8_range(0, pres.method_len) or ""
		msstd_serve_slot_swap_str(slots, SLOT_METHOD, mcustom)
	}

	var use_raw_target UInt8 = 0
	var raw_path_off = 0
	var raw_path_len = 0
	var raw_query_off = 0
	var raw_query_len = 0
	tscan := http_target_scan_fast(unread, pres.target_off, pres.target_len)

	if tscan.clean {
		ms_serve_rt_conn_consume(rt_conn, pres.used)
		use_raw_target = 1
		raw_path_off = tscan.path_off
		raw_path_len = tscan.path_len
		raw_query_off = tscan.query_off
		raw_query_len = tscan.query_len
	} else {
		var tres = http_target_parse(unread, pres.target_off, pres.target_len)
		ms_serve_rt_conn_consume(rt_conn, pres.used)

		if not tres.ok {
			return reject_h1_unread(rt_conn, ex_ptr, slots, 0, 400, tres.reason.clone())
		} else if tres.path == "*" and pres.method_code != 7 {
			return reject_h1_unread(
				rt_conn,
				ex_ptr,
				slots,
				0,
				400,
				"asterisk-form target needs OPTIONS",
			)
		}

		if tres.has_host and not tres.host.is_empty() {
			h1_raw_hdrs_set(rh, B_HOST_HDR, tres.host.view_bytes())
		}
		msstd_serve_slot_swap_str(slots, SLOT_PATH, tres.path)
		msstd_serve_slot_swap_str(slots, SLOT_QUERY, tres.query)
	}

	if not pres.text {
		return reject_h1_unread(rt_conn, ex_ptr, slots, 0, 400, "invalid UTF-8 request")
	}
	if (framing_kind == H1_BODY_LENGTH and max_body >= 0 and framing_length > max_body) {
		return reject_h1_unread(
			rt_conn,
			ex_ptr,
			slots,
			0,
			413,
			"invalid or oversized request body",
		)
	}

	if (
		ms_serve_rt_conn_get(rt_conn, CONN_IS_CLOSING) != 0
		or ms_serve_rt_conn_admit(rt_conn) == 0
	) {
		st503 := if ms_serve_rt_conn_get(rt_conn, CONN_IS_CLOSING) != 0 {
			"server closed"
		} else {
			"server busy"
		}
		return reject_h1_unread(rt_conn, ex_ptr, slots, 0, 503, st503)
	}

	if framing_has_te { h1_raw_hdrs_remove(rh, B_TE_HDR) }

	req_bv := rh.blob.view(0, rh.blob.length())
	blob_addr := ms_serve_ptr_to_int(bytes_ptr(req_bv))
	groups_addr := ms_serve_ptr_to_int(list_ptr(rh.groups))
	vals_addr := ms_serve_ptr_to_int(list_ptr(rh.vals))
	keep_alive := (not pres.has_close and (pres.minor != 0 or pres.has_keep_alive))
	var bx = ex_ptr.read()
	bx.ws_shared = 0
	bx.method_code = pres.method_code
	bx.decoded_pos = 0
	bx.minor = pres.minor
	bx.status = 0
	bx.is_h2 = 0
	bx.is_head = if pres.method_code == 2 { 1 } else { 0 }
	bx.keep_alive = if keep_alive { 1 } else { 0 }
	bx.expect_continue = if pres.expect_continue { 1 } else { 0 }
	bx.continue_sent = 0
	bx.headers_sent = 0
	bx.response_started = 0
	bx.response_closed = 0
	bx.response_complete = 0
	bx.chunked_out = 0
	bx.upgraded = 0
	bx.upgrade_rejected = 0
	bx.body_bad = 0
	bx.body_oversized = 0
	bx.response_oversized = 0
	bx.deadline_ns = req_deadline
	bx.body_read = 0
	bx.resp_written = 0
	bx.req_blob_addr = blob_addr
	bx.req_blob_len = req_bv.length()
	bx.req_groups_addr = groups_addr
	bx.req_groups_len = rh.gc * 4
	bx.req_vals_addr = vals_addr
	bx.req_vals_len = rh.vc * 2
	bx.use_raw_req_hdrs = 1
	bx.use_raw_target = use_raw_target
	bx.raw_path_off = raw_path_off
	bx.raw_path_len = raw_path_len
	bx.raw_query_off = raw_query_off
	bx.raw_query_len = raw_query_len

	var dec_done = true

	if framing_kind == H1_BODY_NONE {
		bx.dec_mode = H1_BODY_NONE
		bx.dec_state = H1_DEC_DONE
		bx.dec_remaining = 0
		bx.dec_size_len = 0
		bx.dec_trailer_len = 0
	} else {
		var dec = h1_body_new(framing_kind, framing_length)
		dec_done = h1_body_is_done(dec)
		bx.dec_mode = dec.mode
		bx.dec_state = dec.state
		bx.dec_remaining = dec.remaining
		bx.dec_size_len = dec.size_len
		bx.dec_trailer_len = dec.trailer_len
		msstd_serve_slot_swap_bb(slots, SLOT_DEC_LINE, dec.line)
	}

	store_ex(ex_ptr, bx)

	watch_flag UInt8 := if dec_done and not pres.has_upgrade { 1 } else { 0 }
	failure := ms_serve_rt_call_handler(
		rt_conn,
		serve_addr_to_int(ex_ptr.address()),
		req_deadline,
		watch_flag,
	).to_int()
	ms_serve_rt_conn_unadmit(rt_conn)
	return H1TryResult(state: 1, stay: finish_h1_request(ex_ptr, fast_ptr, failure))
}

fn serve_h1_conn(rt_conn Ptr[Void]) Void {
	raw_ex := calloc(csize(1), csize(c_size[ServeEx]()))
	if raw_ex == null { return }

	slots_opt := ms_serve_slots_new()

	if slots_opt == null {
		free(raw_ex)
		return
	}

	ex_ptr Ptr[ServeEx] := raw_ex
	fast_ptr Ptr[ServeExFast] := raw_ex
	slots Ptr[Void] := slots_opt
	max_body := ms_serve_rt_conn_get(rt_conn, CONN_MAX_BODY)
	max_resp := ms_serve_rt_conn_get(rt_conn, CONN_MAX_RESPONSE)
	max_hdr := ms_serve_rt_conn_get(rt_conn, CONN_MAX_HEADER)
	timeout_ns := ms_serve_rt_conn_get(rt_conn, CONN_TIMEOUT_NS)
	has_tls := ms_serve_rt_conn_get(rt_conn, CONN_HAS_TLS)
	store_ex(
		ex_ptr,
		ServeEx(
			rt_conn: rt_conn,
			h2_stream: null,
			slots: slots,
			ws_shared: 0,
			method_code: 0,
			dec_mode: H1_BODY_NONE,
			dec_state: 0,
			dec_remaining: 0,
			dec_size_len: 0,
			dec_trailer_len: 0,
			decoded_pos: 0,
			dcache_sec: -1,
			minor: 1,
			status: 0,
			is_h2: 0,
			is_head: 0,
			has_tls: has_tls,
			keep_alive: 0,
			expect_continue: 0,
			continue_sent: 0,
			headers_sent: 0,
			response_started: 0,
			response_closed: 0,
			response_complete: 0,
			chunked_out: 0,
			upgraded: 0,
			upgrade_rejected: 0,
			body_bad: 0,
			body_oversized: 0,
			response_oversized: 0,
			deadline_ns: -1,
			max_body: max_body,
			max_response: max_resp,
			max_header: max_hdr,
			body_read: 0,
			resp_written: 0,
			req_blob_addr: 0,
			req_blob_len: 0,
			req_groups_addr: 0,
			req_groups_len: 0,
			req_vals_addr: 0,
			req_vals_len: 0,
			use_raw_req_hdrs: 0,
			use_raw_target: 0,
			raw_path_off: 0,
			raw_path_len: 0,
			raw_query_off: 0,
			raw_query_len: 0,
		),
	)

	var init_out = BytesBuilder()
	msstd_serve_slot_swap_bb(slots, SLOT_OUT_BUF, init_out)

	var init_blob = BytesBuilder()
	var rh = H1RawHdrs(
		blob: init_blob,
		groups: h1_make_ints(64),
		gc: 0,
		vals: h1_make_ints(32),
		vc: 0,
	)

	while ms_serve_rt_conn_get(rt_conn, CONN_IS_CLOSING) == 0 {
		var req_deadline = -1
		var got_head = false

		while true {
			ulen := ms_serve_rt_conn_get(rt_conn, CONN_UNREAD_LEN)

			if ulen > 0 {
				tr := try_h1_unread(
					rt_conn,
					ex_ptr,
					fast_ptr,
					slots,
					max_hdr,
					max_body,
					timeout_ns,
					rh,
				)

				if tr.state == 1 {
					got_head = tr.stay
					break
				}

				if tr.state == 2 {
					got_head = false
					break
				}

				ms_serve_rt_conn_set(rt_conn, CONN_SET_IDLE, 0)
			}

			if req_deadline < 0 or ulen == 0 {
				req_deadline = serve_deadline_after(timeout_ns)
			}

			waiting := ulen == 0

			if waiting {
				ms_serve_rt_conn_set(rt_conn, CONN_SET_IDLE, 1)
				ms_serve_rt_conn_idle_list(rt_conn)
			}

			fst := ms_serve_rt_conn_fill(rt_conn, req_deadline).to_int()

			if waiting and ms_serve_rt_conn_idle_unlist(rt_conn) != 0 {
				got_head = false
				break
			}

			if waiting { ms_serve_rt_conn_set(rt_conn, CONN_SET_IDLE, 0) }

			if fst != MS_STATUS_OK {
				if fst == MS_STATUS_TIMED_OUT and ulen > 0 {
					var bx = ex_ptr.read()
					write_h1_error(
						rt_conn,
						slots,
						bx.dcache_sec,
						408,
						"request timeout",
						false,
					)
					store_ex(ex_ptr, bx)
				}

				break
			}
		}

		if not got_head { break }
	}

	ms_serve_slots_free(slots)
	free(ex_ptr)
}

fn h2_flush_writer(cptr Ptr[H2Conn]) Void {
	c := cptr.read()
	ng := c.ng
	if ng != null and h2_want_write(ng) { serve_token_post(c.out_token) }
}

fn h2_writer_loop(raw Ptr[Void]) Void {
	cptr Ptr[H2Conn] := raw

	while true {
		c := cptr.read()
		rc := c.rt_conn
		ng := c.ng
		if rc == null or ng == null { break }
		if ms_serve_rt_conn_get(rc, CONN_H2_HANDED) != 0 or c.pump_dead != 0 {
			break
		}

		chunk := h2_send_next(ng)

		if not chunk.ok or chunk.len < 0 {
			ms_serve_rt_conn_close(rc)
			break
		}

		if chunk.len > 0 {
			dl := serve_deadline_after(c.write_timeout_ns)
			wst := ms_serve_rt_conn_write_ptr(rc, chunk.ptr, chunk.len, dl).to_int()

			if wst != MS_STATUS_OK {
				ms_serve_rt_conn_close(rc)
				break
			}

			continue
		}

		if c.pump_dead != 0 or ms_serve_rt_conn_get(rc, CONN_H2_HANDED) != 0 {
			break
		}

		ms_serve_rt_conn_set(rc, CONN_SET_H2_WRITER_PARKED, 1)
		void ms_serve_rt_token_park_at(c.out_token, -1)
		ms_serve_rt_conn_set(rc, CONN_SET_H2_WRITER_PARKED, 0)
	}

	var cw = cptr.read()
	cw.writer_done = 1
	store_h2_conn(cptr, cw)
}

fn read_h2_body(box_ptr Ptr[ServeEx], has_max Bool, max Int) Bytes?! {
	var box = box_ptr.read()
	sp := box.h2_stream
	if sp == null { return error(Error("closed", kind: "EBADF")) }

	while true {
		var s = sp.read()
		head := s.inbox_head

		if head != null {
			ch := head.read()
			avail := ch.len - s.inbox_pos
			take := if has_max and max < avail { max } else { avail }

			if box.max_body >= 0 {
				rem := box.max_body - box.body_read

				if rem <= 0 or take > rem {
					box.body_oversized = 1
					store_ex(box_ptr, box)
					return error(Error("request body too large", kind: "EOVERFLOW"))
				}
			}

			var out = Bytes()
			dp := ch.data

			if dp != null and take > 0 {
				if s.inbox_pos == 0 {
					out = msrt_bytes_from_ptr(dp.as_const(), take)
				} else {
					full := msrt_bytes_from_ptr(dp.as_const(), ch.len)
					out = full.view(s.inbox_pos, s.inbox_pos + take).clone()
				}
			}

			s.inbox_pos += take

			if s.inbox_pos >= ch.len {
				s.inbox_head = ch.next
				if s.inbox_head == null { s.inbox_tail = null }
				s.inbox_pos = 0
				h2_chunk_free(head)
			}

			store_h2_stream(sp, s)

			cptr := s.conn

			if cptr != null {
				ng := cptr.read().ng
				if ng != null { h2_consume(ng, s.stream_id, take) }
				h2_flush_writer(cptr)
			}

			box.body_read += take
			store_ex(box_ptr, box)
			return ok(out)
		}

		if s.reset != 0 { return error(Error("stream reset", kind: "EIO")) }
		if s.end_in != 0 { return ok(null) }

		pr := ms_serve_rt_token_park_at(s.token, box.deadline_ns)
		if pr == 1 { return error(Error("operation timed out", kind: "ETIMEDOUT")) }
		if pr == 2 { return error(Error("cancelled", kind: "ECANCELED")) }
	}
}

fn write_h2_body(
	box_ptr Ptr[ServeEx],
	hold data Bytes,
	total_len Int,
	end_now Bool,
) Void! {
	var box = box_ptr.read()
	sp := box.h2_stream
	if sp == null { return error(Error("closed", kind: "EBADF")) }

	s0 := sp.read()
	cptr := s0.conn
	if cptr == null { return error(Error("closed", kind: "EBADF")) }

	st := cptr.read().ng
	if st == null { return error(Error("closed", kind: "EBADF")) }

	sid := s0.stream_id

	if box.is_head != 0 or total_len <= 0 {
		if end_now {
			h2_finish_out(st, sid)
			h2_flush_writer(cptr)
		}

		return ok()
	}

	var sent = 0

	while sent < total_len {
		s := sp.read()
		if s.reset != 0 { return error(Error("stream reset", kind: "EIO")) }

		win := h2_window_available(st, sid)

		if win > 0 {
			rem := total_len - sent
			chunk := if win < rem { win } else { rem }
			if not h2_write_data(st, sid, data.view(sent, sent + chunk)) {
				return error(Error("stream write failed", kind: "EIO"))
			}

			sent += chunk
			box.resp_written += chunk
			store_ex(box_ptr, box)
			if sent == total_len and end_now { h2_finish_out(st, sid) }
			h2_flush_writer(cptr)
			if sent == total_len { return ok() }
		} else {
			h2_flush_writer(cptr)

			pr := ms_serve_rt_token_park_at(s.token, box.deadline_ns)
			if pr == 1 {
				return error(Error("operation timed out", kind: "ETIMEDOUT"))
			}
			if pr == 2 { return error(Error("cancelled", kind: "ECANCELED")) }
		}
	}
}

fn flush_h2_first(
	box_ptr Ptr[ServeEx],
	hold first Bytes,
	first_len,
	length Int,
	end_now Bool,
) Void! {
	var box = box_ptr.read()
	sp := box.h2_stream
	slots := box.slots
	if sp == null or slots == null { return error(Error("closed", kind: "EBADF")) }

	s := sp.read()
	if s.reset != 0 { return error(Error("stream reset", kind: "EIO")) }

	cptr := s.conn
	if cptr == null { return error(Error("closed", kind: "EBADF")) }

	ng := cptr.read().ng
	if ng == null { return error(Error("closed", kind: "EBADF")) }

	var staged = header_store_new()
	swap_hdrs(slots, SLOT_STAGED_BLOB, SLOT_STAGED_GROUPS, SLOT_STAGED_VALS, staged)

	allowed := body_allowed(box.status)
	date_val := if not header_store_contains(staged, "Date") {
		date_value_str(slots, box.dcache_sec)
	} else {
		""
	}
	has_cl := (
		allowed
		and length >= 0
		and box.is_head == 0
		and not header_store_contains(staged, "Content-Length")
	)
	ct_val := if (
		allowed
		and first_len > 0
		and not header_store_contains(staged, "Content-Type")
	) {
		http_detect_content_type(first)
	} else {
		""
	}
	end_headers_only := (
		not allowed
		or box.is_head != 0
		or (end_now and first_len == 0)
	)
	has_body := not end_headers_only
	ok_sub := h2_submit_head(
		ng,
		s.stream_id,
		box.status,
		staged,
		true,
		ct_val,
		date_val,
		has_cl,
		length,
		false,
		has_body,
	)
	swap_hdrs(slots, SLOT_STAGED_BLOB, SLOT_STAGED_GROUPS, SLOT_STAGED_VALS, staged)
	if not ok_sub { return error(Error("stream submit failed", kind: "EIO")) }

	box.response_started = 1
	store_ex(box_ptr, box)
	h2_flush_writer(cptr)

	if has_body {
		write_h2_body(box_ptr, first, first_len, end_now)?
	} else if end_now and not end_headers_only {
		h2_finish_out(ng, s.stream_id)
		h2_flush_writer(cptr)
	}
}

fn send_h2_error(
	cptr Ptr[H2Conn],
	var sec Int64,
	var cached String,
	stream_id,
	status Int,
	reason String,
) Void {
	ng := cptr.read().ng
	if ng == null { return }

	body := f"{reason}\n"
	bb := body.view_bytes()
	dval := h2_date_value_str(sec, cached)
	empty := header_store_new()
	ok_sub := h2_submit_head(
		ng,
		stream_id,
		status,
		empty,
		false,
		"text/plain; charset=utf-8",
		dval,
		true,
		bb.length(),
		true,
		true,
	)

	if ok_sub {
		void h2_write_data(ng, stream_id, bb)
		h2_finish_out(ng, stream_id)
		h2_flush_writer(cptr)
	}
}

fn find_h2_stream(cptr Ptr[H2Conn], stream_id Int) Ptr[H2Stream]? {
	var cur = cptr.read().streams

	while cur != null {
		c := cur
		if c == null { break }

		s := c.read()
		if s.stream_id == stream_id { return c }

		cur = s.next
	}

	return null
}

fn remove_h2_stream(cptr Ptr[H2Conn], sp Ptr[H2Stream]) Void {
	var c = cptr.read()
	var prev Ptr[H2Stream]? = null
	var cur = c.streams

	while cur != null {
		node := cur
		if node == null { break }

		s := node.read()

		if node.equals(sp) {
			p := prev

			if p != null {
				var ps = p.read()
				ps.next = s.next
				store_h2_stream(p, ps)
			} else {
				c.streams = s.next
			}

			if c.stream_count > 0 { c.stream_count -= 1 }
			break
		}

		prev = node
		cur = s.next
	}

	store_h2_conn(cptr, c)

	rc := c.rt_conn
	if rc != null { ms_serve_rt_conn_set(rc, CONN_SET_H2_ACTIVE_STREAMS, c.stream_count) }
	if c.stream_count == 0 and c.settle_token != 0 {
		serve_token_post(c.settle_token)
	}
}

fn free_h2_stream(sp Ptr[H2Stream]) Void {
	s := sp.read()
	h2_chunk_free_all(s.inbox_head)
	h2_free_fields_list(s.fields)
	serve_token_free(s.token)
	free(sp)
}

fn h2_stream_entry(raw Ptr[Void]) Void {
	sp Ptr[H2Stream] := raw
	s := sp.read()
	cptr := s.conn
	rt_conn := s.rt_conn

	if cptr == null or rt_conn == null {
		free_h2_stream(sp)
		return
	}

	c := cptr.read()
	raw_ex := calloc(csize(1), csize(c_size[ServeEx]()))

	if raw_ex == null {
		remove_h2_stream(cptr, sp)
		free_h2_stream(sp)
		return
	}

	slots_opt := ms_serve_slots_new()

	if slots_opt == null {
		free(raw_ex)
		remove_h2_stream(cptr, sp)
		free_h2_stream(sp)
		return
	}

	ex_ptr Ptr[ServeEx] := raw_ex
	slots Ptr[Void] := slots_opt
	max_resp := ms_serve_rt_conn_get(rt_conn, CONN_MAX_RESPONSE)
	has_tls := ms_serve_rt_conn_get(rt_conn, CONN_HAS_TLS)
	store_ex(
		ex_ptr,
		ServeEx(
			rt_conn: rt_conn,
			h2_stream: sp,
			slots: slots,
			ws_shared: 0,
			method_code: 0,
			dec_mode: H1_BODY_NONE,
			dec_state: 0,
			dec_remaining: 0,
			dec_size_len: 0,
			dec_trailer_len: 0,
			decoded_pos: 0,
			dcache_sec: -1,
			minor: 0,
			status: 0,
			is_h2: 1,
			is_head: 0,
			has_tls: has_tls,
			keep_alive: 0,
			expect_continue: 0,
			continue_sent: 0,
			headers_sent: 0,
			response_started: 0,
			response_closed: 0,
			response_complete: 0,
			chunked_out: 0,
			upgraded: 0,
			upgrade_rejected: 0,
			body_bad: 0,
			body_oversized: 0,
			response_oversized: 0,
			deadline_ns: s.deadline_ns,
			max_body: c.max_body,
			max_response: max_resp,
			max_header: c.max_header,
			body_read: 0,
			resp_written: 0,
			req_blob_addr: 0,
			req_blob_len: 0,
			req_groups_addr: 0,
			req_groups_len: 0,
			req_vals_addr: 0,
			req_vals_len: 0,
			use_raw_req_hdrs: 0,
			use_raw_target: 0,
			raw_path_off: 0,
			raw_path_len: 0,
			raw_query_off: 0,
			raw_query_len: 0,
		),
	)

	var req_hdrs = header_store_new()
	var bad_status = 0
	var bad_msg = ""
	var method_s = ""
	var raw_target_b = Bytes()
	var auth_s = ""
	var has_method = false
	var has_path = false
	var has_scheme = false
	var has_auth = false
	var saw_regular = false
	var cl_val = -1
	var spans List[Int] = []
	var hdr_raw = BytesBuilder()
	var fcount = 0
	var cur_nv = s.fields

	if cur_nv == null {
		bad_status = 400
		bad_msg = "empty headers"
	}

	m_n := ":method".view_bytes()
	p_n := ":path".view_bytes()
	s_n := ":scheme".view_bytes()
	a_n := ":authority".view_bytes()
	c_n := "connection".view_bytes()
	ka_n := "keep-alive".view_bytes()
	pc_n := "proxy-connection".view_bytes()
	te_n := "transfer-encoding".view_bytes()
	up_n := "upgrade".view_bytes()
	te_s_n := "te".view_bytes()
	tr_v := "trailers".view_bytes()
	cl_n := "content-length".view_bytes()

	while cur_nv != null and bad_status == 0 {
		nvp := cur_nv
		if nvp == null { break }

		item := nvp.read()
		cur_nv = item.next

		np := item.name
		vp := item.value
		nlen := item.namelen
		vlen := item.valuelen
		if np == null or vp == null { continue }

		nb := msrt_bytes_from_ptr(np.as_const(), nlen)
		vb := if vlen > 0 { msrt_bytes_from_ptr(vp.as_const(), vlen) } else { Bytes() }

		if nlen > 0 and nb[0].to_int() == 58 {
			if saw_regular {
				bad_status = 400
				bad_msg = "pseudo-header after regular header"
				break
			}

			if header_eq_ci_range(nb, 0, nlen, m_n) {
				if has_method or vlen <= 0 or not header_valid_name_range(vb, 0, vlen) {
					bad_status = 400
					bad_msg = "invalid :method"
					break
				}

				has_method = true
				method_s = vb.decode_utf8() or ""
			} else if header_eq_ci_range(nb, 0, nlen, p_n) {
				if has_path or vlen <= 0 {
					bad_status = 400
					bad_msg = "invalid :path"
					break
				}

				has_path = true
				raw_target_b = vb
			} else if header_eq_ci_range(nb, 0, nlen, s_n) {
				if has_scheme or vlen <= 0 {
					bad_status = 400
					bad_msg = "invalid :scheme"
					break
				}

				has_scheme = true
			} else if header_eq_ci_range(nb, 0, nlen, a_n) {
				if has_auth or not http_valid_authority(vb, 0, vlen) {
					bad_status = 400
					bad_msg = "invalid :authority"
					break
				}

				has_auth = true
				auth_s = vb.decode_utf8() or ""
			} else {
				bad_status = 400
				bad_msg = "unknown pseudo-header"
				break
			}
		} else {
			saw_regular = true

			var k = 0
			var lower_ok = true

			while k < nlen {
				b := nb[k].to_int()

				if b >= 65 and b <= 90 {
					lower_ok = false
					break
				}

				k += 1
			}

			if (
				not lower_ok
				or not header_valid_name_range(nb, 0, nlen)
				or not header_valid_value_range(vb, 0, vlen)
			) {
				bad_status = 400
				bad_msg = "invalid HTTP/2 header"
				break
			}

			if (
				header_eq_ci_range(nb, 0, nlen, c_n)
				or header_eq_ci_range(nb, 0, nlen, ka_n)
				or header_eq_ci_range(nb, 0, nlen, pc_n)
				or header_eq_ci_range(nb, 0, nlen, te_n)
				or header_eq_ci_range(nb, 0, nlen, up_n)
			) {
				bad_status = 400
				bad_msg = "forbidden connection header in HTTP/2"
				break
			}

			if header_eq_ci_range(nb, 0, nlen, te_s_n) {
				if not header_eq_ci_range(vb, 0, vlen, tr_v) {
					bad_status = 400
					bad_msg = "invalid TE header in HTTP/2"
					break
				}
			}

			if header_eq_ci_range(nb, 0, nlen, cl_n) {
				if vlen <= 0 {
					bad_status = 400
					bad_msg = "invalid Content-Length"
					break
				}

				var cv = 0
				var d = 0

				while d < vlen {
					ch := vb[d].to_int()

					if ch < 48 or ch > 57 {
						bad_status = 400
						bad_msg = "invalid Content-Length"
						break
					}

					digit := ch - 48

					if cv > (I64_MAX - digit) / 10 {
						bad_status = 400
						bad_msg = "invalid Content-Length"
						break
					}

					cv = (cv * 10) + digit
					d += 1
				}

				if bad_status != 0 { break }

				if cl_val < 0 {
					cl_val = cv
				} else if cl_val != cv {
					bad_status = 400
					bad_msg = "conflicting Content-Length"
					break
				}

				if c.max_body >= 0 and cv > c.max_body {
					bad_status = 413
					bad_msg = "invalid or oversized request body"
					break
				}
			}

			noff := hdr_raw.length()
			hdr_raw.append_bytes(nb)

			voff := hdr_raw.length()
			if vlen > 0 { hdr_raw.append_bytes(vb) }
			spans.append(noff)
			spans.append(nlen)
			spans.append(voff)
			spans.append(vlen)
			fcount += 1
		}
	}

	if bad_status == 0 and (not has_method or not has_path or not has_scheme) {
		bad_status = 400
		bad_msg = "missing required pseudo-header"
	}

	var path_s = ""
	var query_s = ""

	if bad_status == 0 {
		if fcount > 0 {
			header_store_from_spans(hdr_raw.build(), spans, fcount, req_hdrs)
		}
		if has_auth and not auth_s.is_empty() {
			header_store_set(req_hdrs, "Host", auth_s)
		}

		scan := h1_scan(req_hdrs)

		if not scan.text {
			bad_status = 400
			bad_msg = "invalid UTF-8 request"
		} else {
			tres := http_target_parse(raw_target_b, 0, raw_target_b.length())

			if not tres.ok {
				bad_status = 400
				bad_msg = tres.reason.clone()
			} else if tres.path == "*" and method_s != "OPTIONS" {
				bad_status = 400
				bad_msg = "asterisk-form target needs OPTIONS"
			} else {
				path_s = tres.path.clone()
				query_s = tres.query.clone()
			}
		}
	}

	var failure = 0
	var admitted = false
	var err_sec = -1
	var err_cached = ""

	if bad_status != 0 {
		send_h2_error(cptr, err_sec, err_cached, s.stream_id, bad_status, bad_msg)
	} else if (
		ms_serve_rt_conn_get(rt_conn, CONN_IS_CLOSING) != 0
		or ms_serve_rt_conn_admit(rt_conn) == 0
	) {
		msg503 := if ms_serve_rt_conn_get(rt_conn, CONN_IS_CLOSING) != 0 {
			"server closed"
		} else {
			"server busy"
		}
		send_h2_error(cptr, err_sec, err_cached, s.stream_id, 503, msg503)
	} else {
		admitted = true

		var ex = ex_ptr.read()
		ex.method_code = 0
		ex.is_head = if method_s == "HEAD" { 1 } else { 0 }
		store_ex(ex_ptr, ex)
		msstd_serve_slot_swap_str(slots, SLOT_METHOD, method_s)
		msstd_serve_slot_swap_str(slots, SLOT_PATH, path_s)
		msstd_serve_slot_swap_str(slots, SLOT_QUERY, query_s)
		swap_hdrs(slots, SLOT_REQ_BLOB, SLOT_REQ_GROUPS, SLOT_REQ_VALS, req_hdrs)
		failure = ms_serve_rt_call_handler(
			rt_conn,
			serve_addr_to_int(ex_ptr.address()),
			s.deadline_ns,
			0,
		).to_int()
		ms_serve_rt_conn_unadmit(rt_conn)
	}

	ng := cptr.read().ng

	if admitted and sp.read().reset == 0 and ng != null {
		ex_after := ex_ptr.read()

		if failure != 0 {
			if ex_after.response_started == 0 {
				var err_st = if failure == 3 { 504 } else { 500 }
				var err_msg = "request failed"

				if ex_after.body_bad != 0 and failure != 3 {
					err_st = 400
					err_msg = "malformed request body"
				} else if ex_after.body_oversized != 0 and failure != 3 {
					err_st = 413
					err_msg = "invalid or oversized request body"
				}

				send_h2_error(cptr, err_sec, err_cached, s.stream_id, err_st, err_msg)
			} else {
				h2_submit_rst(
					ng,
					s.stream_id,
					if failure == 3 { H2_CANCEL } else { H2_INTERNAL_ERROR },
				)
				h2_flush_writer(cptr)
			}
		} else if ex_after.response_started == 0 {
			var flush_len = 0

			if ex_after.headers_sent == 0 {
				var em = ex_after
				em.status = 204
				em.headers_sent = 1
				store_ex(ex_ptr, em)
				flush_len = -1
			}

			void flush_h2_first(ex_ptr, Bytes(), 0, flush_len, true)
		} else if ex_after.response_closed == 0 {
			h2_finish_out(ng, s.stream_id)
			h2_flush_writer(cptr)
		}
	}

	ms_serve_slots_free(slots)
	free(ex_ptr)
	remove_h2_stream(cptr, sp)
	free_h2_stream(sp)
}

fn spawn_h2_stream(cptr Ptr[H2Conn], ev H2EventNode) Void {
	var c = cptr.read()
	rc := c.rt_conn
	ng := c.ng

	if rc == null or ng == null {
		h2_free_fields_list(ev.fields)
		return
	}

	ev_sid := ev.stream_id.to_int()
	raw := calloc(csize(1), csize(c_size[H2Stream]()))

	if raw == null {
		h2_free_fields_list(ev.fields)
		h2_submit_rst(ng, ev_sid, H2_INTERNAL_ERROR)
		return
	}

	sp Ptr[H2Stream] := raw
	store_h2_stream(
		sp,
		H2Stream(
			conn: cptr,
			rt_conn: rc,
			stream_id: ev_sid,
			token: ms_token_new(0),
			task: 0,
			inbox_head: null,
			inbox_tail: null,
			inbox_pos: 0,
			end_in: if ev.end_stream != 0 { 1 } else { 0 },
			reset: 0,
			end_stream_init: if ev.end_stream != 0 { 1 } else { 0 },
			deadline_ns: serve_deadline_after(c.handler_timeout_ns),
			fields: ev.fields,
			next: c.streams,
		),
	)
	if ev_sid > c.last_stream_id { c.last_stream_id = ev_sid }
	c.streams = sp
	c.stream_count += 1
	store_h2_conn(cptr, c)
	ms_serve_rt_conn_set(rc, CONN_SET_H2_ACTIVE_STREAMS, c.stream_count)

	tid := ms_serve_rt_spawn(c_fn(h2_stream_entry), sp, 1)

	if tid == 0 {
		remove_h2_stream(cptr, sp)
		free_h2_stream(sp)
		h2_submit_rst(ng, ev_sid, H2_INTERNAL_ERROR)
		return
	}

	var s2 = sp.read()
	s2.task = tid
	store_h2_stream(sp, s2)
}

fn deliver_h2_data(cptr Ptr[H2Conn], stream_id Int, data Ptr[UInt8]?, len Int) Bool {
	if data == null { return true }

	found := find_h2_stream(cptr, stream_id)

	if found != null {
		ch := h2_chunk_wrap(data, len)

		if ch != null {
			var s = found.read()
			tail := s.inbox_tail

			if tail != null {
				h2_chunk_set_next(tail, ch)
			} else {
				s.inbox_head = ch
			}

			s.inbox_tail = ch
			store_h2_stream(found, s)
			serve_token_post(s.token)
			return false
		}
	}

	return true
}

fn wake_h2_window(cptr Ptr[H2Conn], stream_id Int) Void {
	if stream_id == 0 {
		var cur = cptr.read().streams

		while cur != null {
			c := cur
			if c == null { break }

			s := c.read()
			serve_token_post(s.token)
			cur = s.next
		}

		return
	}

	found := find_h2_stream(cptr, stream_id)
	if found != null { serve_token_post(found.read().token) }
}

fn pump_h2_unread(
	rt_conn Ptr[Void],
	cptr Ptr[H2Conn],
	ng Ptr[NgH2State],
	var sec Int64,
	var cached String,
) Bool {
	unread := msstd_serve_rt_conn_unread(rt_conn)
	ulen := unread.length()
	got := h2_recv(ng, unread)
	ms_serve_rt_conn_consume(rt_conn, ulen)
	if got < 0 { return false }

	var cur = h2_ev_take_all(ng)

	while cur != null {
		node := cur
		if node == null { break }

		ev := node.read()
		next := ev.next
		ev_kind := ev.kind.to_int()
		ev_sid := ev.stream_id.to_int()
		var free_payload = true

		if ev_kind == H2_EV_HEAD {
			if ev.oversized != 0 {
				send_h2_error(
					cptr,
					sec,
					cached,
					ev_sid,
					431,
					"request header fields too large",
				)
			} else {
				spawn_h2_stream(cptr, ev)
				free_payload = false
			}
		} else if ev_kind == H2_EV_DATA {
			free_payload = deliver_h2_data(cptr, ev_sid, ev.data, ev.data_len)
		} else if ev_kind == H2_EV_END_STREAM {
			found := find_h2_stream(cptr, ev_sid)

			if found != null {
				var s = found.read()
				s.end_in = 1
				store_h2_stream(found, s)
				serve_token_post(s.token)
			}
		} else if ev_kind == H2_EV_RST_STREAM {
			found := find_h2_stream(cptr, ev_sid)

			if found != null {
				var s = found.read()
				s.reset = 1
				store_h2_stream(found, s)
				serve_token_post(s.token)
				if s.task != 0 { ms_task_cancel(s.task) }
			}
		} else if ev_kind == H2_EV_GOAWAY {
			c2 := cptr.read()

			if c2.goaway_sent == 0 {
				var cm = c2
				cm.goaway_sent = 1
				store_h2_conn(cptr, cm)
				h2_submit_goaway(ng, cm.last_stream_id, H2_NO_ERROR)
			}
		} else if ev_kind == H2_EV_WINDOW {
			wake_h2_window(cptr, ev_sid)
		}

		h2_event_free_node(node, free_payload)
		cur = next
	}

	h2_flush_writer(cptr)
	return true
}

fn serve_h2_conn(rt_conn Ptr[Void]) Void {
	max_hdr := ms_serve_rt_conn_get(rt_conn, CONN_MAX_HEADER)
	timeout_ns := ms_serve_rt_conn_get(rt_conn, CONN_TIMEOUT_NS)
	existing := ms_serve_rt_conn_take_h2(rt_conn)
	var ng_opt Ptr[NgH2State]? = null

	if existing != null {
		np Ptr[NgH2State] := existing
		ng_opt = np
	} else {
		ng_opt = h2_session_new(max_hdr)
	}

	ng_val := ng_opt
	if ng_val == null { return }

	ng Ptr[NgH2State] := ng_val
	cptr_opt := calloc(csize(1), csize(c_size[H2Conn]()))

	if cptr_opt == null {
		h2_session_free(ng)
		return
	}

	cptr Ptr[H2Conn] := cptr_opt
	out_tok := ms_token_new(0)
	settle_tok := ms_token_new(0)
	store_h2_conn(
		cptr,
		H2Conn(
			rt_conn: rt_conn,
			ng: ng,
			out_token: out_tok,
			settle_token: settle_tok,
			writer_task: 0,
			pump_dead: 0,
			writer_done: 0,
			goaway_sent: 0,
			last_stream_id: 0,
			stream_count: 0,
			write_timeout_ns: timeout_ns,
			max_body: ms_serve_rt_conn_get(rt_conn, CONN_MAX_BODY),
			max_header: max_hdr,
			handler_timeout_ns: timeout_ns,
			streams: null,
		),
	)
	ms_serve_rt_conn_set_h2_state(rt_conn, ng, h2_ng_ptr(ng), out_tok)

	wtid := ms_serve_rt_spawn(c_fn(h2_writer_loop), cptr, 0)
	var cw = cptr.read()
	cw.writer_task = wtid
	store_h2_conn(cptr, cw)

	var taken = false
	var err_sec = -1
	var err_cached = ""

	while true {
		h2_flush_writer(cptr)

		ulen := ms_serve_rt_conn_get(rt_conn, CONN_UNREAD_LEN)

		if ulen > 0 {
			if not pump_h2_unread(rt_conn, cptr, ng, err_sec, err_cached) { break }

			continue
		}

		c_now := cptr.read()

		if ms_serve_rt_conn_get(rt_conn, CONN_IS_CLOSING) != 0 {
			if c_now.goaway_sent == 0 {
				var cm = c_now
				cm.goaway_sent = 1
				store_h2_conn(cptr, cm)
				h2_submit_goaway(ng, cm.last_stream_id, H2_NO_ERROR)
				h2_flush_writer(cptr)
			}

			if cptr.read().stream_count == 0 { break }
		}

		idle_now := cptr.read().stream_count == 0

		if idle_now {
			ms_serve_rt_conn_set(rt_conn, CONN_SET_IDLE, 1)
			ms_serve_rt_conn_idle_list(rt_conn)
		}

		idle_dl := if idle_now { serve_deadline_after(timeout_ns) } else { -1 }
		fst := ms_serve_rt_conn_fill(rt_conn, idle_dl).to_int()

		if idle_now and ms_serve_rt_conn_idle_unlist(rt_conn) != 0 {
			taken = true
			break
		}

		if idle_now { ms_serve_rt_conn_set(rt_conn, CONN_SET_IDLE, 0) }
		if fst != MS_STATUS_OK { break }
	}

	var ce = cptr.read()
	ce.pump_dead = 1
	store_h2_conn(cptr, ce)

	if not taken {
		var cur = ce.streams

		while cur != null {
			sp := cur
			if sp == null { break }

			var sr = sp.read()
			cur = sr.next
			sr.reset = 1
			store_h2_stream(sp, sr)
			serve_token_post(sr.token)
			if sr.task != 0 { ms_task_cancel(sr.task) }
		}

		msrt_shield_enter()
		while cptr.read().stream_count > 0 {
			void ms_serve_rt_token_park_at(ce.settle_token, -1)
		}
		msrt_shield_exit()
	}

	serve_token_post(ce.out_token)
	ms_serve_rt_task_join(ce.writer_task)

	if not taken {
		ms_serve_rt_conn_set_h2_state(rt_conn, null, null, 0)
		h2_session_free(ng)
	}

	serve_token_free(ce.out_token)
	serve_token_free(ce.settle_token)
	free(cptr)
}

export fn serve_conn_entry_cb(rt_conn Ptr[Void]) Void {
	timeout_ns := ms_serve_rt_conn_get(rt_conn, CONN_TIMEOUT_NS)

	if (
		ms_serve_rt_conn_get(rt_conn, CONN_HAS_TLS) != 0
		and ms_serve_rt_conn_get(rt_conn, CONN_IS_RESUMED) == 0
	) {
		hst := ms_serve_rt_conn_handshake(rt_conn, timeout_ns).to_int()
		if hst != MS_STATUS_OK { return }
	}

	if ms_serve_rt_conn_get(rt_conn, CONN_IS_H2) != 0 {
		serve_h2_conn(rt_conn)
		return
	}

	serve_h1_conn(rt_conn)
}

export fn http_serving_new(
	address String,
	max_requests,
	max_body_bytes,
	max_response_bytes,
	max_header_bytes Int?,
	timeout,
	grace Duration?,
	tls TlsOptions?,
	move handler fn(Int) Int
) NativeServing! {
	if max_requests != null and max_requests <= 0 {
		return error(Error("invalid input", kind: "EINVAL"))
	}
	if max_body_bytes != null and max_body_bytes < 0 {
		return error(Error("invalid input", kind: "EINVAL"))
	}
	if max_response_bytes != null and max_response_bytes < 0 {
		return error(Error("invalid input", kind: "EINVAL"))
	}
	if max_header_bytes != null and max_header_bytes <= 0 {
		return error(Error("invalid input", kind: "EINVAL"))
	}

	var timeout_ns = -1
	t := timeout

	if t != null {
		ns := t.to_nanoseconds()
		if ns <= 0 { return error(Error("invalid input", kind: "EINVAL")) }

		timeout_ns = ns
	}

	var grace_ns = -1
	g := grace

	if g != null {
		ns := g.to_nanoseconds()
		if ns < 0 { return error(Error("invalid input", kind: "EINVAL")) }

		grace_ns = ns
	}

	mr := max_requests or -1
	mb := max_body_bytes or -1
	mresp := max_response_bytes or -1
	mhdr := max_header_bytes or DEFAULT_HEADER_BYTES
	var tls_guard = TlsCtxGuard(ctx: null)

	if tls != null {
		var opts = tls.clone()
		if opts.alpn.is_empty() { opts.alpn = ["http/1.1"] }

		ctx := tls_build_ctx(true, opts)
		if ctx == null { return error(Error("invalid input", kind: "EINVAL")) }

		tls_guard = TlsCtxGuard(ctx: ctx)
	}

	listener := net_listen_plain(address)?
	return msstd_serve_rt_new(
		listener,
		mr,
		mb,
		mresp,
		mhdr,
		timeout_ns,
		grace_ns,
		tls_guard.ctx or ms_serve_int_to_ptr(0),
		handler,
		c_fn(serve_conn_entry_cb),
		c_fn(h2_drop_cb),
	)
}
