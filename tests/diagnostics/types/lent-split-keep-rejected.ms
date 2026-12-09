// conform: tags=strings,tier-core
// conform: phase=check
// conform: origin=lent-split
// `split`, `lines` and `chars` lend their receiver: keeping the result needs `.clone()`.
type Row {
	fields List[String]
}

fn keep(line String) Row {
	return Row(line.split(" "))
}

fn first_chars(hold text String) &List[String] {
	return text.chars()
}

fn kept_lines(hold text String) &List[String] {
	return text.lines()
}

fn mutate_while_used(text String) UInt {
	var line = text.clone()
	parts := line.split(" ")
	line = ""
	return parts.length()
}
// expect-error: MS3000 10:21 `split` borrows `line`, which this position would keep; use it in place, `move` the owner instead, or store `.clone()` of it only as a last resort
// expect-error: MS3000 14:17 `chars` borrows `text`, which this position would keep; use it in place, `move` the owner instead, or store `.clone()` of it only as a last resort
// expect-error: MS3000 18:17 `lines` borrows `text`, which this position would keep; use it in place, `move` the owner instead, or store `.clone()` of it only as a last resort
// expect-error: MS3000 24:5 cannot reassign `line` while `parts` borrows it (binding of a part of it, at 23:5); finish using `parts` before this, or reorder so the change comes after its last use; end its initializer with `.clone()` only if it needs its own value
