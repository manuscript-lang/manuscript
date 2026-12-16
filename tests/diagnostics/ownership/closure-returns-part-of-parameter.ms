// conform: tags=closures,diagnostics,ownership,tier-core
// conform: phase=check
// conform: origin=bug bash: people.map(p => p.name) passed check, then lowering failed with an internal error
type Person {
	name String
}

export fn main() UInt {
	people := [Person(name: "bob")]
	names := people.map(p => p.name)
	return names.length()
}
// expect-error: MS3000 10:30 cannot return a borrowed value; return `.clone()`, or mark the source parameter `hold` and return `&`
