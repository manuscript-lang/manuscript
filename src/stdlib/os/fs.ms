// ms: allow_effect ffi
// ms: allow_effect std.clock.read
// ms: allow_effect std.clock.sleep
// ms: allow_effect std.fs.delete
// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write

/*
Files and directories.

Completion rule: an operation on a whole file's contents (`read_file`, `write_file`, `append_file`,
`write_atomic`) returns a `Promise` that is already running, so it can overlap other work; every other call
(metadata, directories, links, handles, copy, move, glob) blocks and returns `T!`.
Text and bytes use one function: `write_file(path, "text")` and `write_file(path, bytes)` both type-check.
Settings beyond a few parameters travel in an `*Options` record.

<!-- manuscript-example: {"mode":"fragment","given":[]} -->
```manuscript
import read_file, write_file from "@std/os/fs.ms"

write_file("notes.txt", "hello").wait()?
data := read_file("notes.txt").wait()?
print(data.length())
```
*/
import (
	Bytes from "@std/bytes.ms",
	Placement,
	Promise,
	PromiseOptions,
	promise,
	promise_when_idle from "@std/concurrency/promise.ms",
	PathLike, Writable from "@std/core.ms",
	ReadStream, WriteStream from "@std/io/io.ms",
	BigInt from "@std/math/math.ms",
	path as lexical_path from "@std/os/path.ms",
	Duration, Timestamp, milliseconds, monotonic, sleep from "@std/time.ms",

	msstd_fs_append_file,
	msstd_fs_exists,
	msstd_fs_file_clone,
	msstd_fs_file_set_times,
	msstd_fs_set_times,
	msstd_fs_stat_filesystem,
	msstd_fs_watch_close,
	msstd_fs_write_file,
	msstd_io_close,
	msstd_io_write_bytes from "@std/internal/abi/fs.ms",
	fs_move_by_copy, fs_replace_atomically from "@std/internal/fs/atomic.ms",
	fs_copy from "@std/internal/fs/copy.ms",
	NativeFile,
	RawWatcher,
	file_read_whole,
	fs_canonicalize,
	fs_file_seek,
	fs_pool_admit,
	fs_pool_release,
	fs_read_link,
	fs_read_whole,
	io_read,
	msstd_fs_watch_next from "@std/internal/fs/fs.ms",
	fs_access,
	fs_chmod,
	fs_chown,
	fs_create_directory,
	fs_create_link,
	fs_file_chmod,
	fs_file_chown,
	fs_file_data_sync,
	fs_file_read_at,
	fs_file_read_vectors,
	fs_file_stat,
	fs_file_sync,
	fs_file_truncate,
	fs_file_try_lock,
	fs_file_unlock,
	fs_file_write_at,
	fs_file_write_vectors,
	fs_hard_link,
	fs_list,
	fs_open_directory_entries,
	fs_open_flags,
	fs_open_raw,
	fs_remove,
	fs_rename,
	fs_stat,
	fs_temporary_directory,
	fs_temporary_remove,
	fs_temporary_root,
	fs_truncate from "@std/internal/fs/ops.ms",
	fs_file_reader, fs_file_writer from "@std/internal/fs/streams.ms",
	fs_ends_with_newline, fs_line_total, fs_split_lines from "@std/internal/fs/text.ms",
	fs_glob_entries from "@std/internal/fs/tree.ms",
	fs_watch_native_checked, fs_watch_poll from "@std/internal/fs/watch.ms",
	invalid_data,
	invalid_input,
	limit_exceeded,
	resource_closed from "@std/internal/runtime/errors.ms",
)

// The name and kind flags for one child returned by a directory listing.
export type DirectoryEntry {
	// The child's file name only, without any directory part, in the host's spelling.
	name String
	// True when the child is a directory; a symbolic link is reported by `symlink`, not
	// as a directory.
	directory Bool
	// True when the child itself is a symbolic link, whatever it points to.
	symlink Bool
}

// What kind of filesystem object an entry is.
export enum FileKind {
	// An ordinary file holding bytes.
	File
	// A directory that lists child entries.
	Directory
	// A symbolic link itself (only reported when links are not followed).
	Symlink
	// A named pipe (FIFO) used for inter-process byte streams.
	Fifo
	// A Unix domain socket file.
	Socket
	// A block special device.
	BlockDevice
	// A character special device.
	CharDevice
}

// How `open` treats the file.
export enum OpenMode {
	// Read an existing file.
	Read
	// Read and write an existing file.
	ReadWrite
	// Write, creating the file or truncating it.
	Write
	// Read and write, creating the file or truncating it.
	WriteRead
	// Write at the end, creating the file when absent.
	Append
	// Read and write at the end, creating the file when absent.
	AppendRead
}

