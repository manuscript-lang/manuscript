// ms: allow_effect ffi

// Every native of the runtime domain that Manuscript code calls: the one place these C
// functions are declared.

import (
	Bytes from "@std/bytes.ms",
	CInt, ConstPtr, Ptr from "@std/c.ms",
	TerminalSize from "@std/cli/terminal.ms",
	Decimal from "@std/math/decimal.ms",
	BigInt from "@std/math/math.ms",

	Bignum, BnCtx, MsMutex, TerminalHandle from "@std/internal/abi/types.ms",
)

// Non-overlapping byte matches; an empty needle has no byte matches.
export extern fn msrt_bytes_count(hold hay, needle Bytes) UInt

// The process-wide output buffer; standard output is flushed at exit
// (`msrt_io_*` / `msstd_io_*` natives).
export extern fn msrt_io_write_stdout_end(text, end String) Void

// Ends the calling task as cancelled when `status` is a cancelled wait or the task was
// asked to stop.
export extern fn msrt_native_failed(status UInt8) Void

// The `_take` twins of `to_bytes`, `upper`, `lower` and `replace`: a receiver that dies
// at the call gives them its storage.
export extern fn msrt_string_to_bytes_take(move s String) Bytes

export extern fn msrt_string_upper_take(move s String) String

export extern fn msrt_string_lower_take(move s String) String

export extern fn msrt_string_ascii_lower(hold s String) String

export extern fn msrt_string_replace_take(
	move s String, hold old, replacement String
) String

// The `_take` twin of `decode_utf8`: the bytes are consumed either way.
export extern fn msrt_bytes_decode_utf8_take(move bytes Bytes) String?

export extern fn msrt_bytes_hash(hold bytes Bytes) Int

export extern fn msrt_float_from_bits(bits Int) Float

export extern fn msrt_float_to_bits(value Float) Int

export extern fn msrt_float32_from_bits(bits Int) Float

export extern fn msrt_float32_to_bits(value Float) Int

// The first offset of `needle` in `hay` at or after `start`, or -1; an empty needle
// matches at `start`, and a `start` past the end finds nothing. `rare` is -1 or the
// result of `msrt_bytes_rare(needle)`, which a loop that searches again and again for
// one needle computes once.
export extern fn msrt_bytes_find_from(hay, needle Bytes, start, rare Int) Int

// The index of the needle's rarest byte, which speeds up long searches, or -1 for a
// needle shorter than two bytes.
export extern fn msrt_bytes_rare(needle Bytes) Int

// The last offset of `needle` in `hay`, or -1; an empty needle matches at the length.
export extern fn msrt_bytes_rfind(hay, needle Bytes) Int

// The bytes of `bytes` followed by those of `other`, as a new value.
export extern fn msrt_bytes_concat(hold bytes, other Bytes) Bytes

// One UInt8 per byte.
export extern fn msrt_bytes_copy(hold bytes Bytes) List[UInt8]

// The offset of the first byte equal to `value` at or after `start`, or none.
export extern fn msrt_bytes_index_of_byte(hold bytes Bytes, value Int, start UInt) UInt?

// The runtime keeps the first of equal elements, hashing them when the element type is
// hashable; the compiler lowers this call from the element type.
export extern fn msrt_list_distinct[T Equal & Clonable](values List[T]) List[T]

export extern fn msrt_list_join_fast[T](values List[T], separator String) String?

// Which of standard input, output and error are terminals: bit 0, 1 and 2.
export extern fn ms_host_tty_bits() Int

export extern fn msstd_io_write_bytes_stdout(data Bytes) Void!

export extern fn msstd_io_flush_stdout() Void!

export extern fn msstd_io_redirect_null(which Int) Void!

export extern fn msstd_terminal_raw_mode(restore String) Ptr[TerminalHandle]?!

export extern fn msstd_terminal_size() TerminalSize!

export extern fn ms_terminal_raw_terminal_free(handle Ptr[TerminalHandle]?) Void

export extern fn msstd_terminal_raw_terminal_close(handle Ptr[TerminalHandle]?) Void

export extern fn msstd_terminal_raw_terminal_share(
	handle Ptr[TerminalHandle]?
) Ptr[TerminalHandle]?

export extern fn ms_terminal_read_bytes(handle Ptr[TerminalHandle]?, quick Bool) Bytes?!

export extern fn msstd_terminal_raw_terminal_size(
	handle Ptr[TerminalHandle]?
) TerminalSize!

export extern fn msstd_terminal_raw_terminal_write(
	handle Ptr[TerminalHandle]?, text String
) Void!

