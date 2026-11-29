// conform: tags=formatter,tier-core
// conform: phase=parse
// conform: origin=bug bash: ms fmt wrote `- x` for a sign after `=>`, `and`, `or`, `if`, `while`, `in`, `..` and `{`
fn sign(x Int) Int {
	a := x > 0 and -x < 0 or -x > 1
	if -x > 0 { return -x }

	b := if a { -x } else { -1 }
	h := fn(v Int) Int => -v
	for i in -3..-1 {
		print(i)
	}
	while -x > 5 { return 0 }

	return match x {
		0 => -1
		_ => b + h(x) - 1
	}
}
// expect-format: unchanged
