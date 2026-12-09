// ms: allow_effect ffi
// HTTP/2 server session over nghttp2: lifecycle, receive and send pumps, response heads
// and bodies.

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	ConstPtr, Ptr, bytes_ptr, c_fn, c_memory, c_size, pointer_to from "@std/c.ms",

	to_csize, to_u8 from "@std/internal/c_int.ms",
	build_callbacks,
	build_options,
	cb_read_body from "@std/internal/http_h2_callbacks.ms",
	H2EventNode,
	H2SendChunk,
	H2_CHUNK_MAX,
	NgH2Out,
	NgH2State,
	NgNv,
	NgSettingsEntry,
	calloc,
	free,
	ms_serve_h2_submit_response,
	nghttp2_option_del,
	nghttp2_session_callbacks_del,
	nghttp2_session_consume,
	nghttp2_session_del,
	nghttp2_session_get_remote_window_size,
	nghttp2_session_get_stream_remote_window_size,
	nghttp2_session_mem_recv2,
	nghttp2_session_mem_send2,
	nghttp2_session_resume_data,
	nghttp2_session_server_new2,
	nghttp2_session_want_write,
	nghttp2_submit_goaway,
	nghttp2_submit_rst_stream,
	nghttp2_submit_settings,
	to_i32,
	to_u32 from "@std/internal/http_h2_ffi.ms",
	copy_bytes_slice_to_c,
	find_out,
	free_out_node,
	free_staged_fields,
	h2_chunk_set_next,
	h2_chunk_wrap,
	h2_free_event_list,
	h2_free_u8,
	remove_out from "@std/internal/http_h2_nodes.ms",
	HeaderStore, header_ascii_lower from "@std/internal/http_headers.ms",
)

export fn h2_session_new(max_header_bytes Int) Ptr[NgH2State]? {
	raw := calloc(to_csize(1), to_csize(c_size[NgH2State]()))
	if raw == null { return null }

	st Ptr[NgH2State] := raw
	st.write(NgH2State(
		ng: null, max_header_bytes: max_header_bytes, hdr_stream: 0, hdr_bytes: 0,
		hdr_oversized: 0, peer_gone: 0, hdr_head: null, hdr_tail: null, ev_head: null,
		ev_tail: null, outs: null
	))

	cbs := build_callbacks()

	if cbs == null {
		free(st)
		return null
	}

	opt := build_options()

	if opt == null {
		nghttp2_session_callbacks_del(cbs)
		free(st)
		return null
	}

	var ng Ptr[Void]? = null
	rc := nghttp2_session_server_new2(pointer_to(ng), cbs, st, opt)
	nghttp2_session_callbacks_del(cbs)
	nghttp2_option_del(opt)

	if rc != 0 {
		free(st)
		return null
	}

	ng_val := ng

	if ng_val == null {
		free(st)
		return null
	}

	var s = st.read()
	s.ng = ng_val

	settings_res := c_memory[NgSettingsEntry](2)

	if settings_res.is_ok() {
		var settings = settings_res.get()
		settings.set(0, NgSettingsEntry(settings_id: 3, value: 100))
		settings.set(1, NgSettingsEntry(settings_id: 4, value: 65535))
		void nghttp2_submit_settings(ng_val, 0, settings.pointer(), to_csize(2))
	}

	return st
}

export fn h2_session_free(raw Ptr[NgH2State]?) Void {
	if raw == null { return }

	st Ptr[NgH2State] := raw
	free_staged_fields(st)

	s := st.read()
	ng := s.ng
	if ng != null { nghttp2_session_del(ng) }
	h2_free_event_list(s.ev_head)

	var cur = s.outs

	while cur != null {
		c := cur
		if c == null { break }

		next := c.read().next
		free_out_node(c)
		cur = next
	}

	free(st)
}

export fn h2_drop_cb(raw Ptr[Void]) Void {
	st Ptr[NgH2State] := raw
	h2_session_free(st)
}