// ms: allow MSL143 the allocator resizes untyped backing blocks for any element type
export extern fn msrt_realloc(block Ptr[Void]?, bytes UInt) Ptr[Void]?

// ms: allow MSL143 a runtime-allocated block of any element type is freed the same way
export extern fn msrt_free(block Ptr[Void]?) Void

export extern fn BN_new() Ptr[Bignum]?

export extern fn BN_free(a Ptr[Bignum]?) Void

export extern fn BN_dup(a ConstPtr[Bignum]?) Ptr[Bignum]?

export extern fn BN_add(r Ptr[Bignum], a, b ConstPtr[Bignum]) CInt

export extern fn BN_sub(r Ptr[Bignum], a, b ConstPtr[Bignum]) CInt

export extern fn BN_mul(r Ptr[Bignum], a, b ConstPtr[Bignum], ctx Ptr[BnCtx]) CInt

export extern fn BN_div(
	dv, rem Ptr[Bignum]?, m, d ConstPtr[Bignum], ctx Ptr[BnCtx]
) CInt

export extern fn BN_nnmod(r Ptr[Bignum], m, d ConstPtr[Bignum], ctx Ptr[BnCtx]) CInt

export extern fn BN_cmp(a, b ConstPtr[Bignum]) CInt

export extern fn BN_mod_exp(
	r Ptr[Bignum], a, p, m ConstPtr[Bignum], ctx Ptr[BnCtx]
) CInt

export extern fn BN_mod_inverse(
	ret Ptr[Bignum]?, a, n ConstPtr[Bignum], ctx Ptr[BnCtx]
) Ptr[Bignum]?

export extern fn BN_lshift(r Ptr[Bignum], a ConstPtr[Bignum], n CInt) CInt

export extern fn BN_rshift(r Ptr[Bignum], a ConstPtr[Bignum], n CInt) CInt

export extern fn BN_is_negative(b ConstPtr[Bignum]) CInt

export extern fn BN_is_zero(a ConstPtr[Bignum]) CInt

export extern fn BN_is_one(a ConstPtr[Bignum]) CInt

export extern fn BN_num_bits(a ConstPtr[Bignum]) CInt

export extern fn BN_clear_bit(a Ptr[Bignum], n CInt) CInt

export extern fn BN_set_negative(b Ptr[Bignum], n CInt) Void

export extern fn BN_bn2lebinpad(a ConstPtr[Bignum], to Ptr[UInt8], tolen CInt) CInt

export extern fn BN_lebin2bn(s ConstPtr[UInt8], len CInt, ret Ptr[Bignum]?) Ptr[Bignum]?

export extern fn msstd_decimal_from_int(value Int) Decimal

export extern fn msstd_decimal_parts(
	value Decimal, var lo &UInt64, var hi, exp &Int
) Void

export extern fn msstd_decimal_make(lo UInt64, hi, exp Int) Decimal

// Parses `text` as a Decimal, or null when the text is not exactly a Decimal.
export extern fn msstd_decimal_parse(text String) Decimal?

export extern fn ms_wide_divide(high, low, divisor UInt64, var remainder &UInt64) UInt64

export extern fn msstd_math_ceil(value Float) Float

export extern fn msstd_math_floor(value Float) Float

export extern fn msstd_math_sqrt(value Float) Float

export extern fn msstd_math_truncate(value Float) Float

export extern fn msrt_bits_rotate_left(value, count Int) Int

export extern fn msrt_bits_rotate_right(value, count Int) Int

export extern fn msrt_bits_count_ones(value Int) Int

export extern fn msrt_bits_leading_zeros(value Int) Int

export extern fn msrt_bits_trailing_zeros(value Int) Int

export extern fn msrt_bits_wrapping_add(left, right Int) Int

export extern fn msrt_bits_wrapping_subtract(left, right Int) Int

export extern fn msrt_bits_wrapping_multiply(left, right Int) Int

export extern fn msstd_bigint_equal(hold value, other BigInt) Bool

export extern fn msrt_bigint_to_string(hold value BigInt) String

export extern fn msrt_post_fault(kind Int, message String) Void

export extern fn msstd_big_bn(hold value BigInt) ConstPtr[Bignum]?

export extern fn msstd_big_wrap(bn Ptr[Bignum]?) BigInt

export extern fn msstd_big_from_i64(value Int) BigInt

export extern fn msstd_big_get_u64(hold value BigInt) UInt64

export extern fn msstd_big_is_odd(hold value BigInt) Bool

