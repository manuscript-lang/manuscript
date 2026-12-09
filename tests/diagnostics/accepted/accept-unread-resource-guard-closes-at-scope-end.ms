// conform: tags=diagnostics
// conform: phase=check
type Guard {
	open Bool
}

fn move Guard.close() Void! {
	return ok()
}

fn work() Int {
	guard := Guard(open: true)
	return 1
}
// expect-exit: 0
