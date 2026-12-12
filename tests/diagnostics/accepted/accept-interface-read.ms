// conform: tags=diagnostics
// conform: phase=check
interface Read {
	fn read(limit Int?) Int
}
// expect-exit: 0
