// ms: allow_effect ffi

// Every native of the runtime domain that Manuscript code calls: the one place these C
// functions are declared.

import (
	Bytes from "@std/bytes.ms",
	CInt, ConstPtr, Ptr from "@std/c.ms",
	BigInt from "@std/math/math.ms",

	Bignum, BnCtx, MsBuf from "@std/internal/abi/types.ms",
	NativeRawTerminalRaw, NativeTerminalSize from "@std/internal/runtime/io.ms",
)

// The process-wide output buffer; standard output is flushed at exit
// (`msrt_io_*` natives).
export extern fn msrt_io_write_stdout_end(text, end String) Void

// Ends the calling task as cancelled when `status` is a cancelled wait or the task was
// asked to stop.
export extern fn msrt_native_failed(status UInt8) Void

// Reads the lanes of a vector from the elements of `list` at `index`; the compiler
// checks the range first.
export extern fn msrt_list_load[T, N](list List[T], index UInt) Simd[T, N]

// Reads the lanes of a vector from the bytes at `index`; the compiler checks the range
// first.
export extern fn msrt_bytes_load[N](bytes Bytes, index UInt) Simd[UInt8, N]

// Writes the lanes of a vector over the elements of `list` at `index`; the compiler
// checks the range first.
export extern fn msrt_list_store[T, N](
	var list &List[T], index UInt, lanes Simd[T, N]
) Void

// Whether `a` and `b` hold the same text.
export extern fn msrt_string_eq(hold a, b String) Bool

// The order of `a` against `b` by bytes: negative, zero or positive.
export extern fn msrt_string_compare(hold a, b String) Int

// Whether `a` begins with `v`.
export extern fn msrt_string_starts_with(hold a, v String) Bool

// Whether `a` ends with `v`.
export extern fn msrt_string_ends_with(hold a, v String) Bool

// The number of Unicode scalars in `s`.
export extern fn msrt_string_scalar_length(hold s String) UInt

// Whether `v` occurs in `a`.
export extern fn msrt_string_contains(hold a, v String) Bool

// The scalar at byte `offset`, or `default` when it is not the start of one; without a
// default, a bad offset faults. Lowering reads an ASCII byte in line and calls this for
// the rest.
export extern fn msrt_string_scalar_at(hold s String, offset Int, default Int?) Int

// The `_take` twins of `to_bytes`, `upper`, `lower` and `replace`: a receiver that dies
// at the call gives them its storage.
export extern fn msrt_string_to_bytes_take(move s String) Bytes

export extern fn msrt_string_upper_take(move s String) String

export extern fn msrt_string_lower_take(move s String) String

export extern fn msrt_string_replace_take(
	move s String, hold old, replacement String
) String

// The bytes of `s` from `start` up to `end`, borrowed from `s`; a bound outside the
// text or inside a scalar faults.
export extern fn msrt_string_view(hold s String, start, end UInt) &String

// The scalar at byte offset `at` of `s`, which is the start of a scalar of the text.
export extern fn msrt_string_scalar_text(hold s String, at UInt) String

// The lines of `s`, each borrowed from `s`.
export extern fn msrt_string_lines(hold s String) List[&String]

// The bytes of `s` as a copy.
export extern fn msrt_string_to_bytes(hold s String) Bytes

// The bytes of `s`, borrowed from `s`.
export extern fn msrt_string_view_bytes(hold s String) &Bytes

// The bytes as text, or none when they are not valid UTF-8.
export extern fn msrt_bytes_decode_utf8(hold bytes Bytes) String?

// The `_take` twin of `decode_utf8`: the bytes are consumed either way.
export extern fn msrt_bytes_decode_utf8_take(move bytes Bytes) String?

// `value` as text in base `radix` (2 to 36), or null when `radix` is outside that range.
export extern fn msrt_int_to_string_radix(value, radix Int) String?

// `value` read as unsigned, as text in base `radix`; passed like `msrt_int_to_string_radix`.
export extern fn msrt_uint_to_string_radix(value UInt64, radix Int) String?

export extern fn msrt_bytes_hash(hold bytes Bytes) Int

export extern fn msrt_bytes_read_word(data Bytes, at UInt, width Int, little Bool) Int!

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

export extern fn ms_stdout_flush() Void

export extern fn ms_sys_fs_redirect_null(which CInt) CInt

export extern fn msstd_io_stdout_status(flush Bool) Void!

export extern fn msstd_terminal_raw_mode() Ptr[NativeRawTerminalRaw]?!

export extern fn msstd_terminal_size() NativeTerminalSize!

export extern fn ms_terminal_raw_terminal_free(handle Ptr[NativeRawTerminalRaw]?) Void

export extern fn msstd_terminal_raw_terminal_close(
	handle Ptr[NativeRawTerminalRaw]?
) Void

export extern fn msstd_terminal_raw_terminal_share(
	handle Ptr[NativeRawTerminalRaw]?
) Ptr[NativeRawTerminalRaw]?

