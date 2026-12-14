// ms: allow_effect ffi

// State a WebSocket session shares between its handles: the close and failure flags,
// the write queue, and the first write error. All changes happen under its mutex.

import (
	Bytes from "@std/bytes.ms",
	Ptr from "@std/c.ms",
	Deque from "@std/collections/deque.ms",

	msrt_shield_enter, msrt_shield_exit from "@std/internal/abi/net.ms",
	MsSpin, msrt_spin_free, msrt_spin_lock, msrt_spin_new,
	msrt_spin_unlock from "@std/internal/abi/runtime.ms",
	ms_alloc_zeroed, ms_free from "@std/internal/c/memory.ms",
	buf_elem_size, buf_put_slot, buf_take_slot,
	buf_view_at from "@std/internal/runtime/buf.ms",
	invalid_input, resource_closed, timed_out from "@std/internal/runtime/errors.ms",
)

export type WsShared {
	lock Ptr[MsSpin]
	refs, handles Int
	client Bool
	closed, failed, reading, flushing Bool = false
	write_err Error?
	queue Deque[Bytes] = Deque[Bytes]()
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

	lock := lock_of(sh)
	msrt_spin_lock(lock)

	var s = buf_take_slot[WsShared](sh)
	s.reading = false
	buf_put_slot[WsShared](sh, s)
	msrt_spin_unlock(lock)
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

	lock := lock_of(sh)
	msrt_spin_lock(lock)

	var s = buf_take_slot[WsShared](sh)
	s.queue.clear()
	s.flushing = false
	if s.write_err == null { s.write_err = resource_closed() }
	buf_put_slot[WsShared](sh, s)
	msrt_spin_unlock(lock)
}

fn lock_of(shared Ptr[WsShared]) Ptr[MsSpin] {
	opt Ptr[WsShared]? := shared
	return buf_view_at[WsShared](opt, 1, 0).lock
}

export fn ws_shared_is_client(shared Ptr[WsShared]) Bool {
	opt Ptr[WsShared]? := shared
	return buf_view_at[WsShared](opt, 1, 0).client
}

export fn ws_shared_is_closed(shared Ptr[WsShared]) Bool {
	opt Ptr[WsShared]? := shared
	return buf_view_at[WsShared](opt, 1, 0).closed
}

export fn ws_shared_is_ended(shared Ptr[WsShared]) Bool {
	opt Ptr[WsShared]? := shared
	s := buf_view_at[WsShared](opt, 1, 0)
	return s.closed or s.failed
}

// The error a write reports for a failed connection write; `on_timeout` replaces the
// timeout error's text when it is not empty.
export fn map_write_error(err &Error, on_timeout &String) Error {
	kind := err.kind.clone() or ""
	if kind == "EBADF" { return resource_closed() }
	if kind == "EINVAL" { return invalid_input() }
	if kind == "ETIMEDOUT" {
		return if on_timeout.is_empty() {
			timed_out()
		} else {
			Error(on_timeout.clone(), kind: "EIO")
		}
	}
	if kind == "EIO" { return Error(err.message.clone(), kind: "EIO") }
	if kind == "EAGAIN" { return Error("operation unavailable", kind: "EIO") }
	if kind == "EBADMSG" { return Error("invalid data", kind: "EIO") }

	return Error("limit exceeded", kind: "EIO")
}

export fn ws_shared_new(client Bool) Ptr[WsShared]? {
	lock := msrt_spin_new()
	sh Ptr[WsShared] := ms_alloc_zeroed(buf_elem_size[WsShared]())
	buf_put_slot[WsShared](
		sh, WsShared(lock: lock, refs: 1, handles: 1, client: client)
	)
	return sh
}

// Adds `refs` references and `handles` handles.
export fn ws_shared_adjust(sh Ptr[WsShared], refs, handles Int) Void {
	lock := lock_of(sh)
	msrt_spin_lock(lock)

	var s = buf_take_slot[WsShared](sh)
	s.refs += refs
	s.handles += handles
	buf_put_slot[WsShared](sh, s)
	msrt_spin_unlock(lock)
}

