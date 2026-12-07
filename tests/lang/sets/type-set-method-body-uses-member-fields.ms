// conform: tags=types,tier-core
// conform: phase=run
type Meters {
	value Int
}

type Feet {
	value Int
}

type Length = Meters | Feet

// The body reads a field and builds a value that every member of the set has.
fn Length.double() Self {
	return Self(value: self.value * 2)
}

fn main() Void {
	print(Meters(value: 4).double().value)
	print(Feet(value: 5).double().value)
}
