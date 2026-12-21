// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write

import (
	read_file, write_file from "@std/os/fs.ms",
)

fn update(path &String) Void! {
	old := read_file(path).wait()?
	return write_file(path, old).wait()
}

fn touch(path &String) Void! {
	return write_file(path, "").wait()
}

fn main() Int {
	return 0
}
