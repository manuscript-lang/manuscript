// ms: allow_effect ffi

// The state a WebSocket connection shares between its handles: a mutex, the queue of
// frames waiting to be written, the first write failure, and the session flags.

import (
	Bytes from "@std/bytes.ms",
	CSize, ConstPtr, Ptr, bytes_ptr, c_size from "@std/c.ms",

	msrt_bytes_from_ptr from "@std/internal/c_bytes.ms",
	to_csize from "@std/internal/c_int.ms",
	invalid_data,
	invalid_input,
	limit_exceeded,
	resource_closed,
	timed_out from "@std/internal/errors.ms",
)

export STATUS_OK := 0
export STATUS_EINVAL := 1
export STATUS_EOVERFLOW := 3
export STATUS_EBADMSG := 4
export STATUS_EBADF := 10
export STATUS_EIO := 11
export STATUS_ETIMEDOUT := 13

extern fn malloc(size CSize) Ptr[Void]?

extern fn calloc(count, size CSize) Ptr[Void]?

extern fn free(ptr Ptr[Void]?) Void

extern fn memcpy(dst Ptr[Void], src ConstPtr[Void], n CSize) Ptr[Void]?

extern fn ms_http_mutex_new() Ptr[Void]?

extern fn ms_http_mutex_free(mutex Ptr[Void]) Void

extern fn ms_http_mutex_lock(mutex Ptr[Void]) Void

extern fn ms_http_mutex_unlock(mutex Ptr[Void]) Void

extern fn msrt_shield_exit() Void

export extern type WsQueueNode {
	buf Ptr[UInt8]?
	len Int
	next Ptr[WsQueueNode]?
}

export extern type WsShared {
	lock Ptr[Void]?
	refs, handles Int
	client Bool
	closed, failed, reading, flushing Int
	write_kind Int
	write_err_ptr Ptr[UInt8]?
	write_err_len Int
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

export type ReadGuard {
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
			ms_http_mutex_unlock(lock)
		}
	}
}

export type FlushGuard {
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
			ms_http_mutex_unlock(lock)
		}
	}
}

export fn lock_of(shared Ptr[WsShared]) Ptr[Void]? {
	return shared.read().lock
}

export fn alloc_c_bytes(data Bytes) Ptr[UInt8]? {
	n := data.length()
	sz := if n > 0 { n } else { 1 }
	raw := malloc(to_csize(sz))
	if raw == null { return null }

	if n > 0 { void memcpy(raw, bytes_ptr(data), to_csize(n)) }

	u8 Ptr[UInt8] := raw
	return u8
}

export fn free_u8(ptr Ptr[UInt8]?) Void {
	if ptr != null {
		p Ptr[UInt8] := ptr
		free(p)
	}
}

