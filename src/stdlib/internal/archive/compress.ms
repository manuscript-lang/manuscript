// ms: allow_effect ffi

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	CChar,
	CInt,
	CSize,
	CUInt,
	CULong,
	ConstPtr,
	Ptr,
	bytes_ptr,
	c_size from "@std/c.ms",

	msrt_bytes_from_ptr from "@std/internal/c/bytes.ms",
	to_cint, to_csize, to_cuint from "@std/internal/c/int.ms",
	signed from "@std/internal/runtime/count.ms",
	invalid_data,
	invalid_input,
	limit_exceeded,
	unsupported from "@std/internal/runtime/errors.ms",
)

COMPRESS_GZIP := 0
COMPRESS_ZLIB := 1
COMPRESS_DEFLATE := 2
INPUT_CHUNK UInt := 65536
OUTPUT_CHUNK UInt := 16384
OUTPUT_CALL_MAX UInt := 1073741824
UNKNOWN_OS := 255
I64_MAX UInt := 9223372036854775807
Z_OK := 0
Z_STREAM_END := 1
Z_NO_FLUSH := 0
Z_SYNC_FLUSH := 2
Z_FINISH := 4
Z_BUF_ERROR := -5
Z_DEFLATED := 8
DEF_MEM_LEVEL := 8
Z_DEFAULT_STRATEGY := 0
WS_DEFLATE_LEVEL := 1

// zlib's private `internal_state`, its allocator hooks and the user data they take: always null here.
extern type ZState

extern type ZAllocFn

extern type ZFreeFn

extern type ZUserData