// Settings of `open` beyond the mode.
export type OpenOptions {
	// When True, creating a file that already exists returns EEXIST. Applies to
	// `Write`, `WriteRead`, `Append` and `AppendRead`.
	exclusive Bool = false
	// Permission bits, from 0 through 4095, given to a created file, subject to umask
	// and OS policy. The default is 438 (0666).
	permissions UInt = 438
}

// The position a `seek` offset counts from.
export enum Seek {
	// The start of the file.
	Start
	// The handle's current position; the offset is relative to it and may be negative.
	Current
	// The end of the file.
	End
}

// File metadata, including portable fields and exact platform-specific numeric values.
export type FileInfo {
	// The final path component's file name only.
	name String
	// File length in bytes.
	size UInt
	// What the entry is. A symbolic link is `Symlink` only when links were not
	// followed.
	kind FileKind
	// Time the file's contents were last changed.
	modified Timestamp
	// Time the file was last read; it falls back to `modified` where the host lacks
	// access times.
	accessed Timestamp
	// Time the file's metadata or contents last changed; it falls back to `modified`
	// where the host lacks it.
	changed Timestamp
	// POSIX mode bits: the file-type bits such as 0100000 for a regular file, plus
	// permission and setuid, setgid, and sticky bits.
	mode UInt
	// Only the permission, setuid, setgid, and sticky bits of `mode`, 0 through 4095.
	permissions UInt
	// Preferred I/O block size in bytes; unavailable fields are zero.
	block_size UInt
	// Allocated 512-byte blocks on POSIX hosts; unavailable fields are zero.
	blocks UInt
	// Device id the entry represents when it is a device file, otherwise 0.
	rdev UInt
	// Unbounded copies of the numeric fields `size`, `mode`, `device`, `inode`,
	// `links`,
	// `uid`, `gid`, `block_size`, `blocks`, and `rdev`, which cannot overflow.
	// It also holds the times as nanoseconds since the Unix epoch under `accessed_ns`,
	// `modified_ns`, `changed_ns`, and `created_ns`. Unavailable values are 0.
	exact Map[String, BigInt]
	// Id of the device that holds the file; with `inode` it identifies the file. 0
	// where unavailable.
	device UInt
	// The file's index number on its device; 0 where unavailable.
	inode UInt
	// Number of hard links to the file; 0 where unavailable.
	links UInt
	// Numeric id of the owning user; 0 where unavailable.
	uid UInt
	// Numeric id of the owning group; 0 where unavailable.
	gid UInt
	// Birth time of the file, or null when the host or filesystem does not record it.
	created Timestamp?
}

// True for an ordinary file.
fn FileInfo.is_file() Bool {
	return self.kind == FileKind.File
}

// True for a directory.
fn FileInfo.is_directory() Bool {
	return self.kind == FileKind.Directory
}

// True for a symbolic link itself, which only happens when links were not followed.
fn FileInfo.is_symlink() Bool {
	return self.kind == FileKind.Symlink
}

// An open file supporting sequential and positional I/O. It owns its descriptor:
// `close` it, or let its binding go out of scope.
export opaque type FileHandle {
	// The runtime handle for the open file; it is released by `close` and owned by this
	// value.
	native NativeFile
}

// Closes the file, interrupts calls in progress, and waits for them to stop.
// Safe to call repeatedly; later operations return EBADF.
fn move FileHandle.close() Void! {
	return msstd_io_close(self.native)
}

/*
Returns a second handle over a duplicate of the file's descriptor, which closes on its own.
Both share the file position, so a read or write through one moves the other; bytes this handle already read ahead stay with it.
A closed handle returns EBADF.
*/
fn FileHandle.duplicate() FileHandle! {
	return msstd_fs_file_clone(self.native)
}

// Duplicates this handle for chunk reads; the stream closes its own descriptor
// independently and shares the file position.
fn FileHandle.reader() ReadStream[Bytes]! {
	own := self.duplicate()?
	return ok(fs_file_reader(own.native))
}

// Duplicates this handle for chunk writes, as `reader` does for reads; flushing the
// stream syncs the file.
fn FileHandle.writer() WriteStream[Bytes]! {
	own := self.duplicate()?
	return ok(fs_file_writer(own.native))
}

// Returns the next chunk of at most `max_bytes` (and never more than 64 KiB), or null
// at the end of the file. A supplied size must be positive.
fn FileHandle.read(max_bytes UInt? = null) Bytes?! {
	return io_read(self.native, max_bytes)
}

// Writes all of `data` (text as UTF-8) at the current position; errors can leave a
// prefix. Does not truncate or reposition this handle. Writes at the end only when
// the handle was opened in an append mode.
fn FileHandle.write(data &Writable) Void! {
	return msstd_io_write_bytes(self.native, data.view_bytes())
}

