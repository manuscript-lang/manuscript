// conform: tags=types,lists
// conform: phase=check
// conform: origin=design/proposals/stored-borrows-are-pointers.md
// `List[&T]` and `List[T]` are two types. Nothing converts one to the other silently;
// `clone()` makes the owned list.
type Big {
	name String
}

fn owned(bigs &List[Big]) Void {
	print(bigs.length())
}

fn borrowed(bigs &List[&Big]) Void {
	print(bigs.length())
}

fn main() Void {
	bigs := [Big("a"), Big("b")]
	var refs List[&Big] = []
	for big in bigs {
		refs.append(big)
	}
	owned(refs)
	borrowed(bigs)

	copies List[Big] := refs
	owned(refs.clone())
	print(copies.length())
}
// expect-error: MS3001 24:11 expected List[Big], found List[&Big] (in argument 'bigs' of owned)
// expect-error: MS3001 25:14 expected List[&Big], found List[Big] (in argument 'bigs' of borrowed)
// expect-error: MS3001 27:25 expected List[Big], found List[&Big] (in the initializer of 'copies')
