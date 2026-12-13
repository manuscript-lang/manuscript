// ms: allow_effect ffi

// Monomorphized multi-writer single-reader in-memory pipe over core spinlock + remote
// wake tokens. Values live inline in `Deque[T]` with no type-erased `MsTypeDesc` calls.

import (
	Ptr from "@std/c.ms",
	Deque from "@std/collections/deque.ms",
	panic from "@std/core.ms",

	MsSpin, ms_token_free, ms_token_new, ms_token_park, ms_token_post_remote,
	msrt_cancel_deliver, msrt_cancel_point, msrt_spin_free, msrt_spin_lock,
	msrt_spin_new, msrt_spin_unlock from "@std/internal/abi/runtime.ms",
	ms_alloc_zeroed, ms_free from "@std/internal/c/memory.ms",
	buf_elem_size, buf_put_slot, buf_take_slot from "@std/internal/runtime/buf.ms",
	timed_out from "@std/internal/runtime/errors.ms",
)

TOKEN_REMOTE UInt32 := 1
WAIT_TIMEOUT UInt32 := 8
WAIT_CANCELLED UInt32 := 16

type PipeCell[T] {
	refs, writers Int
	reader_open Bool
	capacity UInt
	reader_token UInt64 = 0
	queue Deque[T] = Deque[T]()
	flushes List[UInt64] = []
}

// Handle carrying the spinlock pointer alongside the cell pointer so the lock is never
// loaded from inside `PipeCell[T]` concurrently with `buf_take_slot`/`buf_put_slot`.
export type PipeHandle[T] {
	lock Ptr[MsSpin]
	cell Ptr[PipeCell[T]]
}

fn wake_all(tokens &List[UInt64]) Void {
	for tok in tokens {
		ms_token_post_remote(tok)
	}
}

fn take_reader_token[T](var s &PipeCell[T]) UInt64 {
	tok := s.reader_token
	s.reader_token = 0
	return tok
}

fn wait_error(res UInt32, cancel_msg String) Error {
	if (res & WAIT_TIMEOUT) != 0 { return timed_out() }

	if (res & WAIT_CANCELLED) != 0 { msrt_cancel_deliver() }
	return Error(cancel_msg, kind: "ECANCELED")
}

fn remove_token(var tokens &List[UInt64], target UInt64) Void {
	for i in 0..tokens.length() {
		if tokens[i] == target {
			void tokens.remove(i)
			return
		}
	}
}

export fn pipe_new[T](capacity UInt) PipeHandle[T] {
	lock := msrt_spin_new()
	cell Ptr[PipeCell[T]] := ms_alloc_zeroed(buf_elem_size[PipeCell[T]]())
	buf_put_slot[PipeCell[T]](
		cell, PipeCell[T](refs: 1, writers: 0, reader_open: true, capacity: capacity)
	)
	return PipeHandle[T](lock: lock, cell: cell)
}

export fn pipe_add_reader[T](h &PipeHandle[T]) Void {
	msrt_spin_lock(h.lock)

	var s = buf_take_slot[PipeCell[T]](h.cell)
	s.refs += 1
	buf_put_slot[PipeCell[T]](h.cell, s)
	msrt_spin_unlock(h.lock)
}

export fn pipe_add_writer[T](h &PipeHandle[T]) Void {
	msrt_spin_lock(h.lock)

	var s = buf_take_slot[PipeCell[T]](h.cell)
	s.refs += 1
	s.writers += 1
	buf_put_slot[PipeCell[T]](h.cell, s)
	msrt_spin_unlock(h.lock)
}

// Releases one handle, optionally closing the reader or one writer. Queued values and
// wake posts happen outside the spinlock so user destructors never nest under it.
export fn pipe_release[T](h &PipeHandle[T], close_reader, close_writer Bool) Void {
	msrt_spin_lock(h.lock)

	var s = buf_take_slot[PipeCell[T]](h.cell)
	var dropped = Deque[T]()
	var flushes List[UInt64] = []
	var rtok UInt64 = 0

	if close_reader and s.reader_open {
		s.reader_open = false
		rtok = take_reader_token[T](s)
		dropped = s.queue
		s.queue = Deque[T]()
		flushes = s.flushes
		s.flushes = []
	}

	if close_writer and s.writers > 0 {
		s.writers -= 1
		if s.writers == 0 and s.queue.is_empty() { rtok = take_reader_token[T](s) }
	}

	s.refs -= 1

	rem := s.refs
	if rem != 0 { buf_put_slot[PipeCell[T]](h.cell, s) }
	msrt_spin_unlock(h.lock)
	if rtok != 0 { ms_token_post_remote(rtok) }
	wake_all(flushes)
	void dropped

	if rem == 0 {
		msrt_spin_free(h.lock)
		ms_free(h.cell)
	}
}

