// conform: tags=diagnostics,formatter,tier-core
// conform: phase=check,parse
// conform: origin=pkg/checker/interface_hints_test.go:21 TestInterfaceAndReceiverHints
fn area(shape &Shape) Int => shape.area()

fn run() Int => area(Sq(2))
// expect-error: MS2001 4:16 unknown type Shape; did you mean 'Shared'?
// expect-fix: 4:16-4:21 "Shared"
// expect-error: MS2001 6:22 unknown binding Sq
