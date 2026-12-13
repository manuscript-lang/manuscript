// ms: allow_effect ffi

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	is_valid from "@std/data/utf8.ms",

	zlib_ws_deflate, zlib_ws_inflate from "@std/internal/archive/compress.ms",
	entropy_bytes from "@std/internal/crypto/random.ms",
	I64_MAX, NO_POS from "@std/internal/runtime/errors.ms",
)

// WebSocket frame constants, close codes, and the encoder for outgoing frames.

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
export WS_CLOSE_NO_STATUS := 1005
export WS_CLOSE_ABNORMAL := 1006
export WS_CLOSE_INVALID_PAYLOAD := 1007
export WS_CLOSE_MESSAGE_TOO_BIG := 1009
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
	out.append_uint16_be(code.to_uint16_wrapping())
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
	raw := entropy_bytes(4).get_or(Bytes([]))
	if raw.length() != 4 { return null }

	return MaskKey(raw: raw)
}

// Writes the length byte and any extended length of a frame.
fn append_length(var out &BytesBuilder, mask_bit Int, plen UInt) Void {
	plen_int := plen.to_int() or 0

	if plen < 126 {
		out.append((mask_bit + plen_int).to_uint8_wrapping())
	} else if plen <= 65535 {
		out.append((mask_bit + 126).to_uint8_wrapping())
		out.append_uint16_be(plen_int.to_uint16_wrapping())
	} else {
		out.append((mask_bit + 127).to_uint8_wrapping())
		out.append_int64_be(plen_int)
	}
}

