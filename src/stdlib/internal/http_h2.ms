// ms: allow_effect ffi
// HTTP/2 server session over nghttp2: lifecycle, receive and send pumps, response heads
// and bodies.

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	CMemory,
	ConstPtr,
	Ptr,
	bytes_ptr,
	c_fn,
	c_memory,
	c_size,
	pointer_to from "@std/c.ms",

	ascii_lower from "@std/internal/ascii.ms",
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
	HeaderStore from "@std/internal/http_headers.ms",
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
	void submit_settings(ng_val)
	return st
}

fn submit_settings(ng Ptr[Void]) Void! {
	var settings = c_memory[NgSettingsEntry](2)?
	settings.set(0, NgSettingsEntry(settings_id: 3, value: 100))
	settings.set(1, NgSettingsEntry(settings_id: 4, value: 65535))
	void nghttp2_submit_settings(ng, 0, settings.pointer(), to_csize(2))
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

export fn h2_recv(st Ptr[NgH2State], hold data &Bytes) Int {
	ng := st.read().ng
	if ng == null or data.length() <= 0 { return 0 }

	return nghttp2_session_mem_recv2(ng, bytes_ptr(data), to_csize(data.length()))
}

export fn h2_send_next(st Ptr[NgH2State]) H2SendChunk {
	ng := st.read().ng
	if ng == null { return H2SendChunk(ptr: null, len: 0, ok: false) }

	var dp ConstPtr[UInt8]? = null
	got := nghttp2_session_mem_send2(ng, pointer_to(dp))
	n := got.to_uint64()
	if n == null { return H2SendChunk(ptr: null, len: 0, ok: false) }

	return H2SendChunk(ptr: dp, len: n, ok: true)
}

export fn h2_want_write(st Ptr[NgH2State]) Bool {
	ng := st.read().ng
	if ng == null { return false }

	return nghttp2_session_want_write(ng) != 0
}

export fn h2_consume(st Ptr[NgH2State], stream_id Int, n UInt) Void {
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

fn lower_bytes_copy(hold src &Bytes, off, len UInt) Bytes {
	if len == 0 { return Bytes([0]) }

	var out = BytesBuilder()
	out.reserve(len)

	var i UInt = 0

	while i < len {
		out.append(to_u8(ascii_lower(src[off + i].to_int())))
		i += 1
	}

	return out.build()
}

// What the response head carries beyond the header store.
export type H2Head {
	status Int
	content_type, date String
	has_content_len Bool
	content_len UInt
	nosniff, has_body Bool
}

// Response fields in wire order as parallel name and value byte lists.
type H2Fields {
	names, values List[Bytes]
}

fn add_field(var fields &H2Fields, name &String, value Bytes) Void {
	fields.names.append(name.to_bytes())
	fields.values.append(value)
}

fn add_group(
	var fields &H2Fields, hold hdrs &HeaderStore, hold bv &Bytes, g UInt
) Void {
	gb := g * 4
	lname := lower_bytes_copy(bv, hdrs.groups[gb], hdrs.groups[gb + 1])
	vfirst := hdrs.groups[gb + 2]
	var v UInt = 0

	while v < hdrs.groups[gb + 3] {
		vi := (vfirst + v) * 2
		vo := hdrs.vals[vi]
		vl := hdrs.vals[vi + 1]
		vbytes := if vl > 0 {
			bv.view(vo, vo + vl).clone()
		} else {
			Bytes()
		}
		fields.names.append(lname.clone())
		fields.values.append(vbytes)
		v += 1
	}
}

fn head_fields(hold hdrs &HeaderStore, head &H2Head) H2Fields {
	var fields = H2Fields(names: [], values: [])
	add_field(fields, ":status", f"{head.status}".to_bytes())
	if not head.content_type.is_empty() {
		add_field(fields, "content-type", head.content_type.to_bytes())
	}

	bv := hdrs.blob.view(0, hdrs.blob.length())
	var g UInt = 0

	while g < hdrs.groups.length() / 4 {
		add_group(fields, hdrs, bv, g)
		g += 1
	}

	if head.has_content_len {
		add_field(fields, "content-length", f"{head.content_len}".to_bytes())
	}
	if not head.date.is_empty() { add_field(fields, "date", head.date.to_bytes()) }
	if head.nosniff {
		add_field(fields, "x-content-type-options", "nosniff".to_bytes())
	}
	return fields
}

// Points each nghttp2 name and value at the field bytes; empty ones point at `dummy`.
fn fill_nva(var nva &CMemory[NgNv], hold fields &H2Fields, dummy ConstPtr[UInt8]) Void {
	var j UInt = 0

	while j < fields.names.length() {
		nlen := fields.names[j].length()
		vlen := fields.values[j].length()
		nptr := if nlen > 0 { fields.names[j].data() } else { dummy }
		vptr := if vlen > 0 { fields.values[j].data() } else { dummy }
		nva.set(
			j,
			NgNv(
				name: nptr, value: vptr, namelen: to_csize(nlen),
				valuelen: to_csize(vlen), flags: 0
			),
		)
		j += 1
	}
}

fn new_out(st Ptr[NgH2State], stream_id Int32) Ptr[NgH2Out]? {
	raw := calloc(to_csize(1), to_csize(c_size[NgH2Out]()))
	if raw == null { return null }

	var s = st.read()
	np Ptr[NgH2Out] := raw
	np.write(NgH2Out(
		stream_id: stream_id, eof: 0, chunks_head: null, chunks_tail: null, next: s.outs
	))
	s.outs = np
	return np
}

export fn h2_submit_head(
	st Ptr[NgH2State], stream_id Int, hold hdrs &HeaderStore, head &H2Head
) Bool {
	return submit_head(st, stream_id, hdrs, head).get_or(false)
}

fn submit_head(
	st Ptr[NgH2State], stream_id Int, hold hdrs &HeaderStore, head &H2Head
) Bool! {
	ng := st.read().ng
	if ng == null { return ok(false) }

	var fields = head_fields(hdrs, head)
	nv_count := fields.names.length()
	var nva = c_memory[NgNv](nv_count)?
	var dummy = BytesBuilder()
	dummy.append(0)
	fill_nva(nva, fields, dummy.view(0, 1).data())

	var out_ptr Ptr[NgH2Out]? = null

	if head.has_body {
		out_ptr = new_out(st, to_i32(stream_id))
		if out_ptr == null { return ok(false) }
	}

	rc := ms_serve_h2_submit_response(
		ng, to_i32(stream_id), nva.pointer().as_const(), to_csize(nv_count), out_ptr,
		c_fn(cb_read_body)
	)
	fields.names.clear()
	fields.values.clear()
	dummy.clear()

	if rc != 0 {
		if out_ptr != null { remove_out(st, to_i32(stream_id)) }
		return ok(false)
	}

	return ok(true)
}

export fn h2_write_data(st Ptr[NgH2State], stream_id Int, hold data &Bytes) Bool {
	node := find_out(st, to_i32(stream_id))
	if node == null { return false }

	len UInt := data.length()
	var out = node.read()
	var off UInt = 0

	while off < len {
		rem := len - off
		take UInt := if rem > H2_CHUNK_MAX { H2_CHUNK_MAX } else { rem }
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
