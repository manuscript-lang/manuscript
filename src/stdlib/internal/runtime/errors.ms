import Error, panic from "@std/core.ms"

// Faults unless [start, end) lies within a list of length `n` and `target` is an index
// in it.
export fn check_copy_bounds(n, target, start, end UInt) Void {
	if end < start or end > n {
		panic(
			f"List.copy_within: start/end must satisfy 0 <= start <= end <= {n}; found start {start} and end {end}"
		)
	}
	if target > n {
		panic(f"List.copy_within: target must be between 0 and {n}, found {target}")
	}
}

// Reverses the elements of `items` in [start, end) in place, for `rotate`.
export fn reverse_span[T](var items &List[T], start, end UInt) Void {
	var low = start
	var high = end - 1

	while low < high {
		items.swap(low, high)
		low += 1
		high -= 1
	}
}

// No value: an absent position, index or id, or an unbounded limit.
export NO_POS UInt := 18446744073709551615
// The largest count that fits `Int`.
export I64_MAX UInt := 9223372036854775807

// A count or length as a signed number, for arithmetic that can go below zero.
// A count never exceeds the address space, so it always fits `Int`.
export fn signed(count UInt) Int {
	return count.to_int() or panic("count does not fit Int")
}

// Whether `count` is at most `limit`; no limit holds every count.
export fn within(count UInt, limit UInt?) Bool {
	maximum := limit
	if maximum != null { return count <= maximum }

	return true
}

export fn lesser[T Comparable](hold left, right &T) &T {
	if right.compare(left) < 0 { return right }
	return left
}

export fn greater[T Comparable](hold left, right &T) &T {
	if right.compare(left) > 0 { return right }
	return left
}

export fn clamped[T Comparable](hold value, low, high &T) &T {
	if low.compare(high) > 0 {
		panic("clamp: low must not be greater than high")
	}
	if value.compare(low) < 0 { return low }
	if value.compare(high) > 0 { return high }

	return value
}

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
