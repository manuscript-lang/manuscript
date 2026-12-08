import Bytes from "@std/bytes.ms"

// An expected failure as a plain value: a message, a short code callers can branch on,
// and string details. Build one like any record:
// `Error("no such file", kind: "ENOENT", details: {"path": path})`. `T!` is
// `Result[T, Error]`.
export type Error {
	// Human-readable description of the failure.
	message String
	// A short code for what went wrong, or `null` when no code fits. The kind itself
	// never allocates when it is a literal or at most 15 bytes. The standard library
	// reports POSIX errno names (`EAUTH` is Manuscript's own), so
	// `error.kind == "ENOENT"` means the same on every platform:
	//
	// - `EINVAL`: caller input is invalid
	// - `EBADMSG`: input data is malformed
	// - `EOVERFLOW`: a limit was exceeded
	// - `ERANGE`: a value or index is out of range
	// - `ENOENT`: not found
	// - `EEXIST`: already exists
	// - `ENOTEMPTY`: directory not empty
	// - `EACCES`: permission denied
	// - `ENOTSUP`: unsupported
	// - `ENOTTY`: not a terminal
	// - `EBADF`: resource closed
	// - `EIO`: a task, process or peer ended abnormally
	// - `EAGAIN`: service unavailable
	// - `EBUSY`: resource busy
	// - `ENAMETOOLONG`: a file name or path is too long
	// - `ELOOP`: too many symbolic links
	// - `ENOSPC`: no space left on the device
	// - `EROFS`: the file system is read-only
	// - `EXDEV`: the paths are on different devices
	// - `EMFILE`: too many open files
	// - `ETIMEDOUT`: a deadline expired
	// - `ECANCELED`: cancelled
	// - `EAUTH`: authentication failed
	//
	// Your own code uses its own prefix, such as `"EQUOTA"`.
	kind String? = null
	// Extra facts about the failure, such as the path or operation, keyed by name.
	details Map[String, String] = Map[String, String]()
}

// The runtime reports a failed native as a status number; lowering builds the `Error`
// from these rows (`// ms: status <number> <kind> <words>`). The message is `<words>`,
// or `<words>: <text>` when the native explained itself, and `-` words mean the
// native's own text is the whole message. A module that words a status differently
// declares `// ms: words <number> <words>` at the top of its file, covering the externs
// that file declares.
// ms: status 1 EINVAL invalid input
// ms: status 2 ERANGE value out of range
// ms: status 3 EOVERFLOW limit exceeded
// ms: status 4 EBADMSG invalid data
// ms: status 5 ENOENT not found
// ms: status 6 EEXIST already exists
// ms: status 7 ENOTEMPTY directory not empty
// ms: status 8 EACCES permission denied
// ms: status 9 ENOTSUP operation not supported
// ms: status 10 EBADF resource is closed
// ms: status 11 EIO -
// ms: status 12 EAGAIN service unavailable
// ms: status 13 ETIMEDOUT operation timed out
// ms: status 14 EOVERFLOW output limit exceeded
// ms: status 15 ENOTTY not a terminal
// ms: status 17 EBUSY resource is busy
// ms: status 18 EAUTH authentication failed
// ms: status 19 ENAMETOOLONG file name too long
// ms: status 20 ELOOP too many symbolic links
// ms: status 21 ENOSPC no space left on device
// ms: status 22 EROFS read-only file system
// ms: status 23 EXDEV cross-device link
// ms: status 24 EMFILE too many open files

