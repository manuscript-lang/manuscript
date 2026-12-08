// ms: allow_effect ffi

import (
	Bytes from "@std/bytes.ms",
	CChar,
	CInt,
	CSize,
	CUInt,
	CULong,
	ConstPtr,
	Ptr,
	bytes_ptr,
	c_size from "@std/c.ms",
	panic from "@std/core.ms",

	msrt_bytes_from_ptr from "@std/internal/c_bytes.ms",
)

COMPRESS_GZIP := 0
COMPRESS_ZLIB := 1
COMPRESS_DEFLATE := 2
INPUT_CHUNK := 65536
OUTPUT_CHUNK := 16384
OUTPUT_CALL_MAX := 1073741824
UNKNOWN_OS := 255
I64_MAX := 9223372036854775807
Z_OK := 0
Z_STREAM_END := 1
Z_NO_FLUSH := 0
Z_FINISH := 4
Z_BUF_ERROR := -5
Z_DEFLATED := 8
DEF_MEM_LEVEL := 8
Z_DEFAULT_STRATEGY := 0

extern type ZStream {
	next_in ConstPtr[UInt8]?
	avail_in CUInt
	total_in CULong
	next_out Ptr[UInt8]?
	avail_out CUInt
	total_out CULong
	msg ConstPtr[CChar]?
	state Ptr[Void]?
	zalloc Ptr[Void]?
	zfree Ptr[Void]?
	opaque Ptr[Void]?
	data_type CInt
	adler CULong
	reserved CULong
}

extern type GzHeader {
	text CInt
	time CULong
	xflags CInt
	os CInt
	extra Ptr[UInt8]?
	extra_len CUInt
	extra_max CUInt
	name Ptr[UInt8]?
	name_max CUInt
	comment Ptr[UInt8]?
	comm_max CUInt
	hcrc CInt
	done CInt
}

extern fn malloc(size CSize) Ptr[Void]?

extern fn calloc(count, size CSize) Ptr[Void]?

extern fn realloc(ptr Ptr[Void]?, size CSize) Ptr[Void]?

extern fn free(ptr Ptr[Void]?) Void

extern fn memcpy(dst Ptr[Void], src ConstPtr[Void], n CSize) Ptr[Void]?

extern fn zlibVersion() ConstPtr[CChar]

extern fn deflateInit2_(
	strm Ptr[ZStream],
	level,
	method,
	window_bits,
	mem_level,
	strategy CInt,
	version ConstPtr[CChar],
	stream_size CInt,
) CInt

extern fn deflateSetHeader(strm Ptr[ZStream], head Ptr[GzHeader]) CInt

extern fn deflate(strm Ptr[ZStream], flush CInt) CInt

extern fn deflateEnd(strm Ptr[ZStream]) CInt

extern fn inflateInit2_(
	strm Ptr[ZStream],
	window_bits CInt,
	version ConstPtr[CChar],
	stream_size CInt,
) CInt

extern fn inflate(strm Ptr[ZStream], flush CInt) CInt

extern fn inflateReset(strm Ptr[ZStream]) CInt

extern fn inflateEnd(strm Ptr[ZStream]) CInt

fn invalid_input() Error {
	return Error("invalid input", kind: "EINVAL")
}

fn limit_exceeded() Error {
	return Error("limit exceeded", kind: "EOVERFLOW")
}

fn invalid_data() Error {
	return Error("invalid data", kind: "EBADMSG")
}

fn unsupported() Error {
	return Error("operation not supported", kind: "ENOTSUP")
}

fn failed() Error {
	return Error("failed", kind: "EIO")
}

fn failure_error(kind Int) Error {
	if kind == 3 { return limit_exceeded() }
	return invalid_data()
}

fn to_cint(value Int) CInt {
	return value.to_int32() or 0
}

fn to_cuint(value Int) CUInt {
	return value.to_uint32() or 0
}

fn to_csize(value Int) CSize {
	positive := if value > 0 { value } else { 0 }
	return positive.to_uint64() or 0
}

fn window_bits_for(format Int) Int! {
	if format == COMPRESS_GZIP { return ok(31) }
	if format == COMPRESS_ZLIB { return ok(15) }
	if format == COMPRESS_DEFLATE { return ok(-15) }

	return error(unsupported())
}

fn check_level(level Int) Void! {
	if level < 0 or level > 9 { return error(invalid_input()) }
}

fn copy_input_slice(in_buf Ptr[UInt8], data Bytes, in_off, in_step Int) Void {
	if in_step <= 0 { return }

	if in_off == 0 {
		void memcpy(in_buf, bytes_ptr(data), to_csize(in_step))
	} else {
		void memcpy(in_buf, bytes_ptr(data).at(in_off), to_csize(in_step))
	}
}

export type ZlibEncoder {
	out_cap Int
	active, finished Bool
	strm Ptr[ZStream]?
	head Ptr[GzHeader]?
	in_buf, out_buf Ptr[UInt8]?
}

fn move ZlibEncoder.close() Void! {
	strm := self.strm
	self.strm = null

	if self.active and strm != null {
		self.active = false
		void deflateEnd(strm)
	}

	self.active = false

	head := self.head
	self.head = null
	if head != null { free(head) }

	ibuf := self.in_buf
	self.in_buf = null
	if ibuf != null { free(ibuf) }

	obuf := self.out_buf
	self.out_buf = null
	if obuf != null { free(obuf) }
	if strm != null { free(strm) }
}

fn var ZlibEncoder.encode_bytes(data Bytes, flush_code Int) Bytes {
	if not self.active or self.finished { return Bytes([]) }

	strm := self.strm
	in_buf := self.in_buf
	out0 := self.out_buf
	if strm == null or in_buf == null or out0 == null { return Bytes([]) }

	var out_buf = out0
	in_len := data.length()
	var in_off = 0
	var produced_total = 0
	var cap = self.out_cap

	while true {
		in_rem := in_len - in_off
		in_step := if in_rem > INPUT_CHUNK { INPUT_CHUNK } else { in_rem }
		last := in_step == in_rem
		flush := if last { flush_code } else { Z_NO_FLUSH }
		copy_input_slice(in_buf, data, in_off, in_step)

		var s_in = strm.read()
		s_in.next_in = if in_step == 0 { null } else { in_buf.as_const() }
		s_in.avail_in = to_cuint(in_step)
		strm.write(s_in)

		while true {
			if cap - produced_total == 0 {
				new_cap := cap * 2
				grown := realloc(out_buf, to_csize(new_cap))
				if grown == null { panic("zlib: out of memory") }
				out_buf = grown
				self.out_buf = out_buf
				self.out_cap = new_cap
				cap = new_cap
			}

			avail := cap - produced_total
			out_step := if avail > OUTPUT_CALL_MAX { OUTPUT_CALL_MAX } else { avail }
			var s = strm.read()
			s.next_out = out_buf.at(produced_total)
			s.avail_out = to_cuint(out_step)
			strm.write(s)
			void deflate(strm, to_cint(flush))

			s2 := strm.read()
			produced_total += out_step - s2.avail_out.to_int()
			if s2.avail_out.to_int() != 0 { break }
		}

		in_off += in_step
		if last { break }
	}

	if produced_total == 0 { return Bytes([]) }

	return msrt_bytes_from_ptr(out_buf.as_const(), produced_total)
}

fn var ZlibEncoder.push(data Bytes) Bytes {
	if data.is_empty() or not self.active or self.finished { return Bytes([]) }
	return self.encode_bytes(data, Z_NO_FLUSH)
}

fn var ZlibEncoder.end() Bytes {
	if not self.active or self.finished { return Bytes([]) }

	out := self.encode_bytes(Bytes([]), Z_FINISH)
	self.finished = true
	return out
}

export fn zlib_encoder_inactive() ZlibEncoder {
	return ZlibEncoder(
		out_cap: 0,
		active: false,
		finished: true,
		strm: null,
		head: null,
		in_buf: null,
		out_buf: null,
	)
}

export fn zlib_encoder_new(format, level Int) ZlibEncoder! {
	wbits := window_bits_for(format)?
	check_level(level)?

	strm_raw := calloc(1, to_csize(c_size[ZStream]()))
	if strm_raw == null { return error(failed()) }

	strm Ptr[ZStream] := strm_raw
	in_raw := malloc(to_csize(INPUT_CHUNK))

	if in_raw == null {
		free(strm_raw)
		return error(failed())
	}

	in_buf Ptr[UInt8] := in_raw
	out_raw := malloc(to_csize(OUTPUT_CHUNK))

	if out_raw == null {
		free(in_raw)
		free(strm_raw)
		return error(failed())
	}

	out_buf Ptr[UInt8] := out_raw
	var head Ptr[GzHeader]? = null

	if format == COMPRESS_GZIP {
		head_raw := calloc(1, to_csize(c_size[GzHeader]()))

		if head_raw == null {
			free(out_raw)
			free(in_raw)
			free(strm_raw)
			return error(failed())
		}

		hptr Ptr[GzHeader] := head_raw
		var h = hptr.read()
		h.os = to_cint(UNKNOWN_OS)
		hptr.write(h)
		head = hptr
	}

	var enc = ZlibEncoder(
		out_cap: OUTPUT_CHUNK,
		active: false,
		finished: false,
		strm: strm,
		head: head,
		in_buf: in_buf,
		out_buf: out_buf,
	)
	ret := deflateInit2_(
		strm,
		to_cint(level),
		to_cint(Z_DEFLATED),
		to_cint(wbits),
		to_cint(DEF_MEM_LEVEL),
		to_cint(Z_DEFAULT_STRATEGY),
		zlibVersion(),
		to_cint(c_size[ZStream]()),
	)
	if ret != to_cint(Z_OK) { return error(failed()) }

	enc.active = true

	hnonnull := enc.head
	if hnonnull != null {
		void deflateSetHeader(strm, hnonnull)
	}
	return ok(enc)
}

