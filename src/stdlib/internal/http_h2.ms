// ms: allow_effect ffi

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	CFn,
	CInt,
	CSize,
	ConstPtr,
	Ptr,
	bytes_ptr,
	c_fn,
	c_memory,
	c_size,
	const_pointer_to,
	pointer_to from "@std/c.ms",

	msrt_bytes_from_ptr from "@std/internal/c_bytes.ms",
	ms_serve_h2_set_on_header from "@std/internal/http.ms",
	HeaderStore, header_ascii_lower from "@std/internal/http_headers.ms",
)

export H2_EV_HEAD := 1
export H2_EV_DATA := 2
export H2_EV_END_STREAM := 3
export H2_EV_RST_STREAM := 4
export H2_EV_GOAWAY := 5
export H2_EV_WINDOW := 6
export H2_NO_ERROR := 0
export H2_PROTOCOL_ERROR := 1
export H2_INTERNAL_ERROR := 2
export H2_CANCEL := 8
export H2_ENHANCE_YOUR_CALM := 11
H2_FRAME_DATA := 0
H2_FRAME_HEADERS := 1
H2_FRAME_RST_STREAM := 3
H2_FRAME_GOAWAY := 7
H2_FRAME_WINDOW_UPDATE := 8
H2_HCAT_REQUEST := 0
H2_ERR_DEFERRED := -508
H2_DATA_EOF := 1
H2_CHUNK_MAX := 16384

export extern type NgNv {
	name, value ConstPtr[UInt8]?
	namelen, valuelen CSize
	flags UInt8
}

extern type NgFrameHd {
	length CSize
	stream_id Int32
	frame_type, flags, reserved UInt8
}

extern type NgPrioritySpec {
	stream_id, weight Int32
	exclusive UInt8
}

extern type NgHeaders {
	hd NgFrameHd
	padlen CSize
	pri_spec NgPrioritySpec
	nva Ptr[NgNv]?
	nvlen CSize
	cat CInt
}

extern type NgRstStream {
	hd NgFrameHd
	error_code UInt32
}

extern type NgGoaway {
	hd NgFrameHd
	last_stream_id Int32
	error_code UInt32
	opaque_data Ptr[UInt8]?
	opaque_data_len CSize
	reserved UInt8
}

extern type NgSettingsEntry {
	settings_id Int32
	value UInt32
}

export extern type H2NvNode {
	name, value Ptr[UInt8]?
	namelen, valuelen Int64
	next Ptr[H2NvNode]?
}

export extern type H2ChunkNode {
	data Ptr[UInt8]?
	len Int64
	next Ptr[H2ChunkNode]?
}

export extern type H2EventNode {
	kind, stream_id Int32
	end_stream, oversized UInt8
	error_code UInt32
	data Ptr[UInt8]?
	data_len Int64
	fields Ptr[H2NvNode]?
	next Ptr[H2EventNode]?
}

export extern type NgH2Out {
	stream_id Int32
	eof UInt8
	chunks_head, chunks_tail Ptr[H2ChunkNode]?
	next Ptr[NgH2Out]?
}

export extern type NgH2State {
	ng Ptr[Void]?
	max_header_bytes Int64
	hdr_stream Int32
	hdr_bytes Int64
	hdr_oversized, peer_gone UInt8
	hdr_head, hdr_tail Ptr[H2NvNode]?
	ev_head, ev_tail Ptr[H2EventNode]?
	outs Ptr[NgH2Out]?
}

export type H2SendChunk {
	len UInt
	ok Bool
	ptr ConstPtr[UInt8]?
}

extern fn calloc(count, size CSize) Ptr[Void]?

extern fn malloc(size CSize) Ptr[Void]?

extern fn free(ptr Ptr[Void]?) Void

extern fn memcpy(dst Ptr[Void], src ConstPtr[Void], size CSize) Ptr[Void]?

extern fn nghttp2_session_callbacks_new(cbs Ptr[Ptr[Void]?]) CInt

extern fn nghttp2_session_callbacks_del(cbs Ptr[Void]) Void

