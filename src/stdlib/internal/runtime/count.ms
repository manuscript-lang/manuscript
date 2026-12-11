import panic from "@std/core.ms"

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