export fn h2_ng_ptr(st Ptr[NgH2State]) Ptr[Void]? {
	return st.read().ng
}

export fn h2_recv(st Ptr[NgH2State], hold data Bytes) Int {
	ng := st.read().ng
	if ng == null or data.length() <= 0 { return 0 }

	return nghttp2_session_mem_recv2(ng, bytes_ptr(data), to_csize(data.length()))
}

export fn h2_send_next(st Ptr[NgH2State]) H2SendChunk {
	ng := st.read().ng
	if ng == null { return H2SendChunk(ptr: null, len: -1, ok: false) }

	var dp ConstPtr[UInt8]? = null
	got := nghttp2_session_mem_send2(ng, pointer_to(dp))
	if got < 0 { return H2SendChunk(ptr: null, len: got, ok: false) }

	return H2SendChunk(ptr: dp, len: got, ok: true)
}

export fn h2_want_write(st Ptr[NgH2State]) Bool {
	ng := st.read().ng
	if ng == null { return false }

	return nghttp2_session_want_write(ng) != 0
}

export fn h2_consume(st Ptr[NgH2State], stream_id, n Int) Void {
	ng := st.read().ng
	if ng != null and n > 0 {
		void nghttp2_session_consume(ng, to_i32(stream_id), to_csize(n))
	}
}

export fn h2_window_available(st Ptr[NgH2State], stream_id Int) Int {
	ng := st.read().ng
	if ng == null { return 0 }

	sw := nghttp2_session_get_stream_remote_window_size(ng, to_i32(stream_id)).to_int()
	cw := nghttp2_session_get_remote_window_size(ng).to_int()
	return if sw < cw { sw } else { cw }
}

fn lower_bytes_copy(hold src Bytes, off, len Int) Bytes {
	if len <= 0 { return Bytes([0]) }

	var out = BytesBuilder()
	out.reserve(len)

	var i = 0

	while i < len {
		out.append(to_u8(header_ascii_lower(src[off + i].to_int())))
		i += 1
	}

	return out.build()
}

export fn h2_submit_head(
	st Ptr[NgH2State], stream_id, status Int, hold hdrs HeaderStore, has_hdrs Bool,
	content_type, date_val String, has_content_len Bool, content_len Int, nosniff,
	has_body Bool
) Bool {
	var s = st.read()
	ng := s.ng
	if ng == null { return false }

	var val_keep List[Bytes] = []
	var name_keep List[Bytes] = []
	name_keep.append(":status".to_bytes())
	val_keep.append(f"{status}".to_bytes())

	if not content_type.is_empty() {
		name_keep.append("content-type".to_bytes())
		val_keep.append(content_type.to_bytes())
	}

	if has_hdrs {
		gc := hdrs.groups.length() / 4
		bv := hdrs.blob.view(0, hdrs.blob.length())
		var g = 0

		while g < gc {
			gb := g * 4
			noff := hdrs.groups[gb]
			nlen := hdrs.groups[gb + 1]
			vfirst := hdrs.groups[gb + 2]
			vcount := hdrs.groups[gb + 3]
			lname := lower_bytes_copy(bv, noff, nlen)
			var v = 0

			while v < vcount {
				vi := (vfirst + v) * 2
				vo := hdrs.vals[vi]
				vl := hdrs.vals[vi + 1]
				vbytes := if vl > 0 {
					bv.view(vo, vo + vl).clone()
				} else {
					Bytes()
				}
				name_keep.append(lname.clone())
				val_keep.append(vbytes)
				v += 1
			}

			g += 1
		}
	}

	if has_content_len {
		name_keep.append("content-length".to_bytes())
		val_keep.append(f"{content_len}".to_bytes())
	}

	if not date_val.is_empty() {
		name_keep.append("date".to_bytes())
		val_keep.append(date_val.to_bytes())
	}

	if nosniff {
		name_keep.append("x-content-type-options".to_bytes())
		val_keep.append("nosniff".to_bytes())
	}

	nv_count := name_keep.length()
	nva_res := c_memory[NgNv](nv_count)
	if nva_res.is_error() { return false }

	var dummy = BytesBuilder()
	dummy.append(0)

	dummy_ptr := dummy.view(0, 1).data()
	var nva = nva_res.get()
	var j = 0

	while j < nv_count {
		nlen := name_keep[j].length()
		vlen := val_keep[j].length()
		nptr := if nlen > 0 { name_keep[j].data() } else { dummy_ptr }
		vptr := if vlen > 0 { val_keep[j].data() } else { dummy_ptr }
		nva.set(
			j,
			NgNv(
				name: nptr, value: vptr, namelen: to_csize(nlen),
				valuelen: to_csize(vlen), flags: 0
			),
		)
		j += 1
	}

	var out_ptr Ptr[NgH2Out]? = null

	if has_body {
		raw := calloc(to_csize(1), to_csize(c_size[NgH2Out]()))
		if raw == null { return false }

		np Ptr[NgH2Out] := raw
		np.write(NgH2Out(
			stream_id: to_i32(stream_id), eof: 0, chunks_head: null, chunks_tail: null,
			next: s.outs
		))
		s.outs = np
		out_ptr = np
	}

	rc := ms_serve_h2_submit_response(
		ng, to_i32(stream_id), nva.pointer().as_const(), to_csize(nv_count), out_ptr,
		c_fn(cb_read_body)
	)
	name_keep.clear()
	val_keep.clear()
	dummy.clear()

	if rc != 0 {
		if out_ptr != null { remove_out(st, to_i32(stream_id)) }
		return false
	}

	return true
}

