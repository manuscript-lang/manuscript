// ms: words 5 file or directory not found

import (
	Bytes from "@std/bytes.ms",
	Ptr from "@std/c.ms",
	FileEvent, FileHandle, FileSystemInfo, RawWatcher from "@std/os/fs.ms",
	Timestamp from "@std/time.ms",

	bytes_from_c from "@std/internal/c/text.ms",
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

export extern fn msstd_io_read(file NativeFile, max_bytes UInt?) Bytes?!

export extern fn msstd_io_write_bytes(file NativeFile, data Bytes) Void!

export extern fn msstd_fs_file_pread(
	file NativeFile, offset, max_bytes UInt, positioned Bool
) Bytes!

export extern fn msstd_fs_file_pwrite(
	file NativeFile, offset UInt, data Bytes, positioned Bool
) Void!

export extern fn msstd_fs_file_read_file(file NativeFile, max_bytes UInt?) Bytes!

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

export extern fn msstd_fs_watch_next(watcher NativeWatcher) List[FileEvent]?!

export extern fn msstd_fs_watch_close(watcher NativeWatcher) Void

export extern fn msstd_fs_watch_native(
	path String, recursive Bool, max_events UInt?, overflow String
) RawWatcher!

// The text a path resolves to: `which` is PATH_REALPATH or PATH_READLINK.
extern fn msstd_fs_path_text(path Bytes, which Int) Bytes!

export PATH_REALPATH Int := 0
export PATH_READLINK Int := 1

export fn fs_canonicalize(path &Bytes) Bytes! {
	return msstd_fs_path_text(path, PATH_REALPATH)
}

export extern fn msstd_fs_read_file(path String, max_bytes UInt?) Bytes!

export fn fs_read_link(path &Bytes) Bytes! {
	return msstd_fs_path_text(path, PATH_READLINK)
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

export extern fn msstd_fs_scandir_typed(path Bytes) List[NativeDirEntry]!

export extern fn msstd_fs_path_op(
	op Int, path, other Bytes, a, b Int, follow Bool
) Void!

export extern fn msstd_fs_set_times(
	path Bytes, accessed, modified Timestamp, follow Bool
) Void!

export extern fn msstd_fs_stat_filesystem(path String) FileSystemInfo!

export extern fn msstd_fs_wait_tick(interval_ns Int) Void!
