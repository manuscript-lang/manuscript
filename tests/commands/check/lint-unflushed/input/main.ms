type Sink {
	n Int
}

fn move Sink.close() Void! {
	return ok()
}

fn var Sink.flush() Void! {
	return ok()
}

fn bad() Void! {
	s := Sink(n: 1)
	print(f"{s.n}")
	return ok()
}

fn good() Void! {
	var s = Sink(n: 1)
	s.flush()?
	return ok()
}

fn handed() Sink {
	s := Sink(n: 2)
	return s
}