// The kind of the `Error` a runtime status stands for (see the rows above).
fn status_kind(status Int) String {
	if status == 1 { return "EINVAL" }
	if status == 2 { return "ERANGE" }
	if status == 3 { return "EOVERFLOW" }
	if status == 4 { return "EBADMSG" }
	if status == 5 { return "ENOENT" }
	if status == 6 { return "EEXIST" }
	if status == 7 { return "ENOTEMPTY" }
	if status == 8 { return "EACCES" }
	if status == 9 { return "ENOTSUP" }
	if status == 10 { return "EBADF" }
	if status == 11 { return "EIO" }
	if status == 12 { return "EAGAIN" }
	if status == 13 { return "ETIMEDOUT" }
	if status == 14 { return "EOVERFLOW" }
	if status == 15 { return "ENOTTY" }
	if status == 17 { return "EBUSY" }
	if status == 19 { return "ENAMETOOLONG" }
	if status == 20 { return "ELOOP" }
	if status == 21 { return "ENOSPC" }
	if status == 22 { return "EROFS" }
	if status == 23 { return "EXDEV" }
	if status == 24 { return "EMFILE" }

	return "EAUTH"
}

// The words of a status; `-` means the native's own text is the whole message.
fn status_words(status Int) String {
	if status == 1 { return "invalid input" }
	if status == 2 { return "value out of range" }
	if status == 3 { return "limit exceeded" }
	if status == 4 { return "invalid data" }
	if status == 5 { return "not found" }
	if status == 6 { return "already exists" }
	if status == 7 { return "directory not empty" }
	if status == 8 { return "permission denied" }
	if status == 9 { return "operation not supported" }
	if status == 10 { return "resource is closed" }
	if status == 11 { return "-" }
	if status == 12 { return "service unavailable" }
	if status == 13 { return "operation timed out" }
	if status == 14 { return "output limit exceeded" }
	if status == 15 { return "not a terminal" }
	if status == 17 { return "resource is busy" }
	if status == 19 { return "file name too long" }
	if status == 20 { return "too many symbolic links" }
	if status == 21 { return "no space left on device" }
	if status == 22 { return "read-only file system" }
	if status == 23 { return "cross-device link" }
	if status == 24 { return "too many open files" }

	return "authentication failed"
}

// The `Error` of a failed runtime native: `status` is the native's status number,
// `said` is the text the native explained itself in, or empty. `overrides` holds the
// `// ms: words NUMBER TEXT` lines of the file that declares the native, one per line, and takes the place of
// the status's usual words. Lowering calls this for every `extern fn` that returns
// `T!`.
fn msstd_status_error(status UInt8, move said String, overrides String) Error {
	number := status.to_int()

	// A native never ends a cancelled task itself: it frees what it holds and returns a
	// failure. The task ends here instead; the error built below is then never read.
	msrt_native_failed(status)

	kind := status_kind(number)
	words := override_words(overrides, number) or status_words(number)
	return status_error_text(words, kind, said)
}

// The words `overrides` gives `number`, if any.
fn override_words(overrides String, number Int) String? {
	if overrides.is_empty() { return null }

	prefix := f"{number} "

	for line in overrides.split("\n") {
		words := line.cut_prefix(prefix)
		if words != null { return words.clone() }
	}

	return null
}

fn status_error_text(words String, move kind, said String) Error {
	if words == "-" {
		if not said.is_empty() { return Error(said, kind: kind) }
		return Error("failed", kind: kind)
	}

	if said.starts_with(f"{words}: ") { return Error(said, kind: kind) }
	if not said.is_empty() { return Error(f"{words}: {said}", kind: kind) }

	return Error(words.clone(), kind: kind)
}

// Raises a programming fault with the supplied message and stops the current operation.
export fn panic(message String) Never { ... }

// The process-wide output buffer; standard output is flushed at exit
// (`msrt_io_*` natives).
extern fn msrt_io_write_stdout_end(text, end String) Void

// Ends the calling task as cancelled when `status` is a cancelled wait or the task was
// asked to stop.
extern fn msrt_native_failed(status UInt8) Void

// The compiler passes the descriptor of `T` after `list`, and `probe` by address.
export extern fn msrt_list_contains[T](hold list List[T], probe T) Bool

