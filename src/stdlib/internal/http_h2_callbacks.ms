// ms: allow_effect ffi
// nghttp2 session callbacks: they stage request headers, queue events and feed response
// bodies.

import (
	CInt, CSize, ConstPtr, Ptr, bytes_ptr, c_fn, c_size, pointer_to from "@std/c.ms",

	msrt_bytes_from_ptr from "@std/internal/c_bytes.ms",
	to_csize from "@std/internal/c_int.ms",
	ms_serve_h2_set_on_header from "@std/internal/http.ms",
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
	NgRstStream,
	calloc,
	free,
	memcpy,
	nghttp2_option_new,
	nghttp2_option_set_no_auto_window_update,
	nghttp2_session_callbacks_new,
	nghttp2_session_callbacks_set_on_begin_headers_callback,
	nghttp2_session_callbacks_set_on_data_chunk_recv_callback,
	nghttp2_session_callbacks_set_on_frame_recv_callback,
	nghttp2_session_callbacks_set_on_stream_close_callback,
	to_i32,
	to_u32 from "@std/internal/http_h2_ffi.ms",
	copy_c_bytes,
	free_staged_fields,
	h2_free_fields_list,
	h2_free_u8,
	push_event,
	remove_out from "@std/internal/http_h2_nodes.ms",
)

fn cb_on_begin_headers(sess Ptr[Void], frame Ptr[NgHeaders], user Ptr[Void]) CInt {
	st Ptr[NgH2State] := user
	hd := frame.read().hd
	if hd.frame_type.to_int() != H2_FRAME_HEADERS { return 0 }

	free_staged_fields(st)

	var s = st.read()
	s.hdr_stream = hd.stream_id
	s.hdr_bytes = 0
	s.hdr_oversized = 0
	return 0
}

fn cb_on_header(
	user Ptr[Void], stream_id Int32, name ConstPtr[UInt8], namelen CSize,
	val ConstPtr[UInt8], valuelen CSize
) CInt {
	st Ptr[NgH2State] := user
	var s = st.read()
	if s.hdr_stream != stream_id or s.hdr_oversized != 0 { return 0 }

	nl := namelen.to_int() or 0
	vl := valuelen.to_int() or 0
	s.hdr_bytes += nl + vl + 32

	if s.max_header_bytes > 0 and s.hdr_bytes > s.max_header_bytes {
		s.hdr_oversized = 1
		return 0
	}

	raw := calloc(to_csize(1), to_csize(c_size[H2NvNode]()))
	if raw == null {
		return -902
	}

	ncopy := copy_c_bytes(name, nl)
	vcopy := copy_c_bytes(val, vl)

	if ncopy == null or vcopy == null {
		h2_free_u8(ncopy)
		h2_free_u8(vcopy)
		free(raw)
		return -902
	}

	node Ptr[H2NvNode] := raw
	node.write(
		H2NvNode(
			name: ncopy, value: vcopy, namelen: nl, valuelen: vl, next: null
		)
	)

	tail := s.hdr_tail

	if tail != null {
		var t = tail.read()
		t.next = node
	} else {
		s.hdr_head = node
	}

	s.hdr_tail = node
	return 0
}

fn cb_on_data_chunk(
	sess Ptr[Void], flags UInt8, stream_id Int32, data ConstPtr[UInt8], len CSize,
	user Ptr[Void]
) CInt {
	n := len.to_int() or 0
	if n <= 0 { return 0 }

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

			var use_fields = fields

			if over != 0 {
				h2_free_fields_list(fields)
				use_fields = null
			}

			rc := push_event(
				st,
				H2EventNode(
					kind: to_i32(H2_EV_HEAD), stream_id: hd.stream_id,
					end_stream: if has_end { 1 } else { 0 }, oversized: over,
					error_code: 0, data: null, data_len: 0, fields: use_fields,
					next: null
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
					kind: to_i32(H2_EV_END_STREAM), stream_id: hd.stream_id,
					end_stream: 1, oversized: 0, error_code: 0, data: null, data_len: 0,
					fields: null, next: null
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
				kind: to_i32(H2_EV_END_STREAM), stream_id: hd.stream_id, end_stream: 1,
				oversized: 0, error_code: 0, data: null, data_len: 0, fields: null,
				next: null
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
				kind: to_i32(H2_EV_RST_STREAM), stream_id: hd.stream_id, end_stream: 1,
				oversized: 0, error_code: r.error_code, data: null, data_len: 0,
				fields: null, next: null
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

		rc := push_event(
			st,
			H2EventNode(
				kind: to_i32(H2_EV_GOAWAY), stream_id: g.last_stream_id, end_stream: 1,
				oversized: 0, error_code: g.error_code, data: null, data_len: 0,
				fields: null, next: null
			),
		)
		if rc != 0 { return -902 }

		return 0
	}

	if ftype == H2_FRAME_WINDOW_UPDATE and hd.stream_id > 0 {
		rc := push_event(
			st,
			H2EventNode(
				kind: to_i32(H2_EV_WINDOW), stream_id: hd.stream_id, end_stream: 0,
				oversized: 0, error_code: 0, data: null, data_len: 0, fields: null,
				next: null
			),
		)
		if rc != 0 { return -902 }
	}

	return 0
}

fn cb_on_stream_close(
	sess Ptr[Void], stream_id Int32, error_code UInt32, user Ptr[Void]
) CInt {
	st Ptr[NgH2State] := user
	remove_out(st, stream_id)

	rc := push_event(
		st,
		H2EventNode(
			kind: to_i32(H2_EV_RST_STREAM), stream_id: stream_id, end_stream: 1,
			oversized: 0, error_code: error_code, data: null, data_len: 0, fields: null,
			next: null
		),
	)
	if rc != 0 { return -902 }

	return 0
}

export fn cb_read_body(
	user Ptr[Void], stream_id Int32, buf Ptr[UInt8], length CSize,
	data_flags Ptr[UInt32], source Ptr[Void]
) Int64 {
	node Ptr[NgH2Out] := source
	var out = node.read()
	head := out.chunks_head

	if head != null {
		var ch = head.read()
		cap := length.to_int() or 0

		if ch.len <= cap {
			take := ch.len
			dp := ch.data
			if take > 0 and dp != null {
				void memcpy(buf, dp.as_const(), to_csize(take))
			}

			next := ch.next
			out.chunks_head = next
			if next == null { out.chunks_tail = null }
			h2_free_u8(dp)
			free(head)
			if next == null and out.eof != 0 {
				data_flags.write(to_u32(H2_DATA_EOF))
			}
			return take
		}

		dp := ch.data

		if dp != null {
			tmp := msrt_bytes_from_ptr(dp.as_const(), ch.len)
			if cap > 0 { void memcpy(buf, bytes_ptr(tmp.view(0, cap)), to_csize(cap)) }

			rem := ch.len - cap
			void memcpy(dp, bytes_ptr(tmp.view(cap, ch.len)), to_csize(rem))
			ch.len = rem
		}

		return cap
	}

	if out.eof != 0 {
		data_flags.write(to_u32(H2_DATA_EOF))
		return 0
	}

	return H2_ERR_DEFERRED
}

export fn build_callbacks() Ptr[Void]? {
	var cbs Ptr[Void]? = null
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

export fn build_options() Ptr[Void]? {
	var opt Ptr[Void]? = null
	if nghttp2_option_new(pointer_to(opt)) != 0 { return null }

	o := opt
	if o != null { nghttp2_option_set_no_auto_window_update(o, 1) }
	return opt
}
