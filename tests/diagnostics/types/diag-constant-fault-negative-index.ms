// conform: tags=diagnostics,numbers,faults,tier-core
// conform: phase=check
export fn main() Int {
	return [1, 2][-1]
}
// expect-error: MS3070 4:12 index -1 is outside this list literal of 2 element(s) and always faults
