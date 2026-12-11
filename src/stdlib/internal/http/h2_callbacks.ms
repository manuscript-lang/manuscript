// ms: allow_effect ffi
// nghttp2 session callbacks: they stage request headers, queue events and feed response
// bodies.

import (
	CInt, CSize, ConstPtr, Ptr, bytes_ptr, c_fn, c_size, pointer_to from "@std/c.ms",

	msrt_bytes_from_ptr from "@std/internal/c/bytes.ms",
	to_csize from "@std/internal/c/int.ms",
	memcpy, ms_alloc_zeroed, ms_free from "@std/internal/c/memory.ms",
	H2ChunkNode,
	H2EventNode,
	H2NvNode,
	H2_DATA_EOF,
	H2_ERR_DEFERRED,
	H2_EV_DATA,
	H2_EV_END_STREAM,
	H2_EV_GOAWAY,
	H2_EV_HEAD,
	H2_EV_RST_STREAM,
	H2_EV_WINDOW,
	H2_FRAME_DATA,
	H2_FRAME_GOAWAY,
	H2_FRAME_HEADERS,
	H2_FRAME_RST_STREAM,
	H2_FRAME_WINDOW_UPDATE,
	H2_HCAT_REQUEST,
	NgFrameHd,
	NgGoaway,
	NgH2Out,
	NgH2State,
	NgHeaders,
	NgOption,
	NgRstStream,
	NgSession,
	NgSessionCallbacks,
	nghttp2_option_new,
	nghttp2_option_set_no_auto_window_update,
	nghttp2_session_callbacks_new,
	nghttp2_session_callbacks_set_on_begin_headers_callback,
	nghttp2_session_callbacks_set_on_data_chunk_recv_callback,
	nghttp2_session_callbacks_set_on_frame_recv_callback,
	nghttp2_session_callbacks_set_on_stream_close_callback,
	to_i32,
	to_u32 from "@std/internal/http/h2_ffi.ms",
	copy_c_bytes,
	free_staged_fields,
	h2_free_fields_list,
	h2_free_u8,
	push_event,
	remove_out from "@std/internal/http/h2_nodes.ms",
	ms_serve_h2_set_on_header from "@std/internal/http/http.ms",
)

fn cb_on_begin_headers(
	sess Ptr[NgSession], frame Ptr[NgHeaders], st Ptr[NgH2State]
) CInt {
	hd := frame.read().hd
	if hd.frame_type.to_int() != H2_FRAME_HEADERS { return 0 }

	free_staged_fields(st)

	var s = st.read()
	s.hdr_stream = hd.stream_id
	s.hdr_bytes = 0
	s.hdr_oversized = 0
	return 0
}

fn new_field_node(
	name ConstPtr[UInt8], nl UInt, val ConstPtr[UInt8], vl UInt
) Ptr[H2NvNode]? {
	raw := ms_alloc_zeroed(to_csize(c_size[H2NvNode]()))
	ncopy := copy_c_bytes(name, nl)
	vcopy := copy_c_bytes(val, vl)

	if ncopy == null or vcopy == null {
		h2_free_u8(ncopy)
		h2_free_u8(vcopy)
		ms_free(raw)
		return null
	}

	node Ptr[H2NvNode] := raw
	node.write(
		H2NvNode(
			name: ncopy, value: vcopy, namelen: nl, valuelen: vl, next: null
		)
	)
	return node
}

fn stage_field(st Ptr[NgH2State], node Ptr[H2NvNode]) Void {
	var s = st.read()
	tail := s.hdr_tail

	if tail != null {
		var t = tail.read()
		t.next = node
	} else {
		s.hdr_head = node
	}

	s.hdr_tail = node
}

// ms: allow MSL139 nghttp2 fixes the C signature of this callback
fn cb_on_header(
	st Ptr[NgH2State], stream_id Int32, name ConstPtr[UInt8], namelen CSize,
	val ConstPtr[UInt8], valuelen CSize
) CInt {
	var s = st.read()
	if s.hdr_stream != stream_id or s.hdr_oversized != 0 { return 0 }

	nl := namelen
	vl := valuelen
	s.hdr_bytes += (nl + vl + 32).to_int() or 0

	if s.max_header_bytes > 0 and s.hdr_bytes > s.max_header_bytes {
		s.hdr_oversized = 1
		return 0
	}

	node := new_field_node(name, nl, val, vl)
	if node == null { return -902 }

	stage_field(st, node)
	return 0
}

