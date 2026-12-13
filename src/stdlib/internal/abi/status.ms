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

// What a status number stands for: the `Error` kind and the words that lead its message
// (`-` means the native's own text is the whole message).
type StatusRow {
	status Int
	kind, words String
}

STATUS_ROWS List[StatusRow] := [
	StatusRow(1, "EINVAL", "invalid input"),
	StatusRow(2, "ERANGE", "value out of range"),
	StatusRow(3, "EOVERFLOW", "limit exceeded"),
	StatusRow(4, "EBADMSG", "invalid data"),
	StatusRow(5, "ENOENT", "file or directory not found"),
	StatusRow(6, "EEXIST", "already exists"),
	StatusRow(7, "ENOTEMPTY", "directory not empty"),
	StatusRow(8, "EACCES", "permission denied"),
	StatusRow(9, "ENOTSUP", "operation not supported"),
	StatusRow(10, "EBADF", "resource is closed"), StatusRow(11, "EIO", "-"),
	StatusRow(12, "EAGAIN", "service unavailable"),
	StatusRow(13, "ETIMEDOUT", "operation timed out"),
	StatusRow(14, "EOVERFLOW", "output limit exceeded"),
	StatusRow(15, "ENOTTY", "not a terminal"),
	StatusRow(17, "EBUSY", "resource is busy"),
	StatusRow(18, "EAUTH", "authentication failed"),
	StatusRow(19, "ENAMETOOLONG", "file name too long"),
	StatusRow(20, "ELOOP", "too many symbolic links"),
	StatusRow(21, "ENOSPC", "no space left on device"),
	StatusRow(22, "EROFS", "read-only file system"),
	StatusRow(23, "EXDEV", "cross-device link"),
	StatusRow(24, "EMFILE", "too many open files")
]

fn status_row(status Int) StatusRow? {
	for row in STATUS_ROWS {
		if row.status == status { return row.clone() }
	}
	return null
}

// The `Error` kind of a runtime status; an unknown status is `EAUTH`.
export fn status_kind(status Int) String {
	row := status_row(status)
	if row == null { return "EAUTH" }

	return row.kind
}

// The words of a runtime status; `-` means the native's own text is the whole message.
export fn status_words(status Int) String {
	row := status_row(status)
	if row == null { return "authentication failed" }

	return row.words
}

// The words that lead a message for an error `kind`, or null for a kind with none.
export fn kind_words(kind &String) String? {
	for row in STATUS_ROWS {
		if row.kind == kind { return row.words.clone() }
	}
	return null
}
