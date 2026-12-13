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
// expect-error: MS2001 13:26 unknown or ambiguous member city on Address?
