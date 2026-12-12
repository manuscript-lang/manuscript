type Options {
	limit UInt?
}

fn read(path &String, max_bytes UInt?) UInt {
	if max_bytes != null { return 1 }
	return path.length()
}

fn main() Void {
	var found Int? = null
	options := Options()
	print(f"{read("a")} {options.limit == null} {found == null}")
}
