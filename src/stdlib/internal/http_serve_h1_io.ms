// ms: allow_effect ffi

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	Ptr, bytes_ptr from "@std/c.ms",
	Error from "@std/core.ms",

	ms_serve_rt_conn_consume,
	ms_serve_rt_conn_fill,
	ms_serve_rt_conn_get,
	ms_serve_rt_conn_write_ptr,
	msstd_serve_rt_conn_unread,
	msstd_serve_slot_swap_bb from "@std/internal/http.ms",
	H1_BODY_CHUNKED,
	H1_BODY_LENGTH,
	h1_body_feed,
	h1_body_is_done from "@std/internal/http_h1_body.ms",
	h1_write_chunk,
	h1_write_header_line,
	h1_write_header_number,
	h1_write_header_str,
	h1_write_status_line from "@std/internal/http_h1_resp.ms",
	HeaderStore,
	header_ascii_lower,
	header_ascii_upper,
	header_store_contains,
	header_store_new from "@std/internal/http_headers.ms",
	CONN_UNREAD_LEN,
	MS_STATUS_OK,
	SLOT_DECODED,
	SLOT_DEC_LINE,
	SLOT_OUT_BUF,
	ServeEx,
	append_cached_date,
	body_allowed,
	load_dec,
	status_to_error,
	swap_dec,
	swap_staged,
	write_out from "@std/internal/http_serve_types.ms",
	http_detect_content_type from "@std/internal/http_wire.ms",
)

export fn cmp_canonical(hold bv Bytes, aoff, alen, boff, blen UInt) Int {
	n := alen.min(blen)
	var a_up = true
	var b_up = true
	var k UInt = 0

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

	if alen < blen { return -1 }
	if alen > blen { return 1 }

	return 0
}

export fn write_sorted_h1_headers(var out BytesBuilder, hold hdrs HeaderStore) Void {
	gcount := hdrs.groups.length() / 4
	if gcount == 0 { return }

	bv := hdrs.blob.view(0, hdrs.blob.length())
	var order List[UInt] = []
	var g UInt = 0

	while g < gcount {
		order.append(g)
		g += 1
	}

	var i UInt = 1

	while i < gcount {
		cur := order[i]
		aoff := hdrs.groups[cur * 4]
		alen := hdrs.groups[(cur * 4) + 1]
		var j = i

		while j > 0 {
			other := order[j - 1]
			boff := hdrs.groups[other * 4]
			blen := hdrs.groups[(other * 4) + 1]
			if cmp_canonical(bv, aoff, alen, boff, blen) >= 0 { break }

			order[j] = other
			j -= 1
		}

		order[j] = cur
		i += 1
	}

	var k UInt = 0

	while k < gcount {
		og := order[k]
		base := og * 4
		noff := hdrs.groups[base]
		nlen := hdrs.groups[base + 1]
		vf := hdrs.groups[base + 2]
		vc := hdrs.groups[base + 3]
		var v UInt = 0

		while v < vc {
			vi := (vf + v) * 2
			voff := hdrs.vals[vi]
			vlen := hdrs.vals[vi + 1]
			h1_write_header_line(
				out, bv.view(noff, noff + nlen), bv.view(voff, voff + vlen)
			)
			v += 1
		}

		k += 1
	}
}

export fn send_100_continue(box_ptr Ptr[ServeEx]) Void! {
	var box = box_ptr.read()
	if (box.expect_continue == 0 or box.continue_sent != 0 or box.response_started != 0) {
		return ok()
	}

	box.continue_sent = 1

	rc := box.rt_conn

	if rc != null {
		msg := "HTTP/1.1 100 Continue\r\n\r\n".view_bytes()
		st := ms_serve_rt_conn_write_ptr(
			rc, bytes_ptr(msg), msg.length(), box.deadline_ns
		).to_int()
		if st != MS_STATUS_OK { return error(status_to_error(st)) }
	}
}

export fn feed_h1_input(box_ptr Ptr[ServeEx]) Bool {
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
		return false
	}

	max_body := box.max_body.to_uint64()

	if max_body != null and (box.body_read + avail) > max_body {
		box.body_oversized = 1
		return false
	}

	return true
}

