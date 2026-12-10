import panic from "@std/core.ms"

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