// Writes a final frame; `key` masks the payload when it is set.
fn append_frame(
	var out &BytesBuilder, opcode Int, rsv1 Bool, hold payload &Bytes, key &MaskKey?
) Void {
	out.append((opcode % 16 + 128 + (if rsv1 { 64 } else { 0 })).to_uint8_wrapping())
	append_length(out, if key == null { 0 } else { 128 }, payload.length())

	if key == null {
		out.append_bytes(payload)
		return
	}

	out.append_bytes(key.raw)

	var i UInt = 0

	while i < payload.length() {
		kb := key.raw.get(i % 4).to_int()
		out.append((payload.get(i).to_int() ^ kb).to_uint8_wrapping())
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

enum Stage {
	Header
	Payload
}

enum Phase {
	Idle
	More
	Final
}

// What a frame handed up: a data message, or a control frame.
export enum WsEvent {
	Message(text Bool, data Bytes)
	Ping(data Bytes)
	Pong
	Close(code Int, data Bytes)
}

export enum DecodeFault {
	Protocol
	Limit
	InvalidPayload
	Overflow
	Corrupt
}

export type WsDecError {
	kind DecodeFault
	text String
	body, reply_close Bool
}

// One step of decoding: wait for more bytes, hand up an event, or fail.
export enum WsPoll {
	Wait
	Event(event WsEvent)
	Fault(fault WsDecError)
}

export type WsDecoder {
	server, deflate Bool
	input BytesBuilder
	start UInt
	stage Stage
	opcode Int
	fin, masked Bool
	key0, key1, key2, key3 Int
	remaining, mask_pos UInt
	control BytesBuilder
	message_phase Phase
	message_text, compressed Bool
	wire_len UInt
	message BytesBuilder
	// Largest message in bytes; null for no limit.
	limit UInt?
}

fn var WsDecoder.push(data &Bytes) Void {
	n := self.input.length()

	if self.start > 0 and self.start == n {
		self.input.clear()
		self.start = 0
	} else if self.start > 65536 {
		rem := self.input.view(self.start, n).clone()
		self.input.clear()
		self.input.append_bytes(rem)
		self.start = 0
	}

	if not data.is_empty() {
		self.input.append_bytes(data)
	}
}

fn WsDecoder.in_message() Bool {
	return self.message_phase != Phase.Idle
}

fn WsDecoder.avail_len() UInt {
	return self.input.length() - self.start
}

fn WsDecoder.byte_at(offset UInt) Int {
	return self.input.get(self.start + offset).to_int()
}

fn WsDecoder.fail_text(text String) WsPoll {
	return WsPoll.Fault(WsDecError(
		kind: DecodeFault.Protocol, text: text, body: self.in_message(),
		reply_close: false
	))
}

fn WsDecoder.fail_limit() WsPoll {
	return WsPoll.Fault(WsDecError(
		kind: DecodeFault.Limit, text: "", body: self.in_message(), reply_close: true
	))
}

// The reason the sequence of frames is invalid at a frame with this opcode, or empty.
fn WsDecoder.sequence_reason(opcode Int) String {
	if opcode == WS_OP_TEXT or opcode == WS_OP_BINARY {
		return if self.message_phase == Phase.More { "data before FIN" } else { "" }
	}
	if opcode == WS_OP_CONT {
		return if self.message_phase != Phase.More { "continuation after FIN" } else { "" }
	}

	return f"bad opcode {opcode}"
}

fn WsDecoder.check_first_two(b0, b1 Int) WsPoll? {
	opcode := b0 % 16
	var reasons = reserved_reasons(b0, opcode, self.deflate)

	if is_control_opcode(opcode) {
		more := control_reasons(b0, b1)
		if not more.is_empty() { reasons = append_reason(reasons, more) }
	} else {
		more := self.sequence_reason(opcode)
		if not more.is_empty() { reasons = append_reason(reasons, more) }
	}

	if (b1 >= 128) != self.server { reasons = append_reason(reasons, "bad MASK") }
	if reasons.is_empty() { return null }

	return self.fail_text(reasons)
}

fn var WsDecoder.accept_data_header(opcode Int, length UInt, compressed Bool) WsPoll? {
	starts := opcode != WS_OP_CONT
	var base UInt = 0
	if not starts { base = self.wire_len }

	limit := self.limit or I64_MAX
	if length > limit or base > limit - length { return self.fail_limit() }

	self.wire_len = base + length

	if starts {
		self.message_text = opcode == WS_OP_TEXT
		self.compressed = compressed
		self.message.clear()
	}

	return null
}

// Reads the payload length of the frame at the front of the input, or `NO_POS` when it
// does not fit.
fn WsDecoder.read_length(short_len Int) UInt {
	if short_len == 126 {
		return self.input.view(
			self.start + 2, self.start + 4
		).uint16_be(0).get_or(0).to_uint64()
	}

	if short_len == 127 {
		wide := self.input.view(self.start + 2, self.start + 10).int64_be(0).get_or(-1)
		return wide.to_uint64() or NO_POS
	}

	return short_len.to_uint64() or 0
}

fn var WsDecoder.begin_payload(b0, b1 Int, length, total UInt) Void {
	opcode := b0 % 16
	fin := (b0 / 128) % 2 == 1
	ext := extended_length_bytes(b1 % 128)
	if opcode == WS_OP_TEXT or opcode == WS_OP_BINARY or opcode == WS_OP_CONT {
		self.message_phase = if fin { Phase.Final } else { Phase.More }
	}
	self.opcode = opcode
	self.fin = fin
	self.masked = b1 >= 128

	if self.masked {
		self.key0 = self.byte_at(2 + ext)
		self.key1 = self.byte_at(3 + ext)
		self.key2 = self.byte_at(4 + ext)
		self.key3 = self.byte_at(5 + ext)
	}

	self.remaining = length
	self.mask_pos = 0
	self.control.clear()
	self.start += total
	self.stage = Stage.Payload
}

fn var WsDecoder.step_header() WsPoll? {
	avail := self.avail_len()
	if avail < 2 { return WsPoll.Wait }

	b0 := self.byte_at(0)
	b1 := self.byte_at(1)
	bad := self.check_first_two(b0, b1)
	if bad != null { return bad }

	short_len := b1 % 128
	ext := extended_length_bytes(short_len)
	var total = 2 + ext
	if b1 >= 128 { total += 4 }
	if avail < total { return WsPoll.Wait }

	length := self.read_length(short_len)
	if length == NO_POS { return self.fail_limit() }
	if not minimal_length(short_len, length) {
		return self.fail_text("nonminimal payload length")
	}

	opcode := b0 % 16
	rsv1 := (b0 / 64) % 2 == 1

	if not is_control_opcode(opcode) {
		lim := self.accept_data_header(opcode, length, rsv1 and self.deflate)
		if lim != null { return lim }
	}

	self.begin_payload(b0, b1, length, total)
	return null
}

fn WsDecoder.key_at(phase UInt) Int {
	if phase == 0 { return self.key0 }
	if phase == 1 { return self.key1 }
	if phase == 2 { return self.key2 }

	return self.key3
}

fn var WsDecoder.append_to(to_control Bool, x UInt8) Void {
	if to_control {
		self.control.append(x)
	} else {
		self.message.append(x)
	}
}

fn var WsDecoder.append_masked(take UInt, to_control Bool) Void {
	var phase = self.mask_pos % 4

	for i in 0..take {
		x := (self.byte_at(i) ^ self.key_at(phase)).to_uint8_wrapping()
		self.append_to(to_control, x)
		phase = (phase + 1) % 4
	}

	self.mask_pos = phase
}

fn var WsDecoder.append_payload(take UInt, to_control Bool) Void {
	if self.masked {
		self.append_masked(take, to_control)
		return
	}

	slice := self.input.view(self.start, self.start + take).clone()

	if to_control {
		self.control.append_bytes(slice)
	} else {
		self.message.append_bytes(slice)
	}
}

fn var WsDecoder.close_event(payload &Bytes) WsPoll {
	plen := payload.length()
	if plen == 0 {
		return WsPoll.Event(WsEvent.Close(WS_CLOSE_NO_STATUS, Bytes([])))
	}
	if plen == 1 { return self.fail_text("close payload has one byte") }

	code := payload.uint16_be(0).get_or(0).to_int()
	if not valid_received_close_code(code) {
		return self.fail_text(f"bad close code {code}")
	}

	reason := payload.view(2, plen).clone()
	if not is_valid(reason) {
		return WsPoll.Fault(WsDecError(
			kind: DecodeFault.InvalidPayload, text: "", body: self.in_message(),
			reply_close: false
		))
	}

	return WsPoll.Event(WsEvent.Close(code, reason))
}

fn var WsDecoder.control_event() WsPoll {
	payload := self.control.drain()
	if self.opcode == WS_OP_CLOSE { return self.close_event(payload) }
	if self.opcode == WS_OP_PING { return WsPoll.Event(WsEvent.Ping(payload)) }

	return WsPoll.Event(WsEvent.Pong)
}

fn var WsDecoder.finish_message() WsPoll {
	self.message_phase = Phase.Idle

	var data = self.message.drain()

	if self.compressed {
		inf := zlib_ws_inflate(data, self.limit)

		if inf.is_error() {
			ek := inf.err().kind.clone() or ""
			return WsPoll.Fault(WsDecError(
				kind: if ek == "EOVERFLOW" { DecodeFault.Overflow } else { DecodeFault.Corrupt },
				text: "",
				body: false,
				reply_close: false,
			))
		}

		data = inf.get()
	}

	return WsPoll.Event(WsEvent.Message(self.message_text, data))
}

fn var WsDecoder.step_payload() WsPoll? {
	avail := self.avail_len()
	take := if avail < self.remaining { avail } else { self.remaining }

	if take > 0 {
		self.append_payload(take, self.opcode >= WS_OP_CLOSE)
		self.remaining -= take
		self.start += take
	}

	if self.remaining > 0 { return WsPoll.Wait }

	self.stage = Stage.Header
	if self.opcode >= WS_OP_CLOSE { return self.control_event() }
	if self.fin { return self.finish_message() }

	return null
}

fn var WsDecoder.poll() WsPoll {
	while true {
		step := if self.stage == Stage.Header {
			self.step_header()
		} else {
			self.step_payload()
		}
		if step != null { return step }
	}
}

export fn new_ws_decoder(server, deflate Bool, limit UInt?) WsDecoder {
	return WsDecoder(
		server: server, deflate: deflate, limit: limit, input: BytesBuilder(), start: 0,
		stage: Stage.Header, opcode: 0, fin: false, masked: false, key0: 0, key1: 0,
		key2: 0, key3: 0, remaining: 0, mask_pos: 0, control: BytesBuilder(),
		message_phase: Phase.Idle, message_text: false, compressed: false, wire_len: 0,
		message: BytesBuilder()
	)
}

fn append_reason(existing, addition String) String {
	if existing.is_empty() { return addition }
	return f"{existing}, {addition}"
}

// The reasons the reserved bits of a frame whose first byte is `b0` are invalid.
fn reserved_reasons(b0, opcode Int, deflate Bool) String {
	var reasons = ""
	data := opcode == WS_OP_TEXT or opcode == WS_OP_BINARY
	if (b0 / 64) % 2 == 1 and (not deflate or not data) {
		reasons = append_reason(reasons, "RSV1 set")
	}
	if (b0 / 32) % 2 == 1 { reasons = append_reason(reasons, "RSV2 set") }
	if (b0 / 16) % 2 == 1 { reasons = append_reason(reasons, "RSV3 set") }
	return reasons
}

// The reasons a control frame with first bytes `b0`, `b1` is invalid, or empty.
fn control_reasons(b0, b1 Int) String {
	var reasons = ""
	if ((b1 % 128).to_uint64() or 0) > WS_MAX_CONTROL {
		reasons = append_reason(reasons, "len > 125 for control")
	}
	if (b0 / 128) % 2 == 0 {
		reasons = append_reason(reasons, "FIN not set on control")
	}
	return reasons
}

// The number of extended length bytes a 7-bit length announces.
fn extended_length_bytes(short_len Int) UInt {
	if short_len == 126 { return 2 }
	if short_len == 127 { return 8 }

	return 0
}

// Whether `length` is encoded in the fewest bytes its size allows.
fn minimal_length(short_len Int, length UInt) Bool {
	if short_len == 126 { return length >= 126 }
	if short_len == 127 { return length >= 65536 }

	return true
}
