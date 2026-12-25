// ms: allow_effect ffi
// ms: allow_effect std.fs.delete
// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	Ptr, bytes_ptr from "@std/c.ms",
	Placement, Promise, PromiseOptions, promise from "@std/concurrency/promise.ms",
	Writable from "@std/core.ms",
	decode_first from "@std/data/utf8.ms",
	ReadStream from "@std/io/io.ms",
	CopyOptions, FileEvent, FileEventKind, FileHandle, FileInfo, OpenMode, OpenOptions,
	canonicalize, copy, open, remove, rename, stat from "@std/os/fs.ms",
	path as lexical_path from "@std/os/path.ms",

	memcmp from "@std/internal/abi/c.ms",
	PATH_READLINK, PATH_REALPATH, ms_fs_path_resolve, ms_fs_watch_free,
	ms_fs_watch_next, ms_io_read, msstd_fs_pool,
	msstd_fs_write_file from "@std/internal/abi/fs.ms",
	ms_host_cwd from "@std/internal/abi/process.ms",
	kind_words from "@std/internal/abi/status.ms",
	FsFile, FsWatcher from "@std/internal/abi/types.ms",
	bytes_clean, bytes_is_absolute, bytes_join,
	bytes_to_slashes from "@std/internal/path/core.ms",
	path_host_windows from "@std/internal/path/host.ms",
	already_exists, invalid_input from "@std/internal/runtime/errors.ms",
	monotonic_ns from "@std/internal/time/clock.ms",
)

export FS_MAX_DEPTH UInt := 1024

export fn wrap_fs_error(cause &Error, detail &String) Error {
	kind := cause.kind.clone() or ""
	if kind == "EIO" or kind.is_empty() or detail.is_empty() { return cause.clone() }

	words := kind_words(kind)
	if words == null { return cause.clone() }

	return Error(f"{words}: {detail}", kind: kind)
}

export fn lossy_utf8(raw &Bytes) String {
	valid := raw.decode_utf8()
	if valid != null { return valid }

	var out = BytesBuilder()
	var at UInt = 0
	n := raw.length()

	while at < n {
		scalar := decode_first(raw, at).scalar()

		if scalar != null {
			out.append_bytes(raw.view(at, at + scalar.width))
			at += scalar.width
		} else {
			out.append(239)
			out.append(191)
			out.append(189)
			at += 1
		}
	}

	return out.drain().decode_utf8() or ""
}

export fn valid_fs_bytes(raw &Bytes) Bool {
	return not raw.is_empty() and raw.index_of_byte(b'\0') == null
}

export fn fs_absolute_bytes(path Bytes) Bytes {
	windows := path_host_windows()
	if bytes_is_absolute(windows, path) { return bytes_clean(windows, path) }

	cwd := ms_host_cwd()
	if cwd_path := cwd {
		return bytes_join(
			windows, bytes_to_slashes(windows, cwd_path.view_bytes()), path
		)
	}

	return path
}

export fn compare_bytes(a, b &Bytes) Int {
	la := a.length()
	lb := b.length()
	n := la.min(lb)

	if n > 0 {
		cmp := memcmp(bytes_ptr(a), bytes_ptr(b), n).to_int()
		if cmp != 0 { return cmp }
	}

	return if la < lb { -1 } else if la > lb { 1 } else { 0 }
}

export fn same_file(a, b &FileInfo) Bool {
	return a.device == b.device and a.inode == b.inode
}

// Replacing a file atomically and moving a tree across filesystems, built on the public
// file operations of `@std/os/fs.ms`.

// The file a write to `path` replaces: the target of a symbolic link, so the link
// stays, else `path`. A link that cannot be resolved (a dangling one) is replaced
// itself.
fn through_links(path &String) String {
	link := stat(path, follow_links: false)
	if link.is_error() or not link.get().is_symlink() { return path.clone() }

	return canonicalize(path).get_or(path.clone())
}

// A sibling name for `path` that stays within the 255-byte file name limit: the file
// name is cut to 32 characters.
fn temporary_name(path, stamp &String) String {
	var split UInt = 0
	slash := path.last_index_of("/")
	if slash != null { split = slash + 1 }

	slash := path.last_index_of("\\")
	if slash != null {
		if slash + 1 > split { split = slash + 1 }
	}

	directory := path.slice(0, split)
	name := path.view(split, path.length())
	return f"{directory}.{leading_scalars(name, 32)}.{stamp}.tmp"
}

// The first `count` scalars of `text`.
fn leading_scalars(text &String, count UInt) String {
	var end UInt = 0
	var seen UInt = 0

	for c in text.chars() {
		if seen == count { break }

		end += c.length()
		seen += 1
	}

	return text.view(0, end).clone()
}

export fn fs_replace_atomically(link &String, data &Bytes) Void! {
	path := through_links(link)
	existing := stat(path)
	var mode UInt = 420
	if info := existing { mode = info.permissions }

	stamp := monotonic_ns()
	var attempt UInt = 0

	while attempt < 16 {
		temporary := temporary_name(path, f"{stamp}.{attempt}")
		attempt += 1

		opened := open(
			temporary, OpenMode.Write, OpenOptions(exclusive: true, permissions: mode)
		)
		if opened.is_ok() {
			return finish_atomic(
				opened.get(), temporary, path, data,
				if existing.is_ok() { mode } else { null }
			)
		}
		if opened.err().kind != "EEXIST" { return error(opened.into_err()) }
	}

	return error(already_exists())
}

fn write_and_sync(var out &FileHandle, data &Bytes, mode UInt?) Void! {
	out.write(data)?
	if mode != null { out.chmod(mode)? }
	return out.sync()
}

