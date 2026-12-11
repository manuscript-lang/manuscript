// ms: allow_effect ffi

// State a WebSocket session shares between its handles: the close and failure flags,
// the write queue, and the first write error. All changes happen under its mutex.

import (
	Bytes from "@std/bytes.ms",
	CSize, ConstPtr, Ptr, bytes_ptr, c_size from "@std/c.ms",

	msrt_bytes_from_ptr from "@std/internal/c/bytes.ms",
	to_csize from "@std/internal/c/int.ms",
	invalid_data,
	invalid_input,
	limit_exceeded,
	resource_closed,
	timed_out from "@std/internal/runtime/errors.ms",
)

export STATUS_OK := 0
export STATUS_EINVAL := 1
export STATUS_EOVERFLOW := 3
export STATUS_EBADMSG := 4
export STATUS_EBADF := 10
export STATUS_EIO := 11
export STATUS_ETIMEDOUT := 13

// ms: allow MSL143 malloc returns memory with no C type
export extern fn malloc(size CSize) Ptr[Void]?

// ms: allow MSL143 calloc returns memory with no C type
export extern fn calloc(count, size CSize) Ptr[Void]?

// ms: allow MSL143 free takes memory of any C type
export extern fn free(ptr Ptr[Void]?) Void

// ms: allow MSL143 memcpy copies memory of any C type
extern fn memcpy(dst Ptr[Void], src ConstPtr[Void], n CSize) Ptr[Void]?

// A libuv mutex the websocket runtime owns.
export extern type UvMutex

extern fn ms_http_mutex_new() Ptr[UvMutex]?

extern fn ms_http_mutex_free(mutex Ptr[UvMutex]) Void

export extern fn uv_mutex_lock(mutex Ptr[UvMutex]) Void

export extern fn uv_mutex_unlock(mutex Ptr[UvMutex]) Void

extern fn msrt_shield_enter() Void

extern fn msrt_shield_exit() Void

export extern type WsQueueNode {
	buf Ptr[UInt8]?
	len UInt
	next Ptr[WsQueueNode]?
}

export extern type WsShared {
	lock Ptr[UvMutex]?
	refs, handles Int
	client Bool
	closed, failed, reading, flushing Int
	write_kind Int
	write_err_ptr Ptr[UInt8]?
	write_err_len UInt
	head, tail Ptr[WsQueueNode]?
}

export type ShieldGuard {
	active Bool
}

fn move ShieldGuard.close() Void! {
	if self.active {
		self.active = false
		msrt_shield_exit()
	}
}

// Keeps cancellation away from a task until the guard closes.
export fn ws_shield_enter() ShieldGuard {
	msrt_shield_enter()
	return ShieldGuard(active: true)
}

export type ReadGuard {
	active Bool
	shared Ptr[WsShared]?
}

fn move ReadGuard.close() Void! {
	sh := self.shared
	self.shared = null
	if not self.active or sh == null { return }

	self.active = false

	lock := sh.read().lock
	if lock == null { return }

	uv_mutex_lock(lock)

	var s = sh.read()
	s.reading = 0
	uv_mutex_unlock(lock)
}

export type FlushGuard {
	active Bool
	shared Ptr[WsShared]?
}

fn move FlushGuard.close() Void! {
	sh := self.shared
	self.shared = null
	if not self.active or sh == null { return }

	self.active = false

	lock := sh.read().lock
	if lock == null { return }

	uv_mutex_lock(lock)

	var s = sh.read()
	drain_queue_nodes(s.head)
	s.head = null
	s.tail = null
	s.flushing = 0
	if s.write_kind == STATUS_OK { s.write_kind = STATUS_EBADF }
	uv_mutex_unlock(lock)
}

export fn lock_of(shared Ptr[WsShared]) Ptr[UvMutex]? {
	return shared.read().lock
}

export fn alloc_c_bytes(data &Bytes) Ptr[UInt8]? {
	n := data.length()
	sz := if n > 0 { n } else { 1 }
	raw := malloc(to_csize(sz))
	if raw == null { return null }

	if n > 0 { void memcpy(raw, bytes_ptr(data), to_csize(n)) }

	u8 Ptr[UInt8] := raw
	return u8
}

export fn free_u8(ptr Ptr[UInt8]?) Void {
	if ptr == null { return }

	p Ptr[UInt8] := ptr
	free(p)
}

fn free_node(node Ptr[WsQueueNode]) Void {
	n := node.read()
	free_u8(n.buf)
	free(node)
}

