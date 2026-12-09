// ms: allow_effect ffi

// WebSocket wire format: opcodes, close codes and their text, and frame encoding.

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	CInt, CSize, Ptr from "@std/c.ms",

	msrt_bytes_from_ptr from "@std/internal/c_bytes.ms",
	to_cint from "@std/internal/c_int.ms",
	zlib_ws_deflate from "@std/internal/compress.ms",
)

export WS_OP_CONT := 0
export WS_OP_TEXT := 1
export WS_OP_BINARY := 2
export WS_OP_CLOSE := 8
export WS_OP_PING := 9
export WS_OP_PONG := 10
export WS_MAX_CONTROL := 125
export WS_CLOSE_NORMAL := 1000
export WS_CLOSE_GOING_AWAY := 1001
export WS_CLOSE_PROTOCOL_ERROR := 1002
export WS_CLOSE_UNSUPPORTED := 1003
export WS_CLOSE_NO_STATUS := 1005
export WS_CLOSE_ABNORMAL := 1006
export WS_CLOSE_INVALID_PAYLOAD := 1007
export WS_CLOSE_POLICY := 1008
export WS_CLOSE_MESSAGE_TOO_BIG := 1009
export WS_CLOSE_MANDATORY_EXT := 1010
export WS_CLOSE_INTERNAL := 1011
export WS_CLOSE_SERVICE_RESTART := 1012
export WS_CLOSE_TRY_AGAIN := 1013
export WS_CLOSE_TLS := 1015
export WS_CONTROL_WRITE_NS := 1000000000
export WS_CLOSE_WRITE_NS := 100000000
export WS_HEAD_LIMIT := 1048576
export I64_MAX := 9223372036854775807

extern fn RAND_bytes(buf Ptr[Void], num CInt) CInt

extern fn malloc(size CSize) Ptr[Void]?

extern fn free(ptr Ptr[Void]) Void

export fn ws_truncated_text() String {
	return "connection closed before the exchange completed"
}

export fn is_control_opcode(opcode Int) Bool {
	return opcode == WS_OP_CLOSE or opcode == WS_OP_PING or opcode == WS_OP_PONG
}

// Close codes a peer may send: the registered ones and the 3000-4999 range.
CLOSE_CODES_RECEIVABLE List[Int] := [
	WS_CLOSE_NORMAL, WS_CLOSE_GOING_AWAY, WS_CLOSE_PROTOCOL_ERROR, WS_CLOSE_UNSUPPORTED,
	WS_CLOSE_INVALID_PAYLOAD, WS_CLOSE_POLICY, WS_CLOSE_MESSAGE_TOO_BIG,
	WS_CLOSE_MANDATORY_EXT, WS_CLOSE_INTERNAL, WS_CLOSE_SERVICE_RESTART,
	WS_CLOSE_TRY_AGAIN
]

export fn valid_received_close_code(code Int) Bool {
	if code >= 3000 and code <= 4999 { return true }

	for known in CLOSE_CODES_RECEIVABLE {
		if known == code { return true }
	}
	return false
}

// The close codes that have a name, and the name of the code at the same index.
CLOSE_NAMED_CODES List[Int] := [
	WS_CLOSE_NORMAL, WS_CLOSE_GOING_AWAY, WS_CLOSE_PROTOCOL_ERROR, WS_CLOSE_UNSUPPORTED,
	WS_CLOSE_NO_STATUS, WS_CLOSE_ABNORMAL, WS_CLOSE_INVALID_PAYLOAD, WS_CLOSE_POLICY,
	WS_CLOSE_MESSAGE_TOO_BIG, WS_CLOSE_MANDATORY_EXT, WS_CLOSE_INTERNAL, WS_CLOSE_TLS
]
CLOSE_NAMES List[String] := [
	" (normal)", " (going away)", " (protocol error)", " (unsupported data)",
	" (no status)", " (abnormal closure)", " (invalid payload data)",
	" (policy violation)", " (message too big)", " (mandatory extension missing)",
	" (internal server error)", " (TLS handshake error)"
]

fn close_name(code Int) String {
	var i = 0

	while i < CLOSE_NAMED_CODES.length() {
		if CLOSE_NAMED_CODES[i] == code { return CLOSE_NAMES[i].clone() }

		i += 1
	}

	return ""
}

export fn ws_close_error_text(code Int, reason Bytes) String {
	cname := close_name(code)
	base := f"websocket: close {code}{cname}"
	if reason.is_empty() { return base }

	rtext := reason.decode_utf8() or ""
	return f"{base}: {rtext}"
}