// Reads up to `max_bytes` at a byte `offset` without moving the position.
// A short or empty result means the end of the file was reached.
fn FileHandle.read_at(offset UInt, max_bytes UInt? = null) Bytes! {
	return fs_file_read_at(self.native, offset, max_bytes)
}

// Writes all of `data` (text as UTF-8) at an offset without moving the
// position; a handle opened for append returns EINVAL because the host would ignore
// the offset; errors can leave a prefix.
fn FileHandle.write_at(offset UInt, data &Writable) Void! {
	return fs_file_write_at(self.native, offset, data.view_bytes())
}

// Reads the remaining bytes from the current position; at the end of the file it
// returns empty Bytes.
fn FileHandle.read_file(max_bytes UInt? = null) Bytes! {
	return file_read_whole(self.native, max_bytes)
}

// Reads consecutive buffers of the given `sizes` in bytes and returns the bytes
// obtained for each. A null `offset` reads from the current position; other offsets
// read without moving it. A buffer is shorter than requested at end of file.
fn FileHandle.read_vectors(sizes &List[UInt], offset UInt?) List[Bytes]! {
	return fs_file_read_vectors(self.native, sizes, offset)
}

// Writes every buffer; a null offset uses the current position. An offset on
// a handle opened for append returns EINVAL.
fn FileHandle.write_vectors(buffers &List[Bytes], offset UInt?) Void! {
	return fs_file_write_vectors(self.native, buffers, offset)
}

// Moves the position to `offset` bytes from `origin` and returns the new position;
// the OS validates the resulting offset.
fn FileHandle.seek(offset Int, origin Seek = Seek.Start) UInt! {
	position := fs_file_seek(self.native, offset, seek_origin(origin))?
	return ok(position.to_uint64() or 0)
}

// Returns metadata for the open file.
fn FileHandle.stat() FileInfo! {
	return fs_file_stat(self.native)
}

// Sets the file length to `size` bytes, discarding the excess or extending with
// zero bytes. The current position is not moved.
fn FileHandle.truncate(size UInt) Void! {
	return fs_file_truncate(self.native, size)
}

// Flushes the file's data and metadata to stable storage.
fn FileHandle.sync() Void! {
	return fs_file_sync(self.native)
}

// Flushes the file's data to stable storage, skipping metadata that is not needed
// to read it back where the host allows. Hosts without a separate data sync perform
// a full sync.
fn FileHandle.data_sync() Void! {
	return fs_file_data_sync(self.native)
}

/*
Tries to take an advisory lock on the whole file without waiting: shared (many readers) or `exclusive` (one writer).
Returns False when another handle holds a conflicting lock. The lock is advisory: it only excludes other lockers (`flock` on Unix, `LockFileEx` on Windows), and closing the handle releases it.
Handles made by `duplicate` share one lock, and locking a handle that already holds one converts it. A closed handle returns EBADF.
*/
fn FileHandle.try_lock(exclusive Bool) Bool! {
	taken := fs_file_try_lock(self.native, exclusive)?
	return ok(taken == 1)
}

// Takes an advisory lock like `try_lock`, retrying every few milliseconds for up to
// `timeout`; null waits until it is granted. Returns False when the timeout passes
// first. The wait is a cancellable sleep, so task cancellation ends it.
fn FileHandle.lock(exclusive Bool, timeout &Duration?) Bool! {
	started := monotonic()

	while true {
		if self.try_lock(exclusive)? { return ok(true) }

		limit := timeout
		if limit != null {
			if monotonic().difference(started).compare(limit) >= 0 { return ok(false) }
		}
		sleep(milliseconds(5)).wait()?
	}
}

// Releases the advisory lock this handle holds; releasing when null is held
// succeeds.
fn FileHandle.unlock() Void! {
	return fs_file_unlock(self.native)
}

// Sets the permission bits of the open file to `mode` (0 through 4095).
fn FileHandle.chmod(mode UInt) Void! {
	return fs_file_chmod(self.native, mode)
}

// Sets the owner and group of the open file by numeric id; null leaves that id
// unchanged. Usually needs privilege.
fn FileHandle.chown(uid, gid UInt?) Void! {
	return fs_file_chown(self.native, id_arg(uid), id_arg(gid))
}

// Sets the access and modification times of the open file. Returns ENOTSUP on hosts
// without descriptor timestamps.
fn FileHandle.set_times(accessed, modified &Timestamp) Void! {
	return msstd_fs_file_set_times(self.native, accessed, modified)
}

