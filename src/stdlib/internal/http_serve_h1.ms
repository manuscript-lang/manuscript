// ms: allow_effect ffi

// The HTTP/1 connection loop: read a request, serve it, repeat while the connection
// stays open.

import (
	BytesBuilder from "@std/bytes.ms",
	Ptr from "@std/c.ms",

	ms_serve_rt_conn_fill,
	ms_serve_rt_conn_get,
	ms_serve_rt_conn_idle_list,
	ms_serve_rt_conn_idle_unlist,
	ms_serve_rt_conn_set,
	msstd_serve_slot_swap_bb from "@std/internal/http.ms",
	H1RawHdrs, h1_make_ints from "@std/internal/http_h1_hdrs.ms",
	try_write_h1_error from "@std/internal/http_serve_h1_io.ms",
	H1Limits, try_h1_unread from "@std/internal/http_serve_h1_req.ms",
	CONN_IS_CLOSING,
	CONN_MAX_BODY,
	CONN_MAX_HEADER,
	CONN_SET_IDLE,
	CONN_TIMEOUT_NS,
	CONN_UNREAD_LEN,
	MS_STATUS_OK,
	MS_STATUS_TIMED_OUT,
	SLOT_OUT_BUF,
	ServeEx,
	free_serve_ex,
	new_serve_ex,
	serve_deadline_after from "@std/internal/http_serve_types.ms",
)

// Waits for more request bytes. While nothing is buffered the connection is idle and
// the server may take it. Returns false when the connection should stop being served.
fn wait_for_input(ex_ptr Ptr[ServeEx], rt_conn Ptr[Void], ulen, deadline Int) Bool {
	waiting := ulen == 0

	if waiting {
		ms_serve_rt_conn_set(rt_conn, CONN_SET_IDLE, 1)
		ms_serve_rt_conn_idle_list(rt_conn)
	}

	fst := ms_serve_rt_conn_fill(rt_conn, deadline).to_int()
	if waiting and ms_serve_rt_conn_idle_unlist(rt_conn) != 0 { return false }

	if waiting { ms_serve_rt_conn_set(rt_conn, CONN_SET_IDLE, 0) }
	if fst == MS_STATUS_OK { return true }

	if fst == MS_STATUS_TIMED_OUT and ulen > 0 {
		void try_write_h1_error(ex_ptr, 408, "request timeout", false)
	}
	return false
}

// Reads and serves the next request. Returns whether the connection can serve another.
fn serve_next_h1_request(
	ex_ptr Ptr[ServeEx], rt_conn Ptr[Void], lim H1Limits, var rh H1RawHdrs
) Bool {
	var req_deadline = -1

	while true {
		ulen := ms_serve_rt_conn_get(rt_conn, CONN_UNREAD_LEN)

		if ulen > 0 {
			tr := try_h1_unread(ex_ptr, lim, rh)
			if tr.state != 0 { return tr.state == 1 and tr.stay }

			ms_serve_rt_conn_set(rt_conn, CONN_SET_IDLE, 0)
		}

		if req_deadline < 0 or ulen == 0 {
			req_deadline = serve_deadline_after(lim.timeout_ns)
		}
		if not wait_for_input(ex_ptr, rt_conn, ulen, req_deadline) { return false }
	}
}

export fn serve_h1_conn(rt_conn Ptr[Void]) Void {
	lim := H1Limits(
		max_hdr: ms_serve_rt_conn_get(rt_conn, CONN_MAX_HEADER),
		max_body: ms_serve_rt_conn_get(rt_conn, CONN_MAX_BODY),
		timeout_ns: ms_serve_rt_conn_get(rt_conn, CONN_TIMEOUT_NS)
	)
	ex_ptr := new_serve_ex(rt_conn, null, lim.max_body, lim.max_hdr, -1)
	if ex_ptr == null { return }

	slots := ex_ptr.read().slots
	if slots == null { return }

	var init_out = BytesBuilder()
	msstd_serve_slot_swap_bb(slots, SLOT_OUT_BUF, init_out)

	var rh = H1RawHdrs(
		blob: BytesBuilder(), groups: h1_make_ints(64), gc: 0, vals: h1_make_ints(32),
		vc: 0
	)
	while ms_serve_rt_conn_get(rt_conn, CONN_IS_CLOSING) == 0 {
		if not serve_next_h1_request(ex_ptr, rt_conn, lim, rh) { break }
	}
	free_serve_ex(ex_ptr)
}
