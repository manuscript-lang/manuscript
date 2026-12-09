// ms: allow_effect ffi

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	is_valid from "@std/data/utf8.ms",
	ArchiveEntry from "@std/io/archive.ms",

	TAR_TYPE_DIR,
	TAR_TYPE_REG,
	TAR_TYPE_REG_A,
	TarItem,
	tar_next,
	tar_reader_new from "@std/internal/archive_tar.ms",
	tar_finish, tar_write_entry from "@std/internal/archive_tar_write.ms",
	ZipFile,
	ZipKind,
	ZipMember,
	zip_check_open,
	zip_kind,
	zip_open,
	zip_pack,
	zip_read from "@std/internal/archive_zip.ms",
	invalid_data,
	invalid_input,
	limit_exceeded,
	unsupported from "@std/internal/errors.ms",
)

ARCHIVE_TAR := 0
ARCHIVE_ZIP := 1
I64_MAX := 9223372036854775807

fn has_bad_path_bytes(raw Bytes) Bool {
	for i in 0..raw.length() {
		b := raw.get(i).to_int()
		if b == 92 or b == 58 or b == 0 { return true }
	}

	return false
}

fn components_valid(raw Bytes, len Int) Bool {
	var start = 0

	for i in 0..(len + 1) {
		if i < len and raw.get(i).to_int() != 47 { continue }

		part_len := i - start
		if part_len == 0 { return false }
		if part_len == 1 and raw.get(start).to_int() == 46 { return false }
		if (
			part_len == 2 and raw.get(start).to_int() == 46
			and raw.get(start + 1).to_int() == 46
		) {
			return false
		}

		start = i + 1
	}

	return true
}

fn path_valid(raw Bytes, directory Bool) Bool {
	n := raw.length()
	if (
		n == 0 or not is_valid(raw) or has_bad_path_bytes(raw)
		or raw.get(0).to_int() == 47
	) {
		return false
	}

	slash := raw.get(n - 1).to_int() == 47
	var check_len = n

	if directory {
		if slash { check_len = n - 1 }
	} else if slash {
		return false
	}

	return components_valid(raw, check_len)
}

fn clean_path_bytes(raw Bytes, directory Bool) Bytes {
	n := raw.length()
	if directory and n > 0 and raw.get(n - 1).to_int() == 47 {
		return raw.view(0, n - 1).clone()
	}

	return raw.clone()
}

fn clean_path_string(raw Bytes, directory Bool) String? {
	cleaned := clean_path_bytes(raw, directory)
	return cleaned.decode_utf8()
}

fn strip_dot_slash(raw Bytes) Bytes {
	var at = 0
	n := raw.length()
	while at + 1 < n and raw.get(at).to_int() == 46 and raw.get(at + 1).to_int() == 47 {
		at += 2
	}
	if at == 0 { return raw.clone() }

	return raw.view(at, n).clone()
}

fn is_dot_bytes(raw Bytes) Bool {
	return raw.length() == 1 and raw.get(0).to_int() == 46
}

type ArchiveNames {
	kinds Map[String, Bool]
}

fn var ArchiveNames.add(key String, directory Bool) Bool {
	if self.kinds.contains(key) { return false }

	self.kinds.add(key.clone(), directory)
	return true
}

// Whether a proper prefix of `key` before a slash names a file, not a directory.
fn ArchiveNames.under_file(key String) Bool {
	kbytes := key.to_bytes()

	for i in 0..kbytes.length() {
		if kbytes.get(i).to_int() != 47 { continue }

		dir_val := self.kinds.get(key.view(0, i).clone())
		if dir_val != null and not dir_val { return true }
	}

	return false
}

fn ArchiveNames.has_conflict() Bool {
	for key in self.kinds.keys() {
		if self.under_file(key) { return true }
	}
	return false
}

// The name of `entry` as stored: the cleaned path, with a trailing slash on
// directories.
fn member_name(entry ArchiveEntry) Bytes {
	cbytes := clean_path_bytes(entry.path.to_bytes(), entry.directory)
	var arch = BytesBuilder()
	arch.reserve(cbytes.length() + (if entry.directory { 1 } else { 0 }))
	arch.append_bytes(cbytes)
	if entry.directory { arch.append(47) }
	return arch.build()
}

