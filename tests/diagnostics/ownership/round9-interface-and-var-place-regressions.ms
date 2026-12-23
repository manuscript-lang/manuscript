// conform: tags=ownership,diagnostics,tier-core
// conform: phase=check
// Regression tests for Round 9 type-checker ownership checks:
// 1. Interface move/hold/var method values must enforce the same rules as concrete methods.
// 2. Explicit generic method values must re-check hold-resource returns after type substitution.
// 3. `var` interface parameter invariance must reject variable-indexed places like `dogs[i]`.
import Closeable from "@std/core.ms"

type Handle {
	id Int
}

fn move Handle.close() Void! {
	return ok()
}

interface Peekable {
	hold fn peek() &Handle
}

type Holder {
	h Handle
}

fn hold Holder.view[T](hold x &T) &T {
	return x
}

interface Animal {
	fn speak() String
}

type Dog {
	name String
}

fn Dog.speak() String {
	return self.name
}

fn replace_animal(var a &Animal, next Animal) Void {
	a = next
}

fn bad_iface_move(c Closeable) Void {
	f := c.close
	void f
}

fn bad_iface_hold(p &Peekable) Void {
	f := p.peek
	void f
}

fn bad_generic_hold(b &Holder) Void {
	f := b.view[Handle]
	void f
}

fn bad_var_iface_index(i Int) Void {
	var dogs = [Dog(name: "rex")]
	replace_animal(dogs[i], Dog(name: "spot"))
}
