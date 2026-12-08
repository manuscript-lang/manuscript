// ms: allow_effect ffi

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	is_valid from "@std/data/utf8.ms",
	ArchiveEntry from "@std/io/archive.ms",

	TAR_TYPE_DIR,
	TAR_TYPE_REG,
	TAR_TYPE_REG_A,
	tar_finish,
	tar_next,
	tar_reader_new,
	tar_write_entry from "@std/internal/archive_tar.ms",
	ZipMember,
	zip_check_open,
	zip_kind,
	zip_open,
	zip_pack,
	zip_read from "@std/internal/archive_zip.ms",
)

ARCHIVE_TAR := 0
ARCHIVE_ZIP := 1
I64_MAX := 9223372036854775807

fn invalid_input() Error {
	return Error("invalid input", kind: "EINVAL")
}

fn limit_exceeded() Error {
	return Error("limit exceeded", kind: "EOVERFLOW")
}

fn invalid_data() Error {
	return Error("invalid data", kind: "EBADMSG")
}

fn unsupported() Error {
	return Error("operation not supported", kind: "ENOTSUP")
}

fn has_bad_path_bytes(raw Bytes) Bool {
	for i in 0..raw.length() {
		b := raw.get(i).to_int()
		if b == 92 or b == 58 or b == 0 { return true }
	}

	return false
}

