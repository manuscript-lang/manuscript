// ms: allow_effect ffi

// Reading one HTTP/1 request head from the connection, checking it, and running the
// handler.

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	Ptr, bytes_ptr from "@std/c.ms",

	ms_serve_ptr_to_int,
	ms_serve_rt_call_handler,
	ms_serve_rt_conn_consume,
	ms_serve_rt_conn_set,
	msrt_serve_slot_swap,
	msstd_serve_rt_conn_unread from "@std/internal/abi/net.ms",
	H1_BODY_LENGTH,
	H1_BODY_NONE,
	H1_DEC_DONE,
	h1_body_is_done,
	h1_body_new from "@std/internal/http/h1_body.ms",
	h1_request_framing_raw from "@std/internal/http/h1_frame.ms",
	H1ParseRawResult,
	H1_PARSE_BAD,
	H1_PARSE_PARTIAL,
	h1_parse_request_raw from "@std/internal/http/h1_parse.ms",
	ServeConn, ServeSlots, conn_unadmit from "@std/internal/http/http.ms",
	headers_from_head from "@std/internal/http/serve_ex.ms",
	finish_h1_request from "@std/internal/http/serve_h1_done.ms",
	try_write_h1_error from "@std/internal/http/serve_h1_io.ms",
	CONN_SET_IDLE,
	SLOT_DEC_LINE,
	SLOT_METHOD,
	SLOT_PATH,
	SLOT_QUERY,
	ServeEx,
	admission_problem,
	serve_addr_to_int,
	serve_deadline_after,
	swap_request_hdrs from "@std/internal/http/serve_types.ms",
	http_target_parse,
	http_target_scan_fast,
	http_valid_authority from "@std/internal/http/wire.ms",
)

export type H1TryResult {
	state Int
	stay Bool
}

// The limits a connection reads requests under.
export type H1Limits {
	max_hdr, max_body, timeout_ns Int
}

fn try_result(state Int, stay Bool) H1TryResult {
	return H1TryResult(state: state, stay: stay)
}

// Answers a request that cannot be served and closes the connection after the reply.
// `consume_n` bytes of the request are dropped first.
fn reject_h1_unread(
	ex_ptr Ptr[ServeEx], consume_n UInt, status Int, reason &String
) H1TryResult {
	rt_conn := ex_ptr.read().rt_conn
	if rt_conn != null and consume_n > 0 {
		ms_serve_rt_conn_consume(rt_conn, consume_n)
	}
	void try_write_h1_error(ex_ptr, status, reason, true)
	return try_result(2, false)
}

// Why a request head is refused, with the framing of its body when it is not.
type H1Head {
	status Int
	reason String
	has_te Bool
	kind Int
	length UInt
}

fn refuse_head(status Int, reason String) H1Head {
	return H1Head(
		status: status, reason: reason, has_te: false, kind: H1_BODY_NONE, length: 0
	)
}

// The message for a bad `Host` header, or empty when it is fine.
fn host_problem(hold unread &Bytes, pres &H1ParseRawResult) String {
	if pres.minor == 1 and pres.hosts == 0 { return "missing required Host header" }
	if pres.hosts > 1 { return "too many Host headers" }
	if (
		pres.hosts == 1
		and not http_valid_authority(unread, pres.host_off, pres.host_len)
	) {
		return "invalid Host header"
	}

	return ""
}

// Checks the Host header and the body framing of a parsed request head.
fn check_h1_head(hold unread &Bytes, pres &H1ParseRawResult) H1Head {
	problem := host_problem(unread, pres)
	if not problem.is_empty() { return refuse_head(400, problem.clone()) }
	if not pres.has_te and not pres.has_cl { return refuse_head(0, "") }

	fr := h1_request_framing_raw(pres.minor, unread.view(0, pres.used))
	if not fr.ok { return refuse_head(fr.bad_status, fr.bad_reason) }

	return H1Head(
		status: 0, reason: "", has_te: fr.has_te, kind: fr.kind, length: fr.length
	)
}

// How the request body is framed.
type H1Body {
	kind Int
	length UInt
}

// Where the request path and query are, or why the target is refused.
type H1Target {
	status Int
	reason String
	// The authority of an absolute-form target, which replaces the `Host` header.
	host String
	use_raw UInt8
	path_off, path_len, query_off, query_len UInt
}

