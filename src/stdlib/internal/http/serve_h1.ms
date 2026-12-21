// ms: allow_effect ffi

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	Ptr, bytes_ptr from "@std/c.ms",

	ms_serve_ptr_to_int, ms_serve_rt_call_handler, ms_serve_rt_conn_consume,
	ms_serve_rt_conn_get, ms_serve_rt_conn_set, ms_serve_rt_conn_slot,
	msstd_serve_rt_conn_unread from "@std/internal/abi/net.ms",
	MS_STATUS_OK, MS_STATUS_TIMED_OUT from "@std/internal/abi/status.ms",
	H1Framing, H1_BODY_LENGTH, H1_BODY_NONE, bad_framing, framed, h1_body_is_done,
	h1_body_new, h1_request_framing_raw from "@std/internal/http/h1_body.ms",
	H1ParseRawResult, HeadParse,
	h1_parse_request_raw from "@std/internal/http/h1_parse.ms",
	headers_from_head from "@std/internal/http/serve_ex.ms",
	finish_h1_request, try_write_h1_error from "@std/internal/http/serve_h1_io.ms",
	CONN_IS_CLOSING, CONN_MAX_BODY, CONN_MAX_HEADER, CONN_SET_IDLE, CONN_TIMEOUT_NS,
	CONN_UNREAD_LEN, ServeConn, ServeEx, admission_problem, alloc_ex_slot, free_ex_slot,
	new_serve_ex, put_ex, serve_addr_to_int, serve_deadline_after, take_ex,
	wait_conn_input from "@std/internal/http/serve_types.ms",
	http_target_parse, http_target_scan_fast,
	http_valid_authority from "@std/internal/http/wire.ms",
)

enum H1Try {
	NeedMore
	Served(stay Bool)
	Refused
}

type H1Limits {
	max_hdr, max_body, timeout_ns Int
}

fn reject_h1_unread(var ex &ServeEx, consume_n UInt, status Int, reason &String) H1Try {
	rt_conn := ex.rt_conn
	if rt_conn != null and consume_n > 0 {
		ms_serve_rt_conn_consume(rt_conn, consume_n)
	}
	void try_write_h1_error(ex, status, reason, true)
	return H1Try.Refused
}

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

fn check_h1_head(hold unread &Bytes, pres &H1ParseRawResult) H1Framing {
	problem := host_problem(unread, pres)
	if not problem.is_empty() { return bad_framing(false, 400, problem.clone()) }
	if not pres.has_te and not pres.has_cl { return framed(H1_BODY_NONE, 0, false) }

	return h1_request_framing_raw(pres.minor, unread.view(0, pres.used))
}

type H1Target {
	status Int = 0
	reason, host String = ""
	use_raw Bool = false
	path_off, path_len, query_off, query_len UInt = 0
}

fn resolve_h1_target(
	hold unread &Bytes, pres &H1ParseRawResult, rt_conn Ptr[ServeConn], var ex &ServeEx
) H1Target {
	scan := http_target_scan_fast(unread, pres.target_off, pres.target_len)

	if scan.clean {
		ms_serve_rt_conn_consume(rt_conn, pres.used)
		return H1Target(
			use_raw: true, path_off: scan.path_off, path_len: scan.path_len,
			query_off: scan.query_off, query_len: scan.query_len
		)
	}

	var parsed = http_target_parse(unread, pres.target_off, pres.target_len)
	ms_serve_rt_conn_consume(rt_conn, pres.used)
	if parsed.is_error() {
		return H1Target(status: 400, reason: parsed.err().message.clone())
	}

	var tres = parsed.get()
	if tres.path == "*" and pres.method_code != 7 {
		return H1Target(status: 400, reason: "asterisk-form target needs OPTIONS")
	}

	ex.path = tres.path.clone()
	ex.query = tres.query.clone()

	authority := tres.host
	return H1Target(host: authority.clone() or "")
}

fn reset_exchange(var ex &ServeEx) Void {
	ex.ws_shared = 0
	ex.decoded_pos = 0
	ex.status = 0
	ex.is_h2 = false
	ex.continue_sent = false
	ex.headers_sent = false
	ex.response_started = false
	ex.response_closed = false
	ex.response_complete = false
	ex.chunked_out = false
	ex.upgraded = false
	ex.upgrade_rejected = false
	ex.body_bad = false
	ex.body_oversized = false
	ex.response_oversized = false
	ex.body_read = 0
	ex.resp_written = 0
}

fn start_exchange(
	var ex &ServeEx, hold head &BytesBuilder, pres &H1ParseRawResult,
	framing &H1Framing, target &H1Target
) Bool {
	reset_exchange(ex)
	ex.method_code = pres.method_code
	ex.minor = pres.minor
	ex.is_head = pres.method_code == 2
	ex.keep_alive = not pres.has_close and (pres.minor != 0 or pres.has_keep_alive)
	ex.expect_continue = pres.expect_continue
	ex.use_raw_target = target.use_raw
	ex.raw_path_off = target.path_off
	ex.raw_path_len = target.path_len
	ex.raw_query_off = target.query_off
	ex.raw_query_len = target.query_len

	req_bv := head.view(0, head.length())
	ex.req_blob_addr = ms_serve_ptr_to_int(bytes_ptr(req_bv))
	ex.req_blob_len = req_bv.length()

	dec := h1_body_new(framing.kind, framing.length)
	done := h1_body_is_done(dec)
	ex.dec = dec

	if not framing.has_te and target.host.is_empty() {
		ex.use_raw_req_hdrs = true
	} else {
		var staged = headers_from_head(req_bv)
		if framing.has_te { staged.remove("Transfer-Encoding") }

		if not target.host.is_empty() {
			staged.remove("Host")
			void staged.append("Host", target.host)
		}

		ex.req_hdrs = staged
		ex.use_raw_req_hdrs = false
	}

	return done
}

