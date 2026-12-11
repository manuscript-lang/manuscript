// ms: allow_effect ffi

import (
	Bytes from "@std/bytes.ms",
	Regex from "@std/regex.ms",

	ms_regex_compile from "@std/internal/abi/data.ms",
	MsRegexFailure from "@std/internal/abi/types.ms",
	column_of,
	duplicate_name,
	screen_pattern,
	unclosed_class,
	unclosed_group from "@std/internal/regex/screen.ms",
)

RE_PATTERN_MAX UInt := 1048576
BUILD_BACKREFERENCE := -2

fn data_error(why &String, col UInt) Error {
	return Error(f"invalid data: {why} at column {col}", kind: "EBADMSG")
}

// Maps a compile failure to the dialect's error, with the column of the cause.
fn compile_failure(pat &Bytes, built &MsRegexFailure) Error {
	if built.code == BUILD_BACKREFERENCE {
		return data_error("back-references and subroutine calls are not supported", 1)
	}
	if built.code == 114 {
		return data_error("unclosed group", column_of(pat, unclosed_group(pat)))
	}
	if built.code == 143 {
		return data_error(
			"duplicate capture group name", column_of(pat, duplicate_name(pat))
		)
	}
	if built.code == 106 {
		return data_error(
			"unclosed character class", column_of(pat, unclosed_class(pat))
		)
	}

	return data_error(built.message, column_of(pat, built.offset.to_uint64() or 0))
}

export fn re_compile(pattern &String) Regex! {
	pat := pattern.view_bytes()
	if pat.length() > RE_PATTERN_MAX {
		return error(data_error("pattern is too long", 1))
	}

	screen := screen_pattern(pat)
	if screen.why != "" {
		return error(data_error(screen.why, column_of(pat, screen.at)))
	}

	var failure = MsRegexFailure(code: 0, offset: 0, message: "")
	made := ms_regex_compile(pat, failure)
	if made.is_ok() { return made }

	return error(compile_failure(pat, failure))
}