export fn pop_decoded(box_ptr Ptr[ServeEx], has_max Bool, max UInt) Bytes {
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
	return out
}

// Whether decoded body bytes are waiting to be read.
fn has_decoded(hold box ServeEx, slots Ptr[Void]) Bool {
	var decoded = BytesBuilder()
	msstd_serve_slot_swap_bb(slots, SLOT_DECODED, decoded)

	waiting := box.decoded_pos < decoded.length()
	msstd_serve_slot_swap_bb(slots, SLOT_DECODED, decoded)
	return waiting
}

fn body_is_finished(hold box ServeEx, slots Ptr[Void]) Bool {
	var dec = load_dec(box, slots)
	done := h1_body_is_done(dec)
	msstd_serve_slot_swap_bb(slots, SLOT_DEC_LINE, dec.line)
	return done
}

// What a look at the request body found: bytes to hand out, the end of the body, or
// nothing yet.
type H1Poll {
	kind Int
	data Bytes
}

fn poll_h1_body(box_ptr Ptr[ServeEx], slots Ptr[Void], has_max Bool, max UInt) H1Poll {
	box := box_ptr.read()
	if has_decoded(box, slots) {
		return H1Poll(kind: 1, data: pop_decoded(box_ptr, has_max, max))
	}

	return H1Poll(kind: if body_is_finished(box, slots) { 2 } else { 0 }, data: Bytes())
}

fn feed_error(box_ptr Ptr[ServeEx]) Error {
	if box_ptr.read().body_oversized != 0 {
		return Error("request body too large", kind: "EOVERFLOW")
	}
	return Error("malformed request body", kind: "EINVAL")
}

// Reads more of the request from the connection. Returns false when the body ended
// with the connection.
fn fill_h1_body(box_ptr Ptr[ServeEx], slots Ptr[Void]) Bool! {
	box := box_ptr.read()
	rc := box.rt_conn
	if rc == null { return ok(false) }

	st := ms_serve_rt_conn_fill(rc, box.deadline_ns).to_int()
	if st == MS_STATUS_OK { return ok(true) }
	if st != 16 { return error(status_to_error(st)) }

	sized := box.dec_mode == H1_BODY_LENGTH or box.dec_mode == H1_BODY_CHUNKED
	if sized and not body_is_finished(box, slots) {
		return error(Error("unexpected EOF", kind: "EINVAL"))
	}

	return ok(false)
}

// The bytes a poll found, or null when the body ended.
fn poll_bytes(p H1Poll) Bytes? {
	if p.kind == 1 { return p.data.clone() }
	return null
}

export fn read_h1_body(box_ptr Ptr[ServeEx], has_max Bool, max UInt) Bytes?! {
	send_100_continue(box_ptr)?

	while true {
		slots := box_ptr.read().slots
		if slots == null { return ok(null) }

		before := poll_h1_body(box_ptr, slots, has_max, max)
		if before.kind != 0 { return ok(poll_bytes(before)) }
		if not feed_h1_input(box_ptr) { return error(feed_error(box_ptr)) }

		after := poll_h1_body(box_ptr, slots, has_max, max)
		if after.kind != 0 { return ok(poll_bytes(after)) }
		if not fill_h1_body(box_ptr, slots)? { return ok(null) }
	}
}

// Writes the headers that tell how long the body is and what it holds.
fn put_h1_content_headers(
	var out BytesBuilder, hold staged HeaderStore, hold first Bytes, length UInt?
) Void {
	if length != null and not header_store_contains(staged, "Content-Length") {
		h1_write_header_number(out, "Content-Length", length)
	}
	if not first.is_empty() and not header_store_contains(staged, "Content-Type") {
		h1_write_header_str(out, "Content-Type", http_detect_content_type(first))
	}
}

