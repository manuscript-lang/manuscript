// conform: tags=testing,tier-stdlib
// conform: phase=test
import expect_equal from "@std/test/test.ms"

interface Reader[A Equal] {
	fn read[B Equal = A]() List[B]
	fn nested[B = List[A]]() List[B]
}

type Box[A Equal] {
	value A
}

fn Box[A Equal].read[B Equal = A]() List[B] => return []

fn Box[A Equal].nested[B = List[A]]() List[B] => return []

fn Box[A].own[B = A, C = B]() List[C] => return []

fn Box[A].copies[B = Self]() List[B] => return []

fn exercise() UInt {
	box := Box(7)
	read := box.read()
	nested := box.nested()
	own := box.own()
	copies := box.copies()
	ints List[Int] := read
	lists List[List[Int]] := nested
	more_ints List[Int] := own
	boxes List[Box[Int]] := copies
	return ints.length() + lists.length() + more_ints.length() + boxes.length()
}

test "method type defaults specialize receiver parameters and Self" {
	expect_equal(exercise(), 0)?

	box := Box(7)
	bound := box.own[String]
	values List[String] := bound()
	expect_equal(values.length(), 0)?
}

interface Mark {
	fn mark() Int
}

type Value {
	number Int
}

fn read[T Mark = Value](value &T) Int => return value.mark()

type Holder[T Mark = Value] {
	value T
}

interface Factory {
	fn create[T Mark = Value](value &T) Int
}

fn Value.mark() Int => return self.number

fn Value.read[T Mark = Value](value &T) Int => return value.mark()

interface Relation[T] {
	fn relation(value &T) Int
}

fn Value.relation(value &Value) Int => return value.number

fn related[T Relation[T] = Value](value &T) Int {
	return value.relation(value)
}

fn default_value[T Mark = Value]() List[T] => return []

fn recursive_default[T Relation[T] = Value]() List[T] => return []

test "type defaults validate local and recursive interface implementations" {
	values := default_value()
	typed List[Value] := values
	expect_equal(typed.length(), 0)?

	related := recursive_default()
	recursive List[Value] := related
	expect_equal(recursive.length(), 0)?
	expect_equal(read(Value(7)), 7)?
}

fn from_bound[S Reader[Int]](source &S) UInt {
	values := source.read()
	ints List[Int] := values
	return ints.length()
}

fn alternate_receivers() UInt {
	int_box := Box(7)
	text_box := Box("value")
	first := int_box.own()
	second := text_box.own()
	again := int_box.own()
	ints List[Int] := first
	strings List[String] := second
	more_ints List[Int] := again
	return ints.length() + strings.length() + more_ints.length() + from_bound(int_box)
}

test "receiver defaults stay independent and work through generic bounds" {
	expect_equal(alternate_receivers(), 0)?
}

type ForwardFirst[T = ForwardMiddle] {
	value T
}

type ForwardMiddle[U = ForwardLast] {
	value U
}

type ForwardLast[V = Int] {
	value V
}

fn forward_read(value &ForwardFirst) Int => value.value.value.value

test "a default may name a type declared later, through several hops" {
	expect_equal(forward_read(ForwardFirst(ForwardMiddle(ForwardLast(5)))), 5)?
}
// expect-exit: 0
// expect-tests: passed=4 failed=0