fn target_refused(status Int, reason String) H1Target {
	return H1Target(
		status: status, reason: reason, host: "", use_raw: 0, path_off: 0, path_len: 0,
		query_off: 0, query_len: 0
	)
}

// Resolves the request target after the head is consumed. A clean target is read in
// place; any other is decoded into the exchange's slots.
fn resolve_h1_target(hold unread &Bytes, pres &H1ParseRawResult, ex_ptr Ptr[ServeEx]) H1Target {
	box := ex_ptr.read()
	rt_conn := box.rt_conn
	slots := box.slots
	if rt_conn == null or slots == null { return target_refused(500, "internal error") }

	scan := http_target_scan_fast(unread, pres.target_off, pres.target_len)

	if scan.clean {
		ms_serve_rt_conn_consume(rt_conn, pres.used)
		return H1Target(
			status: 0, reason: "", host: "", use_raw: 1, path_off: scan.path_off,
			path_len: scan.path_len, query_off: scan.query_off,
			query_len: scan.query_len
		)
	}

	var tres = http_target_parse(unread, pres.target_off, pres.target_len)
	ms_serve_rt_conn_consume(rt_conn, pres.used)
	if not tres.ok { return target_refused(400, tres.reason.clone()) }
	if tres.path == "*" and pres.method_code != 7 {
		return target_refused(400, "asterisk-form target needs OPTIONS")
	}

	msrt_serve_slot_swap(slots, SLOT_PATH, tres.path)
	msrt_serve_slot_swap(slots, SLOT_QUERY, tres.query)

	var accepted = target_refused(0, "")
	if tres.has_host { accepted.host = tres.host }
	return accepted
}

// Resets the exchange for a new request.
fn reset_exchange(var bx &ServeEx) Void {
	bx.ws_shared = 0
	bx.decoded_pos = 0
	bx.status = 0
	bx.is_h2 = 0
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
	bx.body_read = 0
	bx.resp_written = 0
}

// Points the exchange at the request head's headers. A request whose headers differ
// from its head gets them built now: `Transfer-Encoding` is dropped once the body is
// framed, and the authority of an absolute-form target replaces `Host`.
fn set_exchange_headers(
	var bx &ServeEx, slots Ptr[ServeSlots], hold head &BytesBuilder, host &String,
	drop_te Bool
) Void {
	req_bv := head.view(0, head.length())
	bx.req_blob_addr = ms_serve_ptr_to_int(bytes_ptr(req_bv))
	bx.req_blob_len = req_bv.length()

	if not drop_te and host.is_empty() {
		bx.use_raw_req_hdrs = 1
		return
	}

	var staged = headers_from_head(req_bv)
	if drop_te { staged.remove("Transfer-Encoding") }

	if not host.is_empty() {
		staged.remove("Host")
		void staged.append("Host", host)
	}

	swap_request_hdrs(slots, staged)
	bx.use_raw_req_hdrs = 0
}

// Sets the request body decoder of the exchange. Returns whether the body has nothing
// left to read.
fn set_exchange_body(var bx &ServeEx, slots Ptr[ServeSlots], head &H1Body) Bool {
	if head.kind == H1_BODY_NONE {
		bx.dec_mode = H1_BODY_NONE
		bx.dec_state = H1_DEC_DONE
		bx.dec_remaining = 0
		bx.dec_size_len = 0
		bx.dec_trailer_len = 0
		return true
	}

	var dec = h1_body_new(head.kind, head.length)
	bx.dec_mode = dec.mode
	bx.dec_state = dec.state
	bx.dec_remaining = dec.remaining
	bx.dec_size_len = dec.size_len
	bx.dec_trailer_len = dec.trailer_len
	msrt_serve_slot_swap(slots, SLOT_DEC_LINE, dec.line)
	return h1_body_is_done(dec)
}

// Sets up the exchange for a parsed request. Returns whether the request has no body
// bytes left to read.
fn start_exchange(
	ex_ptr Ptr[ServeEx], slots Ptr[ServeSlots], pres &H1ParseRawResult, head &H1Body,
	target &H1Target
) Bool {
	var bx = ex_ptr.read()
	reset_exchange(bx)
	bx.method_code = pres.method_code
	bx.minor = pres.minor
	bx.is_head = if pres.method_code == 2 { 1 } else { 0 }

	keep_alive := not pres.has_close and (pres.minor != 0 or pres.has_keep_alive)
	bx.keep_alive = if keep_alive { 1 } else { 0 }
	bx.expect_continue = if pres.expect_continue { 1 } else { 0 }
	bx.use_raw_target = target.use_raw
	bx.raw_path_off = target.path_off
	bx.raw_path_len = target.path_len
	bx.raw_query_off = target.query_off
	bx.raw_query_len = target.query_len
	return set_exchange_body(bx, slots, head)
}

