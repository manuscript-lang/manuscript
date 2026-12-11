// ms: allow_effect ffi

// What happens after an HTTP/1 handler returns: finishing or failing the response and
// deciding whether the connection stays open.

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	Ptr, bytes_ptr from "@std/c.ms",
	headers from "@std/net/http.ms",

	H1BodyDecoder,
	H1_BODY_CHUNKED,
	H1_BODY_LENGTH,
	H1_BODY_NONE,
	H1_DEC_DONE,
	h1_body_feed,
	h1_body_is_done from "@std/internal/http/h1_body.ms",
	ServeConn,
	ServeSlots,
	conn_shutdown_write,
	ms_serve_rt_conn_consume,
	ms_serve_rt_conn_fill,
	ms_serve_rt_conn_get,
	ms_serve_rt_conn_write_ptr,
	msrt_serve_slot_swap,
	msstd_serve_rt_conn_take_hijacked,
	msstd_serve_rt_conn_unread from "@std/internal/http/http.ms",
	flush_h1_first, try_write_h1_error from "@std/internal/http/serve_h1_io.ms",
	CONN_IS_CLOSING,
	CONN_UNREAD_LEN,
	DRAIN_LIMIT,
	MS_STATUS_OK,
	SLOT_DECODED,
	ServeEx,
	error_plan,
	load_dec,
	serve_addr_to_int,
	serve_deadline_after,
	serve_drain_peer,
	swap_dec,
	swap_staged from "@std/internal/http/serve_types.ms",
	msstd_net_handle_close from "@std/internal/net/net.ms",
)

// Closes the connection a handler took over, once the request is done with it.
fn close_hijacked(conn Ptr[ServeConn]) Void {
	hij := msstd_serve_rt_conn_take_hijacked(serve_addr_to_int(conn.address()))
	if not hij.is_ok() { return }

	hc := hij.get()
	if hc != null { msstd_net_handle_close(hc) }
}

// Drops the decoded body bytes nobody read.
fn clear_decoded(slots Ptr[ServeSlots]) Void {
	var decoded = BytesBuilder()
	msrt_serve_slot_swap(slots, SLOT_DECODED, decoded)
	decoded.clear()
	msrt_serve_slot_swap(slots, SLOT_DECODED, decoded)
}

// Marks a failed drain round; compared only with `==`.
NO_POS UInt := 18446744073709551615

// Whether the whole request body has been decoded.
fn body_complete(box &ServeEx) Bool {
	if box.dec_mode == H1_BODY_LENGTH { return box.dec_remaining == 0 }
	return box.dec_mode == H1_BODY_CHUNKED and box.dec_state == H1_DEC_DONE
}

// Feeds what the connection has buffered to the decoder, then waits for more. Returns
// the body bytes dropped, or `NO_POS` when the body is malformed or the wait failed.
fn drain_round(
	conn Ptr[ServeConn], deadline Int, var dec &H1BodyDecoder, var decoded &BytesBuilder
) UInt {
	var dropped UInt = 0

	if ms_serve_rt_conn_get(conn, CONN_UNREAD_LEN) > 0 {
		fres := h1_body_feed(dec, msstd_serve_rt_conn_unread(conn), decoded)
		ms_serve_rt_conn_consume(conn, fres.used)
		dropped = decoded.length()
		decoded.clear()
		if not fres.ok { return NO_POS }
		if h1_body_is_done(dec) { return dropped }
	}

	if ms_serve_rt_conn_fill(conn, deadline).to_int() != MS_STATUS_OK {
		return NO_POS
	}

	return dropped
}

// Reads and drops the rest of a request body that the handler left unread.
fn drain_h1_stream(
	box_ptr Ptr[ServeEx], conn Ptr[ServeConn], slots Ptr[ServeSlots]
) Bool {
	var box = box_ptr.read()
	var dec = load_dec(box, slots)
	var decoded = BytesBuilder()
	msrt_serve_slot_swap(slots, SLOT_DECODED, decoded)
	decoded.clear()
	box.decoded_pos = 0

	var drained UInt = 0
	var done = h1_body_is_done(dec)
	var failed = false

	while not done and not failed and drained < DRAIN_LIMIT {
		n := drain_round(conn, box.deadline_ns, dec, decoded)
		failed = n == NO_POS
		if not failed { drained += n }
		done = h1_body_is_done(dec)
	}

	msrt_serve_slot_swap(slots, SLOT_DECODED, decoded)
	swap_dec(box, slots, dec)
	return done and not failed
}

// Finishes reading the request body so the connection can serve the next request.
// Returns false when the body is malformed, too long, or cut off.
fn drain_h1_body(
	box_ptr Ptr[ServeEx], conn Ptr[ServeConn], slots Ptr[ServeSlots]
) Bool {
	box := box_ptr.read()
	if box.body_bad != 0 { return false }
	if box.dec_mode == H1_BODY_NONE { return true }

	if body_complete(box) {
		if box.decoded_pos != 0 { clear_decoded(slots) }
		return true
	}

	return drain_h1_stream(box_ptr, conn, slots)
}

