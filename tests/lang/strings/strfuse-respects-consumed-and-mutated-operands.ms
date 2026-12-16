// conform: tags=strings,tier-core
// conform: phase=run

fn make_str(chunk String, n Int) String {
	var s = ""
	var i = 0

	while i < n {
		s += chunk
		i += 1
	}

	return s
}

fn consume(s String) Int {
	return 0
}

fn test_moved_operand() String {
	var a = make_str("aaaaaaaaaa", 3)
	s := make_str("cccccccccc", 4)
	tmp := s + "-mid"
	_ := consume(s)
	a += tmp
	return a
}

fn test_mutated_var_operand() String {
	var a = make_str("aaaaaaaaaa", 3)
	var s = make_str("bbbbbbbbbb", 4)
	tmp := s + "-mid"
	s = make_str("ZZZZZZZZZZ", 4)
	_ := make_str("XXXXXXXXXX", 4)
	a += tmp
	return a
}

fn test_self_alias_operand() String {
	var a = make_str("0123456789", 4)
	tmp := a + "-end"
	a += tmp
	return a
}

fn main() Void {
	print(test_moved_operand())
	print(test_mutated_var_operand())
	print(test_self_alias_operand())
}
// expect-exit: 0
// expect-stdout: aaaaaaaaaaaaaaaaaaaaaaaaaaaaaacccccccccccccccccccccccccccccccccccccccc-mid
// expect-stdout: aaaaaaaaaaaaaaaaaaaaaaaaaaaaaabbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb-mid
// expect-stdout: 01234567890123456789012345678901234567890123456789012345678901234567890123456789-end
