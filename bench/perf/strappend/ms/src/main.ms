import (
	stdout from "@std/io/io.ms",
	monotonic from "@std/time.ms",
)

// Builds a about 1 MB string from pieces of each size and prints the best of 40 runs
// per size in microseconds.
fn run(piece String, count UInt) UInt {
	var sb = ""
	for i in 0..count {
		sb += piece
	}
	return sb.length()
}

// Builds a list of `count` Ints with append in a `while` loop, so growth is by
// doubling, the path every list shares with the builder.
fn fill(count Int) UInt {
	var items List[Int] = []
	var i = 0

	while i < count {
		items.append(i)
		i += 1
	}

	return items.length()
}

fn main() Void {
	var piece = "x"
	size_list List[UInt] := [4, 16, 64, 256, 1024, 8192]

	for size in size_list {
		piece = "x".repeat(size)

		count := 1000000 / size
		var best = 1000000000000
		var checksum UInt = 0

		for rep in 0..40 {
			started := monotonic()
			checksum += run(piece, count)

			elapsed := monotonic().difference(started).to_nanoseconds()
			if elapsed < best {
				best = elapsed
			}
		}

		_ignored := stdout().write(f"append{size}\t{best / 1000}\t# {checksum}\n")
	}

	for count in [10000, 100000, 1000000] {
		var best = 1000000000000
		var checksum UInt = 0

		for rep in 0..40 {
			started := monotonic()
			checksum += fill(count)

			elapsed := monotonic().difference(started).to_nanoseconds()
			if elapsed < best {
				best = elapsed
			}
		}

		_ignored := stdout().write(f"list{count}\t{best / 1000}\t# {checksum}\n")
	}
}