// Reads from the current position to the end and returns the lines with their `\n`
// or `\r\n` terminators removed. Invalid UTF-8 returns EBADMSG, and more bytes than
// `max_bytes` or lines than `max_lines` returns EOVERFLOW.
fn FileHandle.read_lines(max_bytes, max_lines UInt?) List[String]! {
	data := self.read_file(max_bytes)?
	text := data.decode_utf8()
	if text == null { return error(invalid_data()) }

	raw := text.view_bytes()
	if max_lines != null and fs_line_total(raw) > max_lines {
		return error(limit_exceeded())
	}

	return ok(fs_split_lines(text, fs_ends_with_newline(raw)))
}

fn seek_origin(origin Seek) Int {
	match origin {
		Start => return 0
		Current => return 1
		End => return 2
	}
}

// An open directory that yields one child per read and must be closed.
export opaque type Directory {
	dir_path String
	entries List[DirectoryEntry]
	index UInt
	closed Bool
}

// Releases the directory handle. Safe to call repeatedly; later reads return EBADF.
fn move Directory.close() Void! {
	self.closed = true
	self.entries = []
}

// Returns the path this cursor was opened with.
fn Directory.path() String {
	return self.dir_path.clone()
}

// A directory is a stream source: `ReadStream[DirectoryEntry](open_directory(path)?)`
// yields its children in native order, so steps compose:
// `... | filter(...) | collect(null)`. Closing the stream closes the directory.
fn var Directory.next() DirectoryEntry?! {
	if self.closed {
		return error(resource_closed())
	}
	if self.index >= self.entries.length() { return ok(null) }

	entry := self.entries[self.index]
	self.index += 1
	return ok(entry.clone())
}

type WatchSource {
	watcher RawWatcher
}

// Waits for the next change. null once the watched path itself has been removed (its
// removal event comes first). A stream closed by the caller ends (`null`); a native
// watcher that overflowed with policy `error` is `EOVERFLOW`; with the default `Rescan`
// it delivers one `Rescan` event instead.
fn var WatchSource.next() FileEvent?! {
	event := msstd_fs_watch_next(self.watcher.native)?
	if event == null { return ok(null) }

	// Paths are spelled as `join` spells them on this host (Windows: backslashes).
	return ok(FileEvent(lexical_path(event.path).normalize().text.clone(), event.kind))
}

// Stops the watcher and waits for its worker to stop.
fn move WatchSource.close() Void! {
	msstd_fs_watch_close(self.watcher.native)
}

// A temporary directory whose contents are removed when it is closed.
export opaque type TemporaryDirectory {
	// The absolute path of the temporary directory, removed when closed.
	dir String
}

// Removes the directory and everything inside it.
// Safe to call repeatedly.
fn move TemporaryDirectory.close() Void! {
	if not self.dir.is_empty() {
		void fs_temporary_remove(self.dir)
	}
}

// Returns the absolute path of the directory, created under the host's temporary
// root.
fn TemporaryDirectory.path() String {
	return self.dir.clone()
}

// What happened to the path of a `FileEvent`.
export enum FileEventKind {
	// An entry appeared, disappeared, or was renamed.
	Rename
	// An entry's contents or metadata changed.
	Change
	// The queue overflowed and events were lost; `path` is the watched root, so look at
	// the tree again.
	Rescan
}

// What a native watcher does when its queue overflows.
export enum WatchOverflow {
	// Drop the queued events and queue one `Rescan` event for the watched root
	// (default).
	Rescan
	// The stream fails with EOVERFLOW.
	Error
	// Drop the events that do not fit the queue, with no error and no `Rescan` event.
	Ignore
}

// One filesystem change and the affected path.
export type FileEvent {
	// Path of the affected entry, formed from the watched path plus any child
	// components.
	path String
	// What happened to `path`.
	kind FileEventKind
}

// Capacity and free-space statistics for a filesystem. `block_size` is in bytes; the
// block fields count blocks of that size; `files` and `files_free` count native file
// nodes (zero if unavailable).
export type FileSystemInfo {
	// The host's numeric filesystem type code, such as the magic number reported by
	// Linux; 0 where unavailable.
	type_id UInt
	// Size in bytes of the blocks that `blocks`, `blocks_free`, and `blocks_available`
	// count.
	block_size UInt
	// Total number of blocks in the filesystem.
	blocks UInt
	// Number of unused blocks, including space reserved for privileged users.
	blocks_free UInt
	// Number of unused blocks available to unprivileged users.
	blocks_available UInt
	// Total number of file nodes, such as inodes, the filesystem can hold; 0 where
	// unavailable.
	files UInt
	// Number of unused file nodes; 0 where unavailable.
	files_free UInt
}

// Whether a copy asks the filesystem to clone file data (copy-on-write) instead of
// copying bytes.
export enum CloneMode {
	// Always copy the bytes; never ask the filesystem to clone.
	Off
	// Clone when the filesystem can, otherwise copy bytes.
	Prefer
	// Require a native clone; fail when the filesystem cannot.
	Require
}

