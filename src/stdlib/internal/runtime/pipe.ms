// ms: allow_effect ffi

// Monomorphized multi-writer single-reader in-memory pipe over OS mutex + remote
// wake tokens. Values live inline in `Deque[T]` with no type-erased `MsTypeDesc` calls.

import (
	Deque from "@std/collections/deque.ms",
	panic from "@std/core.ms",

	ms_token_free, ms_token_new, ms_token_park, ms_token_post_remote,
	msrt_cancel_deliver, msrt_cancel_point from "@std/internal/abi/runtime.ms",
	timed_out from "@std/internal/runtime/errors.ms",
	mem_replace, ptr_ref from "@std/internal/runtime/mem.ms",
	Locked, locked_new from "@std/internal/runtime/sync.ms",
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

// Handle carrying the OS-backed mutex and heap cell so the mutex outlives the cell
// during final release.
export type PipeHandle[T] {
	state Locked[PipeCell[T]]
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
	return PipeHandle[T](
		state: locked_new(
			PipeCell[T](
				refs: 1, writers: 0, reader_open: true, capacity: capacity
			)
		)
	)
}

export fn pipe_add_reader[T](h &PipeHandle[T]) Void {
	h.state.with(fn(var s &PipeCell[T]) Void { s.refs += 1 })
}

export fn pipe_add_writer[T](h &PipeHandle[T]) Void {
	h.state.with(
		fn(var s &PipeCell[T]) Void {
			s.refs += 1
			s.writers += 1
		}
	)
}

// Releases one handle, optionally closing the reader or one writer. Queued values and
// wake posts happen outside the mutex so user destructors never nest under it.
export fn pipe_release[T](h &PipeHandle[T], close_reader, close_writer Bool) Void {
	var s = ptr_ref[PipeCell[T]](h.state.acquire())
	var dropped = Deque[T]()
	var flushes List[UInt64] = []
	var rtok UInt64 = 0

	if close_reader and s.reader_open {
		s.reader_open = false
		rtok = take_reader_token[T](s)
		dropped = mem_replace(s.queue, Deque[T]())
		flushes = mem_replace(s.flushes, [])
	}

	if close_writer and s.writers > 0 {
		s.writers -= 1
		if s.writers == 0 and s.queue.is_empty() { rtok = take_reader_token[T](s) }
	}

	s.refs -= 1

	rem := s.refs
	h.state.unlock()
	if rtok != 0 { ms_token_post_remote(rtok) }
	wake_all(flushes)
	void dropped
	if rem == 0 { h.state.free() }
}

export fn pipe_flush[T](h &PipeHandle[T]) Void! {
	var s = ptr_ref[PipeCell[T]](h.state.acquire())

	if not s.reader_open or s.queue.length() <= s.capacity {
		h.state.unlock()
		return ok()
	}

	tok := ms_token_new(TOKEN_REMOTE)
	s.flushes.append(tok)
	h.state.unlock()

	res := ms_token_park(tok, -1)
	h.state.with(fn(var after &PipeCell[T]) Void { remove_token(after.flushes, tok) })
	ms_token_free(tok)
	if res == 0 { return ok() }

	return error(wait_error(res, "cancelled"))
}

export fn pipe_write[T](h &PipeHandle[T], value T) Void! {
	var s = ptr_ref[PipeCell[T]](h.state.acquire())

	if not s.reader_open {
		h.state.unlock()
		return error(Error("the reader is gone", kind: "EBADF"))
	}

	s.queue.push_back(value)

	rtok := take_reader_token[T](s)
	full := s.queue.length() > s.capacity
	h.state.unlock()
	if rtok != 0 { ms_token_post_remote(rtok) }
	if full { return pipe_flush[T](h) }

	msrt_cancel_point()
}

fn pipe_park_reader[T](h &PipeHandle[T], tok UInt64) Void! {
	res := ms_token_park(tok, -1)
	h.state.with(
		fn(var after &PipeCell[T]) Void {
			if after.reader_token == tok { after.reader_token = 0 } }
	)
	ms_token_free(tok)
	if res != 0 { return error(wait_error(res, "read cancelled")) }
}

export fn pipe_next[T](h &PipeHandle[T]) T?! {
	msrt_cancel_point()

	while true {
		var s = ptr_ref[PipeCell[T]](h.state.acquire())

		if not s.queue.is_empty() {
			item := s.queue.pop_front()
			var wake List[UInt64] = []
			if s.queue.length() <= s.capacity and not s.flushes.is_empty() {
				wake = s.flushes.drain(0, s.flushes.length())
			}
			h.state.unlock()
			wake_all(wake)
			return ok(item)
		}

		if not s.reader_open or s.writers == 0 {
			h.state.unlock()
			return ok(null)
		}

		if s.reader_token != 0 {
			h.state.unlock()
			panic("a read is already waiting")
		} else {
			tok := ms_token_new(TOKEN_REMOTE)
			s.reader_token = tok
			h.state.unlock()
			pipe_park_reader[T](h, tok)?
		}
	}
}
