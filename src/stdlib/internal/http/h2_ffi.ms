// ms: allow_effect ffi
// nghttp2 and libc bindings, constants and C-layout records for the HTTP/2 session.

import CFn, CInt, CSize, ConstPtr, Ptr from "@std/c.ms"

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
export H2_FRAME_DATA := 0
export H2_FRAME_HEADERS := 1
export H2_FRAME_RST_STREAM := 3
export H2_FRAME_GOAWAY := 7
export H2_FRAME_WINDOW_UPDATE := 8
export H2_HCAT_REQUEST := 0
export H2_ERR_DEFERRED := -508
export H2_DATA_EOF := 1
export H2_CHUNK_MAX UInt := 16384

export extern type NgNv {
	name, value ConstPtr[UInt8]?
	namelen, valuelen CSize
	flags UInt8
}

export extern type NgFrameHd {
	length CSize
	stream_id Int32
	frame_type, flags, reserved UInt8
}

export extern type NgPrioritySpec {
	stream_id, weight Int32
	exclusive UInt8
}

export extern type NgHeaders {
	hd NgFrameHd
	padlen CSize
	pri_spec NgPrioritySpec
	nva Ptr[NgNv]?
	nvlen CSize
	cat CInt
}

export extern type NgRstStream {
	hd NgFrameHd
	error_code UInt32
}

export extern type NgGoaway {
	hd NgFrameHd
	last_stream_id Int32
	error_code UInt32
	opaque_data Ptr[UInt8]?
	opaque_data_len CSize
	reserved UInt8
}

export extern type NgSettingsEntry {
	settings_id Int32
	value UInt32
}

export extern type H2NvNode {
	name, value Ptr[UInt8]?
	namelen, valuelen UInt64
	next Ptr[H2NvNode]?
}

export extern type H2ChunkNode {
	data Ptr[UInt8]?
	len UInt64
	next Ptr[H2ChunkNode]?
}

export extern type H2EventNode {
	kind, stream_id Int32
	end_stream, oversized UInt8
	error_code UInt32
	data Ptr[UInt8]?
	data_len UInt64
	fields Ptr[H2NvNode]?
	next Ptr[H2EventNode]?
}

export extern type NgH2Out {
	stream_id Int32
	eof UInt8
	chunks_head, chunks_tail Ptr[H2ChunkNode]?
	next Ptr[NgH2Out]?
}

export extern type NgSession

export extern type NgSessionCallbacks

export extern type NgOption

export extern type NgH2State {
	ng Ptr[NgSession]?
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

// ms: allow MSL143 calloc returns memory with no C type
export extern fn calloc(count, size CSize) Ptr[Void]?

// ms: allow MSL143 malloc returns memory with no C type
export extern fn malloc(size CSize) Ptr[Void]?

// ms: allow MSL143 free takes memory of any C type
export extern fn free(ptr Ptr[Void]?) Void

// ms: allow MSL143 memcpy copies memory of any C type
export extern fn memcpy(dst Ptr[Void], src ConstPtr[Void], size CSize) Ptr[Void]?

export extern fn nghttp2_session_callbacks_new(cbs Ptr[Ptr[NgSessionCallbacks]?]) CInt

export extern fn nghttp2_session_callbacks_del(cbs Ptr[NgSessionCallbacks]) Void

export extern fn nghttp2_session_callbacks_set_on_begin_headers_callback(
	cbs Ptr[NgSessionCallbacks],
	cb CFn[fn(Ptr[NgSession], Ptr[NgHeaders], Ptr[NgH2State]) CInt],
) Void

export extern fn nghttp2_session_callbacks_set_on_data_chunk_recv_callback(
	cbs Ptr[NgSessionCallbacks],
	cb CFn[
		fn(
			Ptr[NgSession], UInt8, Int32, ConstPtr[UInt8], CSize, Ptr[NgH2State]
		) CInt
	],
) Void

export extern fn nghttp2_session_callbacks_set_on_frame_recv_callback(
	cbs Ptr[NgSessionCallbacks],
	// ms: allow MSL143 nghttp2 passes the frame as a union of frame structs
	cb CFn[fn(Ptr[NgSession], Ptr[Void], Ptr[NgH2State]) CInt],
) Void

export extern fn nghttp2_session_callbacks_set_on_stream_close_callback(
	cbs Ptr[NgSessionCallbacks],
	cb CFn[fn(Ptr[NgSession], Int32, UInt32, Ptr[NgH2State]) CInt],
) Void

export extern fn nghttp2_option_new(opt Ptr[Ptr[NgOption]?]) CInt

export extern fn nghttp2_option_del(opt Ptr[NgOption]) Void

export extern fn nghttp2_option_set_no_auto_window_update(
	opt Ptr[NgOption], val CInt
) Void

export extern fn nghttp2_session_server_new2(
	sess Ptr[Ptr[NgSession]?], cbs Ptr[NgSessionCallbacks], user Ptr[NgH2State],
	opt Ptr[NgOption]
) CInt

export extern fn nghttp2_session_del(sess Ptr[NgSession]) Void

export extern fn nghttp2_session_mem_recv2(
	sess Ptr[NgSession], in ConstPtr[UInt8]?, inlen CSize
) Int64

export extern fn nghttp2_session_mem_send2(
	sess Ptr[NgSession], out Ptr[ConstPtr[UInt8]?]
) Int64

export extern fn nghttp2_session_want_write(sess Ptr[NgSession]) CInt

export extern fn nghttp2_session_consume(
	sess Ptr[NgSession], stream_id Int32, size CSize
) CInt

export extern fn nghttp2_session_get_stream_remote_window_size(
	sess Ptr[NgSession], stream_id Int32
) Int32

export extern fn nghttp2_session_get_remote_window_size(sess Ptr[NgSession]) Int32

export extern fn nghttp2_session_resume_data(sess Ptr[NgSession], stream_id Int32) CInt

export extern fn nghttp2_submit_settings(
	sess Ptr[NgSession], flags UInt8, iv Ptr[NgSettingsEntry], niv CSize
) CInt

export extern fn nghttp2_submit_rst_stream(
	sess Ptr[NgSession], flags UInt8, stream_id Int32, err UInt32
) CInt

export extern fn nghttp2_submit_goaway(
	sess Ptr[NgSession], flags UInt8, last_stream_id Int32, err UInt32,
	opaque ConstPtr[UInt8]?, opaque_len CSize
) CInt

export extern fn ms_serve_h2_submit_response(
	ng_session Ptr[NgSession],
	stream_id Int32,
	nva ConstPtr[NgNv],
	nvlen CSize,
	source_ptr Ptr[NgH2Out]?,
	read_fn CFn[
		fn(
			Ptr[NgSession], Int32, Ptr[UInt8], CSize, Ptr[UInt32], Ptr[NgH2Out]
		) Int64
	],
) Int32

export fn to_u32(v Int) UInt32 {
	return v.to_uint32() or 0
}

export fn to_i32(v Int) Int32 {
	return v.to_int32() or 0
}
