// conform: tags=strings,tier-core
// conform: phase=run
// A split that is only read in place keeps its pieces in the frame (up to eight) or
// finds only the first piece; longer results, longer texts, other separators and kept
// lists behave the same.
fn fields(line, sep String) Int {
	f := line.split(sep)
	var n = 0
	for p in f {
		n += p.length()
	}
	return f.length() * 1000 + n
}

fn first(line, sep String) String {
	return line.split(sep)[0].clone()
}

fn kept(line String) List[String] {
	var last List[String] = []

	for i in 0..3 {
		parts := line.split(" ")
		if i == 1 { last = parts.clone() }
	}

	return last
}

fn main() Int {
	long := "a-fairly-long-piece-of-text another-long-piece-of-text-here and-a-third-one-to-be-safe"
	for line in [
		"",
		"a",
		"a b",
		"a b c d e f g h",
		"a b c d e f g h i",
		long.clone(),
		"x  y",
		" lead trail ",
	] {
		print(f"{fields(line, " ")} {first(line, " ")}|")
	}
	print(
		f"{fields("a--b--c", "--")} {first("a--b--c", "--")} {fields("héllo", "")} {first("héllo", "")}"
	)
	print(f"{kept(long).length()} {kept(long)[1]}")

	var big = ""
	for i in 0..300 {
		big += f"word{i} "
	}
	print(f"{fields(big, " ")} {first(big, " ")}")
	return 0
}
