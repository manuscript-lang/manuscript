// conform: tags=types,diagnostics,tier-core
// conform: phase=check
// A C struct holds values by copy or behind a Ptr, never a Manuscript borrow.
extern type Borrowed {
	value &Int32
}

export fn main() Int {
	return 0
}
// expect-error: MS3000 5:5 field value of C struct Borrowed borrows its value, which C cannot hold; store the value by copy or through a Ptr
