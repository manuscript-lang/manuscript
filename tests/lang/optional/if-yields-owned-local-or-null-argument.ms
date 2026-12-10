// conform: tags=optional,ownership
// conform: phase=run
fn take(input &String?) UInt {
	return (input or "").length()
}

fn pick(drop Bool) UInt {
	var input = "abc".clone()
	if drop { input = "hello".clone() }
	return take(if drop { input } else { null })
}

fn main() Int {
	print(pick(true))
	print(pick(false))
	return 0
}
// expect-exit: 0
// expect-stdout: 5
// expect-stdout: 0
