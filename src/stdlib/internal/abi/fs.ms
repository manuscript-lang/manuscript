// ms: allow_effect ffi

// Every native of the fs domain that Manuscript code calls: the one place these C
// functions are declared.

import (
	Bytes from "@std/bytes.ms",
	Ptr from "@std/c.ms",
	FileSystemInfo from "@std/os/fs.ms",
	Timestamp from "@std/time.ms",

	MsBuf, MsFsDirEntry, MsFsEvent, MsFsStatRaw from "@std/internal/abi/types.ms",
	NativeFileRaw, NativeWatcherRaw from "@std/internal/fs/fs.ms",
)

export extern fn ms_fs_file_free(file Ptr[NativeFileRaw]?) Void

export extern fn msstd_io_close(file Ptr[NativeFileRaw]?) Void!

export extern fn msstd_fs_file_clone(file Ptr[NativeFileRaw]?) Ptr[NativeFileRaw]?!

export extern fn msstd_fs_file_clone_into(output, input Ptr[NativeFileRaw]?) Void!

// Reads up to `cap` bytes into `dst` (a plain C ABI call: Manuscript allocated the
// buffer and builds the
// `Bytes`). `positioned` reads at `offset` instead of the stream position; `until_eof` ends the read with `null`
// when no byte was read.
export extern fn ms_io_read_into(
	file Ptr[NativeFileRaw]?, offset Int, positioned, text, until_eof Bool,
	dst Ptr[UInt8], cap UInt
) UInt?!

export extern fn msstd_io_write_bytes(file Ptr[NativeFileRaw]?, data Bytes) Void!

export extern fn msstd_fs_file_pwrite(
	file Ptr[NativeFileRaw]?, offset UInt, data Bytes, positioned Bool
) Void!

export extern fn ms_fs_file_read_whole(file Ptr[NativeFileRaw]?, max_bytes UInt?) MsBuf!

export extern fn msstd_fs_file_stat_raw(file Ptr[NativeFileRaw]?) MsFsStatRaw!

// Copies the file's name into `buf` and returns its length.
export extern fn ms_fs_file_name_text(
	file Ptr[NativeFileRaw]?, buf Ptr[UInt8], cap UInt
) UInt

// The `op` of `msstd_fs_file_op`; the runtime's `FILE_OP_*` in runtime/std/fs_shared.h.
export FILE_OP_TRUNCATE Int := 0
export FILE_OP_SYNC Int := 1
export FILE_OP_DATA_SYNC Int := 2
export FILE_OP_TRY_LOCK Int := 3
export FILE_OP_UNLOCK Int := 4
export FILE_OP_CHMOD Int := 5
export FILE_OP_CHOWN Int := 6
export FILE_OP_SEEK Int := 7

export extern fn msstd_fs_file_op(file Ptr[NativeFileRaw]?, op, a, b Int) Int!

export extern fn msstd_fs_file_set_times(
	file Ptr[NativeFileRaw]?, accessed, modified Timestamp
) Void!

export extern fn ms_fs_watch_next(watcher Ptr[NativeWatcherRaw]?) MsFsEvent?!

export extern fn msstd_fs_watch_close(watcher Ptr[NativeWatcherRaw]?) Void

export extern fn ms_fs_watch_free(watcher Ptr[NativeWatcherRaw]?) Void

export extern fn msstd_fs_watch_native(
	path String, recursive Bool, max_events UInt?, overflow String
) Ptr[NativeWatcherRaw]?!

// The text a path resolves to, written into `dst`: `which` is PATH_REALPATH or
// PATH_READLINK.
export extern fn ms_fs_path_into(path Bytes, which Int, dst Ptr[UInt8], cap UInt) UInt!

export extern fn ms_fs_read_whole(path String, max_bytes UInt?) MsBuf!

export extern fn msstd_fs_write_file(path String, data Bytes, replace Bool) Void!

export extern fn msstd_fs_append_file(path String, data Bytes) Void!

// The file-write pool: `take` true asks for room for `bytes` and returns whether it was
// granted; false gives the room back.
export extern fn msstd_fs_pool(take Bool, bytes Int) Bool

export extern fn msstd_fs_open(
	path Bytes, mode_code Int, mode UInt
) Ptr[NativeFileRaw]?!

export extern fn msstd_fs_stat_raw(path Bytes, follow Bool) MsFsStatRaw!

export extern fn msstd_fs_exists(path String, follow Bool) Int!

export extern fn msstd_fs_scandir_typed(path Bytes) List[MsFsDirEntry]!

// The `op` of `msstd_fs_path_op`; the runtime's `J_*` in runtime/std/fs_shared.h.
export PATH_OP_MKDIR Int := 0
export PATH_OP_REMOVE Int := 1
export PATH_OP_RENAME Int := 2
export PATH_OP_LINK Int := 3
export PATH_OP_SYMLINK Int := 4
export PATH_OP_CHMOD Int := 5
export PATH_OP_ACCESS Int := 6
export PATH_OP_CHOWN Int := 7
export PATH_OP_TRUNCATE Int := 8

export extern fn msstd_fs_path_op(
	op Int, path, other Bytes, a, b Int, follow Bool
) Void!

export extern fn msstd_fs_set_times(
	path Bytes, accessed, modified Timestamp, follow Bool
) Void!

export extern fn msstd_fs_stat_filesystem(path String) FileSystemInfo!

export extern fn msstd_fs_wait_tick(interval_ns Int) Void!

// The temporary directory in `/` form, as the host spells it; empty when the host has
// none.
export extern fn ms_host_tmp_dir() Bytes

export extern fn msstd_embed_bytes(encoded String) Bytes