// Policies for recursive copies, including replacement, symlinks, and optional limits.
export type CopyOptions {
	// When True, directories are copied with their contents; when False, a directory
	// source returns EINVAL.
	recursive Bool = false
	// When True, an existing destination file or link is replaced; when False, an
	// existing destination returns EEXIST.
	replace Bool = false
	// When True, symbolic links are followed and their targets copied; when False,
	// links are recreated as links.
	dereference Bool = false
	// When True, copied files and directories keep the source's access and modification
	// times.
	preserve_timestamps Bool = false
	// When True, a copied link keeps its target text unchanged. When False, a relative
	// target is rewritten relative to the source directory so it still reaches the
	// original file.
	verbatim_symlinks Bool = false
	// Whether to clone file data natively instead of copying bytes.
	clone CloneMode = CloneMode.Off
	// Most files, directories, and links visited, counting the root. Exceeding it
	// returns EOVERFLOW. null sets no limit.
	max_entries UInt? = null
	// Most file bytes copied in total. Exceeding it returns EOVERFLOW. null sets no
	// limit.
	max_bytes UInt? = null
	// Called with each source and destination path; the entry is skipped when it
	// returns False. null copies everything.
	filter (fn(&String, &String) Bool)? = null
}

/*
How `watch` observes a path: with native OS events by default, or by polling snapshots when `interval` is set.
Every field has a default, so `WatchOptions()` watches natively with no limits and `WatchOptions(interval: seconds(1))` polls.
`max_events` and `overflow` apply only to native watching; combining them with `interval` returns `EINVAL`.
*/
export type WatchOptions {
	// Polling period, which must be positive. null watches with native OS events.
	interval Duration? = null
	// Most paths under the root, counted when the watcher starts. Exceeding it returns
	// EOVERFLOW. null sets no limit.
	max_entries UInt? = null
	// Most queued native events. Native watchers only. null sets no limit.
	max_events UInt? = null
	// What a native watcher does when its queue overflows; null means `Rescan`.
	// Native watchers only.
	overflow WatchOverflow? = null
}

// A matched path together with its filesystem entry metadata.
export type PathEntry {
	// The matched path relative to the glob root, always `/`-separated.
	path String
	// The directory entry record for the match: name, directory flag, and symlink flag.
	entry DirectoryEntry
}

// Include and exclude patterns and limits used by filesystem glob operations.
export type GlobOptions {
	// Glob patterns to include; an entry that matches any of them is returned.
	patterns List[String]
	// Glob patterns for entries to skip; a match is neither returned nor searched
	// further.
	exclude List[String] = []
	// When True, symbolic links to directories are traversed, with cycles detected;
	// when False, links are reported but not entered.
	follow_links Bool = false
	// Most filesystem entries visited while searching. Exceeding it returns EOVERFLOW.
	// null sets no limit.
	max_entries UInt? = null
	// Most distinct matches returned. Exceeding it returns EOVERFLOW. null sets no
	// limit.
	max_results UInt? = null
}

/*
Returns entries matching the include patterns of `options`, sorted by path. `path` is the root; each result's
`path` is relative to it and always `/`-separated. `exclude` skips an entry (and does not enter a skipped directory) when it
returns True. A pattern ending in `/` matches directories only, as in a shell. A malformed pattern, one over 4096 bytes, or a negative limit returns EINVAL.

<!-- manuscript-example: {"mode":"fragment","given":[]} -->
```manuscript
import GlobOptions, glob from "@std/os/fs.ms"

sources := glob(".", GlobOptions(patterns: ["*.ms"]))?
print(sources.length())
```
*/
// ms: effect std.fs.read
export fn glob(
	path &PathLike,
	options &GlobOptions,
	exclude (fn(&PathEntry) Bool)? = null,
) List[PathEntry]! {
	return fs_glob_entries(path.path_text(), options, exclude)
}

/*
Copies a file or, with `options.recursive`, a directory tree.
By default an existing destination returns EEXIST; set `replace` to overwrite it. `options.filter` is called with each
source and destination path and skips the entry when it returns False.
Entry and byte limits apply cumulatively across the whole copy.

<!-- manuscript-example: {"mode":"fragment","given":[]} -->
```manuscript
import CopyOptions, copy from "@std/os/fs.ms"

copy("a.txt", "b.txt", CopyOptions(replace: true))?
```
*/
// ms: effect std.fs.read
// ms: effect std.fs.write
export fn copy(
	source, destination &PathLike, options &CopyOptions = CopyOptions()
) Void! {
	return fs_copy(source.path_text(), destination.path_text(), options)
}

// Reads a path returned by the OS as text; bytes that are not UTF-8 return ENOTSUP.
fn utf8_path(raw &Bytes, path &String) String! {
	text := raw.decode_utf8()
	if text == null {
		return error(Error(f"operation not supported: {path}", kind: "ENOTSUP"))
	}

	return ok(text)
}

