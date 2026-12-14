// The status codes of fallible runtime natives. They mirror `src/abi/status.h`, whose
// numbers never change.

export MS_STATUS_OK := 0
export MS_STATUS_INVALID_INPUT := 1
export MS_STATUS_OUT_OF_RANGE := 2
export MS_STATUS_LIMIT_EXCEEDED := 3
export MS_STATUS_INVALID_DATA := 4
export MS_STATUS_NOT_FOUND := 5
export MS_STATUS_ALREADY_EXISTS := 6
export MS_STATUS_NOT_EMPTY := 7
export MS_STATUS_PERMISSION_DENIED := 8
export MS_STATUS_UNSUPPORTED := 9
export MS_STATUS_CLOSED := 10
export MS_STATUS_FAILED := 11
export MS_STATUS_UNAVAILABLE := 12
export MS_STATUS_TIMED_OUT := 13
export MS_STATUS_OUTPUT_LIMIT := 14
export MS_STATUS_NOT_TERMINAL := 15
export MS_STATUS_NONE := 16
export MS_STATUS_BUSY := 17
export MS_STATUS_AUTHENTICATION_FAILED := 18
export MS_STATUS_NAME_TOO_LONG := 19
export MS_STATUS_LINK_LOOP := 20
export MS_STATUS_NO_SPACE := 21
export MS_STATUS_READ_ONLY := 22
export MS_STATUS_CROSS_DEVICE := 23
export MS_STATUS_TOO_MANY_OPEN := 24
export MS_STATUS_CANCELLED := 25
STATUS_KINDS List[String] := [
	"EAUTH", "EINVAL", "ERANGE", "EOVERFLOW", "EBADMSG", "ENOENT", "EEXIST",
	"ENOTEMPTY", "EACCES", "ENOTSUP", "EBADF", "EIO", "EAGAIN", "ETIMEDOUT",
	"EOVERFLOW", "ENOTTY", "EAUTH", "EBUSY", "EAUTH", "ENAMETOOLONG", "ELOOP", "ENOSPC",
	"EROFS", "EXDEV", "EMFILE"
]
STATUS_WORDS List[String] := [
	"authentication failed", "invalid input", "value out of range", "limit exceeded",
	"invalid data", "file or directory not found", "already exists",
	"directory not empty", "permission denied", "operation not supported",
	"resource is closed", "-", "service unavailable", "operation timed out",
	"output limit exceeded", "not a terminal", "authentication failed",
	"resource is busy", "authentication failed", "file name too long",
	"too many symbolic links", "no space left on device", "read-only file system",
	"cross-device link", "too many open files"
]
KIND_WORDS Map[String, String] := {
	"EINVAL": "invalid input", "ERANGE": "value out of range",
	"EOVERFLOW": "limit exceeded", "EBADMSG": "invalid data",
	"ENOENT": "file or directory not found", "EEXIST": "already exists",
	"ENOTEMPTY": "directory not empty", "EACCES": "permission denied",
	"ENOTSUP": "operation not supported", "EBADF": "resource is closed", "EIO": "-",
	"EAGAIN": "service unavailable", "ETIMEDOUT": "operation timed out",
	"ENOTTY": "not a terminal", "EBUSY": "resource is busy",
	"EAUTH": "authentication failed", "ENAMETOOLONG": "file name too long",
	"ELOOP": "too many symbolic links", "ENOSPC": "no space left on device",
	"EROFS": "read-only file system", "EXDEV": "cross-device link",
	"EMFILE": "too many open files"
}

// The `Error` kind of a runtime status; an unknown status is `EAUTH`.
export fn status_kind(status Int) String {
	idx := status.to_uint64()
	if idx == null or idx >= STATUS_KINDS.length() { return "EAUTH" }

	return STATUS_KINDS[idx].clone()
}

// The words of a runtime status; `-` means the native's own text is the whole message.
export fn status_words(status Int) String {
	idx := status.to_uint64()
	if idx == null or idx >= STATUS_WORDS.length() { return "authentication failed" }

	return STATUS_WORDS[idx].clone()
}

// The words that lead a message for an error `kind`, or null for a kind with none.
export fn kind_words(kind &String) String? {
	found := KIND_WORDS.get(kind)
	if found == null { return null }

	return found.clone()
}