// The first position of `probe` in `list`, or null. The compiler passes the descriptor
// of
// `T` after `list`, and `probe` by address.
extern fn msrt_list_index_of[T](hold list List[T], probe T) Int?

// The last position of `probe` in `list`, or null; passed like `msrt_list_index_of`.
extern fn msrt_list_last_index_of[T](hold list List[T], probe T) Int?

// `list` repeated `count` times, as the method `repeated`. The compiler passes the
// descriptor of `T` after `list`.
extern fn msrt_list_repeated[T](hold list List[T], count Int) List[T]

// `list` without its first `count` elements, as the method `drop`; passed like
// `msrt_list_repeated`.
extern fn msrt_list_drop[T](hold list List[T], count Int) List[T]

// The first `count` elements of `list` as a copy. The compiler passes the descriptor of
// `T` after `list`; a result that is not a scalar is written through a trailing out
// pointer.
export extern fn msrt_list_take[T](hold list List[T], count Int) List[T]

// Consecutive copies of `size` elements of `list`, the last possibly shorter; empty for
// a `size` of zero or less.
export extern fn msrt_list_chunks[T](hold list List[T], size Int) List[List[T]]

// Every run of `size` consecutive elements of `list` as an overlapping copy; empty when
// `list` is shorter.
export extern fn msrt_list_windows[T](hold list List[T], size Int) List[List[T]]

// `list` followed by `other`, as a copy.
export extern fn msrt_list_concat[T](hold list, other List[T]) List[T]

// Reverses `list` in place.
export extern fn msrt_list_reverse[T](var list List[T]) Void

// Appends copies of the elements of `other` to `list`.
export extern fn msrt_list_extend[T](var list List[T], hold other List[T]) Void

// Puts `value` first in `list`, which takes it.
export extern fn msrt_list_prepend[T](var list List[T], move value T) Void

// Exchanges the elements at `i` and `j` of `list`.
export extern fn msrt_list_swap[T](var list List[T], i, j Int) Void

// Puts `value` last in `list`, which takes it.
export extern fn msrt_list_append[T](var list List[T], move value T) Void

// Removes and returns the last element of `list`, or null when it is empty.
export extern fn msrt_list_pop[T](var list List[T]) T?

// Puts `value` at `index` of `list`, which takes it. A fault leaves `value` with the
// caller;
// `msrt_list_insert_check` is called first.
export extern fn msrt_list_insert[T](var list List[T], index Int, move value T) Void

// Whether `index` can take an insert into a list of `length` elements; faults when not.
extern fn msrt_list_insert_check(length, index Int) Void

// Replaces the element at `index` of `list` with `value`, which `list` takes.
export extern fn msrt_list_set[T](var list List[T], index Int, move value T) Void

// Whether `index` is inside a list of `length` elements; faults when not.
extern fn msrt_list_set_check(length, index Int) Void

// Replaces the element at `index` of `list` with `value` and returns the old element.
export extern fn msrt_list_replace[T](var list List[T], index Int, move value T) T

// As `msrt_list_set_check`, for `replace`.
extern fn msrt_list_replace_check(length, index Int) Void

// Sets the elements of `list` in [`start`, `end`) to copies of `value`, which the call
// consumes.
export extern fn msrt_list_fill[T](var list List[T], move value T, start, end Int) Void

// Whether [`start`, `end`) is inside a list of `length` elements; faults when not.
extern fn msrt_list_fill_check(length, start, end Int) Void

// Replaces `count` elements of `list` from `start` with those of `replacement`, which
// the call consumes.
export extern fn msrt_list_splice[T](
	var list List[T],
	start,
	count Int,
	move replacement List[T],
) Void

// Whether `count` elements fit in a list of `length` elements from `start`; faults when
// not.
extern fn msrt_list_splice_check(length, start, count Int) Void

// Removes the element of `list` at `index` and returns it in a list of one, for the
// caller to close.
export extern fn msrt_list_remove_take[T](var list List[T], index Int) List[T]

