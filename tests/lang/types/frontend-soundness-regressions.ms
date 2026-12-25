// conform: tags=types,tier-core
// conform: phase=run
import panic from "@std/core.ms"

interface Store[T] {
	fn get(fallback T? = null) T?
	fn tag[U](extra U? = null) Int
}

type MemStore[T] {
	item T? = null
}

fn MemStore[T].get(fallback T? = null) T? {
	return fallback
}

fn MemStore[T].tag[U](extra U? = null) Int {
	return if extra != null { 1 } else { 0 }
}

type Box[T = Int] = List[T]
type IntBox = Box
type Tagged[A, B = String] = List[A]

fn pick(flag Bool) Int {
	v := match flag {
		true => panic("unreachable")
		false => 42
	}

	return v
}

fn use_store[S Store[Int]](s &S) Int {
	v := s.get(9)

	return match v {
		null => 0
		n => n
	}
}

fn main() Void {
	print(pick(false))

	s := MemStore[Int]()
	print(s.get() == null)
	print(s.get(7) == 7)
	print(use_store(s))
	print(s.tag[String]())

	var xs IntBox = [1, 2, 3]
	var ys Box = [4, 5]
	var zs Tagged[Int] = [6]
	print(xs.length() + ys.length() + zs.length())
}
// expect-exit: 0
// expect-stdout: 42
// expect-stdout: true
// expect-stdout: true
// expect-stdout: 9
// expect-stdout: 0
// expect-stdout: 6