// Queues an event that carries no payload; -902 is nghttp2's callback failure code.
fn queue_event(
	st Ptr[NgH2State], kind Int, stream_id Int32, end_stream UInt8, error_code UInt32
) CInt {
	rc := push_event(
		st,
		H2EventNode(
			kind: to_i32(kind), stream_id: stream_id, end_stream: end_stream,
			oversized: 0, error_code: error_code, data: null, data_len: 0, fields: null,
			next: null
		),
	)
	return if rc != 0 { -902 } else { 0 }
}

// ms: allow MSL139 nghttp2 fixes the C signature of this callback
fn cb_on_data_chunk(
	sess Ptr[NgSession], flags UInt8, stream_id Int32, data ConstPtr[UInt8], len CSize,
	user Ptr[NgH2State]
) CInt {
	n := len
	if n == 0 { return 0 }

	st Ptr[NgH2State] := user
	dcopy := copy_c_bytes(data, n)
	if dcopy == null { return -902 }

	rc := push_event(
		st,
		H2EventNode(
			kind: to_i32(H2_EV_DATA), stream_id: stream_id, end_stream: 0, oversized: 0,
			error_code: 0, data: dcopy, data_len: n, fields: null, next: null
		),
	)

	if rc != 0 {
		h2_free_u8(dcopy)
		return -902
	}

	return 0
}

// Hands the staged request fields to the event queue, or drops them when the block
// outgrew the header limit.
fn queue_head(st Ptr[NgH2State], stream_id Int32, has_end Bool) CInt {
	var s = st.read()
	fields := s.hdr_head
	over := s.hdr_oversized
	s.hdr_head = null
	s.hdr_tail = null
	s.hdr_stream = 0
	s.hdr_bytes = 0
	s.hdr_oversized = 0

	var use_fields = fields

	if over != 0 {
		h2_free_fields_list(fields)
		use_fields = null
	}

	rc := push_event(
		st,
		H2EventNode(
			kind: to_i32(H2_EV_HEAD), stream_id: stream_id,
			end_stream: if has_end { 1 } else { 0 }, oversized: over, error_code: 0,
			data: null, data_len: 0, fields: use_fields, next: null
		),
	)

	if rc != 0 {
		h2_free_fields_list(use_fields)
		return -902
	}

	return 0
}

fn on_headers_frame(
	st Ptr[NgH2State],
	// ms: allow MSL143 nghttp2 passes the frame as a union of frame structs
	frame Ptr[Void],
	hd &NgFrameHd,
	has_end Bool
) CInt {
	hp Ptr[NgHeaders] := frame
	cat := hp.read().cat.to_int()
	if st.read().hdr_stream == hd.stream_id and cat == H2_HCAT_REQUEST {
		return queue_head(st, hd.stream_id, has_end)
	}
	if has_end { return queue_event(st, H2_EV_END_STREAM, hd.stream_id, 1, 0) }

	return 0
}

// ms: allow MSL143 nghttp2 passes the frame as a union of frame structs
fn on_goaway_frame(st Ptr[NgH2State], frame Ptr[Void]) CInt {
	gp Ptr[NgGoaway] := frame
	g := gp.read()
	var s = st.read()
	s.peer_gone = 1
	return queue_event(st, H2_EV_GOAWAY, g.last_stream_id, 1, g.error_code)
}