export extern fn msstd_big_ctz(hold value BigInt) Int

export extern fn msstd_big_from_u128(lo, hi UInt64, neg Bool) BigInt

export extern fn msstd_big_to_u128(hold value BigInt, var lo &UInt64, var hi &Int) Void

export extern fn msstd_big_parse_dec(text String) BigInt!

export extern fn msstd_bn_ctx() Ptr[BnCtx]

export extern fn msstd_bn_must(ok CInt) Void

export extern fn msstd_bn_is_no_inverse() Void

export extern fn msstd_big_mod_sqrt(hold value, modulus BigInt) BigInt?!

export extern fn msrt_promise_put[T](id Int, move value T, failed Int) Void

export extern fn msrt_promise_take[T](id Int) T?

// Waits for the promise without a limit and takes its value. `null` when it ended any
// other way; `msrt_promise_wait` then says which.
export extern fn msrt_promise_result[T](id Int) T?

export extern fn msrt_promise_done(id Int) Bool

// Starts `work` as a new promise and returns its id. The work is called with that id
// and finishes with `msrt_promise_put`. `site` is the line a fault report names as the
// start. `how` picks the thread: SPAWN_ANY queues the work on the calling thread, where
// its waiter runs it or an idle thread takes it; SPAWN_SPREAD uses the least loaded
// thread; SPAWN_HERE is always a task on the calling thread; SPAWN_IDLE is SPAWN_HERE,
// except that with no other task running the work waits for its waiter.
export extern fn msrt_promise_spawn(work fn(Int) Void, site String, how Int) Int

export extern fn msrt_promise_wait(id, timeout_ns Int) Int

// Limits the promise: once `timeout_ns` has passed from now without a result it is
// cancelled and a wait reports a timeout.
export extern fn msrt_promise_limit(id, timeout_ns Int) Void

// Cancels the promise if it has not finished; a wait then reports a cancellation. It
// does not wait.
export extern fn msrt_promise_cancel(id Int) Void

// Makes the promise listen to the cancel switch: when it fires the promise is
// cancelled. Call it once the work has started.
export extern fn msrt_promise_on_cancel(id, cancel Int) Void

// A new cancel switch that has not fired, as an id.
export extern fn msrt_cancel_new() Int

// Fires the switch: every promise listening to it is cancelled. Firing twice does
// nothing.
export extern fn msrt_cancel_fire(id Int) Void

// Whether the switch has fired; a freed switch reads as not fired.
export extern fn msrt_cancel_fired(id Int) Bool

// Frees the switch; the promises that listened keep running.
export extern fn msrt_cancel_free(id Int) Void

// The index of the first of `ids` to finish, waiting up to `timeout_ns` (negative: no
// limit); -1 on timeout.
export extern fn msrt_promise_wait_any(ids List[Int], timeout_ns Int) Int

// A wait group watches promises of this thread and reports each as it finishes, so
// waiting for many costs one step per promise instead of a rescan after every wake.
// `add` answers false when the promise cannot join (it lives on another thread); `next`
// waits for a finished promise and answers the tag it was added with, or -1 when none
// is left.
export extern fn msrt_group_new() Int

export extern fn msrt_group_next(group Int) Int

// Runs promise `id` on the waiter's own stack if no thread has taken it. The waiter's
// promises have the ids `ids`: while the promise runs, one of them that fails ends the
// run at its next wait (the run ends as cancelled), and those from index `from` on join
// `group` when the run first waits. Answers 0 when nothing ran and `id` is still
// pending, 1 when a promise ran, 2 when a failure ended the run, 3 when `id` is
// already finished.
export extern fn msrt_promise_run_watched(id, group Int, ids List[Int], from UInt) Int

// Adds the promises of `ids` from index `from` on to `group`, tagged by index, unless
// that was done; answers 1 when all joined, 2 when some belong to another thread.
export extern fn msrt_group_join(group Int, ids List[Int], from UInt) Int

// The tag of a finished promise not reported yet, or -1; never waits.
export extern fn msrt_group_poll(group Int) Int

export extern fn msrt_group_free(group Int) Void

export extern fn msrt_promise_fault_report(id Int) String

export extern fn msrt_promise_drop(id Int) Void

// Cancels and joins the work of `id`, then drops it unless a result is left for the
// caller to take (true): the caller takes it and calls `msrt_promise_drop`.
export extern fn msrt_promise_close(id Int) Bool

// A promise that finishes after `ns` nanoseconds; it has no task. Wait with code 0.
export extern fn msrt_promise_sleep(ns Int) Int

