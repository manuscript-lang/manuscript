fn slot(count UInt) Int {
	return count.to_int() or -1
}

fn port(text &String) Int {
	return text.parse_int() or -1
}

fn wrapped(count UInt) Int {
	return count.to_int_wrapping()
}

fn defaulted(count UInt) Int {
	return count.to_int() or 0
}

fn total() Int {
	return slot(1) + port("2") + wrapped(3) + defaulted(4)
}
