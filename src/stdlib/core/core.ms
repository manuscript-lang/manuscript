import (
	Bytes from "@std/bytes.ms",
	Ptr from "@std/c.ms",

	msrt_io_write_stdout_end, msrt_native_failed from "@std/internal/abi/runtime.ms",
	NativeErr, err_said from "@std/internal/c/text.ms",
)

// An expected failure as a plain value: a message, a short code callers can branch on,
// and string details. Build one like any record:
// `Error("no such file", kind: "ENOENT", details: {"path": path})`. `T!` is a
// Result: `ok` with a `T`, or `error` with an `Error`.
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
// from `STATUS_KINDS` and `STATUS_WORDS`. The message is the words, or
// `<words>: <text>` when the native explained itself, and `-` words mean the native's
// own text is the whole message. An unknown status is an authentication failure.

STATUS_KINDS Map[Int, String] := {
	1: "EINVAL", 2: "ERANGE", 3: "EOVERFLOW", 4: "EBADMSG", 5: "ENOENT", 6: "EEXIST",
	7: "ENOTEMPTY", 8: "EACCES", 9: "ENOTSUP", 10: "EBADF", 11: "EIO", 12: "EAGAIN",
	13: "ETIMEDOUT", 14: "EOVERFLOW", 15: "ENOTTY", 17: "EBUSY", 18: "EAUTH",
	19: "ENAMETOOLONG", 20: "ELOOP", 21: "ENOSPC", 22: "EROFS", 23: "EXDEV",
	24: "EMFILE"
}
STATUS_WORDS Map[Int, String] := {
	1: "invalid input", 2: "value out of range", 3: "limit exceeded", 4: "invalid data",
	5: "file or directory not found", 6: "already exists", 7: "directory not empty",
	8: "permission denied", 9: "operation not supported", 10: "resource is closed",
	11: "-", 12: "service unavailable", 13: "operation timed out",
	14: "output limit exceeded", 15: "not a terminal", 17: "resource is busy",
	18: "authentication failed", 19: "file name too long",
	20: "too many symbolic links", 21: "no space left on device",
	22: "read-only file system", 23: "cross-device link", 24: "too many open files"
}

// The kind of the `Error` a runtime status stands for (see the tables above).
fn status_kind(status Int) String {
	return STATUS_KINDS.get(status).clone() or "EAUTH"
}

// The words of a status; `-` means the native's own text is the whole message.
fn status_words(status Int) String {
	return STATUS_WORDS.get(status).clone() or "authentication failed"
}

// The `Error` of a failed runtime native: `status` is the native's status number,
// `err` is the plain failure text the native filled in (abi/err_text.h), or empty. Lowering calls this for
// every `extern fn` that returns `T!`.
// ms: allow_effect ffi
fn msstd_status_error(status UInt8, err Ptr[NativeErr]) Error {
	said := err_said(err)
	number := status.to_int()

	// A native never ends a cancelled task itself: it frees what it holds and returns a
	// failure. The task ends here instead; the error built below is then never read.
	msrt_native_failed(status)

	kind := status_kind(number)
	words := status_words(number)
	return status_error_text(words, kind, said)
}

fn status_error_text(words, kind, said String) Error {
	if words == "-" {
		if not said.is_empty() { return Error(said, kind: kind) }
		return Error("failed", kind: kind)
	}

	if said.starts_with(f"{words}: ") { return Error(said, kind: kind) }
	if not said.is_empty() { return Error(f"{words}: {said}", kind: kind) }

	return Error(words, kind: kind)
}

// Raises a programming fault with the supplied message and stops the current operation.
export fn panic(message &String) Never { ... }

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
export fn print[T](value &T, end &String = "\n") Void {
	msrt_io_write_stdout_end(value.to_string(), end)
}

/*
Data that a write accepts as either text or raw bytes. `String` and `Bytes` both implement it, so
`write_file(path, "text")` and `write_file(path, bytes)` call the same function.
Text is written as its UTF-8 encoding.
*/
export interface Writable {
	// Borrows the bytes to write without copying; a writer that keeps them clones.
	hold fn view_bytes() &Bytes
}

