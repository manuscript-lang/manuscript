// ms: allow_effect ffi

// WebSocket frame constants, close codes, and the encoder for outgoing frames.

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	CInt, Ptr from "@std/c.ms",

	zlib_ws_deflate from "@std/internal/archive/compress.ms",
	msrt_bytes_from_ptr from "@std/internal/c/bytes.ms",
	to_cint from "@std/internal/c/int.ms",
	free, malloc from "@std/internal/ws/shared.ms",
)

export WS_OP_CONT := 0
export WS_OP_TEXT := 1
export WS_OP_BINARY := 2
export WS_OP_CLOSE := 8
export WS_OP_PING := 9
export WS_OP_PONG := 10
export WS_MAX_CONTROL UInt := 125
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
// Close codes a peer may send, besides the 3000 to 4999 range.
RECEIVABLE_CLOSE_CODES List[Int] := [
	1000, 1001, 1002, 1003, 1007, 1008, 1009, 1010, 1011, 1012, 1013
]
CLOSE_NAME_CODES List[Int] := [
	1000, 1001, 1002, 1003, 1005, 1006, 1007, 1008, 1009, 1010, 1011, 1015
]
CLOSE_NAMES List[String] := [
	" (normal)", " (going away)", " (protocol error)", " (unsupported data)",
	" (no status)", " (abnormal closure)", " (invalid payload data)",
	" (policy violation)", " (message too big)", " (mandatory extension missing)",
	" (internal server error)", " (TLS handshake error)"
]

extern fn RAND_bytes(buf Ptr[UInt8], num CInt) CInt

export fn is_control_opcode(opcode Int) Bool {
	return opcode == WS_OP_CLOSE or opcode == WS_OP_PING or opcode == WS_OP_PONG
}

export fn valid_received_close_code(code Int) Bool {
	if code >= 3000 and code <= 4999 { return true }
	return RECEIVABLE_CLOSE_CODES.contains(code)
}

fn close_name(code Int) String {
	i := CLOSE_NAME_CODES.index_of(code)
	if i == null { return "" }

	return CLOSE_NAMES[i].clone()
}

export fn ws_close_error_text(code Int, reason &Bytes) String {
	cname := close_name(code)
	base := f"websocket: close {code}{cname}"
	if reason.is_empty() { return base }

	rtext := reason.decode_utf8() or ""
	return f"{base}: {rtext}"
}

export fn ws_format_close(code Int, reason &Bytes) Bytes {
	if code == WS_CLOSE_NO_STATUS { return Bytes([]) }

	var out = BytesBuilder()
	out.append_uint16_be(code.to_uint16() or 0)
	out.append_bytes(reason)
	return out.build()
}

export fn ws_protocol_error_payload(message &String) Bytes {
	raw := ws_format_close(WS_CLOSE_PROTOCOL_ERROR, message.view_bytes())
	if raw.length() > WS_MAX_CONTROL {
		return raw.view(0, WS_MAX_CONTROL).clone()
	}

	return raw
}

// A masking key: four random bytes.
type MaskKey {
	raw Bytes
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
	return MaskKey(raw: raw)
}

// Writes the length byte and any extended length of a frame.
fn append_length(var out &BytesBuilder, mask_bit Int, plen UInt) Void {
	plen_int := plen.to_int() or 0

	if plen < 126 {
		out.append((mask_bit + plen_int).to_uint8() or 0)
	} else if plen <= 65535 {
		out.append((mask_bit + 126).to_uint8() or 0)
		out.append_uint16_be(plen_int.to_uint16() or 0)
	} else {
		out.append((mask_bit + 127).to_uint8() or 0)
		out.append_int64_be(plen_int)
	}
}

// Writes a final frame; `key` masks the payload when it is set.
fn append_frame(
	var out &BytesBuilder, opcode Int, rsv1 Bool, hold payload &Bytes, key &MaskKey?
) Void {
	out.append((opcode % 16 + 128 + (if rsv1 { 64 } else { 0 })).to_uint8() or 0)
	append_length(out, if key == null { 0 } else { 128 }, payload.length())

	if key == null {
		out.append_bytes(payload)
		return
	}

	out.append_bytes(key.raw)

	var i UInt = 0

	while i < payload.length() {
		kb := key.raw.get(i % 4).to_int()
		out.append((payload.get(i).to_int() ^ kb).to_uint8() or 0)
		i += 1
	}
}

fn frame_key(masked Bool) MaskKey?! {
	if not masked { return ok(null) }

	key := new_mask_key()
	if key == null {
		return error(Error("no random bytes for the masking key", kind: "EIO"))
	}

	return ok(key)
}

export fn ws_encode_control(opcode Int, payload &Bytes, masked Bool) Bytes? {
	if payload.length() > WS_MAX_CONTROL { return null }

	keyed := frame_key(masked)
	if keyed.is_error() { return null }

	var out = BytesBuilder()
	append_frame(out, opcode, false, payload, keyed.get())
	return out.build()
}

export fn ws_encode_message(opcode Int, payload &Bytes, masked, compress Bool) Bytes? {
	body := if compress { zlib_ws_deflate(payload) } else { payload.clone() }
	keyed := frame_key(masked)
	if keyed.is_error() { return null }

	var out = BytesBuilder()
	append_frame(out, opcode, compress, body, keyed.get())
	return out.build()
}
