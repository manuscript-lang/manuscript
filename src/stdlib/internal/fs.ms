// ms: words 5 file or directory not found

import (
	Bytes from "@std/bytes.ms",
	FileEvent, FileHandle, FileSystemInfo, RawWatcher from "@std/os/fs.ms",
	Timestamp from "@std/time.ms",
)

// The runtime handle behind a `FileHandle`.
export extern type NativeFile

// The runtime handle behind a `RawWatcher`.
export extern type NativeWatcher

export type NativeStat {
	size, mode, block_size, blocks, rdev, device, inode, links, uid, gid, m_sec, m_ns, a_sec, a_ns, c_sec, c_ns, b_sec, b_ns, created_present Int
}

export type NativeDirEntry {
	name Bytes
	kind Int
}

export extern fn msstd_io_close(file NativeFile) Void!

export extern fn msstd_fs_file_clone(file NativeFile) FileHandle!

export extern fn msstd_fs_file_clone_into(output, input NativeFile) Void!

export extern fn msstd_io_read(file NativeFile, max_bytes Int?) Bytes?!

export extern fn msstd_io_write_bytes(file NativeFile, data Bytes) Void!

export extern fn msstd_fs_file_pread(
	file NativeFile,
	offset,
	max_bytes Int,
	positioned Bool,
) Bytes!

export extern fn msstd_fs_file_pwrite(
	file NativeFile,
	offset Int,
	data Bytes,
	positioned Bool,
) Void!

export extern fn msstd_fs_file_read_file(file NativeFile, max_bytes Int?) Bytes!

export extern fn msstd_fs_file_seek(file NativeFile, offset, origin Int) Int!

export extern fn msstd_fs_file_stat_raw(file NativeFile) NativeStat!

export extern fn msstd_fs_file_name(file NativeFile) String

export extern fn msstd_fs_file_op(file NativeFile, op, a, b Int) Int!

export extern fn msstd_fs_file_set_times(
	file NativeFile,
	accessed,
	modified Timestamp,
) Void!

export extern fn msstd_fs_watch_next(watcher NativeWatcher) List[FileEvent]?!

export extern fn msstd_fs_watch_close(watcher NativeWatcher) Void

export extern fn msstd_fs_watch_native(
	path String,
	recursive Bool,
	max_events Int?,
	overflow String,
) RawWatcher!

export extern fn msstd_fs_canonicalize(path Bytes) Bytes!

export extern fn msstd_fs_read_file(path String, max_bytes Int?) Bytes!

export extern fn msstd_fs_read_link(path Bytes) Bytes!

export extern fn msstd_fs_write_file(path String, data Bytes, replace Bool) Void!

export extern fn msstd_fs_append_file(path String, data Bytes) Void!

export extern fn msstd_fs_admit(bytes Int) Bool

export extern fn msstd_fs_release() Void

export extern fn msstd_fs_open(path Bytes, mode_code, mode Int) NativeFile!

export extern fn msstd_fs_stat_raw(path Bytes, follow Bool) NativeStat!

export extern fn msstd_fs_exists(path String, follow Bool) Int!

export extern fn msstd_fs_scandir_typed(path Bytes) List[NativeDirEntry]!

export extern fn msstd_fs_path_op(
	op Int,
	path,
	other Bytes,
	a,
	b Int,
	follow Bool,
) Void!

export extern fn msstd_fs_set_times(
	path Bytes,
	accessed,
	modified Timestamp,
	follow Bool,
) Void!

export extern fn msstd_fs_stat_filesystem(path String) FileSystemInfo!

export extern fn msstd_fs_tmpdir() String

export extern fn msstd_fs_random_u32() Int

export extern fn msstd_fs_wait_tick(interval_ns Int) Void!
