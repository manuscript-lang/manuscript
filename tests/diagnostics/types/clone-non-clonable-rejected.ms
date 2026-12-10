// conform: tags=types,ownership
// conform: phase=check
type Gate {
	id Int
}

fn move Gate.close() Void! {
	return
}

type Box {
	gate Gate
}

fn bad_direct(g &Gate) Void {
	void g.clone()
}

fn bad_box(b &Box) Void {
	void b.clone()
}

fn bad_list(xs &List[Gate]) Void {
	void xs.clone()
}

fn bad_opt(x &Gate?) Void {
	void x.clone()
}

export fn main() Int {
	return 0
}
// expect-error: MS2001 16:12 unknown or ambiguous member clone on Gate; did you mean 'close'?; available: close, id
// expect-error: MS2001 20:12 unknown or ambiguous member clone on Box; available: gate
// expect-error: MS2001 24:13 unknown or ambiguous member clone on List[Gate]; clone requires Gate to be Clonable; Gate does not satisfy Clonable; it is or holds a Closeable resource, which has one owner and closes once, so it cannot be cloned; move it, or use it in place
// expect-error: MS2001 28:12 unknown or ambiguous member clone on Gate?; clone requires Gate to be Clonable; Gate does not satisfy Clonable; it is or holds a Closeable resource, which has one owner and closes once, so it cannot be cloned; move it, or use it in place