export fn zlib_compress(data Bytes, format, level Int, max_bytes Int?) Bytes! {
	if max_bytes != null {
		m := max_bytes
		if m < 0 { return error(invalid_input()) }
	}

	if level < 0 or level > 9 { return error(invalid_input()) }

	var enc = zlib_encoder_new(format, level)?
	strm := enc.strm
	in_buf := enc.in_buf
	out0 := enc.out_buf
	if strm == null or in_buf == null or out0 == null { return error(failed()) }

	var out_buf = out0
	in_len := data.length()
	var in_off = 0
	var total = 0
	var cap = enc.out_cap

	while true {
		in_rem := in_len - in_off
		in_step := if in_rem > INPUT_CHUNK { INPUT_CHUNK } else { in_rem }
		last := in_step == in_rem
		flush := if last { Z_FINISH } else { Z_NO_FLUSH }
		copy_input_slice(in_buf, data, in_off, in_step)

		var s_in = strm.read()
		s_in.next_in = if in_step == 0 { null } else { in_buf.as_const() }
		s_in.avail_in = to_cuint(in_step)
		strm.write(s_in)

		while true {
			if cap - total == 0 {
				new_cap := cap * 2
				grown := realloc(out_buf, to_csize(new_cap))
				if grown == null { return error(failed()) }

				out_buf = grown
				enc.out_buf = out_buf
				enc.out_cap = new_cap
				cap = new_cap
			}

			avail := cap - total
			out_step := if avail > OUTPUT_CALL_MAX { OUTPUT_CALL_MAX } else { avail }
			var s = strm.read()
			s.next_out = out_buf.at(total)
			s.avail_out = to_cuint(out_step)
			strm.write(s)
			void deflate(strm, to_cint(flush))

			s2 := strm.read()
			total += out_step - s2.avail_out.to_int()

			if max_bytes != null {
				limit := max_bytes
				if total > limit { return error(limit_exceeded()) }
			}

			if s2.avail_out.to_int() != 0 { break }
		}

		in_off += in_step
		if last { break }
	}

	if total == 0 { return ok(Bytes([])) }

	return ok(msrt_bytes_from_ptr(out_buf.as_const(), total))
}

export type ZlibDecoder {
	out_cap Int
	has_max Bool
	max_bytes, total Int
	gzip, ended, done Bool
	failure_kind Int
	active Bool
	strm Ptr[ZStream]?
	in_buf, out_buf Ptr[UInt8]?
}

fn move ZlibDecoder.close() Void! {
	strm := self.strm
	self.strm = null

	if self.active and strm != null {
		self.active = false
		void inflateEnd(strm)
	}

	self.active = false

	ibuf := self.in_buf
	self.in_buf = null
	if ibuf != null { free(ibuf) }

	obuf := self.out_buf
	self.out_buf = null
	if obuf != null { free(obuf) }
	if strm != null { free(strm) }
}

fn ZlibDecoder.room_for(cap Int) Int {
	var want = cap
	if want > OUTPUT_CALL_MAX { want = OUTPUT_CALL_MAX }

	if self.has_max {
		left := if self.max_bytes < self.total { 0 } else { self.max_bytes - self.total }
		if left < want { want = left + 1 }
	}

	return want
}