extern fn nghttp2_session_callbacks_set_on_begin_headers_callback(
	cbs Ptr[Void],
	cb CFn[fn(Ptr[Void], Ptr[NgHeaders], Ptr[Void]) CInt],
) Void

extern fn nghttp2_session_callbacks_set_on_data_chunk_recv_callback(
	cbs Ptr[Void],
	cb CFn[fn(Ptr[Void], UInt8, Int32, ConstPtr[UInt8], CSize, Ptr[Void]) CInt],
) Void

extern fn nghttp2_session_callbacks_set_on_frame_recv_callback(
	cbs Ptr[Void],
	cb CFn[fn(Ptr[Void], Ptr[Void], Ptr[Void]) CInt],
) Void

extern fn nghttp2_session_callbacks_set_on_stream_close_callback(
	cbs Ptr[Void],
	cb CFn[fn(Ptr[Void], Int32, UInt32, Ptr[Void]) CInt],
) Void

extern fn nghttp2_option_new(opt Ptr[Ptr[Void]?]) CInt

extern fn nghttp2_option_del(opt Ptr[Void]) Void

extern fn nghttp2_option_set_no_auto_window_update(opt Ptr[Void], val CInt) Void

extern fn nghttp2_session_server_new2(
	sess Ptr[Ptr[Void]?],
	cbs,
	user,
	opt Ptr[Void],
) CInt

extern fn nghttp2_session_del(sess Ptr[Void]) Void

extern fn nghttp2_session_mem_recv2(
	sess Ptr[Void],
	in ConstPtr[UInt8]?,
	inlen CSize,
) Int64

extern fn nghttp2_session_mem_send2(sess Ptr[Void], out Ptr[ConstPtr[UInt8]?]) Int64

extern fn nghttp2_session_want_read(sess Ptr[Void]) CInt

extern fn nghttp2_session_want_write(sess Ptr[Void]) CInt

extern fn nghttp2_session_consume(sess Ptr[Void], stream_id Int32, size CSize) CInt

extern fn nghttp2_session_get_stream_remote_window_size(
	sess Ptr[Void],
	stream_id Int32,
) Int32

extern fn nghttp2_session_get_remote_window_size(sess Ptr[Void]) Int32

extern fn nghttp2_session_resume_data(sess Ptr[Void], stream_id Int32) CInt

extern fn nghttp2_submit_settings(
	sess Ptr[Void],
	flags UInt8,
	iv Ptr[NgSettingsEntry],
	niv CSize,
) CInt

extern fn nghttp2_submit_rst_stream(
	sess Ptr[Void],
	flags UInt8,
	stream_id Int32,
	err UInt32,
) CInt

extern fn nghttp2_submit_goaway(
	sess Ptr[Void],
	flags UInt8,
	last_stream_id Int32,
	err UInt32,
	opaque ConstPtr[UInt8]?,
	opaque_len CSize,
) CInt

extern fn ms_serve_h2_submit_response(
	ng_session Ptr[Void],
	stream_id Int32,
	nva ConstPtr[NgNv],
	nvlen CSize,
	source_ptr Ptr[NgH2Out]?,
	read_fn CFn[
		fn(Ptr[Void], Int32, Ptr[UInt8], CSize, Ptr[UInt32], Ptr[Void]) Int64
	],
) Int32

fn csize(v Int) CSize {
	p := if v > 0 { v } else { 0 }
	return p.to_uint64() or 0
}

fn to_u32(v Int) UInt32 {
	return v.to_uint32() or 0
}

fn to_i32(v Int) Int32 {
	return v.to_int32() or 0
}

fn to_u8(v Int) UInt8 {
	return v.to_uint8() or 0
}

fn store_state(dst Ptr[NgH2State], value NgH2State) Void {
	void memcpy(dst, const_pointer_to(value), csize(c_size[NgH2State]()))
}

fn store_out(dst Ptr[NgH2Out], value NgH2Out) Void {
	void memcpy(dst, const_pointer_to(value), csize(c_size[NgH2Out]()))
}

fn store_nv(dst Ptr[H2NvNode], value H2NvNode) Void {
	void memcpy(dst, const_pointer_to(value), csize(c_size[H2NvNode]()))
}

