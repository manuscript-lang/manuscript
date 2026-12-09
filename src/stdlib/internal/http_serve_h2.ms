// ms: allow_effect ffi

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	Ptr, c_fn, c_size from "@std/c.ms",

	msrt_bytes_from_ptr from "@std/internal/c_bytes.ms",
	to_csize from "@std/internal/c_int.ms",
	ms_serve_rt_call_handler,
	ms_serve_rt_conn_admit,
	ms_serve_rt_conn_consume,
	ms_serve_rt_conn_fill,
	ms_serve_rt_conn_get,
	ms_serve_rt_conn_idle_list,
	ms_serve_rt_conn_idle_unlist,
	ms_serve_rt_conn_set,
	ms_serve_rt_conn_set_h2_state,
	ms_serve_rt_conn_take_h2,
	ms_serve_rt_conn_unadmit,
	ms_serve_rt_spawn,
	ms_serve_rt_task_join,
	ms_serve_rt_token_park_at,
	ms_serve_slots_free,
	ms_serve_slots_new,
	ms_task_cancel,
	ms_token_new,
	msrt_shield_enter,
	msrt_shield_exit,
	msstd_serve_rt_conn_unread,
	msstd_serve_slot_swap_str from "@std/internal/http.ms",
	h1_scan from "@std/internal/http_h1.ms",
	H1_BODY_NONE from "@std/internal/http_h1_body.ms",
	H2EventNode,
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
	h2_chunk_free_all,
	h2_chunk_set_next,
	h2_chunk_wrap,
	h2_ev_take_all,
	h2_event_free_node,
	h2_finish_out,
	h2_free_fields_list,
	h2_ng_ptr,
	h2_recv,
	h2_session_free,
	h2_session_new,
	h2_submit_goaway,
	h2_submit_rst from "@std/internal/http_h2.ms",
	header_eq_ci_range,
	header_store_from_spans,
	header_store_new,
	header_store_set,
	header_valid_name_range,
	header_valid_value_range from "@std/internal/http_headers.ms",
	flush_h2_first,
	h2_flush_writer,
	h2_writer_loop,
	send_h2_error from "@std/internal/http_serve_h2_io.ms",
	CONN_HAS_TLS,
	CONN_IS_CLOSING,
	CONN_MAX_BODY,
	CONN_MAX_HEADER,
	CONN_MAX_RESPONSE,
	CONN_SET_H2_ACTIVE_STREAMS,
	CONN_SET_IDLE,
	CONN_TIMEOUT_NS,
	CONN_UNREAD_LEN,
	H2Conn,
	H2Stream,
	I64_MAX,
	MS_STATUS_OK,
	SLOT_METHOD,
	SLOT_PATH,
	SLOT_QUERY,
	SLOT_REQ_BLOB,
	SLOT_REQ_GROUPS,
	SLOT_REQ_VALS,
	ServeEx,
	calloc,
	free,
	serve_addr_to_int,
	serve_deadline_after,
	serve_token_free,
	serve_token_post,
	swap_hdrs from "@std/internal/http_serve_types.ms",
	http_target_parse, http_valid_authority from "@std/internal/http_wire.ms",
)

export fn find_h2_stream(cptr Ptr[H2Conn], stream_id Int) Ptr[H2Stream]? {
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

export fn remove_h2_stream(cptr Ptr[H2Conn], sp Ptr[H2Stream]) Void {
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
			} else {
				c.streams = s.next
			}

			if c.stream_count > 0 { c.stream_count -= 1 }
			break
		}

		prev = node
		cur = s.next
	}

	rc := c.rt_conn
	if rc != null {
		ms_serve_rt_conn_set(rc, CONN_SET_H2_ACTIVE_STREAMS, c.stream_count)
	}
	if c.stream_count == 0 and c.settle_token != 0 {
		serve_token_post(c.settle_token)
	}
}

export fn free_h2_stream(sp Ptr[H2Stream]) Void {
	s := sp.read()
	h2_chunk_free_all(s.inbox_head)
	h2_free_fields_list(s.fields)
	serve_token_free(s.token)
	free(sp)
}

