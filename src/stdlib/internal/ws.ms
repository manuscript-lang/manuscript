// ms: allow_effect ffi

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	CInt, CSize, ConstPtr, Ptr, bytes_ptr, c_size, const_pointer_to from "@std/c.ms",
	is_valid from "@std/data/utf8.ms",
	HttpHeaders from "@std/net/http.ms",
	TlsOptions from "@std/net/tls.ms",
	RawWebSocketMessage from "@std/net/websocket.ms",
	Duration, nanoseconds from "@std/time.ms",

	msrt_bytes_from_ptr from "@std/internal/c_bytes.ms",
	zlib_ws_deflate, zlib_ws_inflate from "@std/internal/compress.ms",
	NativeExchange,
	msstd_http_exchange_headers,
	msstd_http_exchange_hijack,
	msstd_http_exchange_hijacked,
	msstd_http_exchange_method,
	msstd_http_exchange_reject_upgrade,
	msstd_http_exchange_take_leftover,
	msstd_http_exchange_upgrade_flags from "@std/internal/http.ms",
	msrt_bits_bit_xor from "@std/internal/math.ms",
	NativeConnection,
	NativeNetwork,
	msstd_net_connection_alias,
	msstd_net_connection_close,
	msstd_net_connection_is_closed,
	msstd_net_connection_read,
	msstd_net_connection_write_bytes,
	msstd_net_network_connect,
	msstd_net_network_connect_tls_config from "@std/internal/net.ms",
	ParsedWsUrl,
	ws_accept_request,
	ws_build_client_request,
	ws_check_response,
	ws_generate_key,
	ws_handshake_headers_valid,
	ws_parse_response_head,
	ws_parse_url,
	ws_rejected_response,
	ws_valid_token from "@std/internal/ws_handshake.ms",
)

WS_OP_CONT := 0
WS_OP_TEXT := 1
WS_OP_BINARY := 2
WS_OP_CLOSE := 8
WS_OP_PING := 9
WS_OP_PONG := 10
WS_MAX_CONTROL := 125
WS_CLOSE_NORMAL := 1000
WS_CLOSE_GOING_AWAY := 1001
WS_CLOSE_PROTOCOL_ERROR := 1002
WS_CLOSE_UNSUPPORTED := 1003
WS_CLOSE_NO_STATUS := 1005
WS_CLOSE_ABNORMAL := 1006
WS_CLOSE_INVALID_PAYLOAD := 1007
WS_CLOSE_POLICY := 1008
WS_CLOSE_MESSAGE_TOO_BIG := 1009
WS_CLOSE_MANDATORY_EXT := 1010
WS_CLOSE_INTERNAL := 1011
WS_CLOSE_SERVICE_RESTART := 1012
WS_CLOSE_TRY_AGAIN := 1013
WS_CLOSE_TLS := 1015
WS_CONTROL_WRITE_NS := 1000000000
WS_CLOSE_WRITE_NS := 100000000
WS_HEAD_LIMIT := 1048576
I64_MAX := 9223372036854775807

fn ws_truncated_text() String {
	return "connection closed before the exchange completed"
}

STATUS_OK := 0
STATUS_EINVAL := 1
STATUS_EOVERFLOW := 3
STATUS_EBADMSG := 4
STATUS_EBADF := 10
STATUS_EIO := 11
STATUS_ETIMEDOUT := 13
STAGE_HEADER := 0
STAGE_PAYLOAD := 1
PHASE_NONE := 0
PHASE_MORE := 1
PHASE_FINAL := 2
POLL_WAIT := 0
POLL_EVENT := 1
POLL_ERROR := 2
EV_MESSAGE := 0
EV_PING := 1
EV_PONG := 2
EV_CLOSE := 3
DEC_ERR_PROTOCOL := 0
DEC_ERR_LIMIT := 1
DEC_ERR_INVALID_PAYLOAD := 2
DEC_ERR_OVERFLOW := 3
DEC_ERR_CORRUPT := 4

extern fn RAND_bytes(buf Ptr[Void], num CInt) CInt

extern fn malloc(size CSize) Ptr[Void]?

extern fn calloc(count, size CSize) Ptr[Void]?

extern fn free(ptr Ptr[Void]?) Void

extern fn memcpy(dst Ptr[Void], src ConstPtr[Void], n CSize) Ptr[Void]?

extern fn ms_http_mutex_new() Ptr[Void]?

extern fn ms_http_mutex_free(mutex Ptr[Void]) Void

extern fn ms_http_mutex_lock(mutex Ptr[Void]) Void

extern fn ms_http_mutex_unlock(mutex Ptr[Void]) Void

extern fn ms_sys_monotonic_ns() Int

extern fn msrt_shield_enter() Void

extern fn msrt_shield_exit() Void

extern type WsQueueNode {
	buf Ptr[UInt8]?
	len Int
	next Ptr[WsQueueNode]?
}

extern type WsShared {
	lock Ptr[Void]?
	refs, handles Int
	client Bool
	closed, failed, reading, flushing Int
	write_kind Int
	write_err_ptr Ptr[UInt8]?
	write_err_len Int
	head, tail Ptr[WsQueueNode]?
}

extern type WsGuardSlot {
	shared Ptr[WsShared]?
}

type ShieldGuard {
	active Bool
}

fn move ShieldGuard.close() Void! {
	if self.active {
		self.active = false
		msrt_shield_exit()
	}
}

type ReadGuard {
	active Bool
	shared Ptr[WsShared]?
}

fn move ReadGuard.close() Void! {
	sh := self.shared
	self.shared = null

	if self.active and sh != null {
		self.active = false

		lock := sh.read().lock

		if lock != null {
			ms_http_mutex_lock(lock)

			var s = sh.read()
			s.reading = 0
			store_shared(sh, s)
			ms_http_mutex_unlock(lock)
		}
	}
}

type FlushGuard {
	active Bool
	shared Ptr[WsShared]?
}

fn move FlushGuard.close() Void! {
	sh := self.shared
	self.shared = null

	if self.active and sh != null {
		self.active = false

		lock := sh.read().lock

		if lock != null {
			ms_http_mutex_lock(lock)

			var s = sh.read()
			drain_queue_nodes(s.head)
			s.head = null
			s.tail = null
			s.flushing = 0
			if s.write_kind == STATUS_OK {
				s.write_kind = STATUS_EBADF
			}
			store_shared(sh, s)
			ms_http_mutex_unlock(lock)
		}
	}
}