fn late_h1_problem(
	rt_conn Ptr[ServeConn], pres &H1ParseRawResult, head &H1Framing, lim &H1Limits
) H1Framing {
	if not pres.text { return bad_framing(false, 400, "invalid UTF-8 request") }

	body_limit := lim.max_body.to_uint64()
	if head.kind == H1_BODY_LENGTH and body_limit != null and head.length > body_limit {
		return bad_framing(false, 413, "invalid or oversized request body")
	}

	busy := admission_problem(rt_conn)
	if not busy.is_empty() { return bad_framing(false, 503, busy) }

	return framed(H1_BODY_NONE, 0, false)
}

fn reject_in_slot(
	slot Ptr[ServeEx], ex ServeEx, consume_n UInt, status Int, reason &String
) H1Try {
	var e = ex
	res := reject_h1_unread(e, consume_n, status, reason)
	put_ex(slot, e)
	return res
}

fn run_h1_staged(
	slot Ptr[ServeEx], ex ServeEx, rt_conn Ptr[ServeConn], deadline Int, watch_peer Bool
) H1Try {
	watch_flag UInt8 := if watch_peer { 1 } else { 0 }
	put_ex(slot, ex)

	failure := ms_serve_rt_call_handler(
		rt_conn, serve_addr_to_int(slot.address()), deadline, watch_flag
	).to_int()
	var done = take_ex(slot)
	void ms_serve_rt_conn_slot(rt_conn, false)

	stay := finish_h1_request(done, failure)
	put_ex(slot, done)
	return H1Try.Served(stay)
}

fn try_h1_unread(
	slot Ptr[ServeEx], rt_conn Ptr[ServeConn], lim &H1Limits, var head &BytesBuilder
) H1Try {
	unread := msstd_serve_rt_conn_unread(rt_conn)
	pres := h1_parse_request_raw(unread, lim.max_hdr.to_uint64() or 0, head)
	if pres.state == HeadParse.Partial { return H1Try.NeedMore }

	ms_serve_rt_conn_set(rt_conn, CONN_SET_IDLE, 0)

	var ex = take_ex(slot)
	if pres.state == HeadParse.Bad {
		return reject_in_slot(slot, ex, 0, pres.bad_status, pres.bad_reason)
	}

	req_deadline := serve_deadline_after(lim.timeout_ns)
	framing := check_h1_head(unread, pres)
	if framing.status != 0 {
		return reject_in_slot(slot, ex, pres.used, framing.status, framing.reason)
	}

	if pres.method_code == 0 {
		ex.method = unread.view(0, pres.method_len).decode_utf8() or ""
	}

	target := resolve_h1_target(unread, pres, rt_conn, ex)
	if target.status != 0 {
		return reject_in_slot(slot, ex, 0, target.status, target.reason)
	}

	late := late_h1_problem(rt_conn, pres, framing, lim)
	if late.status != 0 {
		return reject_in_slot(slot, ex, 0, late.status, late.reason)
	}

	body_done := start_exchange(ex, head, pres, framing, target)
	ex.deadline_ns = req_deadline
	return run_h1_staged(
		slot, ex, rt_conn, req_deadline, body_done and not pres.has_upgrade
	)
}

fn wait_for_input(slot Ptr[ServeEx], rt_conn Ptr[ServeConn], ulen, deadline Int) Bool {
	var taken = false
	fst := wait_conn_input(rt_conn, ulen == 0, deadline, taken)
	if fst == MS_STATUS_OK { return true }

	if fst == MS_STATUS_TIMED_OUT and ulen > 0 {
		var ex = take_ex(slot)
		void try_write_h1_error(ex, 408, "request timeout", false)
		put_ex(slot, ex)
	}

	return false
}

fn serve_next_h1_request(
	slot Ptr[ServeEx], rt_conn Ptr[ServeConn], lim &H1Limits, var head &BytesBuilder
) Bool {
	var req_deadline = -1

	while true {
		ulen := ms_serve_rt_conn_get(rt_conn, CONN_UNREAD_LEN)

		if ulen > 0 {
			match try_h1_unread(slot, rt_conn, lim, head) {
				Served(stay) => return stay
				Refused => return false
				NeedMore => ms_serve_rt_conn_set(rt_conn, CONN_SET_IDLE, 0)
			}
		}

		if req_deadline < 0 or ulen == 0 {
			req_deadline = serve_deadline_after(lim.timeout_ns)
		}
		if not wait_for_input(slot, rt_conn, ulen, req_deadline) { return false }
	}
}

export fn serve_h1_conn(rt_conn Ptr[ServeConn]) Void {
	lim := H1Limits(
		max_hdr: ms_serve_rt_conn_get(rt_conn, CONN_MAX_HEADER),
		max_body: ms_serve_rt_conn_get(rt_conn, CONN_MAX_BODY),
		timeout_ns: ms_serve_rt_conn_get(rt_conn, CONN_TIMEOUT_NS)
	)
	slot := alloc_ex_slot()
	put_ex(slot, new_serve_ex(rt_conn, null, lim.max_body, lim.max_hdr, -1))

	var head = BytesBuilder()
	while ms_serve_rt_conn_get(rt_conn, CONN_IS_CLOSING) == 0 {
		if not serve_next_h1_request(slot, rt_conn, lim, head) { break }
	}
	void take_ex(slot)
	free_ex_slot(slot)
}
