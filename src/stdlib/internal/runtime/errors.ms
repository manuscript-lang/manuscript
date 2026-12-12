// The standard library's common errors, one constructor each.
import Error from "@std/core.ms"

export fn invalid_input() Error {
	return Error("invalid input", kind: "EINVAL")
}

export fn invalid_data() Error {
	return Error("invalid data", kind: "EBADMSG")
}

export fn limit_exceeded() Error {
	return Error("limit exceeded", kind: "EOVERFLOW")
}

export fn unsupported() Error {
	return Error("operation not supported", kind: "ENOTSUP")
}

export fn out_of_range() Error {
	return Error("value out of range", kind: "ERANGE")
}

export fn not_found() Error {
	return Error("file or directory not found", kind: "ENOENT")
}

export fn not_empty() Error {
	return Error("directory not empty", kind: "ENOTEMPTY")
}

export fn already_exists() Error {
	return Error("already exists", kind: "EEXIST")
}

export fn resource_closed() Error {
	return Error("resource is closed", kind: "EBADF")
}

export fn timed_out() Error {
	return Error("operation timed out", kind: "ETIMEDOUT")
}

export fn auth_failed() Error {
	return Error("authentication failed", kind: "EAUTH")
}

// A malformed-input error at a one-based line and column of a `format` document.
export fn malformed_at(format &String, line, column Int, reason &String) Error {
	return Error(
		f"{format} {line}:{column}: {reason}",
		kind: "EBADMSG",
		details: {
			"line": line.to_string(), "column": column.to_string(),
			"reason": reason.clone()
		},
	)
}