export type WsExchangeRef {
	slot Ptr[WsGuardSlot]?
}

export type WsExchangeGuard {
	exchange NativeExchange
	slot Ptr[WsGuardSlot]?
}

fn move WsExchangeGuard.close() Void! {
	slot := self.slot
	self.slot = null

	if slot != null {
		sh := slot.read().shared

		if sh != null {
			close_hijacked(sh, self.exchange)
			ws_shared_release(sh)
		}

		free(slot)
	}
}

export type NativeWebSocket {
	conn NativeConnection
	client, compress, has_limit Bool
	max_message_bytes Int
	subprotocol String
	leftover Bytes
	shared Ptr[WsShared]?
}

fn move NativeWebSocket.close() Void! {
	sh := self.shared
	self.shared = null
	if sh != null { ws_shared_release_handle(sh, self.conn) }
}

type WsEvent {
	kind Int
	text Bool
	code Int
	data Bytes
}

type WsDecError {
	kind Int
	text String
	body, reply_close Bool
}

type WsPollResult {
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
	key0, key1, key2, key3, remaining, mask_pos Int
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
	return WsPollResult(
		status: POLL_ERROR,
		event: null,
		err: WsDecError(
			kind: DEC_ERR_PROTOCOL,
			text: text.clone(),
			body: self.message_phase != PHASE_NONE,
			reply_close: false,
		),
	)
}

fn WsDecoder.fail_limit() WsPollResult {
	return WsPollResult(
		status: POLL_ERROR,
		event: null,
		err: WsDecError(
			kind: DEC_ERR_LIMIT,
			text: "",
			body: self.message_phase != PHASE_NONE,
			reply_close: true,
		),
	)
}

