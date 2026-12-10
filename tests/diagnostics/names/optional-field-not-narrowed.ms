// conform: tags=diagnostics
// conform: phase=check
type Address {
	city String
}

type Person {
	address Address?
}

fn city_of(p &Person) String {
	if p.address != null {
		return p.address.city
	}
	return "unknown"
}
// expect-error: MS2001 13:26 unknown or ambiguous member city on Address?; the value is a nullable of Address, which has city: a field is not narrowed by a null test, so bind it to a name first, as in `x := a.b` then `if x != null { x.city }`, or write `x or default`