fn components_valid(raw Bytes, len UInt) Bool {
	var start UInt = 0

	for i in 0..(len + 1) {
		if i < len and raw.get(i).to_int() != 47 { continue }

		part_len := i - start
		if part_len == 0 { return false }
		if part_len == 1 and raw.get(start).to_int() == 46 { return false }
		if (
			part_len == 2
			and raw.get(start).to_int() == 46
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
		n == 0
		or not is_valid(raw)
		or has_bad_path_bytes(raw)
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
	var at UInt = 0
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

fn ArchiveNames.has_conflict() Bool {
	for key in self.kinds.keys() {
		kbytes := key.to_bytes()
		var i = kbytes.length()

		while i > 0 {
			i -= 1

			if kbytes.get(i).to_int() == 47 {
				anc := key.view(0, i).clone()
				dir_val := self.kinds.get(anc)
				if dir_val != null {
					if not dir_val { return true }
				}
			}
		}
	}

	return false
}

export fn archive_pack(entries List[ArchiveEntry], format Int, max_bytes Int?) Bytes! {
	if max_bytes != null and max_bytes < 0 { return error(invalid_input()) }

	var names = ArchiveNames(kinds: Map[String, Bool]())

	for entry in entries {
		raw := entry.path.to_bytes()
		dir := entry.directory
		if not path_valid(raw, dir) or (dir and not entry.data.is_empty()) {
			return error(invalid_input())
		}

		cleaned := clean_path_string(raw, dir)
		if cleaned == null { return error(invalid_input()) }
		if not names.add(
			cleaned,
			dir,
		) { return error(invalid_data()) }
	}

	if names.has_conflict() { return error(invalid_data()) }
	if format != ARCHIVE_TAR and format != ARCHIVE_ZIP {
		return error(unsupported())
	}

	var out = BytesBuilder()

	if format == ARCHIVE_ZIP {
		var members = List[ZipMember](reserve: entries.length())
		var too_long = false

		for entry in entries {
			cbytes := clean_path_bytes(entry.path.to_bytes(), entry.directory)
			var arch = BytesBuilder()
			arch.reserve(cbytes.length() + (if entry.directory { 1 } else { 0 }))
			arch.append_bytes(cbytes)
			if entry.directory { arch.append(47) }

			mname := arch.build()
			if mname.length() > 65535 { too_long = true }
			members.append(
				ZipMember(
					name: mname,
					data: entry.data.clone(),
					directory: entry.directory,
				)
			)
		}

		if too_long { return error(invalid_input()) }

		zip_pack(out, members)?
	} else {
		for entry in entries {
			cbytes := clean_path_bytes(entry.path.to_bytes(), entry.directory)
			var arch = BytesBuilder()
			arch.reserve(cbytes.length() + (if entry.directory { 1 } else { 0 }))
			arch.append_bytes(cbytes)
			if entry.directory { arch.append(47) }
			if not tar_write_entry(out, arch.build(), entry.data, entry.directory) {
				return error(limit_exceeded())
			}
			if max_bytes != null and out.length() > max_bytes {
				return error(limit_exceeded())
			}
		}

		tar_finish(out)
	}

	packed := out.build()
	if max_bytes != null and packed.length() > max_bytes {
		return error(limit_exceeded())
	}

	return ok(packed)
}

fn exceeds_entry(size UInt, max_entry_bytes UInt?) Bool {
	if max_entry_bytes == null { return false }
	return size > max_entry_bytes
}

fn exceeds_total(size UInt, remaining_total UInt?) Bool {
	if remaining_total == null { return false }
	return size > remaining_total
}

fn exceeds_u64_bound(size UInt64, limit Int?) Bool {
	if limit == null { return false }
	return size > (limit.to_uint64() or 0)
}

export fn archive_unpack(
	data Bytes,
	format Int,
	max_entries,
	max_entry_bytes,
	max_total_bytes Int?,
) List[ArchiveEntry]! {
	if (
		(max_entries != null and max_entries < 0)
		or (max_entry_bytes != null and max_entry_bytes < 0)
		or (max_total_bytes != null and max_total_bytes < 0)
	) {
		return error(invalid_input())
	}
	if format != ARCHIVE_TAR and format != ARCHIVE_ZIP {
		return error(unsupported())
	}

	var names = ArchiveNames(kinds: Map[String, Bool]())
	var entries List[ArchiveEntry] = []
	var remaining_total = max_total_bytes

	if format == ARCHIVE_TAR {
		var reader = tar_reader_new()

		while true {
			next := tar_next(data, reader)?
			if next == null { break }

			item := next
			flag := item.typeflag
			directory := flag == TAR_TYPE_DIR
			if flag != TAR_TYPE_REG and flag != TAR_TYPE_REG_A and not directory {
				return error(unsupported())
			}

			name := strip_dot_slash(item.name)
			if directory and (name.is_empty() or is_dot_bytes(name)) { continue }
			if not path_valid(name, directory) { return error(invalid_data()) }

			cleaned := clean_path_string(name, directory)
			if cleaned == null { return error(invalid_data()) }
			if not names.add(
				cleaned,
				directory,
			) { return error(invalid_data()) }
			if max_entries != null and entries.length() >= max_entries {
				return error(limit_exceeded())
			}
			if (
				exceeds_entry(item.size, max_entry_bytes)
				or exceeds_total(item.size, remaining_total)
			) {
				return error(limit_exceeded())
			}
			if item.truncated { return error(invalid_data()) }
			if (
				exceeds_entry(item.length, max_entry_bytes)
				or exceeds_total(item.length, remaining_total)
			) {
				return error(limit_exceeded())
			}
			if directory and item.length != 0 { return error(invalid_data()) }

			if remaining_total != null {
				rem := remaining_total or 0
				remaining_total = rem - item.length
			}

			body := if item.length == 0 {
				Bytes([])
			} else {
				data.view(item.start, item.start + item.length).clone()
			}
			entries.append(
				ArchiveEntry(
					path: cleaned,
					data: body,
					directory: directory,
				)
			)
		}
	} else {
		files := zip_open(data)?
		if max_entries != null and files.length() > max_entries {
			return error(limit_exceeded())
		}

		for file in files {
			kind := zip_kind(file)
			if not is_valid(file.name) or (not kind.regular and not kind.directory) {
				return error(unsupported())
			}

			directory := kind.directory
			if (
				exceeds_u64_bound(file.size, max_entry_bytes)
				or exceeds_u64_bound(file.size, remaining_total)
			) {
				return error(limit_exceeded())
			}
			if not zip_check_open(file, data) { return error(invalid_data()) }
			if not path_valid(file.name, directory) { return error(invalid_data()) }

			cleaned := clean_path_string(file.name, directory)
			if cleaned == null { return error(invalid_data()) }
			if not names.add(
				cleaned,
				directory,
			) { return error(invalid_data()) }
			if max_entries != null and entries.length() >= max_entries {
				return error(limit_exceeded())
			}

			clamped_size UInt := if file.size > (I64_MAX.to_uint64() or 0) { I64_MAX } else { file.size.to_int() or 0 }
			if (
				exceeds_entry(clamped_size, max_entry_bytes)
				or exceeds_total(clamped_size, remaining_total)
			) {
				return error(limit_exceeded())
			}

			body := zip_read(file, data)?
			if (
				exceeds_entry(body.length(), max_entry_bytes)
				or exceeds_total(body.length(), remaining_total)
			) {
				return error(limit_exceeded())
			}
			if directory and not body.is_empty() { return error(invalid_data()) }

			if remaining_total != null {
				rem UInt := remaining_total or 0
				remaining_total = rem - body.length()
			}

			entries.append(
				ArchiveEntry(
					path: cleaned,
					data: body,
					directory: directory,
				)
			)
		}
	}

	if names.has_conflict() { return error(invalid_data()) }

	return ok(entries)
}
