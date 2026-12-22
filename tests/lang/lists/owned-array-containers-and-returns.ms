// conform: tags=lists,alternatives,closures,interfaces
// conform: phase=run
fn clobber(n Int) Int {
	buf Array[Int, 64] := [
		n, n, n, n, n, n, n, n, n, n, n, n, n, n, n, n,
		n, n, n, n, n, n, n, n, n, n, n, n, n, n, n, n,
		n, n, n, n, n, n, n, n, n, n, n, n, n, n, n, n,
		n, n, n, n, n, n, n, n, n, n, n, n, n, n, n, n,
	]
	if n <= 0 {
		return buf[0]
	}
	return buf[0] + clobber(n - 1)
}

enum Boxed {
	Arr(v Array[String, 2])
	Empty
}

fn make_enum(x String) Boxed {
	arr Array[String, 2] := [f"{x}a", f"{x}b"]
	return Boxed.Arr(arr)
}

fn make_reader(x String) fn() String {
	arr Array[String, 2] := [f"{x}a", f"{x}b"]
	return fn() String => f"{arr[0]}:{arr[1]}"
}

fn make_arr(x String) Array[String, 2] {
	arr Array[String, 2] := [f"{x}a", f"{x}b"]
	return arr
}

interface ArrSrc {
	fn get() Array[String, 2]
}

type MySrc {
	a Array[String, 2]
}

fn MySrc.get() Array[String, 2] => self.a.clone()

fn call_src(s ArrSrc) Array[String, 2] => s.get()

fn main() Void {
	e := make_enum("hello_")
	e2 := e.clone()
	f := make_reader("world_")
	f2 := f.clone()
	g := make_arr
	arr := g("fn_")
	s := MySrc(a: ["x", "y"])
	arr2 := call_src(s)
	_ := clobber(6)
	match e {
		Boxed.Arr(v) => print(f"{v[0]}:{v[1]}")
		Boxed.Empty => print("empty")
	}
	match e2 {
		Boxed.Arr(v) => print(f"{v[0]}:{v[1]}")
		Boxed.Empty => print("empty")
	}
	print(f())
	print(f2())
	print(f"{arr[0]}:{arr[1]}")
	print(f"{arr2[0]}:{arr2[1]}")
}
// expect-exit: 0
// expect-stdout: hello_a:hello_b
// expect-stdout: hello_a:hello_b
// expect-stdout: world_a:world_b
// expect-stdout: world_a:world_b
// expect-stdout: fn_a:fn_b
// expect-stdout: x:y