export fn free_node(node Ptr[WsQueueNode]) Void {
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

export fn alloc_queue_node(data Bytes) Ptr[WsQueueNode]? {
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

export fn err_str_from_c(ptr Ptr[UInt8]?, len Int) String {
	if ptr == null or len <= 0 { return "failed" }
	return msrt_bytes_from_ptr(ptr.as_const(), len).decode_utf8() or "failed"
}

export fn error_from_kind(kind Int, msg String) Error {
	if kind == STATUS_EBADF { return resource_closed() }
	if kind == STATUS_EINVAL { return invalid_input() }
	if kind == STATUS_EOVERFLOW { return limit_exceeded() }
	if kind == STATUS_EBADMSG { return invalid_data() }
	if kind == STATUS_ETIMEDOUT {
		return timed_out()
	}

	return Error(if msg.is_empty() { "failed" } else { msg.clone() }, kind: "EIO")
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

export fn ws_shared_release(sh Ptr[WsShared]) Void {
	lock := lock_of(sh)

	if lock == null {
		free(sh)
		return
	}

	ms_http_mutex_lock(lock)

	var s = sh.read()
	s.refs -= 1

	rem := s.refs
	ms_http_mutex_unlock(lock)

	if rem == 0 {
		final_s := sh.read()
		drain_queue_nodes(final_s.head)
		free_u8(final_s.write_err_ptr)
		ms_http_mutex_free(lock)
		free(sh)
	}
}

export fn remember_write_fault(sh Ptr[WsShared], kind Int, msg String) Void {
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
	ms_http_mutex_unlock(lock)
}

export fn ws_mark_close_sent(sh Ptr[WsShared]) Void {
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
	ms_http_mutex_unlock(lock)
}

export fn next_queued_chunk(sh Ptr[WsShared]) Bytes? {
	lock := lock_of(sh)
	if lock == null { return null }

	ms_http_mutex_lock(lock)

	var s = sh.read()
	head := s.head

	if head == null {
		s.flushing = 0
		ms_http_mutex_unlock(lock)
		return null
	}

	node := head.read()
	s.head = node.next
	if s.head == null { s.tail = null }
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

// Counts one more reference to the shared state; false when it has no lock.
export fn ws_shared_add_ref(sh Ptr[WsShared]) Bool {
	lock := lock_of(sh)
	if lock == null { return false }

	ms_http_mutex_lock(lock)

	var s = sh.read()
	s.refs += 1
	ms_http_mutex_unlock(lock)
	return true
}

// Counts one more handle, which holds its own reference.
export fn ws_shared_add_handle(sh Ptr[WsShared]) Void {
	lock := lock_of(sh)
	if lock == null { return }

	ms_http_mutex_lock(lock)

	var s = sh.read()
	s.handles += 1
	s.refs += 1
	ms_http_mutex_unlock(lock)
}

// Drops one handle and tells whether it was the last.
export fn ws_shared_drop_handle(sh Ptr[WsShared]) Bool? {
	lock := lock_of(sh)
	if lock == null { return null }

	ms_http_mutex_lock(lock)

	var s = sh.read()
	s.handles -= 1

	last := s.handles == 0
	ms_http_mutex_unlock(lock)
	return last
}

// Marks the session failed so that later operations see it ended.
export fn ws_shared_mark_failed(sh Ptr[WsShared]) Void {
	lock := lock_of(sh)
	if lock == null { return }

	ms_http_mutex_lock(lock)

	var s = sh.read()
	s.failed = 1
	ms_http_mutex_unlock(lock)
}

// Claims the single receiver slot of the session.
export fn ws_shared_begin_read(sh Ptr[WsShared]) Void! {
	lock := lock_of(sh)
	if lock == null { return error(resource_closed()) }

	ms_http_mutex_lock(lock)

	var s = sh.read()

	if s.reading != 0 {
		ms_http_mutex_unlock(lock)
		return error(Error("websocket: concurrent receive", kind: "EIO"))
	}

	s.reading = 1
	ms_http_mutex_unlock(lock)
}

// Marks the session closed; false when it already was (or has no lock).
export fn ws_shared_mark_closed(sh Ptr[WsShared]) Bool? {
	lock := lock_of(sh)
	if lock == null { return null }

	ms_http_mutex_lock(lock)

	var s = sh.read()

	if s.closed != 0 {
		ms_http_mutex_unlock(lock)
		return null
	}

	client := s.client
	s.closed = 1
	ms_http_mutex_unlock(lock)
	return client
}

// Queues a frame behind the ones waiting; true when no writer is draining the queue.
export fn ws_shared_enqueue(sh Ptr[WsShared], node Ptr[WsQueueNode]) Bool! {
	lock := lock_of(sh)
	if lock == null { return error(resource_closed()) }

	ms_http_mutex_lock(lock)

	var s = sh.read()

	if s.write_kind != STATUS_OK {
		sticky := error_from_kind(
			s.write_kind, err_str_from_c(s.write_err_ptr, s.write_err_len)
		)
		ms_http_mutex_unlock(lock)
		return error(sticky)
	}

	tail := s.tail

	if tail == null {
		s.head = node
	} else {
		var t = tail.read()
		t.next = node
	}

	s.tail = node

	busy := s.flushing != 0
	s.flushing = 1
	ms_http_mutex_unlock(lock)
	return ok(not busy)
}