// Writes, syncs, closes and renames the temporary file, removing it when any step
// fails.
fn finish_atomic(
	file FileHandle, temporary, path &String, data &Bytes, mode UInt?
) Void! {
	var out = file
	synced := write_and_sync(out, data, mode)
	closed := out.close()
	res := if synced.is_error() {
		synced
	} else if closed.is_error() {
		closed
	} else {
		rename(temporary, path)
	}
	if res.is_error() { void remove(temporary) }
	return res
}

export fn fs_move_by_copy(source, destination &String, cause &Error) Void! {
	info := stat(source, follow_links: false)
	if info.is_error() { return error(cause.clone()) }
	if stat(destination, follow_links: false).is_ok() {
		return error(already_exists())
	}

	copied := copy(
		source, destination, CopyOptions(recursive: info.get().is_directory())
	)

	if copied.is_error() {
		void remove(destination, recursive: true)
		return copied
	}

	return remove(source, recursive: true)
}

// The next chunk of at most `max_bytes` (and never more than 64 KiB), or null at the
// end.
// ms: allow_effect ffi
export fn io_read(file Ptr[FsFile]?, max_bytes UInt?) Bytes?! {
	limit := max_bytes or IO_CHUNK
	return ms_io_read(
		file, 0, false, true, if limit < IO_CHUNK { limit } else { IO_CHUNK }
	)
}

// Reads `size` bytes at `offset` (or at the stream position when not `positioned`).
// ms: allow_effect ffi
export fn file_pread(file Ptr[FsFile]?, offset, size UInt, positioned Bool) Bytes! {
	if size.to_int() == null { return error(invalid_input()) }
	return ok(
		ms_io_read(
			file, offset.to_int() or -1, positioned, false, size
		)? or Bytes()
	)
}

IO_CHUNK UInt := 65536

// The next event, or null once the watcher ends.
// ms: allow_effect ffi
fn msstd_fs_watch_next(watcher Ptr[FsWatcher]?) FileEvent?! {
	raw := ms_fs_watch_next(watcher)?
	if raw == null { return ok(null) }

	path := lossy_utf8(raw.path)
	kind := if raw.kind == 2 {
		FileEventKind.Rescan
	} else if raw.kind == 1 {
		FileEventKind.Rename
	} else {
		FileEventKind.Change
	}
	return ok(FileEvent(path, kind))
}

// ms: allow_effect ffi
export fn fs_canonicalize(path &Bytes) Bytes! {
	return ms_fs_path_resolve(path, PATH_REALPATH)
}

// ms: allow_effect ffi
export fn fs_read_link(path &Bytes) Bytes! {
	return ms_fs_path_resolve(path, PATH_READLINK)
}

// The lines of `text` with `\n` or `\r\n` removed; an unterminated last line keeps a
// trailing `\r`.
export fn fs_split_lines(text &String) List[String] {
	raw := text.view_bytes()
	var out = List[String]()
	var start UInt = 0

	while start < raw.length() {
		nl := raw.index_of_byte(10, start)
		i := nl or raw.length()
		var end = i
		if nl != null and end > start and raw[end - 1] == b'\r' {
			end -= 1
		}
		out.append(text.view(start, end).clone())
		start = i + 1
	}

	return out
}

type WatchSource {
	raw Ptr[FsWatcher]?
}

// Waits for the next change. null once the watched path itself has been removed (its
// removal event comes first). A stream closed by the caller ends (`null`); a native
// watcher that overflowed with policy `error` is `EOVERFLOW`; with the default `Rescan`
// it delivers one `Rescan` event instead.
fn var WatchSource.next() FileEvent?! {
	event := msstd_fs_watch_next(self.raw)?
	if event == null { return ok(null) }

	// Paths are spelled as `join` spells them on this host (Windows: backslashes).
	return ok(FileEvent(lexical_path(event.path).normalize().text.clone(), event.kind))
}

// Stops the watcher and waits for its worker to stop.
fn move WatchSource.close() Void! {
	ms_fs_watch_free(self.raw)
}

export fn fs_watch_stream(watcher Ptr[FsWatcher]?) ReadStream[FileEvent] {
	return ReadStream[FileEvent](WatchSource(watcher))
}

// A slot among the few in-flight copies of large write payloads. The blocking pool has
// a few threads, so a caller that would copy a large payload parks until a slot is free
// instead of piling copies up; dropping it frees the slot.
type WritePermit {
	held Bool
}

fn move WritePermit.drop() Void {
	if self.held {
		void msstd_fs_pool(false, 0)
	}
}

// Copies `data` and the path, takes a slot in the write pool, and starts the write. The
// task runs at once, so the slot frees the moment the write ends, not when the promise
// is dropped: `permit` is a local that drops at the end of the call.
export fn fs_start_write(path &String, data &Writable, mode Int) Promise[Void] {
	payload := data.view_bytes().clone()
	owned := path.clone()
	permit := WritePermit(held: msstd_fs_pool(true, payload.length().to_int() or 0))
	return promise(
		() => write_held(owned, payload, mode, permit),
		options: PromiseOptions(placement: Placement.Here)
	)
}

fn write_held(path &String, data &Bytes, mode Int, permit &WritePermit) Void! {
	void permit
	return msstd_fs_write_file(path, data, mode)
}

// Reads a path returned by the OS as text; bytes that are not UTF-8 return ENOTSUP.
export fn utf8_path(raw &Bytes, path &String) String! {
	text := raw.decode_utf8()
	if text == null {
		return error(Error(f"operation not supported: {path}", kind: "ENOTSUP"))
	}

	return ok(text)
}

// The native id argument for `id`: -1 leaves the id unchanged. An id too large for the
// native's signed argument is invalid input.
export fn id_arg(id UInt?) Int! {
	if id == null { return ok(-1) }

	value := id.to_int()
	if value == null { return error(invalid_input()) }

	return ok(value)
}
