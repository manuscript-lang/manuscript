// conform: tags=strings,tier-core
// conform: phase=check
// conform: origin=lent-split
// `split`, `lines` and `chars` lend their receiver: keeping the result needs `.clone()`.
type Row {
	fields List[String]
}

fn keep(line &String) Row {
	return Row(line.split(" "))
}

fn first_chars(hold text &String) &List[String] {
	return text.chars()
}

fn kept_lines(hold text &String) &List[String] {
	return text.lines()
}

fn mutate_while_used(text &String) UInt {
	var line = text.clone()
	parts := line.split(" ")
	line = ""
	return parts.length()
}
// expect-error: MS3000 10:12 cannot move value borrowed from `line` into a new owner; call `.clone()` to copy it
// expect-error: MS3000 24:5 cannot mutate `line` while `parts` still borrows it; finish using `parts` first, or clone before mutating
