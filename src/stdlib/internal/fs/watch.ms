// ms: allow_effect ffi

import (
	Bytes from "@std/bytes.ms",
	ReadStream from "@std/io/io.ms",
	FileEvent, FileEventKind, WatchOverflow from "@std/os/fs.ms",
	path as lexical_path from "@std/os/path.ms",
	Duration from "@std/time.ms",

	msstd_fs_scandir_typed,
	msstd_fs_stat_raw,
	msstd_fs_wait_tick,
	msstd_fs_watch_native from "@std/internal/abi/fs.ms",
	MsFsStatRaw from "@std/internal/abi/types.ms",
	RawWatcher from "@std/internal/fs/fs.ms",
	FS_OPS_MAX_DEPTH from "@std/internal/fs/ops.ms",
	bytes_join,
	compare_bytes,
	lossy_utf8,
	wrap_fs_error from "@std/internal/fs/path.ms",
	NO_POS from "@std/internal/runtime/count.ms",
	invalid_input,
	limit_exceeded,
	resource_closed,
	unsupported from "@std/internal/runtime/errors.ms",
)

WATCH_MAX_EVENTS UInt := 1048576

type SnapEntry {
	path Bytes
	mode UInt
	seconds, nanos Int
	size UInt
}

// Stats `path`; a path that vanished below the root yields null.
fn snapshot_stat(path &Bytes, depth UInt) MsFsStatRaw?! {
	res := msstd_fs_stat_raw(path, false)
	if res.is_ok() { return ok(res.get()) }

	kind := res.err().kind.clone() or ""
	if depth > 0 and kind == "ENOENT" { return ok(null) }

	return error(res.into_err())
}

fn snapshot_entry(path &Bytes, raw &MsFsStatRaw) SnapEntry {
	return SnapEntry(
		path: path.clone(), mode: raw.mode, size: raw.size, seconds: raw.m_sec,
		nanos: raw.m_ns
	)
}

fn snapshot_children(
	path &Bytes, depth UInt, recursive Bool, max UInt, var snap &List[SnapEntry]
) Void! {
	entries := msstd_fs_scandir_typed(path)?
	for entry in entries {
		snapshot_visit(bytes_join(path, entry.name), depth + 1, recursive, max, snap)?
	}
}

fn snapshot_visit(
	path &Bytes, depth UInt, recursive Bool, max UInt, var snap &List[SnapEntry]
) Void! {
	if snap.length() >= max or depth > FS_OPS_MAX_DEPTH {
		return error(limit_exceeded())
	}
	if path.decode_utf8() == null {
		return error(unsupported())
	}

	raw := snapshot_stat(path, depth)?
	if raw == null { return ok() }

	snap.append(snapshot_entry(path, raw))
	if raw.mode / 4096 != 4 or (depth > 0 and not recursive) { return ok() }

	return snapshot_children(path, depth, recursive, max, snap)
}

fn snapshot_take(root &String, recursive Bool, max UInt) List[SnapEntry]! {
	var snap = List[SnapEntry]()
	snapshot_visit(root.view_bytes(), 0, recursive, max, snap)?
	if snap.length() > 1 {
		snap.sort((a, b) => compare_bytes(a.path, b.path))
	}
	return ok(snap)
}

fn same_snap(a, b &SnapEntry) Bool {
	return (
		a.mode == b.mode and a.size == b.size and a.seconds == b.seconds
		and a.nanos == b.nanos
	)
}

fn push_event(var out &List[FileEvent], path &Bytes, kind FileEventKind) Void {
	out.append(FileEvent(lexical_path(lossy_utf8(path)).normalize().text.clone(), kind))
}

fn snapshot_diff(before, now &List[SnapEntry]) List[FileEvent] {
	var out = List[FileEvent]()
	var i UInt = 0
	var j UInt = 0
	nb := before.length()
	nn := now.length()

	while i < nb and j < nn {
		old := before[i]
		fresh := now[j]
		ord := compare_bytes(old.path, fresh.path)

		if ord < 0 {
			push_event(out, old.path, FileEventKind.Rename)
			i += 1
		} else if ord > 0 {
			push_event(out, fresh.path, FileEventKind.Rename)
			j += 1
		} else {
			if not same_snap(old, fresh) {
				push_event(out, fresh.path, FileEventKind.Change)
			}
			i += 1
			j += 1
		}
	}

	while i < nb {
		push_event(out, before[i].path, FileEventKind.Rename)
		i += 1
	}

	while j < nn {
		push_event(out, now[j].path, FileEventKind.Rename)
		j += 1
	}

	return out
}

type PollWatchSource {
	root String
	recursive Bool
	interval_ns Int
	max_entries UInt
	before List[SnapEntry]
	pending List[FileEvent]
	gone, closed Bool
}

// Takes a new snapshot; a vanished root ends the watch with an empty snapshot.
fn var PollWatchSource.rescan() List[SnapEntry]! {
	taken := snapshot_take(self.root, self.recursive, self.max_entries)
	if taken.is_ok() { return ok(taken.get()) }

	cause := taken.err()
	kind := cause.kind.clone() or ""
	if kind != "ENOENT" { return error(cause.clone()) }

	self.gone = true
	return ok([])
}

fn var PollWatchSource.next() FileEvent?! {
	while true {
		queued := self.pending.pop()
		if queued != null { return ok(queued) }
		if self.closed {
			return error(resource_closed())
		}
		if self.gone { return ok(null) }

		msstd_fs_wait_tick(self.interval_ns)?

		fresh := self.rescan()?
		var events = snapshot_diff(self.before, fresh)
		self.before = fresh

		if not events.is_empty() {
			events.reverse()
			self.pending = events
		} else if self.gone {
			return ok(null)
		}
	}
}

fn move PollWatchSource.close() Void! {
	self.closed = true
	self.pending = []
	self.before = []
}

export fn fs_watch_poll(
	path &String, recursive Bool, interval &Duration, max_entries UInt?
) ReadStream[FileEvent]! {
	ns := interval.nanos
	if ns <= 0 or path.is_empty() or path.view_bytes().index_of_byte(0) != null {
		return error(invalid_input())
	}

	limit := max_entries or NO_POS
	snap_res := snapshot_take(path, recursive, limit)
	if snap_res.is_error() {
		return error(wrap_fs_error(snap_res.err(), path))
	}

	return ok(
		ReadStream[FileEvent](PollWatchSource(
			root: path.clone(), recursive: recursive, interval_ns: ns,
			max_entries: limit, before: snap_res.get(), pending: [], gone: false,
			closed: false
		))
	)
}

fn watch_limits_valid(max_entries, max_events UInt?) Bool {
	if max_entries != null and max_entries == 0 { return false }
	return max_events == null or (max_events > 0 and max_events <= WATCH_MAX_EVENTS)
}

fn watch_target_valid(path &String) Bool {
	return not path.is_empty() and path.view_bytes().index_of_byte(0) == null
}

export fn fs_watch_native_checked(
	path &String, recursive Bool, max_entries, max_events UInt?, overflow WatchOverflow
) RawWatcher! {
	if not watch_limits_valid(max_entries, max_events) { return error(invalid_input()) }
	if not watch_target_valid(path) { return error(invalid_input()) }

	limit := max_entries or NO_POS
	snap_res := snapshot_take(path, recursive, limit)
	if snap_res.is_error() {
		return error(wrap_fs_error(snap_res.err(), path))
	}

	overflow_name := match overflow {
		WatchOverflow.Rescan => "rescan"
		WatchOverflow.Error => "error"
		WatchOverflow.Ignore => "ignore"
	}

	return msstd_fs_watch_native(path, recursive, max_events, overflow_name)
}
