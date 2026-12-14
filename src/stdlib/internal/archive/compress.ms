// ms: allow_effect ffi

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	Ptr from "@std/c.ms",

	ms_zlib_decode, ms_zlib_decoder_free, ms_zlib_decoder_new, ms_zlib_encode,
	ms_zlib_encoder_free, ms_zlib_encoder_new from "@std/internal/abi/crypto.ms",
	ZLIB_DEFLATE, ZLIB_FINISH, ZLIB_PUSH, ZLIB_SYNC, ZlibDecoder as NativeDecoder,
	ZlibEncoder as NativeEncoder from "@std/internal/abi/types.ms",
)

export COMPRESS_DEFLATE := ZLIB_DEFLATE
WS_DEFLATE_LEVEL := 1
NO_LIMIT := -1

fn limit_of(max_bytes UInt?) Int {
	if max_bytes == null { return NO_LIMIT }

	limit := max_bytes
	return limit.to_int() or NO_LIMIT
}

export type ZlibEncoder {
	raw Ptr[NativeEncoder]?
}

fn move ZlibEncoder.drop() Void {
	ms_zlib_encoder_free(self.raw)
}

fn move ZlibEncoder.close() Void! {
	return ok()
}

fn var ZlibEncoder.encode(data &Bytes, flush Int, max_bytes UInt?) Bytes! {
	return ms_zlib_encode(self.raw, data, flush, limit_of(max_bytes))
}

fn var ZlibEncoder.push(data &Bytes) Bytes {
	if data.is_empty() { return Bytes() }
	return self.encode(data, ZLIB_PUSH, null).get_or(Bytes())
}

fn var ZlibEncoder.end() Bytes {
	return self.encode(Bytes(), ZLIB_FINISH, null).get_or(Bytes())
}

export fn zlib_encoder_inactive() ZlibEncoder {
	return ZlibEncoder(raw: null)
}

export fn zlib_encoder_new(format, level Int) ZlibEncoder! {
	return ok(ZlibEncoder(raw: ms_zlib_encoder_new(format, level)?))
}

export fn zlib_compress(data &Bytes, format, level Int, max_bytes UInt?) Bytes! {
	var enc = zlib_encoder_new(format, level)?
	return enc.encode(data, ZLIB_FINISH, max_bytes)
}

export type ZlibDecoder {
	raw Ptr[NativeDecoder]?
}

fn move ZlibDecoder.drop() Void {
	ms_zlib_decoder_free(self.raw)
}

fn move ZlibDecoder.close() Void! {
	return ok()
}

fn var ZlibDecoder.step(data &Bytes, eof Bool) Bytes! {
	return ms_zlib_decode(self.raw, data, eof)
}

fn var ZlibDecoder.push(data &Bytes) Bytes! {
	return self.step(data, false)
}

fn var ZlibDecoder.end() Bytes! {
	return self.step(Bytes(), true)
}

export fn zlib_decoder_inactive() ZlibDecoder {
	return ZlibDecoder(raw: null)
}

export fn zlib_decoder_new(format Int, max_bytes UInt?) ZlibDecoder! {
	return ok(ZlibDecoder(raw: ms_zlib_decoder_new(format, limit_of(max_bytes))?))
}

export fn zlib_decompress(data &Bytes, format Int, max_bytes UInt?) Bytes! {
	var dec = zlib_decoder_new(format, max_bytes)?
	return dec.step(data, true)
}

fn zlib_ws_deflate_inner(data &Bytes) Bytes! {
	var enc = zlib_encoder_new(ZLIB_DEFLATE, WS_DEFLATE_LEVEL)?
	raw := enc.encode(data, ZLIB_SYNC, null)?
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
	return zlib_ws_deflate_inner(data).get_or(Bytes())
}

WS_INFLATE_TRAILER Bytes := Bytes([0, 0, 255, 255, 1, 0, 0, 255, 255])

export fn zlib_ws_inflate(data &Bytes, max_bytes UInt?) Bytes! {
	var dec = zlib_decoder_new(COMPRESS_DEFLATE, max_bytes)?
	head := dec.step(data, false)?
	tail := dec.step(WS_INFLATE_TRAILER, true)?
	if tail.is_empty() { return ok(head) }
	if head.is_empty() { return ok(tail) }

	var out = BytesBuilder()
	out.reserve(head.length() + tail.length())
	out.append_bytes(head)
	out.append_bytes(tail)
	return ok(out.build())
}
