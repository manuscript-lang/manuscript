// conform: tags=closures,scope-cleanup
// conform: phase=run
fn id1(hold s &String) &String => s

fn id2(hold s &String) &String => s

fn make_big(ch String) String {
	var s = ch
	var i = 0
	while i < 5 {
		s = s + s
		i += 1
	}
	return s
}

fn use_closure(f fn(hold &String) &String, ch String) String {
	s := make_big(ch)
	r := f(s)
	junk := make_big("Z")
	return f"{r}:{junk}"
}

fn main() Void {
	fs := [id1, id2]
	print(use_closure(fs[0], "A"))
}
// expect-exit: 0
// expect-stdout: AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA:ZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZ
