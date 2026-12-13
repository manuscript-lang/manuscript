// conform: tags=diagnostics,formatter,lists,tier-core
// conform: phase=check,parse
// conform: origin=pkg/checker/interface_hints_test.go:20 TestInterfaceAndReceiverHints
fn shapes() List[Shape] => [Sq(2)]
// expect-error: MS2001 4:18 unknown type Shape; did you mean 'Shared'?
// expect-fix: 4:18-4:23 "Shared"
// expect-error: MS2001 4:29 unknown binding Sq