fn store_ev(dst Ptr[H2EventNode], value H2EventNode) Void {
	void memcpy(dst, const_pointer_to(value), csize(c_size[H2EventNode]()))
}

fn store_chunk(dst Ptr[H2ChunkNode], value H2ChunkNode) Void {
	void memcpy(dst, const_pointer_to(value), csize(c_size[H2ChunkNode]()))
}

fn store_u32(dst Ptr[UInt32], value UInt32) Void {
	void memcpy(dst, const_pointer_to(value), csize(4))
}

export fn h2_free_u8(ptr Ptr[UInt8]?) Void {
	if ptr != null { free(ptr) }
}

export fn h2_chunk_wrap(data Ptr[UInt8]?, len Int) Ptr[H2ChunkNode]? {
	raw := calloc(csize(1), csize(c_size[H2ChunkNode]()))
	if raw == null { return null }

	np Ptr[H2ChunkNode] := raw
	store_chunk(np, H2ChunkNode(data: data, len: len, next: null))
	return np
}

export fn h2_chunk_set_next(node Ptr[H2ChunkNode], next Ptr[H2ChunkNode]?) Void {
	var c = node.read()
	c.next = next
	store_chunk(node, c)
}

export fn h2_chunk_free(node Ptr[H2ChunkNode]?) Void {
	if node == null { return }

	c := node.read()
	h2_free_u8(c.data)
	free(node)
}

export fn h2_chunk_free_all(head Ptr[H2ChunkNode]?) Void {
	var cur = head

	while cur != null {
		c := cur
		if c == null { break }

		next := c.read().next
		h2_chunk_free(c)
		cur = next
	}
}

fn copy_c_bytes(src ConstPtr[UInt8], n Int) Ptr[UInt8]? {
	alloc_sz := if n > 0 { n } else { 1 }
	raw := malloc(csize(alloc_sz))
	if raw == null { return null }

	if n > 0 { void memcpy(raw, src, csize(n)) }

	dst Ptr[UInt8] := raw
	return dst
}

fn copy_bytes_slice_to_c(hold b Bytes, off UInt, n UInt) Ptr[UInt8]? {
	alloc_sz := if n > 0 { n } else { 1 }
	raw := malloc(csize(alloc_sz))
	if raw == null { return null }

	if n > 0 { void memcpy(raw, bytes_ptr(b.view(off, off + n)), csize(n)) }

	dst Ptr[UInt8] := raw
	return dst
}

export fn h2_free_fields_list(fields Ptr[H2NvNode]?) Void {
	var cur = fields

	while cur != null {
		p := cur
		if p == null { break }

		n := p.read()
		h2_free_u8(n.name)
		h2_free_u8(n.value)
		free(p)
		cur = n.next
	}
}

fn free_staged_fields(st Ptr[NgH2State]) Void {
	var s = st.read()
	h2_free_fields_list(s.hdr_head)
	s.hdr_head = null
	s.hdr_tail = null
	s.hdr_stream = 0
	s.hdr_bytes = 0
	s.hdr_oversized = 0
	store_state(st, s)
}

export fn h2_free_event_list(head Ptr[H2EventNode]?) Void {
	var cur = head

	while cur != null {
		p := cur
		if p == null { break }

		ev := p.read()
		h2_free_u8(ev.data)
		h2_free_fields_list(ev.fields)
		free(p)
		cur = ev.next
	}
}

export fn h2_event_free_node(node Ptr[H2EventNode], free_payload Bool) Void {
	if free_payload {
		ev := node.read()
		h2_free_u8(ev.data)
		h2_free_fields_list(ev.fields)
	}

	free(node)
}

fn push_event(st Ptr[NgH2State], ev H2EventNode) CInt {
	raw := calloc(csize(1), csize(c_size[H2EventNode]()))
	if raw == null { return -1 }

	node Ptr[H2EventNode] := raw
	store_ev(node, ev)

	var s = st.read()
	tail := s.ev_tail

	if tail != null {
		var t = tail.read()
		t.next = node
		store_ev(tail, t)
	} else {
		s.ev_head = node
	}

	s.ev_tail = node
	store_state(st, s)
	return 0
}

