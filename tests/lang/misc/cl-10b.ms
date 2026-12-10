// conform: tags=testing,tier-stdlib
// conform: phase=test
import expect_equal from "@std/test/test.ms"

interface ReadValue[T] {
	fn get() T
}

type Box[T Clonable] {
	value T
}

type ReaderHolder {
	reader ReadValue[Int]
}

type CallbackReader {
	read_value fn() Int
}

fn Box[T].get() T {
	return self.value.clone()
}

fn CallbackReader.get() Int {
	return self.read_value()
}

fn seven() Int {
	return 7
}

fn make_view[T ReadValue[Int]](hold source &T) &ReadValue[Int] {
	return source
}

fn forward_view[T ReadValue[Int]](hold source &T) &ReadValue[Int] {
	return source
}

fn consume[T ReadValue[Int]](source &T) Int {
	return source.get()
}

test "contract views and callbacks" {
	box := Box[Int](7)
	first := make_view(box)
	identity ReadValue[Int] := forward_view(box.clone())
	copied ReadValue[Int] := forward_view(box)
	holder := ReaderHolder(identity)
	readers List[ReadValue[Int]] := [forward_view(box.clone())]
	void readers
	optional ReadValue[Int]? := forward_view(box)
	void optional
	callback := CallbackReader(seven)
	callback_view ReadValue[Int] := callback
	expect_equal(first.get(), 7)?
	expect_equal(copied.get(), 7)?
	expect_equal(callback_view.get(), 7)?
	expect_equal(consume(holder.reader), 7)?
}
// expect-exit: 0
// expect-tests: passed=1 failed=0