// Removes the element of `list` at `index`.
export extern fn msrt_list_remove[T](var list List[T], index Int) Void

// Keeps the first `length` elements of `list`.
export extern fn msrt_list_truncate[T](var list List[T], length Int) Void

// Removes the elements of `list` from `start` up to `end` and returns them.
export extern fn msrt_list_drain[T](var list List[T], start, end Int) List[T]

// Copies the elements from `start` up to `end` over `list` from `target` on.
export extern fn msrt_list_copy_within[T](var list List[T], target, start, end Int) Void

// Orders `list` stably by `compare`. The compiler passes the descriptor of `T` after
// `list`, and the closure as a comparison callback with its environment.
export extern fn msrt_list_sort[T](var list List[T], compare fn(T, T) Int) Void

// A new list of the elements of `list` ordered stably by `compare`; passed like
// `msrt_list_sort`.
export extern fn msrt_list_sorted[T](hold list List[T], compare fn(T, T) Int) List[T]

/*
Writes `value` as text, followed by `end` (a newline unless given), to standard output. `print(chunk, end: "")` streams text without a newline.
A type that declares its own `to_string()` prints that text, also when nested in a list or map; other records print structurally.
`print` returns `Void`. Output to a terminal is flushed at each newline. Output to a pipe or file is flushed when the program blocks or exits, so a line printed before a wait is visible while it waits.
Use `stdout()` from `@std/io/io.ms` to write text with no appended newline, or `stdout_bytes()` for bytes.

<!-- manuscript-example: {"mode":"fragment","given":["total Int","order String"]} -->
```manuscript
print(f"total: {total}")
print(order)
```
*/
// ms: effect std.console.write
export fn print[T](value T, end String = "\n") Void {
	msrt_io_write_stdout_end(value.to_string(), end)
}

/*
Data that a write accepts as either text or raw bytes. `String` and `Bytes` both implement it, so
`write_file(path, "text")` and `write_file(path, bytes)` call the same function.
Text is written as its UTF-8 encoding.
*/
export interface Writable {
	// The bytes to write, as a new value the writer may keep.
	fn as_bytes() Bytes
}

/*
A resource that can be closed. A binding that holds one is closed when its scope ends, on every exit.

The implicit close behaves like `value.close()?`: a failed close becomes the function's error, after the
other bindings of the scopes it leaves have closed. A failed close is a fault where the function cannot
return an `Error`, or where the resource sits inside a holder (a record, list or temporary).
If the scope is already returning an error, that error is kept and the close error is dropped.
Call `close()` yourself to handle the failure; the binding is then consumed.
*/
export interface Closeable {
	/*
Releases the resource. The compiler calls this on every scope exit, including
returns, expected errors, faults and cancellation. A type whose release cannot fail
returns `ok()`.
    */
	move fn close() Void!
}

/*
A source of items that `for` walks: each `next` returns the following item, or `null` once exhausted.
`for item in source:` calls `next` until `null`. A variable or field path advances in place and
keeps its final state, while any other expression is held by the loop alone.
`next` should keep returning `null` after the end.
The item is a borrow: it stays valid, and the iterator stays unchanged, until the loop body ends. Clone it to keep it.
*/
export interface Iterator[T] {
	// Returns the next item, or null when no items remain. The item borrows from the
	// iterator (an iterator over a container borrows from the container instead).
	var fn next() T?
}

// Represents a value that may be absent: a `T` or `null`; a plain `T` converts where a
// `T?` is expected.
export enum Nullable[T] {
	// A present payload, retained by reference when T is mutable.
	some(
		// The contained value; unwrap and matching return this original payload.
		value T
	)
	// An absent value with no payload; no T needs to be constructed.
	null
}

// Returns `ok` with the value, or `error` with `cause` when `value` is `null`. The
// cause is built before the call whether or not it is used.
export fn ok_or[T, E](move value T?, move cause E) T!E {
	if value == null { return error(cause) }
	return ok(value)
}