fn known_format(format Int) Bool {
	return format == ARCHIVE_TAR or format == ARCHIVE_ZIP
}

// Whether `size` is over `cap`, when there is one.
fn over_cap(size Int, cap Int?) Bool {
	if cap == null { return false }
	return size > cap
}

// Checks every entry's path and rejects duplicates and files used as directories.
fn pack_check(entries List[ArchiveEntry]) Void! {
	var names = ArchiveNames(kinds: Map[String, Bool]())

	for entry in entries {
		raw := entry.path.to_bytes()
		dir := entry.directory
		if not path_valid(raw, dir) or (dir and not entry.data.is_empty()) {
			return error(invalid_input())
		}

		cleaned := clean_path_string(raw, dir)
		if cleaned == null { return error(invalid_input()) }
		if not names.add(cleaned, dir) { return error(invalid_data()) }
	}

	if names.has_conflict() { return error(invalid_data()) }
}

fn pack_zip(var out BytesBuilder, entries List[ArchiveEntry]) Void! {
	var members = List[ZipMember](reserve: entries.length())
	var too_long = false

	for entry in entries {
		mname := member_name(entry)
		if mname.length() > 65535 { too_long = true }
		members.append(
			ZipMember(
				name: mname, data: entry.data.clone(), directory: entry.directory
			)
		)
	}

	if too_long { return error(invalid_input()) }

	zip_pack(out, members)?
}

fn pack_tar(var out BytesBuilder, entries List[ArchiveEntry], max_bytes Int?) Void! {
	for entry in entries {
		if not tar_write_entry(out, member_name(entry), entry.data, entry.directory) {
			return error(limit_exceeded())
		}
		if over_cap(out.length(), max_bytes) { return error(limit_exceeded()) }
	}

	tar_finish(out)
}

export fn archive_pack(entries List[ArchiveEntry], format Int, max_bytes Int?) Bytes! {
	if max_bytes != null and max_bytes < 0 { return error(invalid_input()) }

	pack_check(entries)?
	if not known_format(format) { return error(unsupported()) }

	var out = BytesBuilder()

	if format == ARCHIVE_ZIP {
		pack_zip(out, entries)?
	} else {
		pack_tar(out, entries, max_bytes)?
	}

	packed := out.build()
	if over_cap(packed.length(), max_bytes) { return error(limit_exceeded()) }

	return ok(packed)
}

fn exceeds_u64_bound(size UInt64, limit Int?) Bool {
	if limit == null { return false }
	return size > (limit.to_uint64() or 0)
}

// The caller's caps on an unpack: entries, bytes per entry, and the bytes still allowed
// in total.
type ArchiveLimits {
	max_entries, max_entry, remaining Int?
}

fn ArchiveLimits.exceeds_entry(size Int) Bool {
	if self.max_entry == null { return false }
	return size > (self.max_entry or 0)
}

fn ArchiveLimits.exceeds_total(size Int) Bool {
	if self.remaining == null { return false }
	return size > (self.remaining or 0)
}

// Whether `size` is over the per-entry or the remaining total cap.
fn ArchiveLimits.exceeds(size Int) Bool {
	return self.exceeds_entry(size) or self.exceeds_total(size)
}

fn ArchiveLimits.is_valid() Bool {
	if self.max_entries != null and (self.max_entries or 0) < 0 { return false }
	if self.max_entry != null and (self.max_entry or 0) < 0 { return false }

	return self.remaining == null or (self.remaining or 0) >= 0
}

fn var ArchiveLimits.spend(size Int) Void {
	if self.remaining != null { self.remaining = (self.remaining or 0) - size }
}

fn tar_regular(typeflag Int) Bool {
	return typeflag == TAR_TYPE_REG or typeflag == TAR_TYPE_REG_A
}

// Whether `file` is a regular file or a directory with a UTF-8 name.
fn zip_supported(file ZipFile, kind ZipKind) Bool {
	return is_valid(file.name) and (kind.regular or kind.directory)
}

// The entries read so far, the names they claimed and what is left of the caps.
type Unpacked {
	names ArchiveNames
	entries List[ArchiveEntry]
	limits ArchiveLimits
}