export extern fn ms_terminal_read_bytes(
	handle Ptr[NativeRawTerminalRaw]?, quick Bool
) MsBuf?!

export extern fn msstd_terminal_raw_terminal_set_restore(
	handle Ptr[NativeRawTerminalRaw]?, text String
) Void

export extern fn msstd_terminal_raw_terminal_size(
	handle Ptr[NativeRawTerminalRaw]?
) NativeTerminalSize!

export extern fn msstd_terminal_raw_terminal_write(
	handle Ptr[NativeRawTerminalRaw]?, text String
) Void!

export extern fn msrt_realloc(block Ptr[UInt8]?, bytes UInt) Ptr[UInt8]?

export extern fn msrt_free(block Ptr[UInt8]?) Void

export extern fn BN_set_negative(b Ptr[Bignum], n CInt) Void

export extern fn BN_bn2lebinpad(a ConstPtr[Bignum], to Ptr[UInt8], tolen CInt) CInt

export extern fn BN_lebin2bn(s ConstPtr[UInt8], len CInt, ret Ptr[Bignum]?) Ptr[Bignum]?

export extern fn ms_wide_divide(high, low, divisor UInt64, remainder Ptr[UInt64]) UInt64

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

export extern fn msstd_bn_ctx() Ptr[BnCtx]

export extern fn msstd_bn_must(ok CInt) Void

export extern fn msstd_bn_is_no_inverse() UInt8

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

// In-memory pipes. A pipe starts with one writer, the Pipe
// value itself.
export extern fn msrt_pipe_new(capacity UInt) Int

// Another writing end.
export extern fn msrt_pipe_add_writer(pipe Int) Void

// Moves a value in; 0 written, 1 the reader is gone (the value is dropped). Never
// waits.
export extern fn msrt_pipe_write[T](pipe Int, move value T) Int

// A promise for the next value (take it with msrt_promise_take[T]); finishes with no
// value at the end.
export extern fn msrt_pipe_read(pipe Int) Int

// The next queued value without a promise; none when nothing is queued right now.
export extern fn msrt_pipe_try[T](pipe Int) T?

// 1 when a read would end with no value: every writer closed and nothing is queued.
export extern fn msrt_pipe_ended(pipe Int) Int

export extern fn msrt_pipe_brief_wait(pipe Int) Int

// A promise that finishes when no more than `capacity` values are queued, or the reader
// is gone.
export extern fn msrt_pipe_flush(pipe Int) Int

// Drops one writer of the pipe (`reader` false) or the reader itself (`reader` true).
export extern fn msrt_pipe_close(pipe Int, reader Bool) Void

// Raw descriptor wait + step primitives backing DescriptorSource and DescriptorSink in
// @std/io/io.ms. `msrt_fd_wait` parks the task until `fd` is ready for `events` (1
// read, 2 write) and returns the ready bits; 0 when the descriptor cannot be watched,
// -1 when a read limit or deadline passed, -2 when the task was cancelled.
export extern fn msrt_fd_wait(fd, events Int) Int

export extern fn msrt_fd_prep(fd, flags Int, var file_left &UInt) Int

// A plain C ABI read into `dst`: `null` at the end, 0 when the descriptor is not ready,
// else the byte count.
export extern fn ms_fd_read_into(
	fd Int, check_ready Bool, dst Ptr[UInt8], cap UInt
) UInt?!

// Writes `data` from `start`: the byte count, 0 when the descriptor is full.
export extern fn ms_fd_write_from(fd Int, src ConstPtr[UInt8], length, start UInt) UInt!

export extern fn msrt_fd_close(fd Int) Void

// The running task's read settings: `which` is TASK_READ_LIMIT (sets the limit, returns
// the previous one), TASK_READ_LIMIT_RESTORE, TASK_READ_WHOLE (sets, returns the
// previous setting) or TASK_READS_WHOLE (asks).
export extern fn msrt_task_read_ctl(which, value Int) Int

// A new promise whose work runs in the first task that waits on it, called with the
// promise's id.
export extern fn msrt_promise_defer(work fn(Int) Void) Int

export extern fn msrt_io_write_stderr(text String) Void

export extern fn msrt_io_write_bytes_stdout(data Bytes) Void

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
export extern fn msrt_shared_new[T](move value T) Ptr[UInt8]

export extern fn msrt_shared_retain(value Ptr[UInt8]?) Void

// Drops one reference; the last one drops the value and frees the block. Ignores null.
export extern fn msrt_shared_release(value Ptr[UInt8]?) Void

// 1 when the caller holds the only reference.
export extern fn msrt_shared_unique(value Ptr[UInt8]?) UInt8

// Frees the block shell after `take()` has moved the value out, without dropping
// `value`.
export extern fn msrt_shared_free_shell(value Ptr[UInt8]?) Void
