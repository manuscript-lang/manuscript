type Log {
	lines List[String]
}

type Sink {
	n Int
}

fn move Sink.close() Void! {
	return ok()
}

fn var Log.add(move line String) Void {
	self.lines.append(line)
}

fn bump(var counter Int, step Int, label String) Void {
	counter += step
}

fn open() Void! {
	sink := Sink(n: 1)
	print(f"{sink.n}")
}

fn name_of(hold label String) &String {
	return label
}

fn main() Void {
	var n = 0
	bump(n, 1, "a")
	void open()
}