export fn pipe_flush[T](h &PipeHandle[T]) Void! {
	msrt_spin_lock(h.lock)

	var s = buf_take_slot[PipeCell[T]](h.cell)

	if not s.reader_open or s.queue.length() <= s.capacity {
		buf_put_slot[PipeCell[T]](h.cell, s)
		msrt_spin_unlock(h.lock)
		return ok()
	}

	tok := ms_token_new(TOKEN_REMOTE)
	s.flushes.append(tok)
	buf_put_slot[PipeCell[T]](h.cell, s)
	msrt_spin_unlock(h.lock)

	res := ms_token_park(tok, -1)
	msrt_spin_lock(h.lock)

	var after = buf_take_slot[PipeCell[T]](h.cell)
	remove_token(after.flushes, tok)
	buf_put_slot[PipeCell[T]](h.cell, after)
	msrt_spin_unlock(h.lock)
	ms_token_free(tok)
	if res == 0 { return ok() }

	return error(wait_error(res, "cancelled"))
}

export fn pipe_write[T](h &PipeHandle[T], value T) Void! {
	msrt_spin_lock(h.lock)

	var s = buf_take_slot[PipeCell[T]](h.cell)

	if not s.reader_open {
		buf_put_slot[PipeCell[T]](h.cell, s)
		msrt_spin_unlock(h.lock)
		return error(Error("the reader is gone", kind: "EBADF"))
	}

	s.queue.push_back(value)

	rtok := take_reader_token[T](s)
	full := s.queue.length() > s.capacity
	buf_put_slot[PipeCell[T]](h.cell, s)
	msrt_spin_unlock(h.lock)
	if rtok != 0 { ms_token_post_remote(rtok) }
	if full { return pipe_flush[T](h) }

	msrt_cancel_point()
}

fn pipe_park_reader[T](h &PipeHandle[T], tok UInt64) Void! {
	res := ms_token_park(tok, -1)
	msrt_spin_lock(h.lock)

	var after = buf_take_slot[PipeCell[T]](h.cell)
	if after.reader_token == tok { after.reader_token = 0 }
	buf_put_slot[PipeCell[T]](h.cell, after)
	msrt_spin_unlock(h.lock)
	ms_token_free(tok)
	if res != 0 { return error(wait_error(res, "read cancelled")) }
}

export fn pipe_next[T](h &PipeHandle[T]) T?! {
	msrt_cancel_point()

	while true {
		msrt_spin_lock(h.lock)

		var s = buf_take_slot[PipeCell[T]](h.cell)

		if not s.queue.is_empty() {
			item := s.queue.pop_front()
			var wake List[UInt64] = []

			if s.queue.length() <= s.capacity and not s.flushes.is_empty() {
				wake = s.flushes
				s.flushes = []
			}

			buf_put_slot[PipeCell[T]](h.cell, s)
			msrt_spin_unlock(h.lock)
			wake_all(wake)
			return ok(item)
		}

		if not s.reader_open or s.writers == 0 {
			buf_put_slot[PipeCell[T]](h.cell, s)
			msrt_spin_unlock(h.lock)
			return ok(null)
		}

		if s.reader_token != 0 {
			buf_put_slot[PipeCell[T]](h.cell, s)
			msrt_spin_unlock(h.lock)
			panic("a read is already waiting")
		} else {
			tok := ms_token_new(TOKEN_REMOTE)
			s.reader_token = tok
			buf_put_slot[PipeCell[T]](h.cell, s)
			msrt_spin_unlock(h.lock)
			pipe_park_reader[T](h, tok)?
		}
	}
}