fn free_out_node(node Ptr[NgH2Out]) Void {
	o := node.read()
	h2_chunk_free_all(o.chunks_head)
	free(node)
}

fn remove_out(st Ptr[NgH2State], stream_id Int32) Void {
	var s = st.read()
	var prev Ptr[NgH2Out]? = null
	var cur = s.outs

	while cur != null {
		c := cur
		if c == null { break }

		n := c.read()

		if n.stream_id == stream_id {
			p := prev

			if p != null {
				var pn = p.read()
				pn.next = n.next
				store_out(p, pn)
			} else {
				s.outs = n.next
				store_state(st, s)
			}

			free_out_node(c)
			return
		}

		prev = c
		cur = n.next
	}
}

fn find_out(st Ptr[NgH2State], stream_id Int32) Ptr[NgH2Out]? {
	var cur = st.read().outs

	while cur != null {
		c := cur
		if c == null { break }

		n := c.read()
		if n.stream_id == stream_id { return c }

		cur = n.next
	}

	return null
}

fn cb_on_begin_headers(sess Ptr[Void], frame Ptr[NgHeaders], user Ptr[Void]) CInt {
	st Ptr[NgH2State] := user
	hd := frame.read().hd
	if hd.frame_type.to_int() != H2_FRAME_HEADERS { return 0 }

	free_staged_fields(st)

	var s = st.read()
	s.hdr_stream = hd.stream_id
	s.hdr_bytes = 0
	s.hdr_oversized = 0
	store_state(st, s)
	return 0
}

fn cb_on_header(
	user Ptr[Void],
	stream_id Int32,
	name ConstPtr[UInt8],
	namelen CSize,
	val ConstPtr[UInt8],
	valuelen CSize,
) CInt {
	st Ptr[NgH2State] := user
	var s = st.read()
	if s.hdr_stream != stream_id or s.hdr_oversized != 0 { return 0 }

	nl := namelen.to_int() or 0
	vl := valuelen.to_int() or 0
	s.hdr_bytes += nl + vl + 32

	if s.max_header_bytes > 0 and s.hdr_bytes > s.max_header_bytes {
		s.hdr_oversized = 1
		store_state(st, s)
		return 0
	}

	raw := calloc(csize(1), csize(c_size[H2NvNode]()))

	if raw == null {
		store_state(st, s)
		return -902
	}

	ncopy := copy_c_bytes(name, nl)
	vcopy := copy_c_bytes(val, vl)

	if ncopy == null or vcopy == null {
		h2_free_u8(ncopy)
		h2_free_u8(vcopy)
		free(raw)
		store_state(st, s)
		return -902
	}

	node Ptr[H2NvNode] := raw
	store_nv(
		node,
		H2NvNode(
			name: ncopy,
			value: vcopy,
			namelen: nl,
			valuelen: vl,
			next: null,
		),
	)

	tail := s.hdr_tail

	if tail != null {
		var t = tail.read()
		t.next = node
		store_nv(tail, t)
	} else {
		s.hdr_head = node
	}

	s.hdr_tail = node
	store_state(st, s)
	return 0
}

fn cb_on_data_chunk(
	sess Ptr[Void],
	flags UInt8,
	stream_id Int32,
	data ConstPtr[UInt8],
	len CSize,
	user Ptr[Void],
) CInt {
	n := len.to_int() or 0
	if n <= 0 { return 0 }

	st Ptr[NgH2State] := user
	dcopy := copy_c_bytes(data, n)
	if dcopy == null { return -902 }

	rc := push_event(
		st,
		H2EventNode(
			kind: to_i32(H2_EV_DATA),
			stream_id: stream_id,
			end_stream: 0,
			oversized: 0,
			error_code: 0,
			data: dcopy,
			data_len: n,
			fields: null,
			next: null,
		),
	)

	if rc != 0 {
		h2_free_u8(dcopy)
		return -902
	}

	return 0
}

