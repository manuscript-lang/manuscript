// ms: allow_effect ffi
// ms: allow_effect std.env.read
// ms: allow_effect std.env.write
// ms: allow_effect std.fs.read

import (
	PathLike from "@std/core.ms",
	parse_dotenv from "@std/data/config.ms",
	set_env from "@std/os/env.ms",

	ms_fs_read_whole from "@std/internal/abi/fs.ms",
	msstd_process_environment_is_set from "@std/internal/process/process.ms",
)

// Reads `KEY=value` lines from the file at `path` and sets each variable that is not
// already present in the environment. Existing variables keep their values, and a later
// duplicate name in the file replaces the earlier one.
// Blank lines, `#` comments, an `export ` prefix, and single-, double-, or
// backtick-quoted values spanning lines are accepted.
// The whole file is validated first, so a malformed or non-UTF-8 file returns EBADMSG
// and changes nothing. A file larger than `max_bytes` returns EOVERFLOW, and a
// directory returns EINVAL, as for `read_file`.
// To parse `.env` text without touching the environment, use `parse_dotenv` from
// `@std/data/config.ms`.
// ms: effect std.env.write
// ms: effect std.fs.read
export fn load_dotenv(path &PathLike, max_bytes UInt?) Void! {
	data := ms_fs_read_whole(path.path_text(), max_bytes)?
	text := data.decode_utf8()
	if text == null {
		return error(Error("dotenv: invalid data", kind: "EBADMSG"))
	}

	entries := parse_dotenv(text)?

	for entry in entries {
		if msstd_process_environment_is_set(entry.key) { continue }

		set_env(entry.key, entry.value)?
	}
}