// Writes the headers after the date, up to the empty line ending the head. Returns
// whether the body is chunked.
fn put_h1_head(
	var out BytesBuilder, box ServeEx, hold staged HeaderStore, hold first Bytes,
	length UInt?
) Bool {
	allowed := body_allowed(box.status)
	chunked := allowed and length == null and box.is_head == 0
	if allowed { put_h1_content_headers(out, staged, first, length) }
	if box.keep_alive == 0 { h1_write_header_str(out, "Connection", "close") }
	if chunked { h1_write_header_str(out, "Transfer-Encoding", "chunked") }
	if not staged.groups.is_empty() { write_sorted_h1_headers(out, staged) }
	out.append_bytes("\r\n".view_bytes())
	return chunked
}

export fn flush_h1_first(box_ptr Ptr[ServeEx], hold first Bytes, length UInt?) Void! {
	var box = box_ptr.read()
	slots := box.slots
	if box.response_started != 0 or slots == null { return ok() }

	var out_buf = BytesBuilder()
	msstd_serve_slot_swap_bb(slots, SLOT_OUT_BUF, out_buf)
	out_buf.clear()

	var staged = header_store_new()
	swap_staged(slots, staged)
	h1_write_status_line(out_buf, box.status)
	if not header_store_contains(staged, "Date") {
		append_cached_date(slots, box.dcache_sec, out_buf)
	}

	chunked := put_h1_head(out_buf, box, staged, first, length)
	swap_staged(slots, staged)

	if body_allowed(box.status) and not first.is_empty() and box.is_head == 0 {
		if chunked {
			h1_write_chunk(out_buf, first)
		} else {
			out_buf.append_bytes(first)
		}

		box.resp_written += first.length()
	}

	box.response_started = 1
	box.chunked_out = if chunked { 1 } else { 0 }

	write_err := write_out(box.rt_conn, out_buf, box.deadline_ns)
	msstd_serve_slot_swap_bb(slots, SLOT_OUT_BUF, out_buf)
	if write_err != MS_STATUS_OK { return error(status_to_error(write_err)) }
}

// Writes a plain-text error response; returns whether it was written.
export fn try_write_h1_error(
	ex_ptr Ptr[ServeEx], status Int, reason String, close Bool
) Bool {
	var bx = ex_ptr.read()
	slots := bx.slots
	if slots == null { return false }

	rb := reason.view_bytes()
	var out_buf = BytesBuilder()
	msstd_serve_slot_swap_bb(slots, SLOT_OUT_BUF, out_buf)
	out_buf.clear()
	h1_write_status_line(out_buf, status)
	append_cached_date(slots, bx.dcache_sec, out_buf)
	h1_write_header_number(out_buf, "Content-Length", rb.length() + 1)
	h1_write_header_str(out_buf, "Content-Type", "text/plain; charset=utf-8")
	h1_write_header_str(out_buf, "X-Content-Type-Options", "nosniff")
	if close { h1_write_header_str(out_buf, "Connection", "close") }
	out_buf.append_bytes("\r\n".view_bytes())
	out_buf.append_bytes(rb)
	out_buf.append(10)

	st := write_out(bx.rt_conn, out_buf, -1)
	msstd_serve_slot_swap_bb(slots, SLOT_OUT_BUF, out_buf)
	return st == MS_STATUS_OK
}

// Writes `data` as the next part of the response body.
export fn write_h1_body(box_ptr Ptr[ServeEx], hold data Bytes) Void! {
	var box = box_ptr.read()
	slots := box.slots
	if slots == null { return error(Error("closed", kind: "EBADF")) }
	if box.response_started == 0 { return flush_h1_first(box_ptr, data, null) }
	if data.is_empty() { return ok() }

	var out_buf = BytesBuilder()
	msstd_serve_slot_swap_bb(slots, SLOT_OUT_BUF, out_buf)
	out_buf.clear()

	if box.chunked_out != 0 {
		h1_write_chunk(out_buf, data)
	} else {
		out_buf.append_bytes(data)
	}

	box.resp_written += data.length()

	write_err := write_out(box.rt_conn, out_buf, box.deadline_ns)
	msstd_serve_slot_swap_bb(slots, SLOT_OUT_BUF, out_buf)
	if write_err != MS_STATUS_OK { return error(status_to_error(write_err)) }
}
