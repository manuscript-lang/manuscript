// ms: words 5 file or directory not found

import (
	Bytes from "@std/bytes.ms",
	ConstPtr, Ptr, list_ptr from "@std/c.ms",
	FileEvent, FileHandle, FileSystemInfo, RawWatcher from "@std/os/fs.ms",
	Timestamp from "@std/time.ms",

	RawBuf,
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

export type NativeStat {
	size, mode, block_size, blocks, rdev, device, inode, links, uid, gid UInt
	m_sec, m_ns, a_sec, a_ns, c_sec, c_ns, b_sec, b_ns, created_present Int
}

export type NativeDirEntry {
	name Bytes
	kind Int
}

export extern fn msstd_io_close(file NativeFile) Void!

export extern fn msstd_fs_file_clone(file NativeFile) FileHandle!

export extern fn msstd_fs_file_clone_into(output, input NativeFile) Void!

// Reads up to `cap` bytes into `dst` (a plain C ABI call: Manuscript allocated the
// buffer and builds the
// `Bytes`). `positioned` reads at `offset` instead of the stream position; `until_eof` ends the read with `null`
// when no byte was read.
extern fn ms_io_read_into(
	file NativeFile, offset Int, positioned, text, until_eof Bool, dst Ptr[UInt8],
	cap UInt
) UInt?!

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

export extern fn msstd_io_write_bytes(file NativeFile, data Bytes) Void!

export extern fn msstd_fs_file_pwrite(
	file NativeFile, offset UInt, data Bytes, positioned Bool
) Void!

extern fn ms_fs_file_read_whole(file NativeFile, max_bytes UInt?) RawBuf!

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

export extern fn msstd_fs_file_stat_raw(file NativeFile) NativeStat!

// Copies the file's name into `buf` and returns its length.
extern fn ms_fs_file_name_text(file NativeFile, buf Ptr[UInt8], cap UInt) UInt

// ms: allow_effect ffi
export fn fs_file_name(file &NativeFile) Bytes {
	return bytes_from_c(
		(buf) => ms_fs_file_name_text(file, buf.pointer(), buf.length())
	)
}

export extern fn msstd_fs_file_op(file NativeFile, op, a, b Int) Int!

export extern fn msstd_fs_file_set_times(
	file NativeFile, accessed, modified Timestamp
) Void!

// One watch event as C hands it over: the path bytes and the kind (0 change, 1 rename,
// 2 rescan).
type RawWatchEvent {
	path_ptr, path_len, path_cap UInt
	kind Int
}

extern fn ms_fs_watch_next(watcher NativeWatcher) RawWatchEvent?!

// The next event as a one-element batch, or null once the watcher ends.
// ms: allow_effect ffi
export fn msstd_fs_watch_next(watcher &NativeWatcher) List[FileEvent]?! {
	raw := ms_fs_watch_next(watcher)?
	if raw == null { return ok(null) }

	bytes := msrt_bytes_adopt(raw.path_ptr, raw.path_len, raw.path_cap)
	path := lossy_utf8(bytes)
	kind := if raw.kind == 2 { "rescan" } else if raw.kind == 1 { "rename" } else { "change" }
	return ok([FileEvent(path, kind)])
}

export extern fn msstd_fs_watch_close(watcher NativeWatcher) Void

export extern fn msstd_fs_watch_native(
	path String, recursive Bool, max_events UInt?, overflow String
) RawWatcher!

// The text a path resolves to, written into `dst`: `which` is PATH_REALPATH or
// PATH_READLINK.
extern fn ms_fs_path_into(path Bytes, which Int, dst Ptr[UInt8], cap UInt) UInt!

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

extern fn ms_fs_read_whole(path String, max_bytes UInt?) RawBuf!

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

export extern fn msstd_fs_write_file(path String, data Bytes, replace Bool) Void!

export extern fn msstd_fs_append_file(path String, data Bytes) Void!

// The file-write pool: `take` true asks for room for `bytes` and returns whether it was
// granted; false gives the room back.
extern fn msstd_fs_pool(take Bool, bytes Int) Bool

export fn fs_pool_admit(bytes Int) Bool {
	return msstd_fs_pool(true, bytes)
}

export fn fs_pool_release() Void {
	void msstd_fs_pool(false, 0)
}

export extern fn msstd_fs_open(path Bytes, mode_code Int, mode UInt) NativeFile!

export extern fn msstd_fs_stat_raw(path Bytes, follow Bool) NativeStat!

export extern fn msstd_fs_exists(path String, follow Bool) Int!

// `MsFsDirEntry`: the name (a `Bytes`, adopted below) and the kind.
extern type DirEntry {
	name_ptr ConstPtr[UInt8]?
	name_len, name_cap UInt64
	kind Int64
}

// What `ms_fs_scandir` fills: the entries and how many.
extern type DirList {
	items Ptr[DirEntry]?
	count UInt64
}

extern fn ms_fs_scandir(path Bytes) DirList!

extern fn ms_fs_dir_free(items Ptr[DirEntry]) Void

// The entries of directory `path`, each a name and a kind (0 unknown, 2 directory, 3
// link).
// ms: allow_effect ffi
export fn msstd_fs_scandir_typed(path &Bytes) List[NativeDirEntry]! {
	dir := ms_fs_scandir(path)?
	items := dir.items
	if items == null { return ok([]) }

	var out = List[NativeDirEntry]()

	for entry in items.as_const().copy(dir.count) {
		var name = Bytes()
		text := entry.name_ptr
		if text != null {
			name = msrt_bytes_adopt(text.address(), entry.name_len, entry.name_cap)
		}
		out.append(NativeDirEntry(name: name, kind: entry.kind))
	}

	ms_fs_dir_free(items)
	return ok(out)
}

export extern fn msstd_fs_path_op(
	op Int, path, other Bytes, a, b Int, follow Bool
) Void!

export extern fn msstd_fs_set_times(
	path Bytes, accessed, modified Timestamp, follow Bool
) Void!

export extern fn msstd_fs_stat_filesystem(path String) FileSystemInfo!

export extern fn msstd_fs_wait_tick(interval_ns Int) Void!