export fn ws_format_close(code Int, reason Bytes) Bytes {
	if code == WS_CLOSE_NO_STATUS { return Bytes([]) }

	var out = BytesBuilder()
	out.append_uint16_be(code.to_uint16() or 0)
	out.append_bytes(reason)
	return out.build()
}

export fn ws_protocol_error_payload(message String) Bytes {
	raw := ws_format_close(WS_CLOSE_PROTOCOL_ERROR, message.view_bytes())
	if raw.length() > WS_MAX_CONTROL {
		return raw.view(0, WS_MAX_CONTROL).clone()
	}

	return raw
}

// The four bytes a client frame's payload is XORed with.
export type MaskKey {
	k0, k1, k2, k3 Int
}

// The key byte for the payload byte at `phase`, which is its offset modulo 4.
fn MaskKey.at(phase Int) Int {
	if phase == 0 { return self.k0 }
	if phase == 1 { return self.k1 }
	if phase == 2 { return self.k2 }

	return self.k3
}

fn new_mask_key() MaskKey? {
	buf := malloc(4)
	if buf == null { return null }

	if RAND_bytes(buf, to_cint(4)) != to_cint(1) {
		free(buf)
		return null
	}

	u8 Ptr[UInt8] := buf
	raw := msrt_bytes_from_ptr(u8.as_const(), 4)
	free(buf)
	return MaskKey(
		k0: raw.get(0).to_int(), k1: raw.get(1).to_int(), k2: raw.get(2).to_int(),
		k3: raw.get(3).to_int()
	)
}

type FrameHead {
	opcode Int
	fin, rsv1 Bool
}

// Appends the length field of a frame: 7 bits, or a marker and 16 or 64 bits.
fn append_length(var out BytesBuilder, mask_bit, plen Int) Void {
	if plen < 126 {
		out.append((mask_bit + plen).to_uint8() or 0)
	} else if plen <= 65535 {
		out.append((mask_bit + 126).to_uint8() or 0)
		out.append_uint16_be(plen.to_uint16() or 0)
	} else {
		out.append((mask_bit + 127).to_uint8() or 0)
		out.append_int64_be(plen)
	}
}

fn append_frame_head(var out BytesBuilder, head FrameHead, plen Int, masked Bool) Void {
	b0 := (
		head.opcode % 16 + (if head.fin { 128 } else { 0 })
		+ (if head.rsv1 { 64 } else { 0 })
	)
	out.append(b0.to_uint8() or 0)
	append_length(out, if masked { 128 } else { 0 }, plen)
}

fn append_masked_payload(var out BytesBuilder, payload Bytes, key MaskKey) Void {
	out.append(key.k0.to_uint8() or 0)
	out.append(key.k1.to_uint8() or 0)
	out.append(key.k2.to_uint8() or 0)
	out.append(key.k3.to_uint8() or 0)

	var i = 0
	plen := payload.length()

	while i < plen {
		out.append((payload.get(i).to_int() ^ key.at(i % 4)).to_uint8() or 0)
		i += 1
	}
}

// Appends one frame; a payload is masked when `key` is given.
fn append_frame(
	var out BytesBuilder, head FrameHead, payload Bytes, key MaskKey?
) Void {
	append_frame_head(out, head, payload.length(), key != null)

	if key == null {
		out.append_bytes(payload)
		return
	}

	append_masked_payload(out, payload, key)
}

// Encodes one frame, masking it with a fresh random key when `masked`; null when no
// random bytes are available.
fn encode_frame(head FrameHead, payload Bytes, masked Bool) Bytes? {
	var key MaskKey? = null

	if masked {
		key = new_mask_key()
		if key == null { return null }
	}

	var out = BytesBuilder()
	append_frame(out, head, payload, key)
	return out.build()
}

export fn ws_encode_control(opcode Int, payload Bytes, masked Bool) Bytes? {
	if payload.length() > WS_MAX_CONTROL { return null }
	return encode_frame(
		FrameHead(opcode: opcode, fin: true, rsv1: false), payload, masked
	)
}

export fn ws_encode_message(opcode Int, payload Bytes, masked, compress Bool) Bytes? {
	body := if compress { zlib_ws_deflate(payload) } else { payload.clone() }
	return encode_frame(
		FrameHead(opcode: opcode, fin: true, rsv1: compress), body, masked
	)
}