// OS-backed mutex and token wait/wake primitives for stdlib concurrency structures.
export extern fn msrt_mutex_new() Ptr[MsMutex]

export extern fn msrt_mutex_lock(m Ptr[MsMutex]) Void

export extern fn msrt_mutex_unlock(m Ptr[MsMutex]) Void

export extern fn msrt_mutex_free(m Ptr[MsMutex]) Void

export extern fn msrt_cancel_deliver() Void

export extern fn msrt_cancel_point() Void

export MS_WAIT_TIMEOUT UInt32 := 8
export MS_WAIT_CANCELLED UInt32 := 16

export extern fn ms_token_new(flags UInt32) UInt64

export extern fn ms_token_park(id UInt64, timeout_ns Int) UInt32

export extern fn ms_token_park_at(id UInt64, at_ns Int) UInt32

export extern fn ms_token_post(id UInt64) Void

export extern fn ms_token_post_remote(id UInt64) Void

export extern fn ms_token_free(id UInt64) Void

export extern fn ms_task_cancel(handle UInt64) Void

export extern fn msrt_shield_enter() Void

export extern fn msrt_shield_exit() Void

// The scheduler threads the runtime starts at most.
export extern fn msrt_runtime_limit() Int

// Raw descriptor wait + step primitives backing DescriptorSource and DescriptorSink in
// @std/io/io.ms. `msrt_fd_wait` parks the task until `fd` is ready for `events` (1
// read, 2 write) and returns the ready bits; 0 when the descriptor cannot be watched,
// -1 when a read limit or deadline passed, -2 when the task was cancelled.
export extern fn msrt_fd_wait(fd, events Int) Int

export extern fn msrt_fd_prep(fd, flags Int, var file_left &UInt) Int

// Reads up to `cap` bytes from `fd`: `null` at EOF, empty `Bytes` when not ready.
export extern fn ms_fd_read(fd Int, check_ready Bool, cap UInt) Bytes?!

// Writes `data` from `start`: the byte count, 0 when the descriptor is full.
export extern fn ms_fd_write(fd Int, data Bytes, start UInt) UInt!

export extern fn msrt_fd_close(fd Int) Void

// The running task's read settings: `which` is TASK_READ_LIMIT (sets the limit, returns
// the previous one), TASK_READ_LIMIT_RESTORE, TASK_READ_WHOLE (sets, returns the
// previous setting) or TASK_READS_WHOLE (asks).
export extern fn msrt_task_read_ctl(which, value Int) Int

// A new promise whose work runs in the first task that waits on it, called with the
// promise's id.
export extern fn msrt_promise_defer(work fn(Int) Void) Int

export extern fn msrt_io_write_bytes_stderr(data Bytes) Void

export extern fn msrt_ucd_bytes() Bytes

export extern fn msrt_html_entities_bytes() Bytes

export extern fn msrt_ucd_props_bytes() Bytes

// `text` without leading (`at_start`) and trailing (`at_end`) white space, borrowed from `text`.
export extern fn msrt_string_trim_by(hold text String, at_start, at_end Bool) &String

export extern fn msrt_string_fields(hold text String) List[&String]

// Ensures `text` owns a buffer with room for at least `bytes` total UTF-8 bytes.
export extern fn msrt_string_reserve(var text &String, bytes UInt) Void

// The counted block behind `Shared[T]` (src/runtime/core/shared.c). `msrt_shared_new`
// moves `value` into a new block with one reference and returns the address of the
// value inside it.
// ms: allow MSL143 the runtime shared cell header precedes an arbitrary payload type T
export extern fn msrt_shared_new[T](move value T) Ptr[Void]

// ms: allow MSL143 the runtime shared cell header precedes an arbitrary payload type T
export extern fn msrt_shared_retain(value Ptr[Void]?) Void

// Drops one reference; the last one drops the value and frees the block. Ignores null.
// ms: allow MSL143 the runtime shared cell header precedes an arbitrary payload type T
export extern fn msrt_shared_release(value Ptr[Void]?) Void

// True when the caller holds the only reference.
// ms: allow MSL143 the runtime shared cell header precedes an arbitrary payload type T
export extern fn msrt_shared_unique(value Ptr[Void]?) Bool

// Frees the block shell after `take()` has moved the value out, without dropping
// `value`.
// ms: allow MSL143 the runtime shared cell header precedes an arbitrary payload type T
export extern fn msrt_shared_free_shell(value Ptr[Void]?) Void
