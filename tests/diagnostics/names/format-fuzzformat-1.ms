// conform: tags=diagnostics,formatter,tier-core
// conform: phase=check,parse
// conform: origin=pkg/tooling/format/format_layout_test.go:607 FuzzFormat
fn f() Bool {
	return active or allowed and remaining > 0
}
// expect-error: MS2001 5:12 unknown binding active
// expect-error: MS2001 5:22 unknown binding allowed
// expect-error: MS2001 5:34 unknown binding remaining