// Holds either a successful value (`ok`) or an expected failure (`error`).
export enum Result[T, E] {
	// A successful result, retaining its payload without a deep copy.
	ok(
		// The successful value returned by unwrap, matching, or propagation.
		value T
	)
	// An expected failure value; it is distinct from faults and cancellation.
	error(
		// The original domain error, retained through compatible Result propagation.
		cause E
	)
}

// Reports whether this result contains a successful value.
fn Result[T, E].is_ok() Bool {
	match self {
		ok(_) => return true
		error(_) => return false
	}
}

// Reports whether this result contains an expected error.
fn Result[T, E].is_error() Bool {
	match self {
		ok(_) => return false
		error(_) => return true
	}
}

// Returns the successful payload; an error raises a fault, so use it only when
// failure is a bug. Prefer `?`, `if value := result:` or `get_or(default)`.
fn hold Result[T, E].get() &T {
	match self {
		ok(value) => return value
		error(cause) => panic(
			f"called Result.get() on error: {cause}; check is_ok first, or use get_or(default)"
		)
	}
}

// Returns the successful payload, or `default` when this is an error. The default is
// always evaluated; use `get_or_else` when it costs work.
fn move Result[T, E].get_or(move default T) T {
	if value := self { return value }
	return default
}

// Returns the error payload; check `is_error()` first, because a successful result
// raises a fault.
fn hold Result[T, E].err() &E {
	match self {
		ok(_) => panic("called Result.err() on ok; check is_error first")
		error(cause) => return cause
	}
}

// Returns the successful payload; for an error, calls `create` once with that error
// and returns its value.
fn move Result[T, E].get_or_else(create fn(move E) T) T {
	match self {
		ok(value) => return value
		error(cause) => return create(cause)
	}
}

// Returns this result when it is successful; for an error, calls `create` once with
// that error and returns the Result it produces.
fn move Result[T, E].or_else(create fn(move E) T!E) T!E {
	match self {
		ok(value) => return ok(value)
		error(cause) => return create(cause)
	}
}

// Transforms only an error, preserving a successful payload unchanged.
fn move Result[T, E].map_error[F](transform fn(move E) F) T!F {
	match self {
		ok(value) => return ok(value)
		error(cause) => return error(transform(cause))
	}
}

// Transforms only a successful payload, preserving an error unchanged.
fn move Result[T, E].map[U](transform fn(move T) U) U!E {
	match self {
		ok(value) => return ok(transform(value))
		error(cause) => return error(cause)
	}
}

// Calls `transform` only on success and returns the Result it produces; an error
// passes through. The error type stays the same.
fn move Result[T, E].and_then[U](transform fn(move T) U!E) U!E {
	match self {
		ok(value) => return transform(value)
		error(cause) => return error(cause)
	}
}

// Returns some with the original success payload, or null for an error.
fn move Result[T, E].to_optional() T? {
	match self {
		ok(value) => return value
		error(_cause) => return null
	}
}

// A type that can be compared for equality. Built-in data keeps its value
// semantics; an explicit implementation chooses what counts as the same value.
export interface Equal {
	// Compares this value with another value of the same type.
	fn equals(other Self) Bool
}

// A type with a total order; `compare` agrees with `equals` when both are implemented.
export interface Comparable {
	// Orders this value against another of the same type: negative when it sorts
	// before, zero when neither sorts first, positive when it sorts after.
	fn compare(other Self) Int
}

// A type whose values can be duplicated. Plain data is Clonable; resource handles,
// natives without a `clone` of their own (a `Regex`, a `Pipe`), function values, and
// any record, alternative or collection holding one of those are not. There is nothing
// to implement: the bound `T Clonable` makes `value.clone()` available on a type
// parameter.
export interface Clonable {
	// Returns an independent deep copy of this value.
	fn clone() Self
}