// ms: allow MSL143 nghttp2 passes the frame as a union of frame structs
fn cb_on_frame_recv(sess Ptr[NgSession], frame Ptr[Void], st Ptr[NgH2State]) CInt {
	fh_ptr Ptr[NgFrameHd] := frame
	hd := fh_ptr.read()
	ftype := hd.frame_type.to_int()
	has_end := (hd.flags.to_int() % 2) != 0
	if ftype == H2_FRAME_HEADERS { return on_headers_frame(st, frame, hd, has_end) }
	if ftype == H2_FRAME_DATA and has_end {
		return queue_event(st, H2_EV_END_STREAM, hd.stream_id, 1, 0)
	}

	if ftype == H2_FRAME_RST_STREAM {
		rp Ptr[NgRstStream] := frame
		return queue_event(st, H2_EV_RST_STREAM, hd.stream_id, 1, rp.read().error_code)
	}

	if ftype == H2_FRAME_GOAWAY { return on_goaway_frame(st, frame) }
	if ftype == H2_FRAME_WINDOW_UPDATE and hd.stream_id > 0 {
		return queue_event(st, H2_EV_WINDOW, hd.stream_id, 0, 0)
	}

	return 0
}

fn cb_on_stream_close(
	sess Ptr[NgSession], stream_id Int32, error_code UInt32, st Ptr[NgH2State]
) CInt {
	remove_out(st, stream_id)
	return queue_event(st, H2_EV_RST_STREAM, stream_id, 1, error_code)
}

// Copies the whole first chunk into the buffer and ends the body when it was the last.
fn drain_whole_chunk(
	node Ptr[NgH2Out], head Ptr[H2ChunkNode], buf Ptr[UInt8], data_flags Ptr[UInt32]
) Int64 {
	var out = node.read()
	ch := head.read()
	take UInt := ch.len
	dp := ch.data
	if take > 0 and dp != null { void memcpy(buf, dp.as_const(), to_csize(take)) }

	next := ch.next
	out.chunks_head = next
	if next == null { out.chunks_tail = null }
	h2_free_u8(dp)
	ms_free(head)
	if next == null and out.eof != 0 { data_flags.write(to_u32(H2_DATA_EOF)) }
	return take.to_int() or 0
}

// Copies the first `cap` bytes of a larger chunk and keeps the rest at its front.
fn drain_partial_chunk(head Ptr[H2ChunkNode], buf Ptr[UInt8], cap UInt) Int64 {
	var ch = head.read()
	dp := ch.data

	if dp != null {
		tmp := msrt_bytes_from_ptr(dp.as_const(), ch.len)
		if cap > 0 { void memcpy(buf, bytes_ptr(tmp.view(0, cap)), to_csize(cap)) }

		rem := ch.len - cap
		void memcpy(dp, bytes_ptr(tmp.view(cap, ch.len)), to_csize(rem))
		ch.len = rem
	}

	return cap.to_int() or 0
}

// ms: allow MSL139 nghttp2 fixes the C signature of this callback
export fn cb_read_body(
	sess Ptr[NgSession], stream_id Int32, buf Ptr[UInt8], length CSize,
	data_flags Ptr[UInt32], node Ptr[NgH2Out]
) Int64 {
	out := node.read()
	head := out.chunks_head

	if head != null {
		cap := length
		if head.read().len <= cap {
			return drain_whole_chunk(node, head, buf, data_flags)
		}

		return drain_partial_chunk(head, buf, cap)
	}

	if out.eof != 0 {
		data_flags.write(to_u32(H2_DATA_EOF))
		return 0
	}

	return H2_ERR_DEFERRED
}

export fn build_callbacks() Ptr[NgSessionCallbacks]? {
	var cbs Ptr[NgSessionCallbacks]? = null
	if nghttp2_session_callbacks_new(pointer_to(cbs)) != 0 { return null }

	c := cbs

	if c != null {
		nghttp2_session_callbacks_set_on_begin_headers_callback(
			c, c_fn(cb_on_begin_headers)
		)
		ms_serve_h2_set_on_header(c, c_fn(cb_on_header))
		nghttp2_session_callbacks_set_on_data_chunk_recv_callback(
			c, c_fn(cb_on_data_chunk)
		)
		nghttp2_session_callbacks_set_on_frame_recv_callback(c, c_fn(cb_on_frame_recv))
		nghttp2_session_callbacks_set_on_stream_close_callback(
			c, c_fn(cb_on_stream_close)
		)
	}

	return cbs
}

export fn build_options() Ptr[NgOption]? {
	var opt Ptr[NgOption]? = null
	if nghttp2_option_new(pointer_to(opt)) != 0 { return null }

	o := opt
	if o != null { nghttp2_option_set_no_auto_window_update(o, 1) }
	return opt
}