fn cb_on_frame_recv(sess, frame, user Ptr[Void]) CInt {
	st Ptr[NgH2State] := user
	fh_ptr Ptr[NgFrameHd] := frame
	hd := fh_ptr.read()
	ftype := hd.frame_type.to_int()
	has_end := (hd.flags.to_int() % 2) != 0

	if ftype == H2_FRAME_HEADERS {
		var s = st.read()
		hp Ptr[NgHeaders] := frame
		cat := hp.read().cat.to_int()

		if s.hdr_stream == hd.stream_id and cat == H2_HCAT_REQUEST {
			fields := s.hdr_head
			over := s.hdr_oversized
			s.hdr_head = null
			s.hdr_tail = null
			s.hdr_stream = 0
			s.hdr_bytes = 0
			s.hdr_oversized = 0
			store_state(st, s)

			var use_fields = fields

			if over != 0 {
				h2_free_fields_list(fields)
				use_fields = null
			}

			rc := push_event(
				st,
				H2EventNode(
					kind: to_i32(H2_EV_HEAD),
					stream_id: hd.stream_id,
					end_stream: if has_end { 1 } else { 0 },
					oversized: over,
					error_code: 0,
					data: null,
					data_len: 0,
					fields: use_fields,
					next: null,
				),
			)

			if rc != 0 {
				h2_free_fields_list(use_fields)
				return -902
			}
		} else if has_end {
			rc := push_event(
				st,
				H2EventNode(
					kind: to_i32(H2_EV_END_STREAM),
					stream_id: hd.stream_id,
					end_stream: 1,
					oversized: 0,
					error_code: 0,
					data: null,
					data_len: 0,
					fields: null,
					next: null,
				),
			)
			if rc != 0 { return -902 }
		}

		return 0
	}

	if ftype == H2_FRAME_DATA and has_end {
		rc := push_event(
			st,
			H2EventNode(
				kind: to_i32(H2_EV_END_STREAM),
				stream_id: hd.stream_id,
				end_stream: 1,
				oversized: 0,
				error_code: 0,
				data: null,
				data_len: 0,
				fields: null,
				next: null,
			),
		)
		if rc != 0 { return -902 }

		return 0
	}

	if ftype == H2_FRAME_RST_STREAM {
		rp Ptr[NgRstStream] := frame
		r := rp.read()
		rc := push_event(
			st,
			H2EventNode(
				kind: to_i32(H2_EV_RST_STREAM),
				stream_id: hd.stream_id,
				end_stream: 1,
				oversized: 0,
				error_code: r.error_code,
				data: null,
				data_len: 0,
				fields: null,
				next: null,
			),
		)
		if rc != 0 { return -902 }

		return 0
	}

	if ftype == H2_FRAME_GOAWAY {
		gp Ptr[NgGoaway] := frame
		g := gp.read()
		var s = st.read()
		s.peer_gone = 1
		store_state(st, s)

		rc := push_event(
			st,
			H2EventNode(
				kind: to_i32(H2_EV_GOAWAY),
				stream_id: g.last_stream_id,
				end_stream: 1,
				oversized: 0,
				error_code: g.error_code,
				data: null,
				data_len: 0,
				fields: null,
				next: null,
			),
		)
		if rc != 0 { return -902 }

		return 0
	}

	if ftype == H2_FRAME_WINDOW_UPDATE and hd.stream_id > 0 {
		rc := push_event(
			st,
			H2EventNode(
				kind: to_i32(H2_EV_WINDOW),
				stream_id: hd.stream_id,
				end_stream: 0,
				oversized: 0,
				error_code: 0,
				data: null,
				data_len: 0,
				fields: null,
				next: null,
			),
		)
		if rc != 0 { return -902 }
	}

	return 0
}

fn cb_on_stream_close(
	sess Ptr[Void],
	stream_id Int32,
	error_code UInt32,
	user Ptr[Void],
) CInt {
	st Ptr[NgH2State] := user
	remove_out(st, stream_id)

	rc := push_event(
		st,
		H2EventNode(
			kind: to_i32(H2_EV_RST_STREAM),
			stream_id: stream_id,
			end_stream: 1,
			oversized: 0,
			error_code: error_code,
			data: null,
			data_len: 0,
			fields: null,
			next: null,
		),
	)
	if rc != 0 { return -902 }

	return 0
}

