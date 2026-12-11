// ms: allow_effect ffi

import (
	Bytes, BytesBuilder from "@std/bytes.ms",

	ZLIB_DEFLATE,
	ZLIB_FINISH,
	ZLIB_PUSH,
	ZLIB_SYNC,
	ZlibDecoder as NativeDecoder,
	ZlibEncoder as NativeEncoder from "@std/internal/abi.ms",
)

export COMPRESS_DEFLATE := ZLIB_DEFLATE
WS_DEFLATE_LEVEL := 1
NO_LIMIT := -1

extern fn ms_zlib_encoder_inactive() NativeEncoder

extern fn ms_zlib_encoder_new(format, level Int) NativeEncoder!

extern fn ms_zlib_encode(
	enc NativeEncoder, data Bytes, flush, max_bytes Int, var out &Bytes
) Void!

extern fn ms_zlib_encoder_close(enc NativeEncoder) Void

extern fn ms_zlib_decoder_inactive() NativeDecoder

extern fn ms_zlib_decoder_new(format, max_bytes Int) NativeDecoder!

extern fn ms_zlib_decode(dec NativeDecoder, data Bytes, eof Bool, var out &Bytes) Void!

extern fn ms_zlib_decoder_close(dec NativeDecoder) Void

fn limit_of(max_bytes UInt?) Int {
	if max_bytes == null { return NO_LIMIT }

	limit := max_bytes
	return limit.to_int() or NO_LIMIT
}

export type ZlibEncoder {
	raw NativeEncoder
}

fn move ZlibEncoder.close() Void! {
	ms_zlib_encoder_close(self.raw)
}

fn var ZlibEncoder.encode(data &Bytes, flush Int, max_bytes UInt?) Bytes! {
	var out = Bytes([])
	ms_zlib_encode(self.raw, data, flush, limit_of(max_bytes), out)?
	return ok(out)
}

fn var ZlibEncoder.push(data &Bytes) Bytes {
	if data.is_empty() { return Bytes([]) }
	return self.encode(data, ZLIB_PUSH, null).get_or(Bytes([]))
}

fn var ZlibEncoder.end() Bytes {
	return self.encode(Bytes([]), ZLIB_FINISH, null).get_or(Bytes([]))
}

export fn zlib_encoder_inactive() ZlibEncoder {
	return ZlibEncoder(raw: ms_zlib_encoder_inactive())
}

export fn zlib_encoder_new(format, level Int) ZlibEncoder! {
	return ok(ZlibEncoder(raw: ms_zlib_encoder_new(format, level)?))
}

export fn zlib_compress(data &Bytes, format, level Int, max_bytes UInt?) Bytes! {
	var enc = zlib_encoder_new(format, level)?
	return enc.encode(data, ZLIB_FINISH, max_bytes)
}

export type ZlibDecoder {
	raw NativeDecoder
}

fn move ZlibDecoder.close() Void! {
	ms_zlib_decoder_close(self.raw)
}

fn var ZlibDecoder.step(data &Bytes, eof Bool) Bytes! {
	var out = Bytes([])
	ms_zlib_decode(self.raw, data, eof, out)?
	return ok(out)
}

fn var ZlibDecoder.push(data &Bytes) Bytes! {
	return self.step(data, false)
}

fn var ZlibDecoder.end() Bytes! {
	return self.step(Bytes([]), true)
}

export fn zlib_decoder_inactive() ZlibDecoder {
	return ZlibDecoder(raw: ms_zlib_decoder_inactive())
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
	return zlib_ws_deflate_inner(data).get_or(Bytes([]))
}

export fn zlib_ws_inflate(data &Bytes, max_bytes UInt?) Bytes! {
	var padded = BytesBuilder()
	padded.reserve(data.length() + 9)
	padded.append_bytes(data)
	padded.extend([0, 0, 255, 255, 1, 0, 0, 255, 255])
	return zlib_decompress(padded.build(), COMPRESS_DEFLATE, max_bytes)
}