/*
A type whose values are plain data: no resource, function, interface value or runtime handle
anywhere inside. Bytes cross a boundary only as data, so `json.parse`, `json.stringify` and the
typed JSON stream codecs require `T Data`. Promises and pipes do not require this bound.

There is nothing to implement. Records and alternatives are `Data` when every field is.
Among the collections, a `List` is `Data` when its element is, and a `Map[String, T]` is `Data` when `T` is (it is a JSON object).
A `Set`, a `Map` with another key type, a `Closeable` type and an `opaque type` are never `Data`.
`JsonValue` is `Data` by declaration, so a dynamic JSON object travels as a `JsonValue`.
*/
export interface Data { ... }

// A type with its own text form. `f"{value}"`, `print` and a container's text use
// `to_string` when a record or alternative has one; the operation must return a
// `String`. Every standard type with a text form meets this interface the same way, by
// declaring `to_string`.
export interface Stringable {
	// Returns this value as text.
	fn to_string() String
}

// A type with a stable hash that is consistent with its `Equal` implementation.
export interface Hashable {
	// Returns a stable hash consistent with `equals` for the same value.
	fn hash() Int
}

/*
Returns a copy of `cause` with `context` in front of its message, as in
`error(wrap_error("read config", cause))`. The kind and details are kept, and the original message is
added to `details["cause"]`.
*/
export fn wrap_error(context String, cause Error) Error {
	var details = cause.details.clone()
	details.add("cause", cause.message.clone())
	return Error(context + ": " + cause.message, cause.kind.clone(), details)
}

// Combines `errors` into one error whose message holds theirs, one per line, and whose
// `count` detail is how many there were. Returns null when the list is empty.
export fn join_errors(errors List[Error]) Error? {
	if errors.is_empty() { return null }

	var text = ""

	for i in 0..errors.length() {
		if i > 0 {
			text += "\n"
		}
		text += errors[i].message
	}

	return Error(text, null, {"count": errors.length().to_string()})
}

// A nullable copies its payload; `null` stays `null`.
fn Nullable[T Clonable].clone() T? {
	match self {
		value => return value.clone()
		null => return null
	}
}

// A String is its own text.
fn String.to_string() String {
	return self.clone()
}

// Pads on the left (`pad_start`) or the right (`pad_end`) until the scalar length
// reaches `target_length`, repeating `padding` and cutting its last copy.
fn String.pad_start(target_length Int, padding String = " ") String {
	if target_length <= 0 or padding.is_empty() { return self.clone() }

	scalars := self.scalar_length()
	if target_length <= scalars { return self.clone() }

	missing := target_length - scalars
	if padding.length() == 1 {
		return padding.repeat(missing) + self
	}

	return padding_multi(padding, missing) + self
}

// Pads on the right until the scalar length reaches `target_length`; see `pad_start`.
fn String.pad_end(target_length Int, padding String = " ") String {
	if target_length <= 0 or padding.is_empty() { return self.clone() }

	scalars := self.scalar_length()
	if target_length <= scalars { return self.clone() }

	missing := target_length - scalars
	if padding.length() == 1 {
		return self + padding.repeat(missing)
	}

	return self + padding_multi(padding, missing)
}

fn padding_multi(padding String, missing Int) String {
	padding_scalars := padding.scalar_length()
	copies := (missing - 1) / padding_scalars + 1
	source := padding.repeat(copies)
	if missing % padding_scalars == 0 {
		return source
	}

	// ASCII padding: a byte is a scalar, so the filler is one copy of the first bytes.
	if padding.length() == padding_scalars {
		return source.view(0, missing).clone()
	}

	var filler = ""
	var count = 0

	for scalar in source.chars() {
		if count >= missing { break }

		filler += scalar
		count += 1
	}

	return filler
}

// Plain numbers and flags copy by value: their `clone` is the value itself.
fn Int.clone() Int {
	return self
}

// Returns the value itself: a Bool copies by value.
fn Bool.clone() Bool {
	return self
}