extern type ZStream {
	next_in ConstPtr[UInt8]?
	avail_in CUInt
	total_in CULong
	next_out Ptr[UInt8]?
	avail_out CUInt
	total_out CULong
	msg ConstPtr[CChar]?
	state Ptr[ZState]?
	zalloc Ptr[ZAllocFn]?
	zfree Ptr[ZFreeFn]?
	opaque Ptr[ZUserData]?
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

// ms: allow MSL143 malloc returns memory with no C type
extern fn malloc(size CSize) Ptr[Void]?

// ms: allow MSL143 calloc returns memory with no C type
extern fn calloc(count, size CSize) Ptr[Void]?

// ms: allow MSL143 free takes memory of any C type
extern fn free(ptr Ptr[Void]?) Void

// ms: allow MSL143 memcpy copies memory of any C type
extern fn memcpy(dst Ptr[Void], src ConstPtr[Void], n CSize) Ptr[Void]?

extern fn zlibVersion() ConstPtr[CChar]

extern fn deflateInit2_(
	strm Ptr[ZStream], level, method, window_bits, mem_level, strategy CInt,
	version ConstPtr[CChar], stream_size CInt
) CInt

extern fn deflateSetHeader(strm Ptr[ZStream], head Ptr[GzHeader]) CInt

extern fn deflate(strm Ptr[ZStream], flush CInt) CInt

extern fn deflateEnd(strm Ptr[ZStream]) CInt

extern fn inflateInit2_(
	strm Ptr[ZStream], window_bits CInt, version ConstPtr[CChar], stream_size CInt
) CInt

extern fn inflate(strm Ptr[ZStream], flush CInt) CInt

extern fn inflateReset(strm Ptr[ZStream]) CInt

extern fn inflateEnd(strm Ptr[ZStream]) CInt

fn failed() Error {
	return Error("failed", kind: "EIO")
}

fn failure_error(kind Int) Error {
	if kind == 3 { return limit_exceeded() }
	return invalid_data()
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

// Copies the next `in_step` bytes of `data` into the C input buffer and points the
// stream at them.
fn load_input(
	strm Ptr[ZStream], in_buf Ptr[UInt8], data &Bytes, in_off, in_step UInt
) Void {
	if in_step > 0 {
		void memcpy(
			in_buf, bytes_ptr(data.view(in_off, in_off + in_step)), to_csize(in_step)
		)
	}

	var s_in = strm.read()
	s_in.next_in = if in_step == 0 { null } else { in_buf.as_const() }
	s_in.avail_in = to_cuint(in_step)
}

// Runs `deflate` until the output buffer is no longer full, appending what it produced
// to `acc`, and returns the byte count.
fn deflate_pending(
	strm Ptr[ZStream], out_buf Ptr[UInt8], flush Int, var acc &BytesBuilder
) UInt {
	var total UInt = 0

	while true {
		var s = strm.read()
		s.next_out = out_buf
		s.avail_out = to_cuint(OUTPUT_CHUNK)
		void deflate(strm, to_cint(flush))

		s2 := strm.read()
		produced := OUTPUT_CHUNK - s2.avail_out.to_uint64()
		total += produced
		if produced > 0 {
			acc.append_bytes(msrt_bytes_from_ptr(out_buf.as_const(), produced))
		}
		if s2.avail_out.to_uint64() != 0 { break }
	}

	return total
}

fn over_limit(total UInt, max_bytes UInt?) Bool {
	if max_bytes == null { return false }

	limit := max_bytes
	return total > limit
}

// Stores a stream or header struct into the C allocation `dst` points at.

export type ZlibEncoder {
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

// Compresses `data` and ends it with `flush_code`; more than `max_bytes` of output is
// an error.
fn var ZlibEncoder.deflate_all(data &Bytes, flush_code Int, max_bytes UInt?) Bytes! {
	if not self.active or self.finished { return ok(Bytes([])) }

	strm := self.strm
	in_buf := self.in_buf
	out_buf := self.out_buf
	if strm == null or in_buf == null or out_buf == null { return ok(Bytes([])) }

	var acc = BytesBuilder()
	var in_off UInt = 0
	var total UInt = 0

	while true {
		in_rem := data.length() - in_off
		in_step := in_rem.min(INPUT_CHUNK)
		last := in_step == in_rem
		load_input(strm, in_buf, data, in_off, in_step)
		total += deflate_pending(
			strm, out_buf, if last { flush_code } else { Z_NO_FLUSH }, acc
		)
		if over_limit(total, max_bytes) { return error(limit_exceeded()) }

		in_off += in_step
		if last { break }
	}

	return ok(acc.build())
}

fn var ZlibEncoder.encode_bytes(data &Bytes, flush_code Int) Bytes {
	return self.deflate_all(data, flush_code, null).get_or(Bytes([]))
}

fn var ZlibEncoder.push(data &Bytes) Bytes {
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
		active: false, finished: true, strm: null, head: null, in_buf: null,
		out_buf: null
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
		head = hptr
	}

	var enc = ZlibEncoder(
		active: false, finished: false, strm: strm, head: head, in_buf: in_buf,
		out_buf: out_buf
	)
	ret := deflateInit2_(
		strm, to_cint(level), to_cint(Z_DEFLATED), to_cint(wbits),
		to_cint(DEF_MEM_LEVEL), to_cint(Z_DEFAULT_STRATEGY), zlibVersion(),
		to_cint(signed(c_size[ZStream]()))
	)
	if ret != to_cint(Z_OK) { return error(failed()) }

	enc.active = true

	hnonnull := enc.head
	if hnonnull != null {
		void deflateSetHeader(strm, hnonnull)
	}
	return ok(enc)
}

export fn zlib_compress(data &Bytes, format, level Int, max_bytes UInt?) Bytes! {
	var enc = zlib_encoder_new(format, level)?
	return enc.deflate_all(data, Z_FINISH, max_bytes)
}

// Where one `inflate` run stopped: its return code and the input it left unread.
type InflateStop {
	code Int
	avail_in UInt
}

export type ZlibDecoder {
	has_max Bool
	max_bytes, total UInt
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

fn ZlibDecoder.room_for(cap UInt) UInt {
	var want = cap
	if want > OUTPUT_CALL_MAX { want = OUTPUT_CALL_MAX }

	if self.has_max {
		var left UInt = 0
		if self.max_bytes >= self.total { left = self.max_bytes - self.total }
		if left < want { want = left + 1 }
	}

	return want
}

fn var ZlibDecoder.corrupt() Error {
	self.failure_kind = 4
	return invalid_data()
}

// Counts `produced` output bytes against the limit.
fn var ZlibDecoder.account(produced UInt) Void! {
	self.total = if self.total > I64_MAX - produced { I64_MAX } else { self.total + produced }

	if self.has_max and self.total > self.max_bytes {
		self.failure_kind = 3
		return error(limit_exceeded())
	}
}

// Runs `inflate` until the output buffer is no longer full, appending to `acc`.
fn var ZlibDecoder.inflate_pending(
	strm Ptr[ZStream], out_buf Ptr[UInt8], var acc &BytesBuilder
) InflateStop! {
	while true {
		out_step := self.room_for(OUTPUT_CHUNK)
		var s = strm.read()
		s.next_out = out_buf
		s.avail_out = to_cuint(out_step)

		code := inflate(strm, to_cint(Z_NO_FLUSH)).to_int()
		s2 := strm.read()
		produced := out_step - s2.avail_out.to_uint64()
		if produced > 0 {
			acc.append_bytes(msrt_bytes_from_ptr(out_buf.as_const(), produced))
		}
		self.account(produced)?
		if code != Z_OK and code != Z_STREAM_END and code != Z_BUF_ERROR {
			return error(self.corrupt())
		}
		if not (code == Z_OK and s2.avail_out.to_uint64() == 0) {
			return ok(InflateStop(code: code, avail_in: s2.avail_in.to_uint64()))
		}
	}
}

// True once the input is spent at the end of a member; a finished stream with input
// left is corrupt, and a gzip stream with more input starts the next member.
fn var ZlibDecoder.at_end(strm Ptr[ZStream], consumed Bool) Bool! {
	if self.done or (self.ended and not self.gzip) {
		self.done = true
		if not consumed { return error(self.corrupt()) }

		return ok(true)
	}

	if self.ended {
		if consumed { return ok(true) }

		void inflateReset(strm)
		self.ended = false
	}

	return ok(false)
}

fn var ZlibDecoder.drive(
	strm Ptr[ZStream], in_buf, out_buf Ptr[UInt8], data &Bytes, eof Bool
) Bytes! {
	var acc = BytesBuilder()
	in_len := data.length()
	var in_off UInt = 0

	while true {
		if self.at_end(strm, in_off == in_len)? { break }

		in_step := (in_len - in_off).min(INPUT_CHUNK)
		load_input(strm, in_buf, data, in_off, in_step)

		stop := self.inflate_pending(strm, out_buf, acc)?
		in_off += in_step - stop.avail_in

		if stop.code == Z_STREAM_END {
			self.ended = true
			continue
		}

		if in_off == in_len {
			if eof { return error(self.corrupt()) }

			break
		}
	}

	return ok(acc.build())
}

fn var ZlibDecoder.step(data &Bytes, eof Bool) Bytes! {
	if self.failure_kind != 0 { return error(failure_error(self.failure_kind)) }
	if not self.active { return ok(Bytes([])) }

	strm := self.strm
	in_buf := self.in_buf
	out_buf := self.out_buf
	if strm == null or in_buf == null or out_buf == null { return error(failed()) }

	return self.drive(strm, in_buf, out_buf, data, eof)
}

fn var ZlibDecoder.push(data &Bytes) Bytes! {
	return self.step(data, false)
}

fn var ZlibDecoder.end() Bytes! {
	return self.step(Bytes([]), true)
}

export fn zlib_decoder_inactive() ZlibDecoder {
	return ZlibDecoder(
		has_max: false, max_bytes: 0, total: 0, gzip: false, ended: true, done: true,
		failure_kind: 0, active: false, strm: null, in_buf: null, out_buf: null
	)
}

export fn zlib_decoder_new(format Int, max_bytes UInt?) ZlibDecoder! {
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
	var limit UInt = 0

	if max_bytes != null {
		m := max_bytes
		limit = m
	}

	var dec = ZlibDecoder(
		has_max: max_bytes != null, max_bytes: limit, total: 0,
		gzip: format == COMPRESS_GZIP, ended: false, done: false, failure_kind: 0,
		active: false, strm: strm, in_buf: in_buf, out_buf: out_buf
	)
	ret := inflateInit2_(
		strm, to_cint(wbits), zlibVersion(), to_cint(c_size[ZStream]().to_int() or 0)
	)
	if ret != to_cint(Z_OK) { return error(failed()) }

	dec.active = true
	return ok(dec)
}

export fn zlib_decompress(data &Bytes, format Int, max_bytes UInt?) Bytes! {
	var dec = zlib_decoder_new(format, max_bytes)?
	return dec.step(data, true)
}

fn zlib_ws_deflate_inner(data &Bytes) Bytes! {
	var enc = zlib_encoder_new(COMPRESS_DEFLATE, WS_DEFLATE_LEVEL)?
	raw := enc.encode_bytes(data, Z_SYNC_FLUSH)
	n := raw.length()

	if (
		n >= 4 and raw.get(n - 4) == 0 and raw.get(n - 3) == 0 and raw.get(n - 2) == 255
		and raw.get(n - 1) == 255
	) {
		sliced := raw.slice(0, n - 4)
		if sliced.is_ok() { return ok(sliced.get()) }
	}

	return ok(raw)
}

export fn zlib_ws_deflate(data &Bytes) Bytes {
	return zlib_ws_deflate_inner(data).get_or(Bytes([]))
}

export fn zlib_ws_inflate(data &Bytes, max_bytes UInt?) Bytes! {
	var padded = BytesBuilder()
	padded.reserve(data.length() + 9)
	padded.append_bytes(data)
	padded.append(0)
	padded.append(0)
	padded.append(255)
	padded.append(255)
	padded.append(1)
	padded.append(0)
	padded.append(0)
	padded.append(255)
	padded.append(255)
	return zlib_decompress(padded.build(), COMPRESS_DEFLATE, max_bytes)
}
