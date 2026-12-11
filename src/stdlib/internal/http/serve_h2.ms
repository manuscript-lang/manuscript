// ms: allow_effect ffi

// The HTTP/2 connection loop: feeds received bytes to the session, starts a task for
// each new stream, and shuts the connection down.

import (
	Ptr, c_fn, c_size from "@std/c.ms",

	to_csize from "@std/internal/c/int.ms",
	h2_ev_take_all,
	h2_ng_ptr,
	h2_recv,
	h2_session_free,
	h2_session_new,
	h2_submit_goaway,
	h2_submit_rst from "@std/internal/http/h2.ms",
	H2EventNode,
	H2_EV_DATA,
	H2_EV_END_STREAM,
	H2_EV_GOAWAY,
	H2_EV_HEAD,
	H2_EV_RST_STREAM,
	H2_EV_WINDOW,
	H2_INTERNAL_ERROR,
	H2_NO_ERROR,
	NgH2State from "@std/internal/http/h2_ffi.ms",
	h2_event_free_node, h2_free_fields_list from "@std/internal/http/h2_nodes.ms",
	conn_idle_list,
	conn_idle_unlist,
	ms_serve_rt_conn_consume,
	ms_serve_rt_conn_fill,
	ms_serve_rt_conn_get,
	ms_serve_rt_conn_set,
	ms_serve_rt_conn_set_h2_state,
	ms_serve_rt_conn_take_h2,
	ms_serve_rt_spawn,
	ms_serve_rt_task_join,
	ms_serve_rt_token_park_at,
	ms_task_cancel,
	ms_token_new,
	msrt_shield_enter,
	msrt_shield_exit,
	RtConn from "@std/internal/http/http.ms",
	msstd_serve_rt_conn_unread from "@std/internal/http/http.ms",
	h2_flush_writer,
	h2_writer_loop,
	send_h2_error from "@std/internal/http/serve_h2_io.ms",
	h2_stream_entry from "@std/internal/http/serve_h2_req.ms",
	deliver_h2_data,
	end_h2_input,
	free_h2_stream,
	remove_h2_stream,
	reset_h2_stream,
	wake_h2_window from "@std/internal/http/serve_h2_streams.ms",
	CONN_IS_CLOSING,
	CONN_MAX_BODY,
	CONN_MAX_HEADER,
	CONN_SET_H2_ACTIVE_STREAMS,
	CONN_SET_IDLE,
	CONN_TIMEOUT_NS,
	CONN_UNREAD_LEN,
	H2Conn,
	H2DateCache,
	H2Stream,
	MS_STATUS_OK,
	calloc,
	free,
	serve_deadline_after,
	serve_token_free,
	serve_token_post from "@std/internal/http/serve_types.ms",
)

