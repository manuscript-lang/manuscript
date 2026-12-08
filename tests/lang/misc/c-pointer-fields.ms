// conform: tags=testing,tier-stdlib
// conform: phase=test
// ms: allow_effect ffi
import (
	ConstPtr, Ptr, c_memory, c_size from "@std/c.ms",
	expect_equal from "@std/test/test.ms",
)

extern type Inner {
	x, y Int32
}

extern type Rec {
	tag UInt8
	a Int64
	inner Inner
	flag Bool
	small[3]Int16
	next Ptr[Rec]?
}

extern fn calloc(count, size UInt64) Ptr[Void]?

extern fn free(memory Ptr[Void]) Void

fn bump(p Ptr[Rec]) Void {
	p.a += 1
	p.inner.y = p.inner.x * 2
	p.small[2] = 9
	p.small[1] += 1
}

fn add_one(var n Int64) Void {
	n += 1
}

fn bump_inner(var inner Inner) Void {
	inner.x += 10
}

fn next_index(var calls Int) Int {
	calls += 1
	return 1
}

fn total(p ConstPtr[Rec]) Int64 {
	return p.a + p.inner.y.to_int64() + p.small[2].to_int64()
}

test "a field through a Ptr is read and written in place" {
	raw := calloc(1, (c_size[Rec]()).to_uint64() or 0)
	if raw == null { return }

	p Ptr[Rec] := raw
	p.tag = 7
	p.a = 40
	p.inner.x = 3
	p.flag = true
	bump(p)
	expect_equal(p.tag, 7)?
	expect_equal(p.a, 41)?
	expect_equal(p.inner.y, 6)?
	expect_equal(p.small[1], 1)?
	expect_equal(p.small[2], 9)?
	expect_equal(p.flag, true)?
	expect_equal(total(p.as_const()), 56)?

	copy := p.read()
	expect_equal(copy.a, 41)?
	expect_equal(copy.inner.y, 6)?
	free(raw)
}

test "a pointer field of a C struct is followed after a null check" {
	raw := calloc(2, (c_size[Rec]()).to_uint64() or 0)
	if raw == null { return }

	first Ptr[Rec] := raw
	first.write(Rec(a: 5, inner: Inner(x: 1, y: 2)))
	first.next = first

	next := first.next
	if next != null {
		next.a = 6
	}
	expect_equal(first.a, 6)?
	expect_equal(first.inner.y, 2)?
	free(raw)
}

test "write stores a whole C value" {
	raw := calloc(1, 8)
	if raw == null { return }

	n Ptr[Int32] := raw
	n.write(-12)
	expect_equal(n.read(), -12)?
	free(raw)
}

test "a field of a CMemory element is changed where it lies" {
	var memory = c_memory[Rec](3)?
	memory[1].inner.y = 7
	memory[1].a = 5
	memory[2].small[0] = 4
	expect_equal(memory[1].a, 5)?
	expect_equal(memory[1].inner.y, 7)?
	expect_equal(memory[2].small[0], 4)?
	expect_equal(memory[0].a, 0)?
	memory.close()
}

test "a C place passed as a var argument is changed where it lies" {
	raw := calloc(1, (c_size[Rec]()).to_uint64() or 0)
	if raw == null { return }

	p Ptr[Rec] := raw
	add_one(p.a)
	add_one(p.a)
	bump_inner(p.inner)
	expect_equal(p.a, 2)?
	expect_equal(p.inner.x, 10)?

	var memory = c_memory[Rec](2)?
	var calls = 0
	add_one(memory[next_index(calls)].a)
	expect_equal(memory[1].a, 1)?
	expect_equal(calls, 1)?
	memory.close()
	free(raw)
}

test "a closure writes through a pointer it captures" {
	raw := calloc(1, (c_size[Rec]()).to_uint64() or 0)
	if raw == null { return }

	p Ptr[Rec] := raw
	set := fn(value Int64) Void { p.a = value }
	set(12)
	set(13)
	expect_equal(p.a, 13)?
	free(raw)
}
// expect-exit: 0
// expect-tests: passed=6 failed=0
