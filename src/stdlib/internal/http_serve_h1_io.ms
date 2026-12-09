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
	H1_BODY_LENGTH, h1_body_feed, h1_body_is_done from "@std/internal/http_h1_body.ms",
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
	SLOT_STAGED_BLOB,
	SLOT_STAGED_GROUPS,
	SLOT_STAGED_VALS,
	ServeEx,
	append_cached_date,
	body_allowed,
	load_dec,
	status_to_error,
	swap_dec,
	swap_hdrs from "@std/internal/http_serve_types.ms",
	http_detect_content_type from "@std/internal/http_wire.ms",
)

export fn cmp_canonical(hold bv Bytes, aoff, alen, boff, blen Int) Int {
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

export fn write_sorted_h1_headers(var out BytesBuilder, hold hdrs HeaderStore) Void {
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

	if box.max_body >= 0 and (box.body_read + avail) > box.max_body {
		box.body_oversized = 1
		return false
	}

	return true
}

export fn pop_decoded(box_ptr Ptr[ServeEx], has_max Bool, max Int) Bytes {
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

export fn read_h1_body(box_ptr Ptr[ServeEx], has_max Bool, max Int) Bytes?! {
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

export fn flush_h1_first(
	box_ptr Ptr[ServeEx], hold first Bytes, first_len, length Int
) Void! {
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
			rc, bytes_ptr(out_buf.view(0, out_buf.length())), out_buf.length(),
			box.deadline_ns
		).to_int()
	}
	msstd_serve_slot_swap_bb(slots, SLOT_OUT_BUF, out_buf)
	if write_err != MS_STATUS_OK { return error(status_to_error(write_err)) }
}

export fn try_write_h1_error(
	rt_conn, slots Ptr[Void], var dcache_sec Int64, status Int, reason String,
	close Bool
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
		rt_conn, bytes_ptr(out_buf.view(0, out_buf.length())), out_buf.length(), -1
	).to_int()
	msstd_serve_slot_swap_bb(slots, SLOT_OUT_BUF, out_buf)
	return st == MS_STATUS_OK
}

export fn write_h1_error(
	rt_conn, slots Ptr[Void], var dcache_sec Int64, status Int, reason String,
	close Bool
) Void {
	void try_write_h1_error(rt_conn, slots, dcache_sec, status, reason, close)
}
