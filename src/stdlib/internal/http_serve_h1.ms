// ms: allow_effect ffi

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	Ptr, bytes_ptr, c_size, list_ptr from "@std/c.ms",

	to_csize from "@std/internal/c_int.ms",
	ms_serve_ptr_to_int,
	ms_serve_rt_call_handler,
	ms_serve_rt_conn_admit,
	ms_serve_rt_conn_consume,
	ms_serve_rt_conn_fill,
	ms_serve_rt_conn_get,
	ms_serve_rt_conn_idle_list,
	ms_serve_rt_conn_idle_unlist,
	ms_serve_rt_conn_set,
	ms_serve_rt_conn_shutdown_write,
	ms_serve_rt_conn_unadmit,
	ms_serve_rt_conn_write_ptr,
	ms_serve_slots_free,
	ms_serve_slots_new,
	msstd_serve_rt_conn_take_hijacked,
	msstd_serve_rt_conn_unread,
	msstd_serve_slot_swap_bb,
	msstd_serve_slot_swap_str from "@std/internal/http.ms",
	H1_BODY_CHUNKED,
	H1_BODY_LENGTH,
	H1_BODY_NONE,
	H1_DEC_DONE,
	h1_body_feed,
	h1_body_is_done,
	h1_body_new from "@std/internal/http_h1_body.ms",
	h1_request_framing_raw from "@std/internal/http_h1_frame.ms",
	H1RawHdrs,
	h1_make_ints,
	h1_raw_hdrs_remove,
	h1_raw_hdrs_set from "@std/internal/http_h1_hdrs.ms",
	h1_parse_request_raw from "@std/internal/http_h1_parse.ms",
	header_store_new, header_store_reset from "@std/internal/http_headers.ms",
	flush_h1_first,
	try_write_h1_error,
	write_h1_error from "@std/internal/http_serve_h1_io.ms",
	CONN_HAS_TLS,
	CONN_IS_CLOSING,
	CONN_MAX_BODY,
	CONN_MAX_HEADER,
	CONN_MAX_RESPONSE,
	CONN_SET_IDLE,
	CONN_TIMEOUT_NS,
	CONN_UNREAD_LEN,
	DRAIN_LIMIT,
	MS_STATUS_OK,
	MS_STATUS_TIMED_OUT,
	SLOT_DECODED,
	SLOT_DEC_LINE,
	SLOT_METHOD,
	SLOT_OUT_BUF,
	SLOT_PATH,
	SLOT_QUERY,
	SLOT_STAGED_BLOB,
	SLOT_STAGED_GROUPS,
	SLOT_STAGED_VALS,
	ServeEx,
	calloc,
	free,
	load_dec,
	serve_addr_to_int,
	serve_deadline_after,
	serve_drain_peer,
	swap_dec,
	swap_hdrs from "@std/internal/http_serve_types.ms",
	http_target_parse,
	http_target_scan_fast,
	http_valid_authority from "@std/internal/http_wire.ms",
	msstd_net_connection_close from "@std/internal/net.ms",
)

export fn drain_h1_body(box_ptr Ptr[ServeEx], conn, slots Ptr[Void]) Bool {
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
					return false
				}

				if done { break }
			}

			fst := ms_serve_rt_conn_fill(conn, box.deadline_ns).to_int()

			if fst != MS_STATUS_OK {
				msstd_serve_slot_swap_bb(slots, SLOT_DECODED, decoded)
				swap_dec(box, slots, dec)
				return false
			}
		}

		msstd_serve_slot_swap_bb(slots, SLOT_DECODED, decoded)
		swap_dec(box, slots, dec)
		return done
	}

	var leftover_dec = BytesBuilder()
	msstd_serve_slot_swap_bb(slots, SLOT_DECODED, leftover_dec)
	leftover_dec.clear()
	msstd_serve_slot_swap_bb(slots, SLOT_DECODED, leftover_dec)
	msstd_serve_slot_swap_bb(slots, SLOT_DEC_LINE, dec.line)
	return true
}