fn WsDecoder.check_first_two(b0, b1 Int) WsPollResult? {
	var reasons = ""
	opcode := b0 % 16
	fin := (b0 / 128) % 2 == 1
	rsv1 := (b0 / 64) % 2 == 1
	rsv2 := (b0 / 32) % 2 == 1
	rsv3 := (b0 / 16) % 2 == 1
	masked := b1 >= 128
	if rsv1 and (not self.deflate or (opcode != WS_OP_TEXT and opcode != WS_OP_BINARY)) {
		reasons = append_reason(reasons, "RSV1 set")
	}
	if rsv2 { reasons = append_reason(reasons, "RSV2 set") }
	if rsv3 { reasons = append_reason(reasons, "RSV3 set") }

	if is_control_opcode(opcode) {
		if (b1 % 128) > WS_MAX_CONTROL {
			reasons = append_reason(reasons, "len > 125 for control")
		}
		if not fin { reasons = append_reason(reasons, "FIN not set on control") }
	} else if opcode == WS_OP_TEXT or opcode == WS_OP_BINARY {
		if self.message_phase == PHASE_MORE {
			reasons = append_reason(reasons, "data before FIN")
		}
	} else if opcode == WS_OP_CONT {
		if self.message_phase != PHASE_MORE {
			reasons = append_reason(reasons, "continuation after FIN")
		}
	} else {
		reasons = append_reason(reasons, f"bad opcode {opcode}")
	}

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

fn var WsDecoder.step_header() WsPollResult? {
	avail := self.avail_len()
	if avail < 2 { return WsPollResult(status: POLL_WAIT, event: null, err: null) }

	b0 := self.byte_at(0)
	b1 := self.byte_at(1)
	bad := self.check_first_two(b0, b1)
	if bad != null { return bad }

	short_len := b1 % 128
	masked := b1 >= 128
	ext := if short_len == 126 {
		2
	} else if short_len == 127 {
		8
	} else {
		0
	}
	total := 2 + ext + (if masked { 4 } else { 0 })
	if avail < total { return WsPollResult(status: POLL_WAIT, event: null, err: null) }

	var length = short_len

	if short_len == 126 {
		length = self.byte_at(2) * 256 + self.byte_at(3)
	} else if short_len == 127 {
		if self.byte_at(2) >= 128 { return self.fail_limit() }

		length = 0

		var i = 0

		while i < 8 {
			length = length * 256 + self.byte_at(2 + i)
			i += 1
		}
	}

	if (short_len == 126 and length < 126) or (short_len == 127 and length < 65536) {
		return self.fail_text("nonminimal payload length")
	}

	opcode := b0 % 16
	fin := (b0 / 128) % 2 == 1
	rsv1 := (b0 / 64) % 2 == 1

	if not is_control_opcode(opcode) {
		lim := self.accept_data_header(opcode, length, rsv1 and self.deflate)
		if lim != null { return lim }
	}

	if opcode == WS_OP_TEXT or opcode == WS_OP_BINARY or opcode == WS_OP_CONT {
		self.message_phase = if fin { PHASE_FINAL } else { PHASE_MORE }
	}
	self.opcode = opcode
	self.fin = fin
	self.masked = masked

	if masked {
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
	return null
}

fn var WsDecoder.append_masked(take Int, to_control Bool) Void {
	if not self.masked {
		slice := self.input.view(self.start, self.start + take).clone()

		if to_control {
			self.control.append_bytes(slice)
		} else {
			self.message.append_bytes(slice)
		}

		return
	}

	var phase = self.mask_pos % 4
	var i = 0

	while i < take {
		kb := if phase == 0 {
			self.key0
		} else if phase == 1 {
			self.key1
		} else if phase == 2 {
			self.key2
		} else {
			self.key3
		}
		x := msrt_bits_bit_xor(self.byte_at(i), kb).to_uint8() or 0

		if to_control {
			self.control.append(x)
		} else {
			self.message.append(x)
		}

		phase = (phase + 1) % 4
		i += 1
	}

	self.mask_pos = phase
}

fn var WsDecoder.control_event() WsPollResult {
	payload := self.control.drain()

	if self.opcode == WS_OP_CLOSE {
		plen := payload.length()
		if plen == 0 {
			return WsPollResult(
				status: POLL_EVENT,
				event: WsEvent(
					kind: EV_CLOSE,
					text: false,
					code: WS_CLOSE_NO_STATUS,
					data: Bytes([]),
				),
				err: null,
			)
		}
		if plen == 1 {
			return self.fail_text("close payload has one byte")
		}

		code := payload.get(0).to_int() * 256 + payload.get(1).to_int()
		if not valid_received_close_code(code) {
			return self.fail_text(f"bad close code {code}")
		}

		reason := payload.view(2, plen).clone()
		if not is_valid(reason) {
			return WsPollResult(
				status: POLL_ERROR,
				event: null,
				err: WsDecError(
					kind: DEC_ERR_INVALID_PAYLOAD,
					text: "",
					body: self.message_phase != PHASE_NONE,
					reply_close: false,
				),
			)
		}

		return WsPollResult(
			status: POLL_EVENT,
			event: WsEvent(
				kind: EV_CLOSE,
				text: false,
				code: code,
				data: reason,
			),
			err: null,
		)
	}

	return WsPollResult(
		status: POLL_EVENT,
		event: WsEvent(
			kind: if self.opcode == WS_OP_PING { EV_PING } else { EV_PONG },
			text: false,
			code: 0,
			data: payload,
		),
		err: null,
	)
}

fn var WsDecoder.finish_message() WsPollResult {
	self.message_phase = PHASE_NONE

	var data = self.message.drain()

	if self.compressed {
		max_opt Int? := if self.has_limit { self.limit } else { null }
		inf := zlib_ws_inflate(data, max_opt)

		if inf.is_error() {
			ek := inf.err().kind.clone() or ""
			return WsPollResult(
				status: POLL_ERROR,
				event: null,
				err: WsDecError(
					kind: if ek == "EOVERFLOW" { DEC_ERR_OVERFLOW } else { DEC_ERR_CORRUPT },
					text: "",
					body: false,
					reply_close: false,
				),
			)
		}

		data = inf.get()
	}

	return WsPollResult(
		status: POLL_EVENT,
		event: WsEvent(
			kind: EV_MESSAGE,
			text: self.msg_kind == WS_OP_TEXT,
			code: 0,
			data: data,
		),
		err: null,
	)
}

fn var WsDecoder.step_payload() WsPollResult? {
	avail := self.avail_len()
	take := if avail < self.remaining { avail } else { self.remaining }

	if take > 0 {
		self.append_masked(take, self.opcode >= WS_OP_CLOSE)
		self.remaining -= take
		self.start += take
	}

	if self.remaining > 0 {
		return WsPollResult(status: POLL_WAIT, event: null, err: null)
	}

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

fn to_cint(value Int) CInt {
	return value.to_int32() or 0
}

fn to_csize(value Int) CSize {
	positive := if value > 0 { value } else { 0 }
	return positive.to_uint64() or 0
}

fn store_shared(dst Ptr[WsShared], value WsShared) Void {
	void memcpy(dst, const_pointer_to(value), to_csize(c_size[WsShared]()))
}

fn store_node(dst Ptr[WsQueueNode], value WsQueueNode) Void {
	void memcpy(dst, const_pointer_to(value), to_csize(c_size[WsQueueNode]()))
}

fn store_slot(dst Ptr[WsGuardSlot], value WsGuardSlot) Void {
	void memcpy(dst, const_pointer_to(value), to_csize(c_size[WsGuardSlot]()))
}

fn lock_of(shared Ptr[WsShared]) Ptr[Void]? {
	return shared.read().lock
}

fn alloc_c_bytes(data Bytes) Ptr[UInt8]? {
	n := data.length()
	sz := if n > 0 { n } else { 1 }
	raw := malloc(to_csize(sz))
	if raw == null { return null }

	if n > 0 { void memcpy(raw, bytes_ptr(data), to_csize(n)) }

	u8 Ptr[UInt8] := raw
	return u8
}

fn free_u8(ptr Ptr[UInt8]?) Void {
	if ptr != null {
		p Ptr[UInt8] := ptr
		free(p)
	}
}

fn free_node(node Ptr[WsQueueNode]) Void {
	n := node.read()
	free_u8(n.buf)
	free(node)
}

fn drain_queue_nodes(head Ptr[WsQueueNode]?) Void {
	var cur = head

	while cur != null {
		c := cur
		if c == null { break }

		next := c.read().next
		free_node(c)
		cur = next
	}
}

fn alloc_queue_node(data Bytes) Ptr[WsQueueNode]? {
	raw := malloc(to_csize(c_size[WsQueueNode]()))
	if raw == null { return null }

	buf := alloc_c_bytes(data)

	if buf == null {
		free(raw)
		return null
	}

	ptr Ptr[WsQueueNode] := raw
	store_node(ptr, WsQueueNode(buf: buf, len: data.length(), next: null))
	return ptr
}

fn err_str_from_c(ptr Ptr[UInt8]?, len Int) String {
	if ptr == null or len <= 0 { return "failed" }
	return msrt_bytes_from_ptr(ptr.as_const(), len).decode_utf8() or "failed"
}

fn error_from_kind(kind Int, msg String) Error {
	if kind == STATUS_EBADF { return Error("resource is closed", kind: "EBADF") }
	if kind == STATUS_EINVAL { return Error("invalid input", kind: "EINVAL") }
	if kind == STATUS_EOVERFLOW { return Error("limit exceeded", kind: "EOVERFLOW") }
	if kind == STATUS_EBADMSG { return Error("invalid data", kind: "EBADMSG") }
	if kind == STATUS_ETIMEDOUT { return Error("operation timed out", kind: "ETIMEDOUT") }

	return Error(if msg.is_empty() { "failed" } else { msg.clone() }, kind: "EIO")
}

fn ws_shared_new(client Bool) Ptr[WsShared]? {
	lock := ms_http_mutex_new()
	if lock == null { return null }

	raw := calloc(1, to_csize(c_size[WsShared]()))

	if raw == null {
		ms_http_mutex_free(lock)
		return null
	}

	sh Ptr[WsShared] := raw
	store_shared(
		sh,
		WsShared(
			lock: lock,
			refs: 1,
			handles: 1,
			client: client,
			closed: 0,
			failed: 0,
			reading: 0,
			flushing: 0,
			write_kind: STATUS_OK,
			write_err_ptr: null,
			write_err_len: 0,
			head: null,
			tail: null,
		),
	)
	return sh
}

fn ws_shared_release(sh Ptr[WsShared]) Void {
	lock := lock_of(sh)

	if lock == null {
		free(sh)
		return
	}

	ms_http_mutex_lock(lock)

	var s = sh.read()
	s.refs -= 1

	rem := s.refs
	store_shared(sh, s)
	ms_http_mutex_unlock(lock)

	if rem == 0 {
		final_s := sh.read()
		drain_queue_nodes(final_s.head)
		free_u8(final_s.write_err_ptr)
		ms_http_mutex_free(lock)
		free(sh)
	}
}

fn ws_shared_release_handle(sh Ptr[WsShared], conn NativeConnection) Void {
	lock := lock_of(sh)
	if lock == null { return }

	ms_http_mutex_lock(lock)

	var s = sh.read()
	s.handles -= 1

	last := s.handles == 0
	store_shared(sh, s)
	ms_http_mutex_unlock(lock)
	if last { ws_close_session(sh, conn) }
	ws_shared_release(sh)
}

fn close_hijacked(sh Ptr[WsShared], exchange NativeExchange) Void {
	if conn := msstd_http_exchange_hijacked(exchange) {
		if conn != null { ws_close_session(sh, conn) }
	}
}

export fn ws_guard_new(move exchange NativeExchange) WsExchangeGuard {
	raw := calloc(1, to_csize(c_size[WsGuardSlot]()))

	if raw != null {
		slot Ptr[WsGuardSlot] := raw
		return WsExchangeGuard(exchange: exchange, slot: slot)
	}

	return WsExchangeGuard(exchange: exchange, slot: null)
}

export fn ws_guard_ptr(guard WsExchangeGuard) WsExchangeRef {
	return WsExchangeRef(slot: guard.slot)
}

export fn ws_guard_close_now(ws_ref WsExchangeRef, exchange NativeExchange) Void {
	slot := ws_ref.slot
	if slot == null { return }

	sh := slot.read().shared
	if sh != null { close_hijacked(sh, exchange) }
}

fn ws_guard_attach(ws_ref WsExchangeRef, sh Ptr[WsShared]) Void {
	slot := ws_ref.slot
	if slot == null { return }

	lock := lock_of(sh)
	if lock == null { return }

	ms_http_mutex_lock(lock)

	var s = sh.read()
	s.refs += 1
	store_shared(sh, s)
	ms_http_mutex_unlock(lock)
	store_slot(slot, WsGuardSlot(shared: sh))
}

fn is_control_opcode(opcode Int) Bool {
	return opcode == WS_OP_CLOSE or opcode == WS_OP_PING or opcode == WS_OP_PONG
}

fn append_reason(existing, addition String) String {
	if existing.is_empty() { return addition.clone() }
	return f"{existing}, {addition}"
}

fn valid_received_close_code(code Int) Bool {
	if code >= 3000 and code <= 4999 { return true }
	return (
		code == WS_CLOSE_NORMAL
		or code == WS_CLOSE_GOING_AWAY
		or code == WS_CLOSE_PROTOCOL_ERROR
		or code == WS_CLOSE_UNSUPPORTED
		or code == WS_CLOSE_INVALID_PAYLOAD
		or code == WS_CLOSE_POLICY
		or code == WS_CLOSE_MESSAGE_TOO_BIG
		or code == WS_CLOSE_MANDATORY_EXT
		or code == WS_CLOSE_INTERNAL
		or code == WS_CLOSE_SERVICE_RESTART
		or code == WS_CLOSE_TRY_AGAIN
	)
}

fn close_name(code Int) String {
	if code == WS_CLOSE_NORMAL { return " (normal)" }
	if code == WS_CLOSE_GOING_AWAY { return " (going away)" }
	if code == WS_CLOSE_PROTOCOL_ERROR { return " (protocol error)" }
	if code == WS_CLOSE_UNSUPPORTED { return " (unsupported data)" }
	if code == WS_CLOSE_NO_STATUS { return " (no status)" }
	if code == WS_CLOSE_ABNORMAL { return " (abnormal closure)" }
	if code == WS_CLOSE_INVALID_PAYLOAD { return " (invalid payload data)" }
	if code == WS_CLOSE_POLICY { return " (policy violation)" }
	if code == WS_CLOSE_MESSAGE_TOO_BIG { return " (message too big)" }
	if code == WS_CLOSE_MANDATORY_EXT { return " (mandatory extension missing)" }
	if code == WS_CLOSE_INTERNAL { return " (internal server error)" }
	if code == WS_CLOSE_TLS { return " (TLS handshake error)" }

	return ""
}

fn ws_close_error_text(code Int, reason Bytes) String {
	cname := close_name(code)
	base := f"websocket: close {code}{cname}"
	if reason.is_empty() { return base }

	rtext := reason.decode_utf8() or ""
	return f"{base}: {rtext}"
}

fn ws_format_close(code Int, reason Bytes) Bytes {
	if code == WS_CLOSE_NO_STATUS { return Bytes([]) }

	var out = BytesBuilder()
	out.append((code / 256 % 256).to_uint8() or 0)
	out.append((code % 256).to_uint8() or 0)
	out.append_bytes(reason)
	return out.build()
}

fn ws_protocol_error_payload(message String) Bytes {
	raw := ws_format_close(WS_CLOSE_PROTOCOL_ERROR, message.view_bytes())
	if raw.length() > WS_MAX_CONTROL {
		return raw.view(0, WS_MAX_CONTROL).clone()
	}

	return raw
}

fn append_frame(
	var out BytesBuilder,
	opcode Int,
	fin,
	rsv1 Bool,
	payload Bytes,
	masked Bool,
	k0,
	k1,
	k2,
	k3 Int,
) Void {
	b0 := opcode % 16 + (if fin { 128 } else { 0 }) + (if rsv1 { 64 } else { 0 })
	mask_bit := if masked { 128 } else { 0 }
	plen := payload.length()
	out.append(b0.to_uint8() or 0)

	if plen < 126 {
		out.append((mask_bit + plen).to_uint8() or 0)
	} else if plen <= 65535 {
		out.append((mask_bit + 126).to_uint8() or 0)
		out.append((plen / 256 % 256).to_uint8() or 0)
		out.append((plen % 256).to_uint8() or 0)
	} else {
		out.append((mask_bit + 127).to_uint8() or 0)
		out.append_int64_be(plen)
	}

	if not masked {
		out.append_bytes(payload)
		return
	}

	out.append(k0.to_uint8() or 0)
	out.append(k1.to_uint8() or 0)
	out.append(k2.to_uint8() or 0)
	out.append(k3.to_uint8() or 0)

	var i = 0

	while i < plen {
		m := i % 4
		kb := if m == 0 {
			k0
		} else if m == 1 {
			k1
		} else if m == 2 {
			k2
		} else {
			k3
		}
		out.append(msrt_bits_bit_xor(payload.get(i).to_int(), kb).to_uint8() or 0)
		i += 1
	}
}

type MaskKey {
	k0, k1, k2, k3 Int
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
		k0: raw.get(0).to_int(),
		k1: raw.get(1).to_int(),
		k2: raw.get(2).to_int(),
		k3: raw.get(3).to_int(),
	)
}

fn ws_encode_control(opcode Int, payload Bytes, masked Bool) Bytes? {
	if payload.length() > WS_MAX_CONTROL { return null }

	var k0 = 0
	var k1 = 0
	var k2 = 0
	var k3 = 0

	if masked {
		k := new_mask_key()
		if k == null { return null }

		k0 = k.k0
		k1 = k.k1
		k2 = k.k2
		k3 = k.k3
	}

	var out = BytesBuilder()
	append_frame(out, opcode, true, false, payload, masked, k0, k1, k2, k3)
	return out.build()
}

fn ws_encode_message(opcode Int, payload Bytes, masked, compress Bool) Bytes? {
	body := if compress { zlib_ws_deflate(payload) } else { payload.clone() }
	var k0 = 0
	var k1 = 0
	var k2 = 0
	var k3 = 0

	if masked {
		k := new_mask_key()
		if k == null { return null }

		k0 = k.k0
		k1 = k.k1
		k2 = k.k2
		k3 = k.k3
	}

	var out = BytesBuilder()
	append_frame(out, opcode, true, compress, body, masked, k0, k1, k2, k3)
	return out.build()
}

fn map_write_error(err Error, on_timeout String) Error {
	kind := err.kind.clone() or ""
	if kind == "EBADF" { return Error("resource is closed", kind: "EBADF") }
	if kind == "EINVAL" { return Error("invalid input", kind: "EINVAL") }

	if kind == "ETIMEDOUT" {
		if not on_timeout.is_empty() { return Error(on_timeout.clone(), kind: "EIO") }
		return Error("operation timed out", kind: "ETIMEDOUT")
	}

	if kind == "EIO" { return Error(err.message.clone(), kind: "EIO") }
	if kind == "EAGAIN" { return Error("operation unavailable", kind: "EIO") }
	if kind == "EBADMSG" { return Error("invalid data", kind: "EIO") }

	return Error("limit exceeded", kind: "EIO")
}

fn kind_code_of(err Error) Int {
	kind := err.kind.clone() or ""
	if kind == "EBADF" { return STATUS_EBADF }
	if kind == "EINVAL" { return STATUS_EINVAL }
	if kind == "ETIMEDOUT" { return STATUS_ETIMEDOUT }
	if kind == "EOVERFLOW" { return STATUS_EOVERFLOW }
	if kind == "EBADMSG" { return STATUS_EBADMSG }

	return STATUS_EIO
}

fn remember_write_fault(sh Ptr[WsShared], kind Int, msg String) Void {
	lock := lock_of(sh)
	if lock == null { return }

	msg_ptr := if kind == STATUS_EIO { alloc_c_bytes(msg.to_bytes()) } else { null }
	ms_http_mutex_lock(lock)

	var s = sh.read()
	free_u8(s.write_err_ptr)
	s.write_kind = kind
	s.write_err_ptr = msg_ptr
	s.write_err_len = if msg_ptr != null { msg.to_bytes().length() } else { 0 }
	drain_queue_nodes(s.head)
	s.head = null
	s.tail = null
	s.flushing = 0
	store_shared(sh, s)
	ms_http_mutex_unlock(lock)
}

fn ws_mark_close_sent(sh Ptr[WsShared]) Void {
	lock := lock_of(sh)
	if lock == null { return }

	sent := "websocket: close sent"
	msg_ptr := alloc_c_bytes(sent.to_bytes())
	ms_http_mutex_lock(lock)

	var s = sh.read()
	free_u8(s.write_err_ptr)
	s.write_kind = STATUS_EIO
	s.write_err_ptr = msg_ptr
	s.write_err_len = if msg_ptr != null { sent.to_bytes().length() } else { 0 }
	store_shared(sh, s)
	ms_http_mutex_unlock(lock)
}

fn next_queued_chunk(sh Ptr[WsShared]) Bytes? {
	lock := lock_of(sh)
	if lock == null { return null }

	ms_http_mutex_lock(lock)

	var s = sh.read()
	head := s.head

	if head == null {
		s.flushing = 0
		store_shared(sh, s)
		ms_http_mutex_unlock(lock)
		return null
	}

	node := head.read()
	s.head = node.next
	if s.head == null { s.tail = null }
	store_shared(sh, s)
	ms_http_mutex_unlock(lock)

	bptr := node.buf
	var chunk = Bytes([])
	if bptr != null {
		if node.len > 0 {
			chunk = msrt_bytes_from_ptr(bptr.as_const(), node.len)
		}
	}
	free_node(head)
	return chunk
}

fn ws_session_write(
	sh Ptr[WsShared],
	conn NativeConnection,
	wire Bytes,
	timeout_ns Int,
	on_timeout String,
) Void! {
	node := alloc_queue_node(wire)
	if node == null { return error(Error("out of memory", kind: "EIO")) }

	lock := lock_of(sh)

	if lock == null {
		free_node(node)
		return error(Error("resource is closed", kind: "EBADF"))
	}

	ms_http_mutex_lock(lock)

	var s = sh.read()

	if s.write_kind != STATUS_OK {
		sticky := error_from_kind(
			s.write_kind,
			err_str_from_c(s.write_err_ptr, s.write_err_len),
		)
		ms_http_mutex_unlock(lock)
		free_node(node)
		return error(sticky)
	}

	tail := s.tail

	if tail == null {
		s.head = node
	} else {
		var t = tail.read()
		t.next = node
		store_node(tail, t)
	}

	s.tail = node

	busy := s.flushing != 0
	s.flushing = 1
	store_shared(sh, s)
	ms_http_mutex_unlock(lock)
	if busy { return ok() }

	var guard = FlushGuard(shared: sh, active: true)
	budget Duration? := if timeout_ns >= 0 { nanoseconds(timeout_ns) } else { null }

	while true {
		chunk := next_queued_chunk(sh)

		if chunk == null {
			guard.active = false
			return ok()
		}

		res := msstd_net_connection_write_bytes(conn, chunk, budget)

		if res.is_error() {
			mapped := map_write_error(res.err(), on_timeout)
			remember_write_fault(sh, kind_code_of(mapped), mapped.message.clone())
			guard.active = false
			return error(mapped)
		}
	}
}

fn ws_session_ended(sh Ptr[WsShared], conn NativeConnection) Bool {
	s := sh.read()
	return s.closed != 0 or s.failed != 0 or msstd_net_connection_is_closed(conn)
}

fn ws_session_fail(sh Ptr[WsShared], conn NativeConnection) Void {
	lock := lock_of(sh)

	if lock != null {
		ms_http_mutex_lock(lock)

		var s = sh.read()
		s.failed = 1
		store_shared(sh, s)
		ms_http_mutex_unlock(lock)
	}

	msstd_net_connection_close(conn)
}

fn ws_close_session(sh Ptr[WsShared], conn NativeConnection) Void {
	lock := lock_of(sh)
	if lock == null { return }

	ms_http_mutex_lock(lock)

	var s = sh.read()

	if s.closed != 0 {
		ms_http_mutex_unlock(lock)
		return
	}

	client := s.client
	s.closed = 1
	store_shared(sh, s)
	ms_http_mutex_unlock(lock)
	msrt_shield_enter()

	_shield := ShieldGuard(active: true)

	if not msstd_net_connection_is_closed(conn) {
		payload := ws_format_close(WS_CLOSE_NORMAL, Bytes([]))
		frame := ws_encode_control(WS_OP_CLOSE, payload, client)

		if frame != null {
			void ws_session_write(sh, conn, frame, WS_CLOSE_WRITE_NS, "")
			ws_mark_close_sent(sh)
		}
	}

	msstd_net_connection_close(conn)
}

fn ws_session_control(
	sh Ptr[WsShared],
	conn NativeConnection,
	client Bool,
	opcode Int,
	payload Bytes,
	timeout_ns Int,
	on_timeout String,
) Void! {
	frame := ws_encode_control(opcode, payload, client)
	if frame == null { return error(Error("invalid input", kind: "EINVAL")) }

	ws_session_write(sh, conn, frame, timeout_ns, on_timeout)?
	if opcode == WS_OP_CLOSE { ws_mark_close_sent(sh) }
}

fn ws_send_close(
	sh Ptr[WsShared],
	conn NativeConnection,
	client Bool,
	code Int,
	reason Bytes,
	timeout_ns Int,
) Void {
	payload := ws_format_close(code, reason)
	void ws_session_control(sh, conn, client, WS_OP_CLOSE, payload, timeout_ns, "")
}

export fn ws_decoder_new(native NativeWebSocket) WsDecoder {
	var dec = WsDecoder(
		server: not native.client,
		deflate: native.compress,
		has_limit: native.has_limit,
		limit: if native.has_limit { native.max_message_bytes } else { I64_MAX },
		input: BytesBuilder(),
		start: 0,
		stage: STAGE_HEADER,
		opcode: 0,
		fin: false,
		masked: false,
		key0: 0,
		key1: 0,
		key2: 0,
		key3: 0,
		remaining: 0,
		mask_pos: 0,
		control: BytesBuilder(),
		message_phase: PHASE_NONE,
		msg_kind: WS_OP_BINARY,
		compressed: false,
		wire_len: 0,
		message: BytesBuilder(),
	)
	if not native.leftover.is_empty() { dec.push(native.leftover) }
	return dec
}

export fn ws_session_subprotocol(native NativeWebSocket) String {
	return native.subprotocol.clone()
}

export fn ws_session_share(native NativeWebSocket) NativeWebSocket {
	sh := native.shared

	if sh != null {
		lock := lock_of(sh)

		if lock != null {
			ms_http_mutex_lock(lock)

			var s = sh.read()
			s.handles += 1
			s.refs += 1
			store_shared(sh, s)
			ms_http_mutex_unlock(lock)
		}
	}

	return NativeWebSocket(
		shared: sh,
		conn: msstd_net_connection_alias(native.conn),
		client: native.client,
		compress: native.compress,
		has_limit: native.has_limit,
		max_message_bytes: native.max_message_bytes,
		subprotocol: native.subprotocol.clone(),
		leftover: Bytes([]),
	)
}

export fn ws_session_send(native NativeWebSocket, data Bytes, text Bool) Void! {
	sh := native.shared
	if sh == null or ws_session_ended(sh, native.conn) {
		return error(Error("resource is closed", kind: "EBADF"))
	}
	if native.has_limit and data.length() > native.max_message_bytes {
		return error(Error("limit exceeded", kind: "EOVERFLOW"))
	}
	if text and not is_valid(data) {
		return error(Error("invalid data", kind: "EBADMSG"))
	}

	wire := ws_encode_message(
		if text { WS_OP_TEXT } else { WS_OP_BINARY },
		data,
		native.client,
		native.compress,
	)
	if wire == null {
		return error(Error("no random bytes for the masking key", kind: "EIO"))
	}

	return ws_session_write(sh, native.conn, wire, -1, "")
}

export fn ws_session_ping(native NativeWebSocket, data Bytes) Void! {
	sh := native.shared
	if sh == null or ws_session_ended(sh, native.conn) {
		return error(Error("resource is closed", kind: "EBADF"))
	}

	return ws_session_control(
		sh,
		native.conn,
		native.client,
		WS_OP_PING,
		data,
		WS_CONTROL_WRITE_NS,
		"i/o timeout",
	)
}

fn finish_receive(sh Ptr[WsShared], conn NativeConnection, move cause Error) Error {
	local := sh.read().closed != 0 or msstd_net_connection_is_closed(conn)
	ws_session_fail(sh, conn)
	if local { return Error("resource is closed", kind: "EBADF") }

	return cause
}

fn answer_ping(
	sh Ptr[WsShared],
	conn NativeConnection,
	client,
	body Bool,
	payload Bytes,
) Void! {
	res := ws_session_control(
		sh,
		conn,
		client,
		WS_OP_PONG,
		payload,
		WS_CONTROL_WRITE_NS,
		"",
	)
	if res.is_ok() { return ok() }

	cause := res.err()
	ek := cause.kind.clone() or ""
	if ek == "ETIMEDOUT" or (ek == "EIO" and cause.message == "websocket: close sent") {
		return ok()
	}

	if ek == "EIO" {
		msg := if body { ws_truncated_text() } else { cause.message.clone() }
		return error(finish_receive(sh, conn, Error(msg, kind: "EIO")))
	}

	return error(finish_receive(sh, conn, Error(ws_truncated_text(), kind: "EIO")))
}

fn handle_decode_error(
	sh Ptr[WsShared],
	conn NativeConnection,
	client Bool,
	derr WsDecError,
) Error {
	var cause = Error(ws_truncated_text(), kind: "EIO")

	if derr.kind == DEC_ERR_PROTOCOL {
		payload := ws_protocol_error_payload(derr.text)
		void ws_session_control(
			sh,
			conn,
			client,
			WS_OP_CLOSE,
			payload,
			WS_CONTROL_WRITE_NS,
			"",
		)
		if not derr.body { cause = Error(f"websocket: {derr.text}", kind: "EIO") }
	} else if derr.kind == DEC_ERR_LIMIT {
		if derr.reply_close {
			ws_send_close(
				sh,
				conn,
				client,
				WS_CLOSE_MESSAGE_TOO_BIG,
				Bytes([]),
				WS_CONTROL_WRITE_NS,
			)
		}
		if not derr.body { cause = Error("limit exceeded", kind: "EOVERFLOW") }
	} else if derr.kind == DEC_ERR_INVALID_PAYLOAD {
		ws_send_close(
			sh,
			conn,
			client,
			WS_CLOSE_INVALID_PAYLOAD,
			Bytes([]),
			WS_CONTROL_WRITE_NS,
		)
		cause = Error("invalid data", kind: "EBADMSG")
	} else if derr.kind == DEC_ERR_OVERFLOW {
		cause = Error("limit exceeded", kind: "EOVERFLOW")
	}

	return finish_receive(sh, conn, cause)
}

export fn ws_session_receive(
	native NativeWebSocket,
	var decoder WsDecoder,
) RawWebSocketMessage?! {
	sh := native.shared
	if sh == null or ws_session_ended(sh, native.conn) {
		return error(Error("resource is closed", kind: "EBADF"))
	}

	lock := lock_of(sh)
	if lock == null { return error(Error("resource is closed", kind: "EBADF")) }

	ms_http_mutex_lock(lock)

	var s = sh.read()

	if s.reading != 0 {
		ms_http_mutex_unlock(lock)
		return error(Error("websocket: concurrent receive", kind: "EIO"))
	}

	s.reading = 1
	store_shared(sh, s)
	ms_http_mutex_unlock(lock)

	_rguard := ReadGuard(shared: sh, active: true)

	while true {
		polled := decoder.poll()

		if polled.status == POLL_WAIT {
			got := msstd_net_connection_read(native.conn, null, null)
			body := decoder.in_message()

			if got.is_error() {
				cause := got.err()
				ek := cause.kind.clone() or ""
				if ek == "EBADF" {
					return error(
						finish_receive(
							sh,
							native.conn,
							Error(
								"resource is closed",
								kind: "EBADF",
							),
						)
					)
				}

				if ek == "EIO" {
					msg := if body { ws_truncated_text() } else { cause.message.clone() }
					return error(
						finish_receive(
							sh,
							native.conn,
							Error(msg, kind: "EIO"),
						)
					)
				}

				return error(
					finish_receive(
						sh,
						native.conn,
						Error(ws_truncated_text(), kind: "EIO"),
					)
				)
			}

			chunk := got.get()

			if chunk == null {
				msg := if body {
					ws_truncated_text()
				} else {
					ws_close_error_text(WS_CLOSE_ABNORMAL, "unexpected EOF".to_bytes())
				}
				return error(finish_receive(sh, native.conn, Error(msg, kind: "EIO")))
			}

			decoder.push(chunk)
			continue
		}

		if polled.status == POLL_ERROR {
			derr := polled.err
			if derr != null {
				return error(handle_decode_error(sh, native.conn, native.client, derr))
			}

			return error(
				finish_receive(
					sh,
					native.conn,
					Error(ws_truncated_text(), kind: "EIO"),
				)
			)
		}

		ev := polled.event
		if ev == null { continue }

		if ev.kind == EV_MESSAGE {
			if ev.text and not is_valid(ev.data) {
				lock2 := lock_of(sh)

				if lock2 != null {
					ms_http_mutex_lock(lock2)

					var s2 = sh.read()
					s2.failed = 1
					store_shared(sh, s2)
					ms_http_mutex_unlock(lock2)
				}

				ws_send_close(
					sh,
					native.conn,
					native.client,
					WS_CLOSE_INVALID_PAYLOAD,
					Bytes([]),
					WS_CLOSE_WRITE_NS,
				)
				msstd_net_connection_close(native.conn)
				return error(Error("invalid data", kind: "EBADMSG"))
			}

			return ok(RawWebSocketMessage(data: ev.data.clone(), text: ev.text))
		}

		if ev.kind == EV_PING {
			answer_ping(sh, native.conn, native.client, decoder.in_message(), ev.data)?
			continue
		}

		if ev.kind == EV_PONG { continue }

		ws_send_close(
			sh,
			native.conn,
			native.client,
			ev.code,
			Bytes([]),
			WS_CONTROL_WRITE_NS,
		)

		in_body := decoder.in_message()

		if (
			not in_body
			and (
				ev.code == WS_CLOSE_NORMAL
				or ev.code == WS_CLOSE_GOING_AWAY
			)
		) {
			ws_session_fail(sh, native.conn)
			return ok(null)
		}

		msg := if in_body {
			ws_truncated_text()
		} else {
			ws_close_error_text(ev.code, ev.data)
		}
		return error(finish_receive(sh, native.conn, Error(msg, kind: "EIO")))
	}
}

fn time_left(start, timeout_ns Int) Duration? {
	if timeout_ns < 0 { return null }

	left := timeout_ns - (ms_sys_monotonic_ns() - start)
	return nanoseconds(if left > 0 { left } else { 0 })
}

fn open_session(
	sh Ptr[WsShared],
	move conn NativeConnection,
	client,
	compress,
	has_limit Bool,
	max_bytes Int,
	subprotocol String,
	move leftover Bytes,
) NativeWebSocket {
	return NativeWebSocket(
		shared: sh,
		conn: conn,
		client: client,
		compress: compress,
		has_limit: has_limit,
		max_message_bytes: max_bytes,
		subprotocol: subprotocol.clone(),
		leftover: leftover,
	)
}

fn ws_dial_connect(
	net NativeNetwork,
	parsed ParsedWsUrl,
	tls TlsOptions,
	wait Duration?,
) NativeConnection! {
	if parsed.secure {
		tls_cfg := TlsOptions(
			server_name: parsed.tls_host.clone(),
			roots_pem: tls.roots_pem.clone(),
			certificate_pem: tls.certificate_pem.clone(),
			private_key_pem: tls.private_key_pem.clone(),
			alpn: ["http/1.1"],
			require_client_certificate: tls.require_client_certificate,
		)
		return msstd_net_network_connect_tls_config(
			net,
			parsed.dial_address,
			tls_cfg,
			wait,
		)
	}

	return msstd_net_network_connect(net, parsed.dial_address, wait)
}

export fn ws_dial(
	net NativeNetwork,
	url String,
	headers HttpHeaders,
	subprotocols List[String],
	tls TlsOptions,
	compression Bool,
	max_message_bytes,
	timeout_ns Int?,
) NativeWebSocket! {
	if max_message_bytes != null and max_message_bytes <= 0 {
		return error(Error("invalid input", kind: "EINVAL"))
	}
	if timeout_ns != null and timeout_ns < 0 {
		return error(Error("invalid input", kind: "EINVAL"))
	}

	parsed := ws_parse_url(url)
	if parsed == null { return error(Error("invalid input", kind: "EINVAL")) }

	for proto in subprotocols {
		if not ws_valid_token(proto.view_bytes()) {
			return error(Error("invalid input", kind: "EINVAL"))
		}
	}
	if not ws_handshake_headers_valid(headers) {
		return error(Error("invalid input", kind: "EINVAL"))
	}

	has_timeout := timeout_ns != null
	budget := timeout_ns or -1
	start := ms_sys_monotonic_ns()
	first_wait := time_left(start, if has_timeout { budget } else { -1 })
	conn := ws_dial_connect(net, parsed, tls, first_wait)?
	key_res := ws_generate_key()

	if key_res.is_error() {
		msstd_net_connection_close(conn)
		return error(key_res.err().clone())
	}

	key := key_res.get()
	req := ws_build_client_request(
		parsed.target,
		parsed.authority,
		key,
		subprotocols,
		headers,
		compression,
	)
	wres := msstd_net_connection_write_bytes(
		conn,
		req,
		time_left(start, if has_timeout { budget } else { -1 }),
	)

	if wres.is_error() {
		msstd_net_connection_close(conn)
		return error(wres.err().clone())
	}

	var buf = BytesBuilder()
	var code = 0
	var fields HttpHeaders? = null
	var leftover = Bytes([])

	while true {
		parsed_head := ws_parse_response_head(
			buf.view(0, buf.length()).clone(),
			WS_HEAD_LIMIT,
		)

		if parsed_head.kind == 1 {
			cur := buf.view(0, buf.length()).clone()
			leftover = cur.view(parsed_head.used, cur.length()).clone()
			code = parsed_head.status
			fields = parsed_head.fields
			break
		}

		if parsed_head.kind == 2 {
			msstd_net_connection_close(conn)
			return error(Error("malformed HTTP response", kind: "EIO"))
		}

		read_res := msstd_net_connection_read(
			conn,
			8192,
			time_left(start, if has_timeout { budget } else { -1 }),
		)

		if read_res.is_error() {
			msstd_net_connection_close(conn)
			return error(read_res.err().clone())
		}

		chunk := read_res.get()

		if chunk == null {
			msstd_net_connection_close(conn)
			return error(Error(ws_truncated_text(), kind: "EIO"))
		}

		buf.append_bytes(chunk)
	}

	hdrs := fields
	var checked = ws_check_response(0, headers, key, subprotocols)
	if hdrs != null {
		checked = ws_check_response(code, hdrs, key, subprotocols)
	}

	if checked.code != 0 {
		msstd_net_connection_close(conn)
		return error(Error(checked.message.clone(), kind: "EIO"))
	}

	sh := ws_shared_new(true)

	if sh == null {
		msstd_net_connection_close(conn)
		return error(Error("out of memory", kind: "EIO"))
	}

	return ok(
		open_session(
			sh,
			conn,
			true,
			checked.compress,
			max_message_bytes != null,
			max_message_bytes or 0,
			checked.subprotocol,
			leftover,
		)
	)
}

export fn ws_server_upgrade(
	exchange NativeExchange,
	allowed_origins,
	subprotocols List[String],
	max_message_bytes Int?,
	ws_ref WsExchangeRef,
) NativeWebSocket! {
	if max_message_bytes != null and max_message_bytes <= 0 {
		return error(Error("invalid input", kind: "EINVAL"))
	}

	flags := msstd_http_exchange_upgrade_flags(exchange)
	if flags % 2 == 0 { return error(Error("invalid input", kind: "EINVAL")) }

	for proto in subprotocols {
		if not ws_valid_token(proto.view_bytes()) {
			return error(Error("invalid input", kind: "EINVAL"))
		}
	}

	tls := (flags / 2) % 2 == 1
	http11 := (flags / 4) % 2 == 1
	method := msstd_http_exchange_method(exchange)
	hdrs := msstd_http_exchange_headers(exchange)
	hosts := hdrs.get_all("Host")
	host := if hosts.is_empty() { "" } else { hosts[0].clone() }
	outcome := ws_accept_request(
		method,
		host,
		tls,
		http11,
		hdrs,
		allowed_origins,
		subprotocols,
	)

	if not outcome.ok {
		msstd_http_exchange_reject_upgrade(
			exchange,
			ws_rejected_response(outcome.status),
		)
		return error(Error(outcome.message.clone(), kind: "EIO"))
	}

	conn := msstd_http_exchange_hijack(exchange, outcome.response)?
	leftover := msstd_http_exchange_take_leftover(exchange)
	sh := ws_shared_new(false)

	if sh == null {
		msstd_net_connection_close(conn)
		return error(Error("out of memory", kind: "EIO"))
	}

	ws_guard_attach(ws_ref, sh)
	return ok(
		open_session(
			sh,
			conn,
			false,
			outcome.compress,
			max_message_bytes != null,
			max_message_bytes or 0,
			outcome.subprotocol,
			leftover,
		)
	)
}
