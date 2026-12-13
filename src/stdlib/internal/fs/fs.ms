// ms: allow_effect ffi
// ms: allow_effect std.clock.read
// ms: allow_effect std.fs.delete
// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write

import (
	Bytes from "@std/bytes.ms",
	Ptr, list_ptr from "@std/c.ms",
	ReadStream, WriteStream from "@std/io/io.ms",
	CopyOptions, FileEvent, FileEventKind, FileHandle, OpenMode, OpenOptions,
	canonicalize, copy, open, remove, rename, stat from "@std/os/fs.ms",
	now from "@std/time.ms",

	FILE_OP_SEEK, ms_fs_file_free, ms_fs_file_name_text, ms_fs_file_read_whole,
	ms_fs_path_into, ms_fs_read_whole, ms_fs_watch_free, ms_fs_watch_next,
	ms_io_read_into, msstd_fs_file_op, msstd_fs_pool, msstd_io_close,
	msstd_io_write_bytes from "@std/internal/abi/fs.ms",
	bytes_from_c, msrt_bytes_adopt, msrt_bytes_buffer,
	msrt_list_into_bytes from "@std/internal/c/memory.ms",
	fs_file_sync from "@std/internal/fs/ops.ms",
	lossy_utf8 from "@std/internal/fs/path.ms",
	already_exists, invalid_input from "@std/internal/runtime/errors.ms",
)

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

	stamp := now()
	var attempt UInt = 0

	while attempt < 16 {
		temporary := temporary_name(path, f"{stamp.seconds}.{stamp.nanos}.{attempt}")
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

// Writes, syncs, closes and renames the temporary file, removing it when any step
// fails.
fn finish_atomic(
	file FileHandle, temporary, path &String, data &Bytes, mode UInt?
) Void! {
	var out = file
	var prepared = out.write(data)

	if prepared.is_ok() {
		permissions := mode
		if permissions != null {
			prepared = out.chmod(permissions)
		}
	}

	synced := if prepared.is_error() { prepared } else { out.sync() }
	closed := out.close()

	if synced.is_error() {
		void remove(temporary)
		return synced
	}

	if closed.is_error() {
		void remove(temporary)
		return closed
	}

	moved := rename(temporary, path)
	if moved.is_error() {
		void remove(temporary)
	}
	return moved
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

// The runtime handle behind a `FileHandle`.
export extern type NativeFileRaw

export type NativeFile {
	raw Ptr[NativeFileRaw]?
}

// ms: allow_effect ffi
fn move NativeFile.drop() Void {
	ms_fs_file_free(self.raw)
}

// The runtime handle behind a `RawWatcher`.
export extern type NativeWatcherRaw

// The native watcher a watch operation returns; `watch` wraps it into a stream.
export type RawWatcher {
	// The runtime handle for the watch; `drop` releases it.
	raw Ptr[NativeWatcherRaw]?
}

// ms: allow_effect ffi
fn move RawWatcher.drop() Void {
	ms_fs_watch_free(self.raw)
}

// The next chunk of at most `max_bytes` (and never more than 64 KiB), or null at the
// end.
// ms: allow_effect ffi
export fn io_read(file &NativeFile, max_bytes UInt?) Bytes?! {
	limit := max_bytes or IO_CHUNK
	cap := if limit < IO_CHUNK { limit } else { IO_CHUNK }
	var buf = msrt_bytes_buffer(cap)
	got := ms_io_read_into(file.raw, 0, false, true, true, list_ptr(buf), cap)?
	if got == null { return ok(null) }

	buf.truncate(got)
	return ok(msrt_list_into_bytes(buf))
}

// Reads `size` bytes at `offset` (or at the stream position when not `positioned`).
// ms: allow_effect ffi
export fn file_pread(file &NativeFile, offset, size UInt, positioned Bool) Bytes! {
	if size.to_int() == null { return error(invalid_input()) }

	var buf = msrt_bytes_buffer(size)
	got := ms_io_read_into(
		file.raw, offset.to_int() or -1, positioned, false, false, list_ptr(buf), size
	)?
	buf.truncate(got or 0)
	return ok(msrt_list_into_bytes(buf))
}

IO_CHUNK UInt := 65536

// The rest of an open file (up to `max_bytes`): the runtime reads it into memory it
// hands over.
// ms: allow_effect ffi
export fn file_read_whole(file &NativeFile, max_bytes UInt?) Bytes! {
	raw := ms_fs_file_read_whole(file.raw, max_bytes)?
	return ok(msrt_bytes_adopt(raw.ptr, raw.len, raw.cap))
}

export fn fs_file_seek(file &NativeFile, offset, origin Int) Int! {
	return msstd_fs_file_op(file.raw, FILE_OP_SEEK, offset, origin)
}

// ms: allow_effect ffi
export fn fs_file_name(file &NativeFile) Bytes {
	return bytes_from_c(
		(buf) => ms_fs_file_name_text(file.raw, buf.pointer(), buf.length())
	)
}

// The next event, or null once the watcher ends.
// ms: allow_effect ffi
export fn msstd_fs_watch_next(watcher &RawWatcher) FileEvent?! {
	raw := ms_fs_watch_next(watcher.raw)?
	if raw == null { return ok(null) }

	bytes := msrt_bytes_adopt(raw.path_ptr, raw.path_len, raw.path_cap)
	path := lossy_utf8(bytes)
	kind := if raw.kind == 2 {
		FileEventKind.Rescan
	} else if raw.kind == 1 {
		FileEventKind.Rename
	} else {
		FileEventKind.Change
	}
	return ok(FileEvent(path, kind))
}

// The largest path any supported host returns: Windows' 32767 UTF-16 units are 98301
// UTF-8 bytes.
PATH_RESULT_MAX UInt := 98304

// ms: allow_effect ffi
fn path_text(path &Bytes, which Int) Bytes! {
	var buf = msrt_bytes_buffer(PATH_RESULT_MAX)
	got := ms_fs_path_into(path, which, list_ptr(buf), PATH_RESULT_MAX)?
	buf.truncate(got)

	// The result keeps no more memory than its length.
	return ok(msrt_list_into_bytes(buf).clone())
}

export PATH_REALPATH Int := 0
export PATH_READLINK Int := 1

// ms: allow_effect ffi
export fn fs_canonicalize(path &Bytes) Bytes! {
	return path_text(path, PATH_REALPATH)
}

// The whole file at `path` (up to `max_bytes`): the runtime reads it into memory it
// hands over.
// ms: allow_effect ffi
export fn fs_read_whole(path &String, max_bytes UInt?) Bytes! {
	raw := ms_fs_read_whole(path, max_bytes)?
	return ok(msrt_bytes_adopt(raw.ptr, raw.len, raw.cap))
}

// ms: allow_effect ffi
export fn fs_read_link(path &Bytes) Bytes! {
	return path_text(path, PATH_READLINK)
}

export fn fs_pool_admit(bytes Int) Bool {
	return msstd_fs_pool(true, bytes)
}

export fn fs_pool_release() Void {
	void msstd_fs_pool(false, 0)
}

type FileSource {
	native NativeFile
}

fn var FileSource.next() Bytes?! {
	return io_read(self.native, null)
}

fn move FileSource.close() Void! {
	return msstd_io_close(self.native.raw)
}

type FileSink {
	native NativeFile
}

fn var FileSink.write(value Bytes) Void! {
	return msstd_io_write_bytes(self.native.raw, value)
}

fn var FileSink.flush() Void! {
	return fs_file_sync(self.native)
}

fn move FileSink.close() Void! {
	return msstd_io_close(self.native.raw)
}

// A stream of chunks read from the open file `native`; closing it closes the file.
export fn fs_file_reader(native NativeFile) ReadStream[Bytes] {
	return ReadStream[Bytes](FileSource(native))
}

// A stream that writes to the open file `native`; flushing it syncs the file.
export fn fs_file_writer(native NativeFile) WriteStream[Bytes] {
	return WriteStream[Bytes](FileSink(native))
}

// The number of lines in `raw`: one per `\n`, plus an unterminated last line.
export fn fs_line_total(raw &Bytes) UInt {
	var total UInt = 0
	var at UInt = 0

	while at < raw.length() {
		total += 1

		nl := raw.index_of_byte(10, at)
		if nl == null { break }

		at = nl + 1
	}

	return total
}

// Whether the last line of `raw` has its `\n` (an empty `raw` counts as terminated).
export fn fs_ends_with_newline(raw &Bytes) Bool {
	return raw.is_empty() or raw[raw.length() - 1] == b'\n'
}

// The lines of `text` with `\n` or `\r\n` removed; an unterminated last line keeps a
// trailing `\r`.
export fn fs_split_lines(text &String, terminated Bool) List[String] {
	raw := text.view_bytes()
	var out = List[String]()
	var start UInt = 0

	while start < raw.length() {
		nl := raw.index_of_byte(10, start)
		i := nl or raw.length()
		var end = i
		if (nl != null or terminated) and end > start and raw[end - 1] == b'\r' {
			end -= 1
		}
		out.append(text.view(start, end).clone())
		start = i + 1
	}

	return out
}