export fn h2_stream_entry(raw Ptr[Void]) Void {
	sp Ptr[H2Stream] := raw
	s := sp.read()
	cptr := s.conn
	rt_conn := s.rt_conn

	if cptr == null or rt_conn == null {
		free_h2_stream(sp)
		return
	}

	c := cptr.read()
	raw_ex := calloc(to_csize(1), to_csize(c_size[ServeEx]()))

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
	ex_ptr.write(ServeEx(
		rt_conn: rt_conn, h2_stream: sp, slots: slots, ws_shared: 0, method_code: 0,
		dec_mode: H1_BODY_NONE, dec_state: 0, dec_remaining: 0, dec_size_len: 0,
		dec_trailer_len: 0, decoded_pos: 0, dcache_sec: -1, minor: 0, status: 0,
		is_h2: 1, is_head: 0, has_tls: has_tls, keep_alive: 0, expect_continue: 0,
		continue_sent: 0, headers_sent: 0, response_started: 0, response_closed: 0,
		response_complete: 0, chunked_out: 0, upgraded: 0, upgrade_rejected: 0,
		body_bad: 0, body_oversized: 0, response_oversized: 0,
		deadline_ns: s.deadline_ns, max_body: c.max_body, max_response: max_resp,
		max_header: c.max_header, body_read: 0, resp_written: 0, req_blob_addr: 0,
		req_blob_len: 0, req_groups_addr: 0, req_groups_len: 0, req_vals_addr: 0,
		req_vals_len: 0, use_raw_req_hdrs: 0, use_raw_target: 0, raw_path_off: 0,
		raw_path_len: 0, raw_query_off: 0, raw_query_len: 0
	))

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
				not lower_ok or not header_valid_name_range(nb, 0, nlen)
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
		msstd_serve_slot_swap_str(slots, SLOT_METHOD, method_s)
		msstd_serve_slot_swap_str(slots, SLOT_PATH, path_s)
		msstd_serve_slot_swap_str(slots, SLOT_QUERY, query_s)
		swap_hdrs(slots, SLOT_REQ_BLOB, SLOT_REQ_GROUPS, SLOT_REQ_VALS, req_hdrs)
		failure = ms_serve_rt_call_handler(
			rt_conn, serve_addr_to_int(ex_ptr.address()), s.deadline_ns, 0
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
					ng, s.stream_id,
					if failure == 3 { H2_CANCEL } else { H2_INTERNAL_ERROR }
				)
				h2_flush_writer(cptr)
			}
		} else if ex_after.response_started == 0 {
			var flush_len = 0

			if ex_after.headers_sent == 0 {
				var em = ex_after
				em.status = 204
				em.headers_sent = 1
				ex_ptr.write(em)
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

export fn spawn_h2_stream(cptr Ptr[H2Conn], ev H2EventNode) Void {
	var c = cptr.read()
	rc := c.rt_conn
	ng := c.ng

	if rc == null or ng == null {
		h2_free_fields_list(ev.fields)
		return
	}

	ev_sid := ev.stream_id.to_int()
	raw := calloc(to_csize(1), to_csize(c_size[H2Stream]()))

	if raw == null {
		h2_free_fields_list(ev.fields)
		h2_submit_rst(ng, ev_sid, H2_INTERNAL_ERROR)
		return
	}

	sp Ptr[H2Stream] := raw
	sp.write(H2Stream(
		conn: cptr, rt_conn: rc, stream_id: ev_sid, token: ms_token_new(0), task: 0,
		inbox_head: null, inbox_tail: null, inbox_pos: 0,
		end_in: if ev.end_stream != 0 { 1 } else { 0 }, reset: 0,
		end_stream_init: if ev.end_stream != 0 { 1 } else { 0 },
		deadline_ns: serve_deadline_after(c.handler_timeout_ns), fields: ev.fields,
		next: c.streams
	))
	if ev_sid > c.last_stream_id { c.last_stream_id = ev_sid }
	c.streams = sp
	c.stream_count += 1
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
}

export fn deliver_h2_data(
	cptr Ptr[H2Conn], stream_id Int, data Ptr[UInt8]?, len Int
) Bool {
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
			serve_token_post(s.token)
			return false
		}
	}

	return true
}

export fn wake_h2_window(cptr Ptr[H2Conn], stream_id Int) Void {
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

export fn pump_h2_unread(
	rt_conn Ptr[Void], cptr Ptr[H2Conn], ng Ptr[NgH2State], var sec Int64,
	var cached String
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
					cptr, sec, cached, ev_sid, 431, "request header fields too large"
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
				serve_token_post(s.token)
			}
		} else if ev_kind == H2_EV_RST_STREAM {
			found := find_h2_stream(cptr, ev_sid)

			if found != null {
				var s = found.read()
				s.reset = 1
				serve_token_post(s.token)
				if s.task != 0 { ms_task_cancel(s.task) }
			}
		} else if ev_kind == H2_EV_GOAWAY {
			var c2 = cptr.read()

			if c2.goaway_sent == 0 {
				c2.goaway_sent = 1
				h2_submit_goaway(ng, c2.last_stream_id, H2_NO_ERROR)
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

export fn serve_h2_conn(rt_conn Ptr[Void]) Void {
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
	cptr_opt := calloc(to_csize(1), to_csize(c_size[H2Conn]()))

	if cptr_opt == null {
		h2_session_free(ng)
		return
	}

	cptr Ptr[H2Conn] := cptr_opt
	out_tok := ms_token_new(0)
	settle_tok := ms_token_new(0)
	cptr.write(H2Conn(
		rt_conn: rt_conn, ng: ng, out_token: out_tok, settle_token: settle_tok,
		writer_task: 0, pump_dead: 0, writer_done: 0, goaway_sent: 0, last_stream_id: 0,
		stream_count: 0, write_timeout_ns: timeout_ns,
		max_body: ms_serve_rt_conn_get(rt_conn, CONN_MAX_BODY), max_header: max_hdr,
		handler_timeout_ns: timeout_ns, streams: null
	))
	ms_serve_rt_conn_set_h2_state(rt_conn, ng, h2_ng_ptr(ng), out_tok)

	wtid := ms_serve_rt_spawn(c_fn(h2_writer_loop), cptr, 0)
	var cw = cptr.read()
	cw.writer_task = wtid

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
				var cm = cptr.read()
				cm.goaway_sent = 1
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

	if not taken {
		var cur = ce.streams

		while cur != null {
			sp := cur
			if sp == null { break }

			var sr = sp.read()
			cur = sr.next
			sr.reset = 1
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