// Returns the value itself: a Float copies by value.
fn Float.clone() Float {
	return self
}

// Returns the value itself: a Float32 copies by value.
fn Float32.clone() Float32 {
	return self
}

// Returns the value itself: a Int8 copies by value.
fn Int8.clone() Int8 {
	return self
}

// Returns the value itself: a Int16 copies by value.
fn Int16.clone() Int16 {
	return self
}

// Returns the value itself: a Int32 copies by value.
fn Int32.clone() Int32 {
	return self
}

// Returns the value itself: a UInt8 copies by value.
fn UInt8.clone() UInt8 {
	return self
}

// Returns the value itself: a UInt16 copies by value.
fn UInt16.clone() UInt16 {
	return self
}

// Returns the value itself: a UInt32 copies by value.
fn UInt32.clone() UInt32 {
	return self
}

// Returns the value itself: a UInt64 copies by value.
fn UInt64.clone() UInt64 {
	return self
}

// Whether `a` and `b` hold the same text.
extern fn msrt_string_eq(hold a, b String) Bool

// The order of `a` against `b` by bytes: negative, zero or positive.
extern fn msrt_string_compare(hold a, b String) Int

// Whether `a` begins with `v`.
extern fn msrt_string_starts_with(hold a, v String) Bool

// Whether `a` ends with `v`.
extern fn msrt_string_ends_with(hold a, v String) Bool

// The number of Unicode scalars in `s`.
extern fn msrt_string_scalar_length(hold s String) Int

// Whether `v` occurs in `a`.
extern fn msrt_string_contains(hold a, v String) Bool

// How many times `v` occurs in `a`, without overlap.
extern fn msrt_string_count(hold a, v String) Int

// `s` without leading and trailing white space, borrowed from `s`.
extern fn msrt_string_trim(hold s String) &String

// `s` without leading white space, borrowed from `s`.
extern fn msrt_string_trim_start(hold s String) &String

// `s` without trailing white space, borrowed from `s`.
extern fn msrt_string_trim_end(hold s String) &String

// The bytes of `s` from `start` up to `end`, borrowed from `s`; a bound outside the
// text or inside a scalar faults.
extern fn msrt_string_view(hold s String, start, end Int) &String

// The scalar at byte offset `at` of `s`, which is the start of a scalar of the text.
extern fn msrt_string_scalar_text(hold s String, at Int) String

// The lines of `s`, each borrowed from `s`.
extern fn msrt_string_lines(hold s String) List[&String]

// The bytes of `s` as a copy.
extern fn msrt_string_to_bytes(hold s String) Bytes

// The bytes of `s`, borrowed from `s`.
extern fn msrt_string_view_bytes(hold s String) &Bytes

// The byte offset of the first `v` in `a`, or none.
extern fn msrt_string_index_of(hold a, v String) Int?

// The byte offset of the last `v` in `a`, or none.
extern fn msrt_string_last_index_of(hold a, v String) Int?

// The byte offset of the first scalar of `s` that is in `set`, or none.
extern fn msrt_string_index_any(hold s, set String) Int?

// `value` as text in base `radix` (2 to 36), or null when `radix` is outside that range.
extern fn msrt_int_to_string_radix(value, radix Int) String?

// `value` read as unsigned, as text in base `radix`; passed like `msrt_int_to_string_radix`.
extern fn msrt_uint_to_string_radix(value UInt64, radix Int) String?

// The map natives. The compiler passes the descriptors of `K` and `V` after `map`, a
// key by address, and a `move` operand to the map; a result that is not a scalar is
// written through a trailing out pointer.

// Makes room for `extra` more entries.
extern fn msrt_map_reserve[K Hashable, V](var map Map[K, V], extra Int) Void

// Stores `value` under `key` only when the key is absent; the map takes both.
extern fn msrt_map_add_default[K Hashable, V](
	var map Map[K, V],
	move key K,
	move value V,
) Void