export fn h2_write_data(st Ptr[NgH2State], stream_id Int, hold data Bytes) Bool {
	node := find_out(st, to_i32(stream_id))
	if node == null { return false }

	len := data.length()
	var out = node.read()
	var off = 0

	while off < len {
		rem := len - off
		take := if rem > H2_CHUNK_MAX { H2_CHUNK_MAX } else { rem }
		dp := copy_bytes_slice_to_c(data, off, take)
		if dp == null { return false }

		cp := h2_chunk_wrap(dp, take)

		if cp == null {
			h2_free_u8(dp)
			return false
		}

		tail := out.chunks_tail

		if tail != null {
			h2_chunk_set_next(tail, cp)
		} else {
			out.chunks_head = cp
		}

		out.chunks_tail = cp
		off += take
	}

	ng := st.read().ng
	if ng != null {
		void nghttp2_session_resume_data(ng, to_i32(stream_id))
	}
	return true
}

export fn h2_finish_out(st Ptr[NgH2State], stream_id Int) Void {
	node := find_out(st, to_i32(stream_id))

	if node != null {
		var out = node.read()
		out.eof = 1

		ng := st.read().ng
		if ng != null {
			void nghttp2_session_resume_data(ng, to_i32(stream_id))
		}
	}
}

export fn h2_submit_rst(st Ptr[NgH2State], stream_id, err_code Int) Void {
	ng := st.read().ng
	if ng != null {
		void nghttp2_submit_rst_stream(ng, 0, to_i32(stream_id), to_u32(err_code))
	}
}

export fn h2_submit_goaway(st Ptr[NgH2State], last_stream_id, err_code Int) Void {
	ng := st.read().ng
	if ng != null {
		void nghttp2_submit_goaway(
			ng, 0, to_i32(last_stream_id), to_u32(err_code), null, to_csize(0)
		)
	}
}

export fn h2_ev_take_all(st Ptr[NgH2State]) Ptr[H2EventNode]? {
	var s = st.read()
	head := s.ev_head
	if head == null { return null }

	s.ev_head = null
	s.ev_tail = null
	return head
}
