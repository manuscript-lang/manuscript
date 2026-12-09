// ms: allow_effect ffi

// Response bodies of the curl-backed HTTP client: the buffered read and the chunked
// reader, both undoing gzip when the client asked for it.

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	HttpResponseMetadata from "@std/net/http.ms",

	ZlibDecoder,
	zlib_decoder_inactive,
	zlib_decoder_new from "@std/internal/compress.ms",
	invalid_data, limit_exceeded from "@std/internal/errors.ms",
	NativeCurlTransfer,
	msstd_curl_transfer_close,
	msstd_curl_transfer_read from "@std/internal/http.ms",
	closed_error, slice_bytes from "@std/internal/http_client_util.ms",
)

BODY_CHUNK UInt := 65536

export type CurlBody {
	transfer NativeCurlTransfer
	head HttpResponseMetadata
	gzip, closed Bool
	max_response_bytes UInt?
}

fn move CurlBody.close() Void! {
	self.closed = true
	msstd_curl_transfer_close(self.transfer)
}

fn CurlBody.metadata() HttpResponseMetadata {
	return self.head.clone()
}

fn CurlBody.read_all() Bytes! {
	if self.closed { return error(closed_error()) }
	if self.gzip { return self.read_all_decoded() }

	return self.read_all_plain()
}

fn CurlBody.read_all_decoded() Bytes! {
	made := zlib_decoder_new(0, self.max_response_bytes)

	if made.is_error() {
		msstd_curl_transfer_close(self.transfer)
		return error(made.err().clone())
	}

	if dec := made {
		var d = dec
		res := self.read_all_gzip(d)
		if res.is_error() { msstd_curl_transfer_close(self.transfer) }
		return res
	}

	msstd_curl_transfer_close(self.transfer)
	return error(invalid_data())
}

fn CurlBody.read_all_gzip(var dec ZlibDecoder) Bytes! {
	var out = BytesBuilder()

	while true {
		chunk := msstd_curl_transfer_read(self.transfer, BODY_CHUNK)?

		if chunk == null {
			out.append_bytes(dec.end()?)
			return ok(out.build())
		}

		out.append_bytes(dec.push(chunk)?)
	}
}

fn CurlBody.read_all_plain() Bytes! {
	max := self.max_response_bytes
	var out = BytesBuilder()
	var total UInt = 0

	while true {
		chunk := msstd_curl_transfer_read(self.transfer, BODY_CHUNK)?
		if chunk == null { return ok(out.build()) }

		if max != null and chunk.length() > max - total {
			msstd_curl_transfer_close(self.transfer)
			return error(limit_exceeded())
		}

		total += chunk.length()
		out.append_bytes(chunk)
	}
}

export type CurlBodyReader {
	body CurlBody
	decoder ZlibDecoder
	decoder_init Bool
	pending Bytes
	pending_pos, total UInt
	overflow, eof, closed Bool
}

fn var CurlBodyReader.emit_pending_slice() Bytes {
	n := self.pending.length()
	rem := n - self.pending_pos
	take := if rem < BODY_CHUNK { rem } else { BODY_CHUNK }
	end := self.pending_pos + take
	slice := slice_bytes(self.pending, self.pending_pos, end)
	self.pending_pos = end

	if self.pending_pos >= n {
		self.pending = Bytes([])
		self.pending_pos = 0
	}

	return slice
}

fn var CurlBodyReader.ensure_decoder() Void! {
	if not self.body.gzip or self.decoder_init { return ok() }

	made := zlib_decoder_new(0, self.body.max_response_bytes)

	if made.is_error() {
		msstd_curl_transfer_close(self.body.transfer)
		return error(made.err().clone())
	}

	if dec := made {
		old := self.decoder
		self.decoder = dec
		self.decoder_init = true
		void old.close()
	}
}

fn var CurlBodyReader.next_chunk() Bytes?! {
	if self.closed { return error(closed_error()) }
	if self.pending_pos < self.pending.length() {
		return ok(self.emit_pending_slice())
	}
	if self.overflow { return error(limit_exceeded()) }
	if self.eof { return ok(null) }

	self.ensure_decoder()?
	return self.read_chunk()
}

// Reads from the transfer until there is a chunk to hand out or the stream ends.
fn var CurlBodyReader.read_chunk() Bytes?! {
	while true {
		chunk := msstd_curl_transfer_read(self.body.transfer, BODY_CHUNK)?
		if chunk == null { return self.finish_stream() }
		if not self.body.gzip {
			return self.plain_chunk(chunk)
		}

		decoded := self.decode_chunk(chunk)?
		if decoded != null { return ok(decoded) }
	}
}

// The end of the stream: the decoder's tail when it has one, else nothing.
fn var CurlBodyReader.finish_stream() Bytes?! {
	self.eof = true
	if not self.body.gzip { return ok(null) }

	tail_res := self.decoder.end()

	if tail_res.is_error() {
		msstd_curl_transfer_close(self.body.transfer)
		return error(tail_res.err().clone())
	}

	if tail := tail_res {
		if tail.is_empty() { return ok(null) }
		return ok(stage_output_chunk(self, tail))
	}

	return ok(null)
}

// Decodes one gzip chunk: the first piece of its output, or null when it produced none
// yet.
fn var CurlBodyReader.decode_chunk(move chunk Bytes) Bytes?! {
	push_res := self.decoder.push(chunk)

	if push_res.is_error() {
		msstd_curl_transfer_close(self.body.transfer)
		return error(push_res.err().clone())
	}

	if decoded := push_res {
		if not decoded.is_empty() { return ok(stage_output_chunk(self, decoded)) }
	}
	return ok(null)
}

// Passes one plain chunk through, cut at the response limit.
fn var CurlBodyReader.plain_chunk(move chunk Bytes) Bytes?! {
	max := self.body.max_response_bytes

	if max != null and chunk.length() > max - self.total {
		keep := max - self.total
		self.total = max
		self.overflow = true
		msstd_curl_transfer_close(self.body.transfer)
		if keep > 0 { return ok(chunk.slice(0, keep)?) }

		return error(limit_exceeded())
	}

	self.total += chunk.length()
	return ok(chunk)
}

fn move CurlBodyReader.close() Void! {
	self.closed = true
	void self.decoder.close()
	return self.body.close()
}

export fn curl_body_reader(move body CurlBody) CurlBodyReader {
	return CurlBodyReader(
		body: body, decoder: zlib_decoder_inactive(), decoder_init: false,
		pending: Bytes([]), pending_pos: 0, total: 0, overflow: false, eof: false,
		closed: false
	)
}

fn stage_output_chunk(var r CurlBodyReader, move data Bytes) Bytes {
	if data.length() <= BODY_CHUNK { return data }

	head := slice_bytes(data, 0, BODY_CHUNK)
	r.pending = data
	r.pending_pos = BODY_CHUNK
	return head
}