// Removes every entry.
extern fn msrt_map_clear[K Hashable, V](var map Map[K, V]) Void

// The keys in insertion order, borrowed from `map`.
extern fn msrt_map_keys[K Hashable, V](hold map Map[K, V]) &List[K]

// The values in insertion order, borrowed from `map`.
extern fn msrt_map_values[K Hashable, V](hold map Map[K, V]) &List[V]

// Whether an equal key is present.
extern fn msrt_map_contains[K Hashable, V](hold map Map[K, V], key K) Bool

// The value of an equal key, borrowed from `map`, or none.
extern fn msrt_map_get[K Hashable, V](hold map Map[K, V], key K) &V?

// The number of entries; the descriptors are unused.
extern fn msrt_map_length[K Hashable, V](hold map Map[K, V]) Int

// Stores `value` under `key`, which keeps its place when it is present.
extern fn msrt_map_add[K Hashable, V](var map Map[K, V], move key K, move value V) Void

// Removes an equal key.
extern fn msrt_map_remove[K Hashable, V](var map Map[K, V], key K) Void

// Stores `change` applied to the value of `key`, or to `initial` when the key is
// absent. The compiler passes `change` as a callback that replaces the value at the
// address it gets, then the closure itself.
extern fn msrt_map_update[K Hashable, V](
	var map Map[K, V],
	key K,
	move initial V,
	change fn(V) V
) Void

// Copies every entry of `other` into `map`.
extern fn msrt_map_merge[K Hashable, V](var map Map[K, V], hold other Map[K, V]) Void

// `remove`, `add` and `clear` that hand the replaced or removed values back as a list, so
// the caller can close them.
extern fn msrt_map_remove_take[K Hashable, V](var map Map[K, V], key K) List[V]

extern fn msrt_map_add_take[K Hashable, V](
	var map Map[K, V],
	move key K,
	move value V,
) List[V]

extern fn msrt_map_clear_take[K Hashable, V](var map Map[K, V]) List[V]

// The set natives. The compiler passes the descriptor of `T` after `set` and a value by
// address; a result that is not a scalar is written through a trailing out pointer.

// Adds `value`, which the set takes, or drops it when an equal one is present.
extern fn msrt_set_add[T Hashable](var set Set[T], move value T) Void

// The number of values; the descriptor is unused.
extern fn msrt_set_length[T Hashable](hold set Set[T]) Int

// Whether an equal value is present.
extern fn msrt_set_contains[T Hashable](hold set Set[T], value T) Bool

// Removes an equal value.
extern fn msrt_set_remove[T Hashable](var set Set[T], value T) Void

// Removes every value.
extern fn msrt_set_clear[T Hashable](var set Set[T]) Void

// Makes room for `extra` more values.
extern fn msrt_set_reserve[T Hashable](var set Set[T], extra Int) Void

// Copies of the values in insertion order.
extern fn msrt_set_values[T Hashable](hold set Set[T]) List[T]

// The values of `set` and `other`, `set` first.
extern fn msrt_set_union[T Hashable](hold set, other Set[T]) Set[T]

// The values of `set` that `other` also holds.
extern fn msrt_set_intersection[T Hashable](hold set, other Set[T]) Set[T]

// The values of `set` that `other` lacks.
extern fn msrt_set_difference[T Hashable](hold set, other Set[T]) Set[T]

// The values held by exactly one of `set` and `other`.
extern fn msrt_set_symmetric_difference[T Hashable](hold set, other Set[T]) Set[T]

// Whether every value of `set` is in `other`.
extern fn msrt_set_is_subset_of[T Hashable](hold set, other Set[T]) Bool

// Whether every value of `other` is in `set`.
extern fn msrt_set_is_superset_of[T Hashable](hold set, other Set[T]) Bool

// Whether `set` and `other` share no value.
extern fn msrt_set_is_disjoint_from[T Hashable](hold set, other Set[T]) Bool