fn cb_read_body(
	user Ptr[Void],
	stream_id Int32,
	buf Ptr[UInt8],
	length CSize,
	data_flags Ptr[UInt32],
	source Ptr[Void],
) Int64 {
	node Ptr[NgH2Out] := source
	var out = node.read()
	head := out.chunks_head

	if head != null {
		var ch = head.read()
		cap UInt := length.to_int() or 0

		if ch.len <= cap {
			take := ch.len
			dp := ch.data
			if take > 0 and dp != null {
				void memcpy(buf, dp.as_const(), csize(take))
			}

			next := ch.next
			out.chunks_head = next
			if next == null { out.chunks_tail = null }
			h2_free_u8(dp)
			free(head)
			store_out(node, out)
			if next == null and out.eof != 0 {
				store_u32(data_flags, to_u32(H2_DATA_EOF))
			}
			return take
		}

		dp := ch.data

		if dp != null {
			tmp := msrt_bytes_from_ptr(dp.as_const(), ch.len)
			if cap > 0 { void memcpy(buf, bytes_ptr(tmp.view(0, cap)), csize(cap)) }

			rem := ch.len - cap
			void memcpy(dp, bytes_ptr(tmp.view(cap, ch.len)), csize(rem))
			ch.len = rem
			store_chunk(head, ch)
		}

		return cap
	}

	if out.eof != 0 {
		store_u32(data_flags, to_u32(H2_DATA_EOF))
		return 0
	}

	return H2_ERR_DEFERRED
}

fn build_callbacks() Ptr[Void]? {
	var cbs Ptr[Void]? = null
	if nghttp2_session_callbacks_new(pointer_to(cbs)) != 0 { return null }

	c := cbs

	if c != null {
		nghttp2_session_callbacks_set_on_begin_headers_callback(
			c,
			c_fn(cb_on_begin_headers),
		)
		ms_serve_h2_set_on_header(c, c_fn(cb_on_header))
		nghttp2_session_callbacks_set_on_data_chunk_recv_callback(
			c,
			c_fn(cb_on_data_chunk),
		)
		nghttp2_session_callbacks_set_on_frame_recv_callback(c, c_fn(cb_on_frame_recv))
		nghttp2_session_callbacks_set_on_stream_close_callback(
			c,
			c_fn(cb_on_stream_close),
		)
	}

	return cbs
}

fn build_options() Ptr[Void]? {
	var opt Ptr[Void]? = null
	if nghttp2_option_new(pointer_to(opt)) != 0 { return null }

	o := opt
	if o != null { nghttp2_option_set_no_auto_window_update(o, 1) }
	return opt
}