// Resolves symlinks and returns the canonical absolute path.
// ms: effect std.fs.read
export fn canonicalize(path &PathLike) String! {
	raw := fs_canonicalize(path.path_text().view_bytes())?
	return utf8_path(raw, path.path_text())
}

// Creates one directory; recursive defaults to False, requiring its parent to exist.
// ms: effect std.fs.write
export fn create_directory(path &PathLike, recursive Bool = false) Void! {
	return fs_create_directory(path.path_text().view_bytes(), recursive)
}

// Creates a symbolic link at `path` pointing to `target`.
// ms: effect std.fs.write
export fn create_symlink(path &PathLike, target &String) Void! {
	return fs_create_link(path.path_text().view_bytes(), target.view_bytes())
}

// Lists a directory in native order. A directory with more than `max_entries` entries
// returns EOVERFLOW rather than a shortened list, and a negative `max_entries` returns
// EINVAL; null sets no limit. A name that is not valid UTF-8 is listed with U+FFFD in
// place of each invalid byte, so it no longer addresses the entry. The same holds for
// `glob`, `stat` names and directory cursors.
// ms: effect std.fs.read
export fn list(path &PathLike, max_entries UInt? = null) List[DirectoryEntry]! {
	return fs_list(path.path_text(), max_entries)
}

// A slot among the few in-flight copies of large write payloads. The blocking pool has
// a few threads, so a caller that would copy a large payload parks until a slot is free
// instead of piling copies up; closing it frees the slot.
type WritePermit {
	held Bool
}

fn move WritePermit.close() Void! {
	if self.held {
		self.held = false
		fs_pool_release()
	}
}

// Starts reading a file fully into memory and returns its promise. Supply `max_bytes`
// for untrusted or large files.
// ms: effect std.fs.read
export fn read_file(path &PathLike, max_bytes UInt? = null) Promise[Bytes] {
	owned := path.path_text().clone()
	return promise_when_idle(() => fs_read_whole(owned, max_bytes))
}

// Returns the target text stored in the symbolic link at `path`, without resolving it.
// A path that is not a link returns EINVAL.
// ms: effect std.fs.read
export fn read_symlink(path &PathLike) String! {
	raw := fs_read_link(path.path_text().view_bytes())?
	return utf8_path(raw, path.path_text())
}

// Removes a file or an empty directory. With `recursive`, it removes a directory and
// everything inside it; otherwise a nonempty directory returns ENOTEMPTY. A missing
// path returns ENOENT, except that a recursive removal of a missing path succeeds.
// ms: effect std.fs.delete
export fn remove(path &PathLike, recursive Bool = false) Void! {
	return fs_remove(path.path_text().view_bytes(), recursive)
}

// Moves `source` to `destination` using the operating system's rename, applying its
// rules for replacing an existing destination. It never falls back to copying, so a
// move across devices returns an error.
// ms: effect std.fs.write
// ms: effect std.fs.delete
export fn rename(source, destination &PathLike) Void! {
	return fs_rename(source.path_text(), destination.path_text())
}

// Returns metadata for `path`. `follow_links` True (the default) describes the link
// target and False describes the link itself.
// ms: effect std.fs.read
export fn stat(path &PathLike, follow_links Bool = true) FileInfo! {
	return fs_stat(path.path_text().view_bytes(), follow_links)
}

// Reports whether `path` names anything. A missing path (ENOENT) or a missing directory
// part (ENOTDIR, such as `file.txt/child`) is `false`; any other failure, such as a
// permission error, is returned so it is not mistaken for absence. A dangling link is
// `false` unless `follow_links` is False.
// ms: effect std.fs.read
export fn exists(path &PathLike, follow_links Bool = true) Bool! {
	found := msstd_fs_exists(path.path_text(), follow_links)?
	return ok(found != 0)
}

// Returns the host's temporary directory path, without creating or checking it.
// ms: effect std.fs.read
export fn temporary_root() String {
	return fs_temporary_root()
}

// Creates a new directory under the host's temporary directory and returns its path;
// the caller must remove it. `prefix` must be nonempty and contain no slash, backslash,
// or NUL. The name is the prefix followed by random digits. If the prefix has a `*`,
// the last one marks where the digits go instead, so `"build-*.tmp"` makes
// `build-4123.tmp`.
// ms: effect std.fs.write
export fn temporary_directory(prefix &String) String! {
	return fs_temporary_directory(prefix)
}

