// ms: words 5 file or directory not found

import (
	Bytes from "@std/bytes.ms",
	Directory,
	DirectoryEntry,
	FileEvent,
	FileHandle,
	FileInfo,
	FileSystemInfo,
	RawWatcher from "@std/os/fs.ms",
	Duration, Timestamp from "@std/time.ms",
)

// The runtime handle behind a `FileHandle`.
export extern type NativeFile

// The runtime handle behind a `Directory`.
export extern type NativeDirectory

// The runtime handle behind a `FileWatcher`.
export extern type NativeWatcher

export extern fn msstd_io_close(file NativeFile) Void!

export extern fn msstd_fs_file_clone(file NativeFile) FileHandle!

export extern fn msstd_fs_file_clone_into(output, input NativeFile) Void!

export extern fn msstd_io_read(file NativeFile, max_bytes Int?) Bytes?!

export extern fn msstd_io_write_bytes(file NativeFile, data Bytes) Void!

export extern fn msstd_fs_file_read_at(
	file NativeFile,
	offset Int,
	max_bytes Int?,
) Bytes!

export extern fn msstd_fs_file_write_at(file NativeFile, offset Int, data Bytes) Void!

export extern fn msstd_fs_file_read_file(file NativeFile, max_bytes Int?) Bytes!

export extern fn msstd_fs_file_read_vectors(
	file NativeFile,
	sizes List[Int],
	offset Int,
) List[Bytes]!

export extern fn msstd_fs_file_write_vectors(
	file NativeFile,
	buffers List[Bytes],
	offset Int,
) Void!

export extern fn msstd_fs_file_seek(file NativeFile, offset, origin Int) Int!

export extern fn msstd_fs_file_stat(file NativeFile) FileInfo!

export extern fn msstd_fs_file_truncate(file NativeFile, size Int) Void!

export extern fn msstd_fs_file_sync(file NativeFile) Void!

export extern fn msstd_fs_file_data_sync(file NativeFile) Void!

export extern fn msstd_fs_file_try_lock(file NativeFile, exclusive Bool) Int!

export extern fn msstd_fs_file_unlock(file NativeFile) Void!

export extern fn msstd_fs_file_chmod(file NativeFile, mode Int) Void!

export extern fn msstd_fs_file_chown(file NativeFile, uid, gid Int) Void!

export extern fn msstd_fs_file_set_times(
	file NativeFile,
	accessed,
	modified Timestamp,
) Void!

export extern fn msstd_fs_directory_read(dir NativeDirectory) DirectoryEntry?!

export extern fn msstd_fs_directory_path(dir NativeDirectory) String

export extern fn msstd_fs_directory_close(dir NativeDirectory) Void

export extern fn msstd_fs_watch_next(watcher NativeWatcher) List[FileEvent]?!

export extern fn msstd_fs_watch_close(watcher NativeWatcher) Void

export extern fn msstd_fs_canonicalize(path Bytes) Bytes!

export extern fn msstd_fs_create_directory(path Bytes, recursive Bool) Void!

export extern fn msstd_fs_create_link(path, target Bytes) Void!

export extern fn msstd_fs_read_file(path String, max_bytes Int?) Bytes!

export extern fn msstd_fs_read_link(path Bytes) Bytes!

export extern fn msstd_fs_remove(path Bytes, recursive Bool) Void!

export extern fn msstd_fs_rename(source, destination String) Void!

export extern fn msstd_fs_temporary_root() String

export extern fn msstd_fs_temporary_directory(prefix String) String!

export extern fn msstd_fs_temporary_remove(path String) Void!

export extern fn msstd_fs_write_file(path String, data Bytes, replace Bool) Void!

export extern fn msstd_fs_access(path String, mode Int) Void!

export extern fn msstd_fs_append_file(path String, data Bytes) Void!

export extern fn msstd_fs_chmod(path Bytes, mode Int, follow Bool) Void!

export extern fn msstd_fs_chown(path String, uid, gid Int, follow Bool) Void!

export extern fn msstd_fs_admit(bytes Int) Bool

export extern fn msstd_fs_release() Void

export extern fn msstd_fs_truncate(path String, size Int) Void!

export extern fn msstd_fs_hard_link(source, destination String) Void!

export extern fn msstd_fs_open(path Bytes, flags String, mode Int) NativeFile!

export extern fn msstd_fs_directory_open(path String) Directory!

export extern fn msstd_fs_stat(path Bytes, follow Bool) FileInfo!

export extern fn msstd_fs_exists(path String, follow Bool) Int!

export extern fn msstd_fs_list(path String, max_entries Int?) List[DirectoryEntry]!

export extern fn msstd_fs_scandir(path Bytes) List[Bytes]!

export extern fn msstd_fs_set_times(
	path Bytes,
	accessed,
	modified Timestamp,
	follow Bool,
) Void!

export extern fn msstd_fs_stat_filesystem(path String) FileSystemInfo!

export extern fn msstd_fs_watch(
	path String,
	recursive Bool,
	interval Duration,
	max_entries Int?,
) RawWatcher!

export extern fn msstd_fs_watch_native(
	path String,
	recursive Bool,
	max_entries,
	max_events Int?,
	overflow String,
) RawWatcher!