/*
A filesystem path given as text or as a `Path` from `@std/os/path.ms`. `String` and `Path` both implement it, so
`read_file("a.txt")` and `read_file(config_path)` call the same function.
*/
export interface PathLike {
	// Borrows the path text without copying; a function that keeps it clones.
	hold fn path_text() &String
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
export fn ok_or[T](value T?, cause Error) T! {
	if value == null { return error(cause) }
	return ok(value)
}

// Holds either a successful value (`ok`) or an expected failure (`error`).
export enum Result[T] {
	// A successful result, retaining its payload without a deep copy.
	ok(
		// The successful value returned by unwrap, matching, or propagation.
		value T
	)
	// An expected failure value; it is distinct from faults and cancellation.
	error(
		// The error, passed on unchanged by `?`.
		cause Error
	)
}

// Reports whether this result contains a successful value.
fn Result[T].is_ok() Bool {
	match self {
		ok(_) => return true
		error(_) => return false
	}
}

// Reports whether this result contains an expected error.
fn Result[T].is_error() Bool {
	match self {
		ok(_) => return false
		error(_) => return true
	}
}

// Returns the successful payload; an error raises a fault, so use it only when
// failure is a bug. Prefer `?`, `if value := result:` or `get_or(default)`.
fn hold Result[T].get() &T {
	match self {
		ok(value) => return value
		error(cause) => panic(
			f"called Result.get() on error: {cause}; check is_ok first, or use get_or(default)"
		)
	}
}

// Returns the successful payload, or `default` when this is an error. The default is
// always evaluated; use `get_or_else` when it costs work.
fn move Result[T].get_or(default T) T {
	if value := self { return value }
	return default
}

// Returns the error payload; check `is_error()` first, because a successful result
// raises a fault.
fn hold Result[T].err() &Error {
	match self {
		ok(_) => panic("called Result.err() on ok; check is_error first")
		error(cause) => return cause
	}
}

// Returns the error payload and consumes the result, so an error can be handed on
// without a copy: `if r.is_error() { return error(r.into_err()) }`. An ok result raises
// a fault.
fn move Result[T].into_err() Error {
	match self {
		ok(_) => panic("called Result.into_err() on ok; check is_error first")
		error(cause) => return cause
	}
}

// Returns the successful payload; for an error, calls `create` once with that error
// and returns its value.
fn move Result[T].get_or_else(create fn(Error) T) T {
	match self {
		ok(value) => return value
		error(cause) => return create(cause)
	}
}

// Returns this result when it is successful; for an error, calls `create` once with
// that error and returns the Result it produces.
fn move Result[T].or_else(create fn(Error) T!) T! {
	match self {
		ok(value) => return ok(value)
		error(cause) => return create(cause)
	}
}

// Transforms only an error, preserving a successful payload unchanged. Use it to add
// context: `r.map_error(e => wrap_error("read config", e))`.
fn move Result[T].map_error(transform fn(Error) Error) T! {
	match self {
		ok(value) => return ok(value)
		error(cause) => return error(transform(cause))
	}
}

// Transforms only a successful payload, preserving an error unchanged.
fn move Result[T].map[U](transform fn(T) U) U! {
	match self {
		ok(value) => return ok(transform(value))
		error(cause) => return error(cause)
	}
}

// Calls `transform` only on success and returns the Result it produces; an error
// passes through.
fn move Result[T].and_then[U](transform fn(T) U!) U! {
	match self {
		ok(value) => return transform(value)
		error(cause) => return error(cause)
	}
}

// Returns some with the original success payload, or null for an error.
fn move Result[T].to_optional() T? {
	match self {
		ok(value) => return value
		error(_cause) => return null
	}
}

// A type that can be compared for equality. Built-in data keeps its value
// semantics; an explicit implementation chooses what counts as the same value.
export interface Equal {
	// Compares this value with another value of the same type.
	fn equals(other &Self) Bool
}

// A type with a total order; `compare` agrees with `equals` when both are implemented.
export interface Comparable {
	// Orders this value against another of the same type: negative when it sorts
	// before, zero when neither sorts first, positive when it sorts after.
	fn compare(other &Self) Int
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

// A function type. There is nothing to implement: `fn(Int) Int` is Callable, `Int` is
// not. The bound `F Callable` restricts a type parameter to function types, as
// `CFn[F Callable]` does.
export interface Callable { ... }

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
export fn wrap_error(context &String, cause &Error) Error {
	var details = cause.details.clone()
	details.add("cause", cause.message.clone())
	return Error(context + ": " + cause.message, cause.kind.clone(), details)
}

// Combines `errors` into one error whose message holds theirs, one per line, and whose
// `count` detail is how many there were. Returns null when the list is empty.
export fn join_errors(errors &List[Error]) Error? {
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
fn String.pad_start(target_length UInt, padding &String = " ") String {
	fill := padding_for(self, target_length, padding)
	if fill.is_empty() { return self.clone() }

	return fill + self
}

// Pads on the right until the scalar length reaches `target_length`; see `pad_start`.
fn String.pad_end(target_length UInt, padding &String = " ") String {
	fill := padding_for(self, target_length, padding)
	if fill.is_empty() { return self.clone() }

	return self + fill
}

// The text that brings `text` up to `target_length` scalars: empty when it is already
// that long.
fn padding_for(text &String, target_length UInt, padding &String) String {
	if target_length == 0 or padding.is_empty() { return "" }

	scalars := text.scalar_length()
	if target_length <= scalars { return "" }

	missing := target_length - scalars
	if padding.length() == 1 { return padding.repeat(missing) }

	return padding_multi(padding, missing)
}

fn padding_multi(padding &String, missing UInt) String {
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
	var count UInt = 0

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

// Returns the value itself: an Int8 copies by value.
fn Int8.clone() Int8 {
	return self
}

// Returns the value itself: an Int16 copies by value.
fn Int16.clone() Int16 {
	return self
}

// Returns the value itself: an Int32 copies by value.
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
// The map natives. The compiler passes the descriptors of `K` and `V` after `map`, a
// key by address, and a `move` operand to the map; a result that is not a scalar is
// written through a trailing out pointer.

// The set natives. The compiler passes the descriptor of `T` after `set` and a value by
// address; a result that is not a scalar is written through a trailing out pointer.