// The response was sent in full: keep the connection when the request body is drained
// and neither side asked to close.
fn finish_started(
	ex_ptr Ptr[ServeEx], conn Ptr[ServeConn], slots Ptr[ServeSlots]
) Bool {
	if not drain_h1_body(ex_ptr, conn, slots) {
		serve_drain_peer(conn)
		return false
	}

	closing := ms_serve_rt_conn_get(conn, CONN_IS_CLOSING) != 0

	if ex_ptr.read().keep_alive == 0 or closing {
		conn_shutdown_write(conn)
		return false
	}

	return true
}

// The handler failed or ran out of time: answer with an error when nothing was sent.
fn finish_failed(
	ex_ptr Ptr[ServeEx], conn Ptr[ServeConn], slots Ptr[ServeSlots], timed Bool
) Bool {
	box := ex_ptr.read()

	if box.response_started != 0 {
		conn_shutdown_write(conn)
		return false
	}

	plan := error_plan(box, timed)
	keeps_alive := box.keep_alive != 0
	drained := not plan.force_close and drain_h1_body(ex_ptr, conn, slots)
	var close_conn = (
		plan.force_close or not drained or not keeps_alive
		or ms_serve_rt_conn_get(conn, CONN_IS_CLOSING) != 0
	)
	wrote := try_write_h1_error(ex_ptr, plan.status, plan.reason, close_conn)
	if not wrote { return false }
	if not close_conn and ms_serve_rt_conn_get(conn, CONN_IS_CLOSING) == 0 {
		return true
	}

	if drained {
		conn_shutdown_write(conn)
	} else {
		serve_drain_peer(conn)
	}

	return false
}

// Sends the empty response of a handler that returned without answering. Returns
// whether the write worked.
fn flush_empty_response(ex_ptr Ptr[ServeEx], slots Ptr[ServeSlots]) Bool {
	var box = ex_ptr.read()
	var length UInt? = 0

	if box.headers_sent == 0 {
		box.status = 204
		box.headers_sent = 1

		var staged = headers()
		swap_staged(slots, staged)
		length = null
	}

	return not flush_h1_first(ex_ptr, Bytes(), length).is_error()
}

// Ends a chunked response. Returns whether the write worked.
fn write_last_chunk(box &ServeEx, conn Ptr[ServeConn]) Bool {
	end_chunk := "0\r\n\r\n".view_bytes()
	st := ms_serve_rt_conn_write_ptr(
		conn, bytes_ptr(end_chunk), end_chunk.length(), box.deadline_ns
	).to_int()
	return st == MS_STATUS_OK
}

// The handler returned normally: complete the response and decide on the connection.
fn finish_completed(
	ex_ptr Ptr[ServeEx], conn Ptr[ServeConn], slots Ptr[ServeSlots]
) Bool {
	box := ex_ptr.read()
	keeps_alive := box.keep_alive != 0
	var ok_open = true

	if box.response_started == 0 {
		ok_open = flush_empty_response(ex_ptr, slots)
	} else if box.chunked_out != 0 {
		ok_open = write_last_chunk(box, conn)
	}

	drained := drain_h1_body(ex_ptr, conn, slots)
	closing := ms_serve_rt_conn_get(conn, CONN_IS_CLOSING) != 0
	if ok_open and drained and keeps_alive and not closing { return true }

	if ok_open and drained {
		conn_shutdown_write(conn)
	} else if ok_open {
		serve_drain_peer(conn)
	}

	return false
}

// Closes a connection whose request upgraded or whose upgrade was rejected.
fn finish_upgrade(conn Ptr[ServeConn], hijacked Bool) Void {
	if hijacked {
		close_hijacked(conn)
		return
	}

	conn_shutdown_write(conn)
}

// Finishes a request that neither upgraded nor was rejected.
fn finish_h1_ordinary(
	ex_ptr Ptr[ServeEx], conn Ptr[ServeConn], slots Ptr[ServeSlots], failure Int
) Bool {
	fast := ex_ptr.read()
	late := fast.deadline_ns >= 0 and serve_deadline_after(0) > fast.deadline_ns
	if failure != 0 or late {
		return finish_failed(ex_ptr, conn, slots, late or failure == 3)
	}
	if fast.response_started != 0 and fast.chunked_out == 0 {
		return finish_started(ex_ptr, conn, slots)
	}

	return finish_completed(ex_ptr, conn, slots)
}

// Finishes the request after the handler returned with `failure` (0 when it did not
// fail). Returns whether the connection can serve another request.
export fn finish_h1_request(ex_ptr Ptr[ServeEx], failure Int) Bool {
	fast := ex_ptr.read()
	conn := fast.rt_conn
	slots := fast.slots
	if conn == null or slots == null { return false }

	if fast.upgraded != 0 or fast.upgrade_rejected != 0 {
		finish_upgrade(conn, fast.upgraded != 0)
		return false
	}

	return finish_h1_ordinary(ex_ptr, conn, slots, failure)
}
