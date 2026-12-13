// conform: tags=diagnostics,formatter,tier-core
// conform: phase=check,parse
// conform: origin=pkg/checker/interface_hints_test.go:26 TestInterfaceAndReceiverHints
fn error_value() Error => Error.message("bad input")
// expect-error: MS2001 4:33 Error has no member message