export fn finish_h1_request(box_ptr, fast_ptr Ptr[ServeEx], failure Int) Bool {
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
		failure == 0 and not late and fast.response_started != 0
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

		keep_alive := box.keep_alive
		drained := if force_close { false } else { drain_h1_body(box_ptr, conn, slots) }
		var close_conn = (
			force_close or not drained or keep_alive == 0
			or ms_serve_rt_conn_get(conn, CONN_IS_CLOSING) != 0
		)
		var after = box_ptr.read()
		wrote := try_write_h1_error(
			conn, slots, after.dcache_sec, err_st, err_msg, close_conn
		)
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
	keeps_alive := box.keep_alive

	if box.response_started == 0 {
		var flush_len = 0

		if box.headers_sent == 0 {
			box.status = 204
			box.headers_sent = 1

			var staged = header_store_new()
			swap_hdrs(
				slots, SLOT_STAGED_BLOB, SLOT_STAGED_GROUPS, SLOT_STAGED_VALS, staged
			)
			header_store_reset(staged)
			swap_hdrs(
				slots, SLOT_STAGED_BLOB, SLOT_STAGED_GROUPS, SLOT_STAGED_VALS, staged
			)
			flush_len = -1
		}

		wres := flush_h1_first(box_ptr, Bytes(), 0, flush_len)
		ok_open = not wres.is_error()
	} else if box.chunked_out != 0 {
		end_chunk := "0\r\n\r\n".view_bytes()
		wst := ms_serve_rt_conn_write_ptr(
			conn, bytes_ptr(end_chunk), end_chunk.length(), box.deadline_ns
		).to_int()
		ok_open = wst == MS_STATUS_OK
	}

	drained := drain_h1_body(box_ptr, conn, slots)
	close_conn := (
		not ok_open or not drained or keeps_alive == 0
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

export type H1TryResult {
	state Int
	stay Bool
}

export fn reject_h1_unread(
	rt_conn Ptr[Void], ex_ptr Ptr[ServeEx], slots Ptr[Void], consume_n, status Int,
	reason String
) H1TryResult {
	if consume_n > 0 { ms_serve_rt_conn_consume(rt_conn, consume_n) }

	var bx = ex_ptr.read()
	write_h1_error(rt_conn, slots, bx.dcache_sec, status, reason, true)
	return H1TryResult(state: 2, stay: false)
}

export fn try_h1_unread(
	rt_conn Ptr[Void], ex_ptr, fast_ptr Ptr[ServeEx], slots Ptr[Void], max_hdr,
	max_body, timeout_ns Int, var rh H1RawHdrs
) H1TryResult {
	unread := msstd_serve_rt_conn_unread(rt_conn)
	pres := h1_parse_request_raw(unread, max_hdr, rh)
	if pres.state == 0 { return H1TryResult(state: 0, stay: true) }

	ms_serve_rt_conn_set(rt_conn, CONN_SET_IDLE, 0)
	if pres.state == 2 {
		return reject_h1_unread(
			rt_conn, ex_ptr, slots, 0, pres.bad_status, pres.bad_reason
		)
	}

	req_deadline := serve_deadline_after(timeout_ns)

	if pres.minor == 1 and pres.hosts == 0 {
		return reject_h1_unread(
			rt_conn, ex_ptr, slots, pres.used, 400, "missing required Host header"
		)
	} else if pres.hosts > 1 {
		return reject_h1_unread(
			rt_conn, ex_ptr, slots, pres.used, 400, "too many Host headers"
		)
	} else if pres.hosts == 1 {
		if not http_valid_authority(unread, pres.host_off, pres.host_len) {
			return reject_h1_unread(
				rt_conn, ex_ptr, slots, pres.used, 400, "invalid Host header"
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
				rt_conn, ex_ptr, slots, pres.used, fr.bad_status, fr.bad_reason.clone()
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
				rt_conn, ex_ptr, slots, 0, 400, "asterisk-form target needs OPTIONS"
			)
		}

		if tres.has_host and not tres.host.is_empty() {
			h1_raw_hdrs_set(rh, "Host".view_bytes(), tres.host.view_bytes())
		}
		msstd_serve_slot_swap_str(slots, SLOT_PATH, tres.path)
		msstd_serve_slot_swap_str(slots, SLOT_QUERY, tres.query)
	}

	if not pres.text {
		return reject_h1_unread(rt_conn, ex_ptr, slots, 0, 400, "invalid UTF-8 request")
	}
	if (framing_kind == H1_BODY_LENGTH and max_body >= 0 and framing_length > max_body) {
		return reject_h1_unread(
			rt_conn, ex_ptr, slots, 0, 413, "invalid or oversized request body"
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

	if framing_has_te { h1_raw_hdrs_remove(rh, "Transfer-Encoding".view_bytes()) }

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

	watch_flag UInt8 := if dec_done and not pres.has_upgrade { 1 } else { 0 }
	failure := ms_serve_rt_call_handler(
		rt_conn, serve_addr_to_int(ex_ptr.address()), req_deadline, watch_flag
	).to_int()
	ms_serve_rt_conn_unadmit(rt_conn)
	return H1TryResult(state: 1, stay: finish_h1_request(ex_ptr, fast_ptr, failure))
}

export fn serve_h1_conn(rt_conn Ptr[Void]) Void {
	raw_ex := calloc(to_csize(1), to_csize(c_size[ServeEx]()))
	if raw_ex == null { return }

	slots_opt := ms_serve_slots_new()

	if slots_opt == null {
		free(raw_ex)
		return
	}

	ex_ptr Ptr[ServeEx] := raw_ex
	fast_ptr Ptr[ServeEx] := raw_ex
	slots Ptr[Void] := slots_opt
	max_body := ms_serve_rt_conn_get(rt_conn, CONN_MAX_BODY)
	max_resp := ms_serve_rt_conn_get(rt_conn, CONN_MAX_RESPONSE)
	max_hdr := ms_serve_rt_conn_get(rt_conn, CONN_MAX_HEADER)
	timeout_ns := ms_serve_rt_conn_get(rt_conn, CONN_TIMEOUT_NS)
	has_tls := ms_serve_rt_conn_get(rt_conn, CONN_HAS_TLS)
	ex_ptr.write(ServeEx(
		rt_conn: rt_conn, h2_stream: null, slots: slots, ws_shared: 0, method_code: 0,
		dec_mode: H1_BODY_NONE, dec_state: 0, dec_remaining: 0, dec_size_len: 0,
		dec_trailer_len: 0, decoded_pos: 0, dcache_sec: -1, minor: 1, status: 0,
		is_h2: 0, is_head: 0, has_tls: has_tls, keep_alive: 0, expect_continue: 0,
		continue_sent: 0, headers_sent: 0, response_started: 0, response_closed: 0,
		response_complete: 0, chunked_out: 0, upgraded: 0, upgrade_rejected: 0,
		body_bad: 0, body_oversized: 0, response_oversized: 0, deadline_ns: -1,
		max_body: max_body, max_response: max_resp, max_header: max_hdr, body_read: 0,
		resp_written: 0, req_blob_addr: 0, req_blob_len: 0, req_groups_addr: 0,
		req_groups_len: 0, req_vals_addr: 0, req_vals_len: 0, use_raw_req_hdrs: 0,
		use_raw_target: 0, raw_path_off: 0, raw_path_len: 0, raw_query_off: 0,
		raw_query_len: 0
	))

	var init_out = BytesBuilder()
	msstd_serve_slot_swap_bb(slots, SLOT_OUT_BUF, init_out)

	var init_blob = BytesBuilder()
	var rh = H1RawHdrs(
		blob: init_blob, groups: h1_make_ints(64), gc: 0, vals: h1_make_ints(32), vc: 0
	)

	while ms_serve_rt_conn_get(rt_conn, CONN_IS_CLOSING) == 0 {
		var req_deadline = -1
		var got_head = false

		while true {
			ulen := ms_serve_rt_conn_get(rt_conn, CONN_UNREAD_LEN)

			if ulen > 0 {
				tr := try_h1_unread(
					rt_conn, ex_ptr, fast_ptr, slots, max_hdr, max_body, timeout_ns, rh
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
						rt_conn, slots, bx.dcache_sec, 408, "request timeout", false
					)
				}

				break
			}
		}

		if not got_head { break }
	}

	ms_serve_slots_free(slots)
	free(ex_ptr)
}