// Starts writing `data` to a new file at `path` and returns its promise. `data` is text
// (written as UTF-8) or `Bytes`. By default an existing file returns EEXIST; set
// `replace` to overwrite it.
// ms: effect std.fs.write
export fn write_file(
	path &PathLike, data &Writable, replace Bool = false
) Promise[Void] {
	payload := data.view_bytes().clone()
	held := fs_pool_admit(payload.length().to_int() or 0)
	owned := path.path_text().clone()
	return promise(
		() => write_held(owned, payload, replace, held),
		options: PromiseOptions(placement: Placement.Here)
	)
}

// The work of `write_file`. The task runs at once, so the slot frees the moment the
// write ends, not when the promise is dropped: `permit` is a local that closes at the
// end of the call.
fn write_held(path &String, data &Bytes, replace, held Bool) Void! {
	permit := WritePermit(held: held)
	return msstd_fs_write_file(path, data, replace)
}

// Checks that the process may access `path` in `mode`, from 0 through 7: 0 checks
// existence, 4 read, 2 write, 1 execute, and a sum of them checks several at once.
// Native permissions and Windows access policy still apply. A missing path returns
// ENOENT.
// ms: effect std.fs.read
export fn access(path &PathLike, mode UInt) Void! {
	return fs_access(path.path_text(), mode)
}

// Starts appending `data` (text or `Bytes`) to the end of the file and returns its
// promise, creating the file with mode 0600 when absent. Writes every byte or fails,
// possibly leaving a partial append.
//
// <!-- manuscript-example: {"mode":"fragment","given":[]} -->
// ```manuscript
// import append_file, read_file, temporary, write_file from "@std/os/fs.ms"
//
// dir := temporary("demo")?
// path := f"{dir.path()}/notes.txt"
// write_file(path, "a").wait()?
// append_file(path, "b").wait()?
// print(read_file(path).wait()?.decode_utf8() or "")
// ```
// ms: effect std.fs.write
export fn append_file(path &PathLike, data &Writable) Promise[Void] {
	payload := data.view_bytes().clone()
	held := fs_pool_admit(payload.length().to_int() or 0)
	owned := path.path_text().clone()
	return promise(
		() => append_held(owned, payload, held),
		options: PromiseOptions(placement: Placement.Here)
	)
}

fn append_held(path &String, data &Bytes, held Bool) Void! {
	permit := WritePermit(held: held)
	return msstd_fs_append_file(path, data)
}

// Sets the permission bits of `path` to `mode`, from 0 through 4095. `follow_links`
// True (the default) follows a final symbolic link; False changes the link itself,
// which returns ENOTSUP on hosts lacking this operation.
// ms: effect std.fs.write
export fn chmod(path &PathLike, mode UInt, follow_links Bool = true) Void! {
	return fs_chmod(path.path_text().view_bytes(), mode, follow: follow_links)
}

// Sets the owning user and group of `path` by numeric id; null leaves that id
// unchanged.
// `follow_links` True (the default) follows a final symbolic link; False changes the link
// itself, with ENOTSUP on hosts lacking this operation.
// Usually needs privilege, and Windows returns ENOTSUP.
// ms: effect std.fs.write
export fn chown(path &PathLike, uid, gid UInt?, follow_links Bool = true) Void! {
	return fs_chown(path.path_text(), id_arg(uid), id_arg(gid), follow: follow_links)
}

// Sets the length of the file at `path` to `size` bytes, following a final symbolic
// link.
// ms: effect std.fs.write
export fn truncate(path &PathLike, size UInt) Void! {
	return fs_truncate(path.path_text(), size)
}

// Sets the access and modification times of `path`. `follow_links` True (the default)
// follows a final symbolic link; False updates the link itself, with ENOTSUP where the
// host lacks it, such as Windows.
// ms: effect std.fs.write
export fn set_times(
	path &PathLike, accessed, modified &Timestamp, follow_links Bool = true
) Void! {
	return msstd_fs_set_times(
		path.path_text().view_bytes(), accessed, modified, follow: follow_links
	)
}

// Creates `destination` as another name for the file at `source`. An existing
// destination returns EEXIST; it must be on the same filesystem as `source`.
// ms: effect std.fs.write
export fn create_hard_link(source, destination &PathLike) Void! {
	return fs_hard_link(source.path_text(), destination.path_text())
}

/*
Opens `path` in `mode` (default `Read`). `options.exclusive` makes creation fail with EEXIST when the file exists;
`options.permissions` is applied on creation, subject to umask and OS policy.

<!-- manuscript-example: {"mode":"fragment","given":[]} -->
```manuscript
import OpenMode, open from "@std/os/fs.ms"

var file = open("out.log", OpenMode.Append)?
file.close()?
```
*/
// ms: effect std.fs.read
// ms: effect std.fs.write
export fn open(
	path &PathLike, mode OpenMode = OpenMode.Read, options &OpenOptions = OpenOptions()
) FileHandle! {
	native := fs_open_raw(
		path.path_text().view_bytes(), fs_open_flags(mode, options.exclusive),
		options.permissions
	)?
	return ok(FileHandle(native: native))
}

