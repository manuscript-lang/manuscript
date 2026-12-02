import promise from "@std/concurrency/promise.ms"

fn work() Int! {
	return ok(1)
}

fn go() Void {
	promise(work)
	var xs = List[Int]()
	while true {
		xs.append(1)
	}
}

fn waits() Void {
	var xs = List[Int]()
	while true {
		xs.append(1)
		if xs.length() > 3 { break }
	}
}