export fn ws_shared_release(sh Ptr[WsShared]) Void {
	lock := lock_of(sh)
	msrt_spin_lock(lock)

	var s = buf_take_slot[WsShared](sh)
	s.refs -= 1

	rem := s.refs
	if rem != 0 { buf_put_slot[WsShared](sh, s) }
	msrt_spin_unlock(lock)
	if rem != 0 { return }

	msrt_spin_free(lock)
	ms_free(sh)
}

// Drops one handle; returns whether it was the last.
export fn ws_shared_drop_handle(sh Ptr[WsShared]) Bool {
	lock := lock_of(sh)
	msrt_spin_lock(lock)

	var s = buf_take_slot[WsShared](sh)
	s.handles -= 1

	last := s.handles == 0
	buf_put_slot[WsShared](sh, s)
	msrt_spin_unlock(lock)
	return last
}

// Marks the session closed; returns false when it already was.
export fn ws_shared_mark_closed(sh Ptr[WsShared]) Bool {
	lock := lock_of(sh)
	msrt_spin_lock(lock)

	var s = buf_take_slot[WsShared](sh)
	first := not s.closed
	s.closed = true
	buf_put_slot[WsShared](sh, s)
	msrt_spin_unlock(lock)
	return first
}

export fn ws_shared_mark_failed(sh Ptr[WsShared]) Void {
	lock := lock_of(sh)
	msrt_spin_lock(lock)

	var s = buf_take_slot[WsShared](sh)
	s.failed = true
	buf_put_slot[WsShared](sh, s)
	msrt_spin_unlock(lock)
}

// Claims the single reader slot; returns false when a receive is already running.
export fn ws_shared_begin_read(sh Ptr[WsShared]) Bool {
	lock := lock_of(sh)
	msrt_spin_lock(lock)

	var s = buf_take_slot[WsShared](sh)
	free_slot := not s.reading
	s.reading = true
	buf_put_slot[WsShared](sh, s)
	msrt_spin_unlock(lock)
	return free_slot
}

// Records the first write failure and drops what was queued.
export fn remember_write_fault(sh Ptr[WsShared], err Error) Void {
	lock := lock_of(sh)
	msrt_spin_lock(lock)

	var s = buf_take_slot[WsShared](sh)
	s.write_err = err
	s.queue.clear()
	s.flushing = false
	buf_put_slot[WsShared](sh, s)
	msrt_spin_unlock(lock)
}

export fn ws_mark_close_sent(sh Ptr[WsShared]) Void {
	lock := lock_of(sh)
	msrt_spin_lock(lock)

	var s = buf_take_slot[WsShared](sh)
	s.write_err = Error("websocket: close sent", kind: "EIO")
	buf_put_slot[WsShared](sh, s)
	msrt_spin_unlock(lock)
}

// Takes the next queued chunk to write, or null (ending the flush) when none is left.
export fn next_queued_chunk(sh Ptr[WsShared]) Bytes? {
	lock := lock_of(sh)
	msrt_spin_lock(lock)

	var s = buf_take_slot[WsShared](sh)
	chunk := s.queue.pop_front()
	if chunk == null { s.flushing = false }
	buf_put_slot[WsShared](sh, s)
	msrt_spin_unlock(lock)
	return chunk
}

// Appends `wire` to the write queue. Returns whether another task is already
// flushing it; fails with the recorded error once a write has failed.
export fn ws_shared_enqueue(sh Ptr[WsShared], wire &Bytes) Bool! {
	lock := lock_of(sh)
	msrt_spin_lock(lock)

	var s = buf_take_slot[WsShared](sh)
	err := s.write_err

	if err != null {
		sticky := err.clone()
		buf_put_slot[WsShared](sh, s)
		msrt_spin_unlock(lock)
		return error(sticky)
	}

	s.queue.push_back(wire.clone())

	busy := s.flushing
	s.flushing = true
	buf_put_slot[WsShared](sh, s)
	msrt_spin_unlock(lock)
	return ok(busy)
}
