// conform: tags=testing,tier-core
// conform: phase=check
fn first(o Int?) Int {
	match o {
		Optional.some(n) => return n
		Optional.null => return 0
	}
}
// expect-error: MS3000 5:9 a nullable has no qualified cases; match its value with a bare name and its absence with null
// expect-error: MS3000 6:9 a nullable has no qualified cases; match its value with a bare name and its absence with null
