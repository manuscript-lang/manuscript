import (
	Bytes from "@std/bytes.ms",
	list_ptr from "@std/c.ms",
	FileEvent, FileEventKind from "@std/os/fs.ms",

	ms_fs_file_name_text,
	ms_fs_file_read_whole,
	ms_fs_path_into,
	ms_fs_read_whole,
	ms_fs_watch_next,
	ms_io_read_into,
	msstd_fs_file_op,
	msstd_fs_pool from "@std/internal/abi/fs.ms",
	msrt_bytes_adopt,
	msrt_bytes_buffer,
	msrt_list_into_bytes from "@std/internal/c/bytes.ms",
	bytes_from_c from "@std/internal/c/text.ms",
	lossy_utf8 from "@std/internal/fs/path.ms",
	invalid_input from "@std/internal/runtime/errors.ms",
)

// The runtime handle behind a `FileHandle`.
export extern type NativeFile

// The runtime handle behind a `RawWatcher`.
export extern type NativeWatcher

// The native watcher a watch operation returns; `watch` wraps it into a stream.
export type RawWatcher {
	// The runtime handle for the watch; the stream releases it when it closes.
	native NativeWatcher
}

// The next chunk of at most `max_bytes` (and never more than 64 KiB), or null at the
// end.
// ms: allow_effect ffi
export fn io_read(file &NativeFile, max_bytes UInt?) Bytes?! {
	limit := max_bytes or IO_CHUNK
	cap := if limit < IO_CHUNK { limit } else { IO_CHUNK }
	var buf = msrt_bytes_buffer(cap)
	got := ms_io_read_into(file, 0, false, true, true, list_ptr(buf), cap)?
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
		file, offset.to_int() or -1, positioned, false, false, list_ptr(buf), size
	)?
	buf.truncate(got or 0)
	return ok(msrt_list_into_bytes(buf))
}

IO_CHUNK UInt := 65536

// The rest of an open file (up to `max_bytes`): the runtime reads it into memory it
// hands over.
// ms: allow_effect ffi
export fn file_read_whole(file &NativeFile, max_bytes UInt?) Bytes! {
	raw := ms_fs_file_read_whole(file, max_bytes)?
	return ok(msrt_bytes_adopt(raw.ptr, raw.len, raw.cap))
}

export FILE_OP_SEEK Int := 7

export fn fs_file_seek(file &NativeFile, offset, origin Int) Int! {
	return msstd_fs_file_op(file, FILE_OP_SEEK, offset, origin)
}

// ms: allow_effect ffi
export fn fs_file_name(file &NativeFile) Bytes {
	return bytes_from_c(
		(buf) => ms_fs_file_name_text(file, buf.pointer(), buf.length())
	)
}

// The next event, or null once the watcher ends.
// ms: allow_effect ffi
export fn msstd_fs_watch_next(watcher &NativeWatcher) FileEvent?! {
	raw := ms_fs_watch_next(watcher)?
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