export fn drain_queue_nodes(head Ptr[WsQueueNode]?) Void {
	var cur = head

	while cur != null {
		c := cur
		if c == null { break }

		next := c.read().next
		free_node(c)
		cur = next
	}
}

fn alloc_queue_node(data &Bytes) Ptr[WsQueueNode]? {
	raw := malloc(to_csize(c_size[WsQueueNode]()))
	if raw == null { return null }

	buf := alloc_c_bytes(data)

	if buf == null {
		free(raw)
		return null
	}

	ptr Ptr[WsQueueNode] := raw
	ptr.write(WsQueueNode(buf: buf, len: data.length(), next: null))
	return ptr
}

fn err_str_from_c(ptr Ptr[UInt8]?, len UInt) String {
	if ptr == null or len == 0 { return "failed" }
	return msrt_bytes_from_ptr(ptr.as_const(), len).decode_utf8() or "failed"
}

// The error a recorded write failure of `kind` reports.
fn error_from_kind(kind Int, msg &String) Error {
	if kind == STATUS_EBADF { return resource_closed() }
	if kind == STATUS_EINVAL { return invalid_input() }
	if kind == STATUS_EOVERFLOW { return limit_exceeded() }
	if kind == STATUS_EBADMSG { return invalid_data() }
	if kind == STATUS_ETIMEDOUT { return timed_out() }

	return Error(if msg.is_empty() { "failed" } else { msg.clone() }, kind: "EIO")
}

// The recorded failure code of an error.
export fn kind_code_of(err &Error) Int {
	kind := err.kind.clone() or ""
	if kind == "EBADF" { return STATUS_EBADF }
	if kind == "EINVAL" { return STATUS_EINVAL }
	if kind == "ETIMEDOUT" { return STATUS_ETIMEDOUT }
	if kind == "EOVERFLOW" { return STATUS_EOVERFLOW }
	if kind == "EBADMSG" { return STATUS_EBADMSG }

	return STATUS_EIO
}

// The error a write reports for a failed connection write; `on_timeout` replaces the
// timeout error's text when it is not empty.
export fn map_write_error(err &Error, on_timeout &String) Error {
	kind := err.kind.clone() or ""
	if kind == "EBADF" { return resource_closed() }
	if kind == "EINVAL" { return invalid_input() }
	if kind == "ETIMEDOUT" { return timeout_error(on_timeout) }
	if kind == "EIO" { return Error(err.message.clone(), kind: "EIO") }
	if kind == "EAGAIN" { return Error("operation unavailable", kind: "EIO") }
	if kind == "EBADMSG" { return Error("invalid data", kind: "EIO") }

	return Error("limit exceeded", kind: "EIO")
}

fn timeout_error(on_timeout &String) Error {
	if on_timeout.is_empty() { return timed_out() }
	return Error(on_timeout.clone(), kind: "EIO")
}

export fn ws_shared_new(client Bool) Ptr[WsShared]? {
	lock := ms_http_mutex_new()
	if lock == null { return null }

	raw := calloc(1, to_csize(c_size[WsShared]()))

	if raw == null {
		ms_http_mutex_free(lock)
		return null
	}

	sh Ptr[WsShared] := raw
	sh.write(WsShared(
		lock: lock, refs: 1, handles: 1, client: client, closed: 0, failed: 0,
		reading: 0, flushing: 0, write_kind: STATUS_OK, write_err_ptr: null,
		write_err_len: 0, head: null, tail: null
	))
	return sh
}

// Adds `refs` references and `handles` handles.
export fn ws_shared_adjust(sh Ptr[WsShared], refs, handles Int) Void {
	lock := lock_of(sh)
	if lock == null { return }

	uv_mutex_lock(lock)

	var s = sh.read()
	s.refs += refs
	s.handles += handles
	uv_mutex_unlock(lock)
}

export fn ws_shared_release(sh Ptr[WsShared]) Void {
	lock := lock_of(sh)

	if lock == null {
		free(sh)
		return
	}

	uv_mutex_lock(lock)

	var s = sh.read()
	s.refs -= 1

	rem := s.refs
	uv_mutex_unlock(lock)
	if rem != 0 { return }

	final_s := sh.read()
	drain_queue_nodes(final_s.head)
	free_u8(final_s.write_err_ptr)
	ms_http_mutex_free(lock)
	free(sh)
}