// Checks a request that parsed cleanly against the server's state and limits.
fn late_h1_problem(
	rt_conn Ptr[ServeConn], pres &H1ParseRawResult, head &H1Body, lim &H1Limits
) H1Head {
	if not pres.text { return refuse_head(400, "invalid UTF-8 request") }

	body_limit := lim.max_body.to_uint64()
	if head.kind == H1_BODY_LENGTH and body_limit != null and head.length > body_limit {
		return refuse_head(413, "invalid or oversized request body")
	}

	busy := admission_problem(rt_conn)
	if not busy.is_empty() { return refuse_head(503, busy) }

	return refuse_head(0, "")
}

// Stores the method text when it is not one of the known methods.
fn store_custom_method(
	slots Ptr[ServeSlots], hold unread &Bytes, pres &H1ParseRawResult
) Void {
	if pres.method_code != 0 { return }

	var custom = unread.view(0, pres.method_len).decode_utf8() or ""
	msrt_serve_slot_swap(slots, SLOT_METHOD, custom)
}

// Runs the handler for the staged request, then finishes the exchange.
fn run_h1_handler(
	ex_ptr Ptr[ServeEx], rt_conn Ptr[ServeConn], deadline Int, body_done Bool
) Bool {
	watch_flag UInt8 := if body_done { 1 } else { 0 }
	failure := ms_serve_rt_call_handler(
		rt_conn, serve_addr_to_int(ex_ptr.address()), deadline, watch_flag
	).to_int()
	conn_unadmit(rt_conn)
	return finish_h1_request(ex_ptr, failure)
}

// Parses the request head in `unread` within the header limit of `lim`.
fn parse_h1_unread(hold unread &Bytes, lim &H1Limits, var head &BytesBuilder) H1ParseRawResult {
	return h1_parse_request_raw(unread, lim.max_hdr.to_uint64() or 0, head)
}

// Reads the request head at the front of the connection's input and, when it is
// complete, runs the handler and finishes the request. The state of the result is 0
// when more input is needed, 1 when the request was served, 2 when it was refused.
export fn try_h1_unread(
	ex_ptr Ptr[ServeEx], lim &H1Limits, var head &BytesBuilder
) H1TryResult {
	box := ex_ptr.read()
	rt_conn := box.rt_conn
	slots := box.slots
	if rt_conn == null or slots == null { return try_result(2, false) }

	unread := msstd_serve_rt_conn_unread(rt_conn)
	pres := parse_h1_unread(unread, lim, head)
	if pres.state == H1_PARSE_PARTIAL { return try_result(0, true) }

	ms_serve_rt_conn_set(rt_conn, CONN_SET_IDLE, 0)
	if pres.state == H1_PARSE_BAD {
		return reject_h1_unread(ex_ptr, 0, pres.bad_status, pres.bad_reason)
	}

	req_deadline := serve_deadline_after(lim.timeout_ns)
	framing := check_h1_head(unread, pres)
	if framing.status != 0 {
		return reject_h1_unread(ex_ptr, pres.used, framing.status, framing.reason)
	}

	store_custom_method(slots, unread, pres)

	body := H1Body(kind: framing.kind, length: framing.length)
	has_te := framing.has_te
	target := resolve_h1_target(unread, pres, ex_ptr)
	if target.status != 0 {
		return reject_h1_unread(ex_ptr, 0, target.status, target.reason)
	}

	late := late_h1_problem(rt_conn, pres, body, lim)
	if late.status != 0 { return reject_h1_unread(ex_ptr, 0, late.status, late.reason) }

	var hx = ex_ptr.read()
	set_exchange_headers(hx, slots, head, target.host, has_te)

	body_done := start_exchange(ex_ptr, slots, pres, body, target)
	var bx = ex_ptr.read()
	bx.deadline_ns = req_deadline
	return try_result(
		1,
		run_h1_handler(
			ex_ptr, rt_conn, req_deadline, body_done and not pres.has_upgrade
		),
	)
}