// Starts the task of a new stream from its request head.
fn spawn_h2_stream(cptr Ptr[H2Conn], ev &H2EventNode) Void {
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

	ended := if ev.end_stream != 0 { 1 } else { 0 }
	sp Ptr[H2Stream] := raw
	sp.write(H2Stream(
		conn: cptr, rt_conn: rc, stream_id: ev_sid, token: ms_token_new(0), task: 0,
		inbox_head: null, inbox_tail: null, inbox_pos: 0, end_in: ended, reset: 0,
		end_stream_init: ended, deadline_ns: serve_deadline_after(c.handler_timeout_ns),
		fields: ev.fields, next: c.streams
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

// A request head arrived: serve it, or answer that it was too large. Returns whether
// the caller still owns the event's payload.
fn on_h2_head(cptr Ptr[H2Conn], ev &H2EventNode, var cache &H2DateCache) Bool {
	if ev.oversized != 0 {
		send_h2_error(
			cptr, cache, ev.stream_id.to_int(), 431, "request header fields too large"
		)
		return true
	}

	spawn_h2_stream(cptr, ev)
	return false
}

// The peer is going away: answer with our own GOAWAY once.
fn send_goaway(cptr Ptr[H2Conn], ng Ptr[NgH2State]) Void {
	var c = cptr.read()
	if c.goaway_sent != 0 { return }

	c.goaway_sent = 1
	h2_submit_goaway(ng, c.last_stream_id, H2_NO_ERROR)
}

// Handles one session event. Returns whether the caller still owns the event's payload.
fn handle_h2_event(
	cptr Ptr[H2Conn], ng Ptr[NgH2State], ev &H2EventNode, var cache &H2DateCache
) Bool {
	kind := ev.kind.to_int()
	sid := ev.stream_id.to_int()
	if kind == H2_EV_HEAD { return on_h2_head(cptr, ev, cache) }
	if kind == H2_EV_DATA { return deliver_h2_data(cptr, sid, ev.data, ev.data_len) }

	if kind == H2_EV_END_STREAM { end_h2_input(cptr, sid) }
	if kind == H2_EV_RST_STREAM { reset_h2_stream(cptr, sid) }
	if kind == H2_EV_GOAWAY { send_goaway(cptr, ng) }
	if kind == H2_EV_WINDOW { wake_h2_window(cptr, sid) }
	return true
}

// Feeds the buffered input to the session and handles the events it produced. Returns
// false when the session failed.
fn pump_h2_unread(
	rt_conn Ptr[RtConn], cptr Ptr[H2Conn], ng Ptr[NgH2State], var cache &H2DateCache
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
		free_payload := handle_h2_event(cptr, ng, ev, cache)
		h2_event_free_node(node, free_payload)
		cur = next
	}

	h2_flush_writer(cptr)
	return true
}

// The session of the connection: the one passed from the TLS handshake, or a new one.
fn open_h2_session(rt_conn Ptr[RtConn]) Ptr[NgH2State]? {
	existing := ms_serve_rt_conn_take_h2(rt_conn)

	if existing != null {
		np Ptr[NgH2State] := existing
		return np
	}

	return h2_session_new(ms_serve_rt_conn_get(rt_conn, CONN_MAX_HEADER))
}

// Allocates the connection state and starts its writer task, or returns null.
fn new_h2_conn(rt_conn Ptr[RtConn], ng Ptr[NgH2State]) Ptr[H2Conn]? {
	raw := calloc(to_csize(1), to_csize(c_size[H2Conn]()))
	if raw == null { return null }

	cptr Ptr[H2Conn] := raw
	timeout_ns := ms_serve_rt_conn_get(rt_conn, CONN_TIMEOUT_NS)
	out_tok := ms_token_new(0)
	cptr.write(H2Conn(
		rt_conn: rt_conn, ng: ng, out_token: out_tok, settle_token: ms_token_new(0),
		writer_task: 0, pump_dead: 0, writer_done: 0, goaway_sent: 0, last_stream_id: 0,
		stream_count: 0, write_timeout_ns: timeout_ns,
		max_body: ms_serve_rt_conn_get(rt_conn, CONN_MAX_BODY),
		max_header: ms_serve_rt_conn_get(rt_conn, CONN_MAX_HEADER),
		handler_timeout_ns: timeout_ns, streams: null
	))
	ms_serve_rt_conn_set_h2_state(rt_conn, ng, h2_ng_ptr(ng), out_tok)

	writer := ms_serve_rt_spawn(c_fn(h2_writer_loop), cptr, 0)
	var c = cptr.read()
	c.writer_task = writer
	return cptr
}

// Waits for input while no stream is open; the server may take an idle connection.
// Returns false when the connection should stop, setting `taken` when it was taken.
fn wait_h2_input(rt_conn Ptr[RtConn], cptr Ptr[H2Conn], var taken &Bool) Bool {
	idle := cptr.read().stream_count == 0

	if idle {
		ms_serve_rt_conn_set(rt_conn, CONN_SET_IDLE, 1)
		conn_idle_list(rt_conn)
	}

	timeout_ns := ms_serve_rt_conn_get(rt_conn, CONN_TIMEOUT_NS)
	fst := ms_serve_rt_conn_fill(
		rt_conn, if idle { serve_deadline_after(timeout_ns) } else { -1 }
	)

	if idle and conn_idle_unlist(rt_conn) != 0 {
		taken = true
		return false
	}

	if idle { ms_serve_rt_conn_set(rt_conn, CONN_SET_IDLE, 0) }
	return fst.to_int() == MS_STATUS_OK
}

// Serves the connection until it closes, goes away, or is taken. Returns whether the
// server took it.
fn run_h2_conn(rt_conn Ptr[RtConn], cptr Ptr[H2Conn], ng Ptr[NgH2State]) Bool {
	var cache = H2DateCache(sec: -1, cached: "")
	var taken = false

	while true {
		h2_flush_writer(cptr)

		if ms_serve_rt_conn_get(rt_conn, CONN_UNREAD_LEN) > 0 {
			if not pump_h2_unread(rt_conn, cptr, ng, cache) { break }

			continue
		}

		if ms_serve_rt_conn_get(rt_conn, CONN_IS_CLOSING) != 0 {
			send_goaway(cptr, ng)
			h2_flush_writer(cptr)
			if cptr.read().stream_count == 0 { break }
		}

		if not wait_h2_input(rt_conn, cptr, taken) { break }
	}

	return taken
}

// Resets every open stream and waits for their tasks to finish.
fn stop_h2_streams(cptr Ptr[H2Conn]) Void {
	var cur = cptr.read().streams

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
		void ms_serve_rt_token_park_at(cptr.read().settle_token, -1)
	}
	msrt_shield_exit()
}

export fn serve_h2_conn(rt_conn Ptr[RtConn]) Void {
	ng_opt := open_h2_session(rt_conn)
	if ng_opt == null { return }

	ng Ptr[NgH2State] := ng_opt
	cptr := new_h2_conn(rt_conn, ng)

	if cptr == null {
		h2_session_free(ng)
		return
	}

	taken := run_h2_conn(rt_conn, cptr, ng)
	var ce = cptr.read()
	ce.pump_dead = 1
	if not taken { stop_h2_streams(cptr) }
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