// Drops one handle; returns whether it was the last.
export fn ws_shared_drop_handle(sh Ptr[WsShared]) Bool {
	lock := lock_of(sh)
	if lock == null { return false }

	uv_mutex_lock(lock)

	var s = sh.read()
	s.handles -= 1

	last := s.handles == 0
	uv_mutex_unlock(lock)
	return last
}

// Marks the session closed; returns false when it already was.
export fn ws_shared_mark_closed(sh Ptr[WsShared]) Bool {
	lock := lock_of(sh)
	if lock == null { return false }

	uv_mutex_lock(lock)

	var s = sh.read()
	first := s.closed == 0
	s.closed = 1
	uv_mutex_unlock(lock)
	return first
}

export fn ws_shared_mark_failed(sh Ptr[WsShared]) Void {
	lock := lock_of(sh)
	if lock == null { return }

	uv_mutex_lock(lock)

	var s = sh.read()
	s.failed = 1
	uv_mutex_unlock(lock)
}

// Claims the single reader slot; returns false when a receive is already running.
export fn ws_shared_begin_read(sh Ptr[WsShared]) Bool {
	lock := lock_of(sh)
	if lock == null { return false }

	uv_mutex_lock(lock)

	var s = sh.read()
	free_slot := s.reading == 0
	s.reading = 1
	uv_mutex_unlock(lock)
	return free_slot
}

// Records the first write failure and drops what was queued.
export fn remember_write_fault(sh Ptr[WsShared], kind Int, msg &String) Void {
	lock := lock_of(sh)
	if lock == null { return }

	msg_ptr := if kind == STATUS_EIO { alloc_c_bytes(msg.to_bytes()) } else { null }
	uv_mutex_lock(lock)

	var s = sh.read()
	free_u8(s.write_err_ptr)
	s.write_kind = kind
	s.write_err_ptr = msg_ptr
	s.write_err_len = if msg_ptr != null { msg.to_bytes().length() } else { 0 }
	drain_queue_nodes(s.head)
	s.head = null
	s.tail = null
	s.flushing = 0
	uv_mutex_unlock(lock)
}

export fn ws_mark_close_sent(sh Ptr[WsShared]) Void {
	lock := lock_of(sh)
	if lock == null { return }

	sent := "websocket: close sent"
	msg_ptr := alloc_c_bytes(sent.to_bytes())
	uv_mutex_lock(lock)

	var s = sh.read()
	free_u8(s.write_err_ptr)
	s.write_kind = STATUS_EIO
	s.write_err_ptr = msg_ptr
	s.write_err_len = if msg_ptr != null { sent.to_bytes().length() } else { 0 }
	uv_mutex_unlock(lock)
}

// Takes the next queued chunk to write, or null (ending the flush) when none is left.
export fn next_queued_chunk(sh Ptr[WsShared]) Bytes? {
	lock := lock_of(sh)
	if lock == null { return null }

	uv_mutex_lock(lock)

	var s = sh.read()
	head := s.head

	if head == null {
		s.flushing = 0
		uv_mutex_unlock(lock)
		return null
	}

	node := head.read()
	s.head = node.next
	if s.head == null { s.tail = null }
	uv_mutex_unlock(lock)

	chunk := node_bytes(node)
	free_node(head)
	return chunk
}

fn node_bytes(node &WsQueueNode) Bytes {
	bptr := node.buf
	if bptr == null or node.len == 0 { return Bytes([]) }

	return msrt_bytes_from_ptr(bptr.as_const(), node.len)
}

// Appends `wire` to the write queue. Returns whether another task is already
// flushing it; fails with the recorded error once a write has failed.
export fn ws_shared_enqueue(sh Ptr[WsShared], wire &Bytes) Bool! {
	node := alloc_queue_node(wire)
	if node == null { return error(Error("out of memory", kind: "EIO")) }

	lock := lock_of(sh)

	if lock == null {
		free_node(node)
		return error(resource_closed())
	}

	uv_mutex_lock(lock)

	var s = sh.read()

	if s.write_kind != STATUS_OK {
		sticky := error_from_kind(
			s.write_kind, err_str_from_c(s.write_err_ptr, s.write_err_len)
		)
		uv_mutex_unlock(lock)
		free_node(node)
		return error(sticky)
	}

	link_node(s, node)

	busy := s.flushing != 0
	s.flushing = 1
	uv_mutex_unlock(lock)
	return ok(busy)
}

fn link_node(var s &WsShared, node Ptr[WsQueueNode]) Void {
	tail := s.tail

	if tail == null {
		s.head = node
	} else {
		var t = tail.read()
		t.next = node
	}

	s.tail = node
}