fn var ZlibDecoder.step(data Bytes, eof Bool) Bytes! {
	if self.failure_kind != 0 { return error(failure_error(self.failure_kind)) }
	if not self.active { return ok(Bytes([])) }

	strm := self.strm
	in_buf := self.in_buf
	out0 := self.out_buf
	if strm == null or in_buf == null or out0 == null { return error(failed()) }

	var out_buf = out0
	in_len := data.length()
	var in_off = 0
	var produced_total = 0
	var cap = self.out_cap

	while true {
		if self.done or (self.ended and not self.gzip) {
			self.done = true
			if in_off == in_len { break }

			self.failure_kind = 4
			return error(invalid_data())
		}

		if self.ended {
			if in_off == in_len { break }

			void inflateReset(strm)
			self.ended = false
		}

		in_rem := in_len - in_off
		in_step := if in_rem > INPUT_CHUNK { INPUT_CHUNK } else { in_rem }
		copy_input_slice(in_buf, data, in_off, in_step)

		var s_in = strm.read()
		s_in.next_in = if in_step == 0 { null } else { in_buf.as_const() }
		s_in.avail_in = to_cuint(in_step)
		strm.write(s_in)

		var last_code = Z_OK
		var avail_in_after = 0

		while true {
			if cap - produced_total == 0 {
				new_cap := cap * 2
				grown := realloc(out_buf, to_csize(new_cap))
				if grown == null { return error(failed()) }

				out_buf = grown
				self.out_buf = out_buf
				self.out_cap = new_cap
				cap = new_cap
			}

			out_step := self.room_for(cap - produced_total)
			var s = strm.read()
			s.next_out = out_buf.at(produced_total)
			s.avail_out = to_cuint(out_step)
			strm.write(s)

			code := inflate(strm, to_cint(Z_NO_FLUSH)).to_int()
			s2 := strm.read()
			produced := out_step - s2.avail_out.to_int()
			produced_total += produced

			if self.total > I64_MAX - produced {
				self.total = I64_MAX
			} else {
				self.total += produced
			}

			if self.has_max and self.total > self.max_bytes {
				self.failure_kind = 3
				return error(limit_exceeded())
			}

			if code != Z_OK and code != Z_STREAM_END and code != Z_BUF_ERROR {
				self.failure_kind = 4
				return error(invalid_data())
			}

			if not (code == Z_OK and s2.avail_out.to_int() == 0) {
				last_code = code
				avail_in_after = s2.avail_in.to_int()
				break
			}
		}

		in_off += in_step - avail_in_after

		if last_code == Z_STREAM_END {
			self.ended = true
			continue
		}

		if in_off == in_len {
			if eof {
				self.failure_kind = 4
				return error(invalid_data())
			}

			break
		}
	}

	if produced_total == 0 { return ok(Bytes([])) }

	return ok(msrt_bytes_from_ptr(out_buf.as_const(), produced_total))
}

fn var ZlibDecoder.push(data Bytes) Bytes! {
	return self.step(data, false)
}

fn var ZlibDecoder.end() Bytes! {
	return self.step(Bytes([]), true)
}

export fn zlib_decoder_inactive() ZlibDecoder {
	return ZlibDecoder(
		out_cap: 0,
		has_max: false,
		max_bytes: 0,
		total: 0,
		gzip: false,
		ended: true,
		done: true,
		failure_kind: 0,
		active: false,
		strm: null,
		in_buf: null,
		out_buf: null,
	)
}

export fn zlib_decoder_new(format Int, max_bytes Int?) ZlibDecoder! {
	wbits := window_bits_for(format)?
	strm_raw := calloc(1, to_csize(c_size[ZStream]()))
	if strm_raw == null { return error(failed()) }

	strm Ptr[ZStream] := strm_raw
	in_raw := malloc(to_csize(INPUT_CHUNK))

	if in_raw == null {
		free(strm_raw)
		return error(failed())
	}

	in_buf Ptr[UInt8] := in_raw
	out_raw := malloc(to_csize(OUTPUT_CHUNK))

	if out_raw == null {
		free(in_raw)
		free(strm_raw)
		return error(failed())
	}

	out_buf Ptr[UInt8] := out_raw
	var limit = 0

	if max_bytes != null {
		m := max_bytes
		if m > 0 { limit = m }
	}

	var dec = ZlibDecoder(
		out_cap: OUTPUT_CHUNK,
		has_max: max_bytes != null,
		max_bytes: limit,
		total: 0,
		gzip: format == COMPRESS_GZIP,
		ended: false,
		done: false,
		failure_kind: 0,
		active: false,
		strm: strm,
		in_buf: in_buf,
		out_buf: out_buf,
	)
	ret := inflateInit2_(
		strm,
		to_cint(wbits),
		zlibVersion(),
		to_cint(c_size[ZStream]()),
	)
	if ret != to_cint(Z_OK) { return error(failed()) }

	dec.active = true
	return ok(dec)
}

export fn zlib_decompress(data Bytes, format Int, max_bytes Int?) Bytes! {
	if max_bytes != null {
		m := max_bytes
		if m < 0 { return error(invalid_input()) }
	}

	var dec = zlib_decoder_new(format, max_bytes)?
	return dec.step(data, true)
}
