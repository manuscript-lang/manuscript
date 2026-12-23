// conform: tags=ownership,diagnostics,tier-core
// conform: phase=check
// `var` parameters pass the caller's place by mutable address and must match
// types invariantly (no nullable widening, callback mode widening, or concrete
// place boxing to an interface). Fresh rvalue interface boxing remains valid.
interface Counter {
	var fn bump() Void
}

type Tally {
	n Int
}

fn var Tally.bump() Void {
	self.n += 1
}

type Holder {
	t Tally
}

fn clear_opt(var p &Int?) Void {
	p = null
}

fn clear_generic[T](var p &T?) Void {
	p = null
}

fn pair_widen[T](var a &T, b T) Void {
	a = b
}

fn bump_iface(var c &Counter) Void {
	c.bump()
}

fn reader(n &Int) Void {
	void n
}

fn swap_cb(var f fn(var &Int) Void) Void {
	void f
}

fn main() Void {
	var x = 42
	clear_opt(x)
	clear_opt(42)
	clear_generic(x)
	clear_generic[Int](x)

	opt Int? := null
	pair_widen(x, opt)

	var tally = Tally(n: 1)
	bump_iface(tally)

	var holder = Holder(t: Tally(n: 1))
	bump_iface(holder.t)

	var items = [Tally(n: 1)]
	bump_iface(items[0])

	// Fresh rvalue boxing to a `var` interface parameter is allowed.
	bump_iface(Tally(n: 1))

	var cb fn(&Int) Void = reader
	swap_cb(cb)
}
