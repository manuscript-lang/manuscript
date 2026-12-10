// conform: tags=diagnostics,maps,optional,strings,tier-core,try-result
// conform: phase=check
// conform: origin=pkg/tooling/format/format_layout_test.go:380 TestFormatExpressionLayouts
fn work(first Int, second &String) (Map[String, String]?)! {
	return error(cause)
}
// expect-error: MS2001 5:18 unknown binding cause; declare it with 'cause := ...' before use, define 'fn cause(...) T { ... }', or import it from a module
