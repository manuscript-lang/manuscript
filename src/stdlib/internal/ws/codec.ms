// ms: allow_effect ffi

// The WebSocket frame decoder: turns received bytes into messages, control events and
// protocol errors.

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	is_valid from "@std/data/utf8.ms",

	zlib_ws_inflate from "@std/internal/archive/compress.ms",
	WS_CLOSE_NO_STATUS,
	WS_MAX_CONTROL,
	WS_OP_BINARY,
	WS_OP_CLOSE,
	WS_OP_CONT,
	WS_OP_PING,
	WS_OP_TEXT,
	is_control_opcode,
	valid_received_close_code from "@std/internal/ws/frame.ms",
)

export I64_MAX UInt := 9223372036854775807
// Marks a missing length; compared only with `==` and `!=`.
NO_POS UInt := 18446744073709551615
STAGE_HEADER := 0
STAGE_PAYLOAD := 1
PHASE_NONE := 0
PHASE_MORE := 1
PHASE_FINAL := 2
export POLL_WAIT := 0
export POLL_EVENT := 1
export POLL_ERROR := 2
export EV_MESSAGE := 0
export EV_PING := 1
export EV_PONG := 2
export EV_CLOSE := 3
export DEC_ERR_PROTOCOL := 0
export DEC_ERR_LIMIT := 1
export DEC_ERR_INVALID_PAYLOAD := 2
export DEC_ERR_OVERFLOW := 3
export DEC_ERR_CORRUPT := 4

export type WsEvent {
	kind Int
	text Bool
	code Int
	data Bytes
}

export type WsDecError {
	kind Int
	text String
	body, reply_close Bool
}

export type WsPollResult {
	status Int
	event WsEvent?
	err WsDecError?
}

export type WsDecoder {
	server, deflate, has_limit Bool
	limit UInt
	input BytesBuilder
	start UInt
	stage, opcode Int
	fin, masked Bool
	key0, key1, key2, key3 Int
	remaining, mask_pos UInt
	control BytesBuilder
	message_phase, msg_kind Int
	compressed Bool
	wire_len UInt
	message BytesBuilder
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
	return self.message_phase != PHASE_NONE
}

fn WsDecoder.avail_len() UInt {
	return self.input.length() - self.start
}

fn WsDecoder.byte_at(offset UInt) Int {
	return self.input.get(self.start + offset).to_int()
}

fn WsDecoder.fail_text(text &String) WsPollResult {
	return error_result(WsDecError(
		kind: DEC_ERR_PROTOCOL, text: text.clone(), body: self.in_message(),
		reply_close: false
	))
}

fn WsDecoder.fail_limit() WsPollResult {
	return error_result(WsDecError(
		kind: DEC_ERR_LIMIT, text: "", body: self.in_message(), reply_close: true
	))
}

// The reason the sequence of frames is invalid at a frame with this opcode, or empty.
fn WsDecoder.sequence_reason(opcode Int) String {
	if opcode == WS_OP_TEXT or opcode == WS_OP_BINARY {
		return if self.message_phase == PHASE_MORE { "data before FIN" } else { "" }
	}
	if opcode == WS_OP_CONT {
		return if self.message_phase != PHASE_MORE { "continuation after FIN" } else { "" }
	}

	return f"bad opcode {opcode}"
}