export fn h2_session_new(max_header_bytes Int) Ptr[NgH2State]? {
	raw := calloc(csize(1), csize(c_size[NgH2State]()))
	if raw == null { return null }

	st Ptr[NgH2State] := raw
	store_state(
		st,
		NgH2State(
			ng: null,
			max_header_bytes: max_header_bytes,
			hdr_stream: 0,
			hdr_bytes: 0,
			hdr_oversized: 0,
			peer_gone: 0,
			hdr_head: null,
			hdr_tail: null,
			ev_head: null,
			ev_tail: null,
			outs: null,
		),
	)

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
	store_state(st, s)

	settings_res := c_memory[NgSettingsEntry](2)

	if settings_res.is_ok() {
		var settings = settings_res.get()
		settings.set(0, NgSettingsEntry(settings_id: 3, value: 100))
		settings.set(1, NgSettingsEntry(settings_id: 4, value: 65535))
		void nghttp2_submit_settings(ng_val, 0, settings.pointer(), csize(2))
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

	return nghttp2_session_mem_recv2(ng, bytes_ptr(data), csize(data.length()))
}

export fn h2_send_next(st Ptr[NgH2State]) H2SendChunk {
	ng := st.read().ng
	if ng == null { return H2SendChunk(ptr: null, len: -1, ok: false) }

	var dp ConstPtr[UInt8]? = null
	got := nghttp2_session_mem_send2(ng, pointer_to(dp))
	if got < 0 { return H2SendChunk(ptr: null, len: got, ok: false) }

	return H2SendChunk(ptr: dp, len: got, ok: true)
}

export fn h2_want_read(st Ptr[NgH2State]) Bool {
	ng := st.read().ng
	if ng == null { return false }

	return nghttp2_session_want_read(ng) != 0
}

export fn h2_want_write(st Ptr[NgH2State]) Bool {
	ng := st.read().ng
	if ng == null { return false }

	return nghttp2_session_want_write(ng) != 0
}

export fn h2_consume(st Ptr[NgH2State], stream_id, n Int) Void {
	ng := st.read().ng
	if ng != null and n > 0 {
		void nghttp2_session_consume(ng, to_i32(stream_id), csize(n))
	}
}

export fn h2_window_available(st Ptr[NgH2State], stream_id Int) Int {
	ng := st.read().ng
	if ng == null { return 0 }

	sw := nghttp2_session_get_stream_remote_window_size(ng, to_i32(stream_id)).to_int()
	cw := nghttp2_session_get_remote_window_size(ng).to_int()
	return if sw < cw { sw } else { cw }
}

fn lower_bytes_copy(hold src Bytes, off, len UInt) Bytes {
	if len <= 0 { return Bytes([0]) }

	var out = BytesBuilder()
	out.reserve(len)

	var i UInt = 0

	while i < len {
		out.append(to_u8(header_ascii_lower(src[off + i].to_int())))
		i += 1
	}

	return out.build()
}

export fn h2_submit_head(
	st Ptr[NgH2State],
	stream_id,
	status Int,
	hold hdrs HeaderStore,
	has_hdrs Bool,
	content_type,
	date_val String,
	has_content_len Bool,
	content_len Int,
	nosniff,
	has_body Bool,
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
		var g UInt = 0

		while g < gc {
			gb := g * 4
			noff UInt := hdrs.groups[gb]
			nlen UInt := hdrs.groups[gb + 1]
			vfirst := hdrs.groups[gb + 2]
			vcount := hdrs.groups[gb + 3]
			lname := lower_bytes_copy(bv, noff, nlen)
			var v = 0

			while v < vcount {
				vi := (vfirst + v) * 2
				vo UInt := hdrs.vals[vi]
				vl UInt := hdrs.vals[vi + 1]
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
	var j UInt = 0

	while j < nv_count {
		nlen := name_keep[j].length()
		vlen := val_keep[j].length()
		nptr := if nlen > 0 { name_keep[j].data() } else { dummy_ptr }
		vptr := if vlen > 0 { val_keep[j].data() } else { dummy_ptr }
		nva.set(
			j,
			NgNv(
				name: nptr,
				value: vptr,
				namelen: csize(nlen),
				valuelen: csize(vlen),
				flags: 0,
			),
		)
		j += 1
	}

	var out_ptr Ptr[NgH2Out]? = null

	if has_body {
		raw := calloc(csize(1), csize(c_size[NgH2Out]()))
		if raw == null { return false }

		np Ptr[NgH2Out] := raw
		store_out(
			np,
			NgH2Out(
				stream_id: to_i32(stream_id),
				eof: 0,
				chunks_head: null,
				chunks_tail: null,
				next: s.outs,
			),
		)
		s.outs = np
		store_state(st, s)
		out_ptr = np
	}

	rc := ms_serve_h2_submit_response(
		ng,
		to_i32(stream_id),
		nva.pointer().as_const(),
		csize(nv_count),
		out_ptr,
		c_fn(cb_read_body),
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

	store_out(node, out)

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
		store_out(node, out)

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
			ng,
			0,
			to_i32(last_stream_id),
			to_u32(err_code),
			null,
			csize(0),
		)
	}
}

export fn h2_ev_take_all(st Ptr[NgH2State]) Ptr[H2EventNode]? {
	var s = st.read()
	head := s.ev_head
	if head == null { return null }

	s.ev_head = null
	s.ev_tail = null
	store_state(st, s)
	return head
}