// Validates and claims the name of the next entry; returns its cleaned path.
fn var Unpacked.claim(raw Bytes, directory Bool) String! {
	if not path_valid(raw, directory) { return error(invalid_data()) }

	cleaned := clean_path_string(raw, directory)
	if cleaned == null { return error(invalid_data()) }
	if not self.names.add(cleaned, directory) { return error(invalid_data()) }
	if (
		self.limits.max_entries != null
		and self.entries.length() >= (self.limits.max_entries or 0)
	) {
		return error(limit_exceeded())
	}

	return ok(cleaned)
}

fn var Unpacked.push(move path String, move body Bytes, directory Bool) Void {
	self.entries.append(ArchiveEntry(path: path, data: body, directory: directory))
}

// Rejects a member over the caps, cut short, or a directory with content.
fn Unpacked.check_tar_sizes(item TarItem, directory Bool) Void! {
	if self.limits.exceeds(item.size) { return error(limit_exceeded()) }
	if item.truncated { return error(invalid_data()) }
	if self.limits.exceeds(item.length) { return error(limit_exceeded()) }
	if directory and item.length != 0 { return error(invalid_data()) }
}

// Adds the tar member `item`; `.` directories are skipped.
fn var Unpacked.add_tar(data Bytes, item TarItem) Void! {
	directory := item.typeflag == TAR_TYPE_DIR
	if not (directory or tar_regular(item.typeflag)) { return error(unsupported()) }

	name := strip_dot_slash(item.name)
	if directory and (name.is_empty() or is_dot_bytes(name)) { return ok(void) }

	cleaned := self.claim(name, directory)?
	self.check_tar_sizes(item, directory)?
	self.limits.spend(item.length)

	body := if item.length == 0 {
		Bytes([])
	} else {
		data.view(item.start, item.start + item.length).clone()
	}
	self.push(cleaned, body, directory)
}

// Adds the zip member `file`.
fn var Unpacked.add_zip(data Bytes, file ZipFile) Void! {
	kind := zip_kind(file)
	if not zip_supported(file, kind) { return error(unsupported()) }
	if (
		exceeds_u64_bound(file.size, self.limits.max_entry)
		or exceeds_u64_bound(file.size, self.limits.remaining)
	) {
		return error(limit_exceeded())
	}
	if not zip_check_open(file, data) { return error(invalid_data()) }

	cleaned := self.claim(file.name, kind.directory)?
	body := zip_read(file, data)?
	if self.limits.exceeds(body.length()) { return error(limit_exceeded()) }
	if kind.directory and not body.is_empty() { return error(invalid_data()) }

	self.limits.spend(body.length())
	self.push(cleaned, body, kind.directory)
}

fn var Unpacked.read_tar(data Bytes) Void! {
	var reader = tar_reader_new()

	while true {
		next := tar_next(data, reader)?
		if next == null { return ok(void) }

		self.add_tar(data, next)?
	}
}

fn var Unpacked.read_zip(data Bytes) Void! {
	files := zip_open(data)?
	if (
		self.limits.max_entries != null
		and files.length() > (self.limits.max_entries or 0)
	) {
		return error(limit_exceeded())
	}

	for file in files {
		self.add_zip(data, file)?
	}
}

// The entries, unless a file is also used as a directory.
fn move Unpacked.finish() List[ArchiveEntry]! {
	if self.names.has_conflict() { return error(invalid_data()) }
	return ok(self.entries)
}

export fn archive_unpack(
	data Bytes, format Int, max_entries, max_entry_bytes, max_total_bytes Int?
) List[ArchiveEntry]! {
	limits := ArchiveLimits(
		max_entries: max_entries, max_entry: max_entry_bytes, remaining: max_total_bytes
	)
	if not limits.is_valid() { return error(invalid_input()) }
	if not known_format(format) { return error(unsupported()) }

	var state = Unpacked(
		names: ArchiveNames(kinds: Map[String, Bool]()), entries: [], limits: limits
	)

	if format == ARCHIVE_TAR { state.read_tar(data)? } else { state.read_zip(data)? }

	return state.finish()
}
