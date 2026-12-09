// conform: tags=diagnostics,formatter,modules,stdlib-errors,strings,tier-stdlib,try-result
// conform: phase=check,parse
// conform: origin=documentation/core-language/errors/propagation.md:24

fn prepare() Void! => ok()

fn ready_label() String! {
	prepare()?
	return ok("ready")
}
// expect-exit: 0
