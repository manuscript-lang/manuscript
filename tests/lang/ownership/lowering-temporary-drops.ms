// conform: tags=ownership,tier-core
// conform: phase=run
import panic from "@std/core.ms"

interface Greeter {
	fn greet() UInt64
	fn add_all(xs &List[Int] = [1, 2, 3]) UInt64
}

type Dog {
	name String
}

fn Dog.greet() UInt64 {
	return self.name.length()
}

fn Dog.add_all(xs &List[Int] = [1, 2, 3]) UInt64 {
	return self.name.length() + xs.length()
}

type StrView {
	raw &String
}

fn view_len(s &String) UInt64 {
	v := StrView(raw: s)
	return v.raw.length()
}

fn count_items(xs &List[Int] = [1, 2, 3]) UInt64 {
	return xs.length()
}

type NamedA {
	label String
	extra String
}

type NamedB {
	label String
	extra String
}

type Named = NamedA | NamedB

fn make_named(i Int) NamedA {
	return NamedA(label: "label-" + i.to_string(), extra: "0123456789abcdef-" + i.to_string())
}

fn make_and_peek[T Named](mk fn(Int) T, i Int) String {
	return mk(i).label
}

fn call_greeter(g &Greeter) UInt64 {
	return g.add_all()
}

fn check(cond Bool, label String) Void {
	if not cond {
		panic(label)
	}
}

fn main() Void {
	// 1. Borrowed-field struct constructor should not clone into a non-dropping field.
	var total UInt64 = 0
	for i in 0..10 {
		s := "0123456789abcdef-" + i.to_string()
		total = total + view_len(s)
	}
	check(total == 180, "view_len")

	// 2. String interpolation temporaries from to_string() should be dropped after concat/join.
	xs := [10, 20, 30]
	msg := f"xs={xs} total={total}"
	check(msg == "xs=[10, 20, 30] total=180", "interp")

	// 3. Closure and interface calls with borrowing interface conversions and defaults.
	d := Dog(name: "0123456789abcdef-dog")
	f fn(&Greeter) UInt64 := g => g.greet()
	check(f(d) == 20, "closure_iface")
	check(call_greeter(d) == 23, "iface_default")

	// 4. Function-value and bound-method thunks with defaulted borrowing parameters.
	count_fn := count_items
	check(count_fn() == 3, "fnval_default")
	check(count_fn(xs) == 3, "fnval_explicit")
	bound_add := d.add_all
	check(bound_add() == 23, "bound_default")
	check(bound_add(xs) == 23, "bound_explicit")

	// 5. Generic type-set member access on a moved temporary.
	check(make_and_peek(make_named, 7) == "label-7", "typeset_move")
	print("ok")
}
