// ms: allow_effect ffi

// WebSocket frame decoder: turns received bytes into messages, control events and
// protocol errors.

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	is_valid from "@std/data/utf8.ms",

	zlib_ws_inflate from "@std/internal/compress.ms",
	I64_MAX,
	MaskKey,
	WS_CLOSE_NO_STATUS,
	WS_MAX_CONTROL,
	WS_OP_BINARY,
	WS_OP_CLOSE,
	WS_OP_CONT,
	WS_OP_PING,
	WS_OP_TEXT,
	is_control_opcode,
	valid_received_close_code from "@std/internal/ws_wire.ms",
)

export STAGE_HEADER := 0
export STAGE_PAYLOAD := 1
export PHASE_NONE := 0
export PHASE_MORE := 1
export PHASE_FINAL := 2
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
	limit Int
	input BytesBuilder
	start, stage, opcode Int
	fin, masked Bool
	key MaskKey
	remaining, mask_pos Int
	control BytesBuilder
	message_phase, msg_kind Int
	compressed Bool
	wire_len Int
	message BytesBuilder
}

fn var WsDecoder.push(data Bytes) Void {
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

fn WsDecoder.avail_len() Int {
	return self.input.length() - self.start
}

fn WsDecoder.byte_at(offset Int) Int {
	return self.input.get(self.start + offset).to_int()
}

fn WsDecoder.fail_text(text String) WsPollResult {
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

// The reasons the reserved bits of the first byte are not allowed.
fn WsDecoder.rsv_reasons(b0, opcode Int) String {
	var reasons = ""
	rsv1 := (b0 / 64) % 2 == 1
	rsv2 := (b0 / 32) % 2 == 1
	rsv3 := (b0 / 16) % 2 == 1
	if rsv1 and (not self.deflate or (opcode != WS_OP_TEXT and opcode != WS_OP_BINARY)) {
		reasons = append_reason(reasons, "RSV1 set")
	}
	if rsv2 { reasons = append_reason(reasons, "RSV2 set") }
	if rsv3 { reasons = append_reason(reasons, "RSV3 set") }
	return reasons
}

// The reason a data or continuation opcode does not fit the message in progress.
fn WsDecoder.sequence_reason(opcode Int) String {
	if opcode == WS_OP_TEXT or opcode == WS_OP_BINARY {
		if self.message_phase == PHASE_MORE { return "data before FIN" }
		return ""
	}

	if opcode == WS_OP_CONT {
		if self.message_phase != PHASE_MORE { return "continuation after FIN" }
		return ""
	}

	return f"bad opcode {opcode}"
}

fn WsDecoder.opcode_reasons(b1, opcode Int, fin Bool) String {
	if is_control_opcode(opcode) { return control_reasons(b1, fin) }
	return self.sequence_reason(opcode)
}

fn WsDecoder.check_first_two(b0, b1 Int) WsPollResult? {
	opcode := b0 % 16
	fin := (b0 / 128) % 2 == 1
	masked := b1 >= 128
	var reasons = self.rsv_reasons(b0, opcode)
	reasons = join_reasons(reasons, self.opcode_reasons(b1, opcode, fin))
	if masked != self.server { reasons = append_reason(reasons, "bad MASK") }
	if reasons.is_empty() { return null }

	return self.fail_text(reasons)
}

fn var WsDecoder.accept_data_header(opcode, length Int, compressed Bool) WsPollResult? {
	starts := opcode != WS_OP_CONT
	base := if starts { 0 } else { self.wire_len }
	if length > self.limit or base > self.limit - length { return self.fail_limit() }

	self.wire_len = base + length

	if starts {
		self.msg_kind = opcode
		self.compressed = compressed
		self.message.clear()
	}

	return null
}

// The payload length, or null when a 64-bit length has its top bit set.
fn WsDecoder.read_length(short_len Int) Int? {
	if short_len == 126 {
		return (self.input.view(self.start + 2, self.start + 4).uint16_be(0).get_or(0)).to_int()
	}

	if short_len == 127 {
		wide := self.input.view(self.start + 2, self.start + 10).int64_be(0).get_or(-1)
		if wide < 0 { return null }

		return wide
	}

	return short_len
}

fn var WsDecoder.read_mask_key(ext Int) Void {
	self.key = MaskKey(
		k0: self.byte_at(2 + ext), k1: self.byte_at(3 + ext), k2: self.byte_at(4 + ext),
		k3: self.byte_at(5 + ext)
	)
}

// Starts the payload of the frame whose header `total` bytes long was read.
fn var WsDecoder.begin_payload(b0, length, total, ext Int) Void {
	opcode := b0 % 16
	fin := (b0 / 128) % 2 == 1
	masked := self.byte_at(1) >= 128
	if opcode == WS_OP_TEXT or opcode == WS_OP_BINARY or opcode == WS_OP_CONT {
		self.message_phase = if fin { PHASE_FINAL } else { PHASE_MORE }
	}
	self.opcode = opcode
	self.fin = fin
	self.masked = masked
	if masked { self.read_mask_key(ext) }
	self.remaining = length
	self.mask_pos = 0
	self.control.clear()
	self.start += total
	self.stage = STAGE_PAYLOAD
}

fn var WsDecoder.step_header() WsPollResult? {
	if self.avail_len() < 2 { return wait_result() }

	b0 := self.byte_at(0)
	b1 := self.byte_at(1)
	bad := self.check_first_two(b0, b1)
	if bad != null { return bad }

	short_len := b1 % 128
	ext := length_ext_bytes(short_len)
	total := 2 + ext + (if b1 >= 128 { 4 } else { 0 })
	if self.avail_len() < total { return wait_result() }

	length := self.read_length(short_len)
	if length == null { return self.fail_limit() }
	if nonminimal_length(short_len, length) {
		return self.fail_text("nonminimal payload length")
	}

	opcode := b0 % 16
	rsv1 := (b0 / 64) % 2 == 1

	if not is_control_opcode(opcode) {
		lim := self.accept_data_header(opcode, length, rsv1 and self.deflate)
		if lim != null { return lim }
	}

	self.begin_payload(b0, length, total, ext)
	return null
}

fn var WsDecoder.sink(x UInt8, to_control Bool) Void {
	if to_control {
		self.control.append(x)
	} else {
		self.message.append(x)
	}
}

fn var WsDecoder.append_plain(take Int, to_control Bool) Void {
	slice := self.input.view(self.start, self.start + take).clone()

	if to_control {
		self.control.append_bytes(slice)
	} else {
		self.message.append_bytes(slice)
	}
}

fn var WsDecoder.append_unmasked(take Int, to_control Bool) Void {
	var phase = self.mask_pos % 4
	var i = 0

	while i < take {
		self.sink((self.byte_at(i) ^ self.key.at(phase)).to_uint8() or 0, to_control)
		phase = (phase + 1) % 4
		i += 1
	}

	self.mask_pos = phase
}

fn var WsDecoder.append_masked(take Int, to_control Bool) Void {
	if not self.masked {
		self.append_plain(take, to_control)
		return
	}

	self.append_unmasked(take, to_control)
}

fn WsDecoder.close_event(payload Bytes) WsPollResult {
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
		max_opt Int? := if self.has_limit { self.limit } else { null }
		inf := zlib_ws_inflate(data, max_opt)

		if inf.is_error() {
			ek := inf.err().kind.clone() or ""
			return corrupt_result(ek == "EOVERFLOW")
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
		self.append_masked(take, self.opcode >= WS_OP_CLOSE)
		self.remaining -= take
		self.start += take
	}

	if self.remaining > 0 { return wait_result() }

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

// A decoder for a connection: `limit` bounds a message when `has_limit`.
export fn new_decoder(server, deflate, has_limit Bool, limit Int) WsDecoder {
	return WsDecoder(
		server: server, deflate: deflate, has_limit: has_limit,
		limit: if has_limit { limit } else { I64_MAX }, input: BytesBuilder(), start: 0,
		stage: STAGE_HEADER, opcode: 0, fin: false, masked: false,
		key: MaskKey(k0: 0, k1: 0, k2: 0, k3: 0), remaining: 0, mask_pos: 0,
		control: BytesBuilder(), message_phase: PHASE_NONE, msg_kind: WS_OP_BINARY,
		compressed: false, wire_len: 0, message: BytesBuilder()
	)
}

fn wait_result() WsPollResult {
	return WsPollResult(status: POLL_WAIT, event: null, err: null)
}

fn event_result(move event WsEvent) WsPollResult {
	return WsPollResult(status: POLL_EVENT, event: event, err: null)
}

fn error_result(move err WsDecError) WsPollResult {
	return WsPollResult(status: POLL_ERROR, event: null, err: err)
}

fn append_reason(existing, addition String) String {
	if existing.is_empty() { return addition.clone() }
	return f"{existing}, {addition}"
}

fn control_reasons(b1 Int, fin Bool) String {
	var reasons = ""
	if (b1 % 128) > WS_MAX_CONTROL {
		reasons = append_reason(reasons, "len > 125 for control")
	}
	if not fin { reasons = append_reason(reasons, "FIN not set on control") }
	return reasons
}

// Joins two lists of reasons, skipping an empty `more`.
fn join_reasons(reasons, more String) String {
	if more.is_empty() { return reasons.clone() }
	return append_reason(reasons, more)
}

// The number of extended length bytes a 7-bit length field announces.
fn length_ext_bytes(short_len Int) Int {
	if short_len == 126 { return 2 }
	if short_len == 127 { return 8 }

	return 0
}

fn nonminimal_length(short_len, length Int) Bool {
	return (short_len == 126 and length < 126) or (short_len == 127 and length < 65536)
}

fn corrupt_result(overflow Bool) WsPollResult {
	return error_result(WsDecError(
		kind: if overflow { DEC_ERR_OVERFLOW } else { DEC_ERR_CORRUPT }, text: "",
		body: false, reply_close: false
	))
}
