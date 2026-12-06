// conform: tags=types,diagnostics,tier-core
// conform: phase=check
// An extern type with fields is a C struct, so every field is a value C can hold.
extern type Entry {
	size Int
	label String
}

export fn main() Int {
	return Entry(size: 1, label: "a").size
}
// expect-error: MS3000 6:5 field label of C struct Entry has type String, which C cannot hold; a C struct's fields are sized numbers, Int, Float, Bool, Ptr and other C structs (extern types with fields)