fn WsDecoder.check_first_two(b0, b1 Int) WsPollResult? {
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

fn var WsDecoder.accept_data_header(
	opcode Int, length UInt, compressed Bool
) WsPollResult? {
	starts := opcode != WS_OP_CONT
	var base UInt = 0
	if not starts { base = self.wire_len }
	if length > self.limit or base > self.limit - length { return self.fail_limit() }

	self.wire_len = base + length

	if starts {
		self.msg_kind = opcode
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
		self.message_phase = if fin { PHASE_FINAL } else { PHASE_MORE }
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
	self.stage = STAGE_PAYLOAD
}

fn var WsDecoder.step_header() WsPollResult? {
	avail := self.avail_len()
	if avail < 2 { return waiting() }

	b0 := self.byte_at(0)
	b1 := self.byte_at(1)
	bad := self.check_first_two(b0, b1)
	if bad != null { return bad }

	short_len := b1 % 128
	ext := extended_length_bytes(short_len)
	var total = 2 + ext
	if b1 >= 128 { total += 4 }
	if avail < total { return waiting() }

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
		x := (self.byte_at(i) ^ self.key_at(phase)).to_uint8() or 0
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

fn var WsDecoder.close_event(payload &Bytes) WsPollResult {
	plen := payload.length()
	if plen == 0 {
		return event_result(WsEvent(
			kind: EV_CLOSE, text: false, code: WS_CLOSE_NO_STATUS, data: Bytes([])
		))
	}
	if plen == 1 { return self.fail_text("close payload has one byte") }

	code := payload.uint16_be(0).get_or(0).to_int()
	if not valid_received_close_code(code) {
		return self.fail_text(f"bad close code {code}")
	}

	reason := payload.view(2, plen).clone()
	if not is_valid(reason) {
		return error_result(WsDecError(
			kind: DEC_ERR_INVALID_PAYLOAD, text: "", body: self.in_message(),
			reply_close: false
		))
	}

	return event_result(WsEvent(kind: EV_CLOSE, text: false, code: code, data: reason))
}

fn var WsDecoder.control_event() WsPollResult {
	payload := self.control.drain()
	if self.opcode == WS_OP_CLOSE { return self.close_event(payload) }

	return event_result(WsEvent(
		kind: if self.opcode == WS_OP_PING { EV_PING } else { EV_PONG }, text: false,
		code: 0, data: payload
	))
}

fn var WsDecoder.finish_message() WsPollResult {
	self.message_phase = PHASE_NONE

	var data = self.message.drain()

	if self.compressed {
		max_opt UInt? := if self.has_limit { self.limit } else { null }
		inf := zlib_ws_inflate(data, max_opt)

		if inf.is_error() {
			ek := inf.err().kind.clone() or ""
			return error_result(WsDecError(
				kind: if ek == "EOVERFLOW" { DEC_ERR_OVERFLOW } else { DEC_ERR_CORRUPT },
				text: "",
				body: false,
				reply_close: false,
			))
		}

		data = inf.get()
	}

	return event_result(WsEvent(
		kind: EV_MESSAGE, text: self.msg_kind == WS_OP_TEXT, code: 0, data: data
	))
}

fn var WsDecoder.step_payload() WsPollResult? {
	avail := self.avail_len()
	take := if avail < self.remaining { avail } else { self.remaining }

	if take > 0 {
		self.append_payload(take, self.opcode >= WS_OP_CLOSE)
		self.remaining -= take
		self.start += take
	}

	if self.remaining > 0 { return waiting() }

	self.stage = STAGE_HEADER
	if self.opcode >= WS_OP_CLOSE { return self.control_event() }
	if self.fin { return self.finish_message() }

	return null
}

fn var WsDecoder.poll() WsPollResult {
	while true {
		step := if self.stage == STAGE_HEADER {
			self.step_header()
		} else {
			self.step_payload()
		}
		if step != null { return step }
	}
}

export fn new_ws_decoder(server, deflate, has_limit Bool, limit UInt) WsDecoder {
	return WsDecoder(
		server: server, deflate: deflate, has_limit: has_limit, limit: limit,
		input: BytesBuilder(), start: 0, stage: STAGE_HEADER, opcode: 0, fin: false,
		masked: false, key0: 0, key1: 0, key2: 0, key3: 0, remaining: 0, mask_pos: 0,
		control: BytesBuilder(), message_phase: PHASE_NONE, msg_kind: WS_OP_BINARY,
		compressed: false, wire_len: 0, message: BytesBuilder()
	)
}

fn waiting() WsPollResult {
	return WsPollResult(status: POLL_WAIT, event: null, err: null)
}

fn event_result(event WsEvent) WsPollResult {
	return WsPollResult(status: POLL_EVENT, event: event, err: null)
}

fn error_result(err WsDecError) WsPollResult {
	return WsPollResult(status: POLL_ERROR, event: null, err: err)
}

fn append_reason(existing, addition &String) String {
	if existing.is_empty() { return addition.clone() }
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