// Opens `path` as a directory cursor that yields one child per `read` in native order;
// close it when done. It is also a stream source:
// `stream[DirectoryEntry](open_directory(path)?)`. A path that is not a directory
// returns EINVAL.
// ms: effect std.fs.read
export fn open_directory(path &PathLike) Directory! {
	entries := fs_open_directory_entries(path.path_text())?
	return ok(Directory(
		dir_path: path.path_text().clone(), entries: entries, index: 0, closed: false
	))
}

/*
Starts replacing the file at `path` with `data` (text or `Bytes`) all-or-nothing and returns its promise: readers see the old contents or the new, never a partial file.
The data goes to a new file beside `path`, is synced to stable storage, and then renamed over `path`, so the directory of `path` must be writable.
When `path` is a symbolic link, the file it names is replaced and the link stays; a link that cannot be resolved is replaced itself.
An existing file keeps its permission bits and a new one gets 0644. On failure the temporary file is removed and `path` is unchanged.
Example: `write_atomic("config.json", text).wait()`.
*/
// ms: effect std.fs.write
export fn write_atomic(path &PathLike, data &Writable) Promise[Void] {
	payload := data.view_bytes().clone()
	owned := path.path_text().clone()
	return promise(
		() => fs_replace_atomically(owned, payload),
		options: PromiseOptions(placement: Placement.Here)
	)
}

// Moves a file or tree from `source` to `destination`, across filesystems too. It
// renames when it can. When the rename fails with EIO, as a move across devices does,
// it copies the tree, then removes `source`, and removes the partial copy if copying
// fails. The copy fallback does not replace an existing destination and returns EEXIST.
// ms: effect std.fs.write
// ms: effect std.fs.delete
export fn move(source, destination &PathLike) Void! {
	renamed := rename(source.path_text(), destination.path_text())
	if renamed.is_ok() { return renamed }

	cause := renamed.err()
	if cause.kind == "EIO" {
		return fs_move_by_copy(source.path_text(), destination.path_text(), cause)
	}

	return error(cause.clone())
}

/*
Watches `path` for changes and returns the changes as a stream, one event per item. Dropping the stream stops the watcher.
When `path` itself is removed or moved away, the stream delivers that event and then ends (`next` returns null).
With `recursive`, a directory that appears is watched at once and its existing entries are reported as `rename` events.
Without `options.interval` it uses native OS events (inotify on Linux, kqueue on macOS, ReadDirectoryChangesW on Windows).
With an interval it compares snapshots of the tree every `interval`, which must be positive, and can miss transient changes;
`max_events` and `overflow` apply only to native events and return EINVAL together with an interval.
`max_entries` bounds the paths under the root (the root, files and directories), counted when the watcher starts, and
fails with EOVERFLOW the same way on every platform.

<!-- manuscript-example: {"mode":"fragment","given":[]} -->
```manuscript
import WatchOptions, watch from "@std/os/fs.ms"

var watcher = watch("src", recursive: true, options: WatchOptions(interval: 1.seconds()))?
watcher.close()?
```
*/
// ms: effect std.fs.read
export fn watch(
	path &PathLike, recursive Bool = false, options &WatchOptions = WatchOptions()
) ReadStream[FileEvent]! {
	interval := options.interval

	if interval != null {
		if (options.max_events != null) or (options.overflow != null) {
			return error(invalid_input())
		}
		return fs_watch_poll(path.path_text(), recursive, interval, options.max_entries)
	}

	watcher := fs_watch_native_checked(
		path.path_text(), recursive, options.max_entries, options.max_events,
		options.overflow or WatchOverflow.Rescan
	)?
	return ok(ReadStream[FileEvent](WatchSource(watcher)))
}

// Creates a new temporary directory that is removed, with its contents, when it is
// closed, as at the end of its scope. `prefix` follows the rules of
// `temporary_directory`.
// ms: effect std.fs.write
export fn temporary(prefix &String) TemporaryDirectory! {
	return ok(TemporaryDirectory(dir: temporary_directory(prefix)?))
}

// Returns capacity and free-space statistics for the filesystem containing `path`.
// Hosts without the query return ENOTSUP.
// ms: effect std.fs.read
export fn stat_filesystem(path &PathLike) FileSystemInfo! {
	return msstd_fs_stat_filesystem(path.path_text())
}

// `n` for a native that takes a signed count; a value too large for it reads as -1,
// which the native rejects as invalid.
fn signed(n UInt) Int {
	return n.to_int() or -1
}

// The native id argument for `id`: -1 leaves the id unchanged.
fn id_arg(id UInt?) Int {
	if id == null { return -1 }
	return signed(id)
}
