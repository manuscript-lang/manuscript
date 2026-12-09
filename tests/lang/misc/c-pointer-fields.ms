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
	small Array[Int16, 3]
	next Ptr[Rec]?
}

extern fn calloc(count, size UInt64) Ptr[Void]?

extern fn free(memory Ptr[Void]) Void

fn bump(p Ptr[Rec]) Void {
	var r = p.read()
	r.a += 1
	r.inner.y = r.inner.x * 2
	r.small[2] = 9
	r.small[1] += 1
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
	r := p.read()
	return r.a + r.inner.y.to_int64() + r.small[2].to_int64()
}

test "a binding of read() borrows the C struct, so changes reach C memory" {
	raw := calloc(1, (c_size[Rec]()).to_uint64() or 0)
	if raw == null { return }

	p Ptr[Rec] := raw
	var r = p.read()
	r.tag = 7
	r.a = 40
	r.inner.x = 3
	r.flag = true
	bump(p)
	expect_equal(p.read().a, 41)?
	expect_equal(p.read().tag, 7)?
	expect_equal(p.read().inner.y, 6)?
	expect_equal(p.read().small[1], 1)?
	expect_equal(p.read().small[2], 9)?
	expect_equal(p.read().flag, true)?
	expect_equal(total(p.as_const()), 56)?

	copy := p.read().inner
	expect_equal(copy.y, 6)?
	free(raw)
}

test "write replaces the contents" {
	raw := calloc(2, (c_size[Rec]()).to_uint64() or 0)
	if raw == null { return }

	first Ptr[Rec] := raw
	first.write(Rec(a: 5, inner: Inner(x: 1, y: 2)))
	var r = first.read()
	r.next = first
	next := r.next
	if next != null {
		var n = next.read()
		n.a = 6
	}
	expect_equal(r.a, 6)?
	r = Rec(a: 9)
	expect_equal(first.read().a, 9)?
	expect_equal(first.read().inner.y, 0)?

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

test "a field of C memory passed as a var argument is changed where it lies" {
	raw := calloc(1, (c_size[Rec]()).to_uint64() or 0)
	if raw == null { return }

	p Ptr[Rec] := raw
	var r = p.read()
	add_one(r.a)
	add_one(r.a)
	bump_inner(r.inner)
	expect_equal(p.read().a, 2)?
	expect_equal(p.read().inner.x, 10)?

	var memory = c_memory[Rec](2)?
	var calls = 0
	add_one(memory[next_index(calls)].a)
	expect_equal(memory[1].a, 1)?
	expect_equal(calls, 1)?
	memory.close()
	free(raw)
}
// expect-exit: 0
// expect-tests: passed=4 failed=0
