// conform: tags=diagnostics,formatter,maps,tier-core
// conform: phase=check,parse
// conform: origin=pkg/compiler/recursive_types_test.go:15 TestRecursiveTypesPreserveInitializationAndHashing
fn f(values &Map[Node, Int]) Void => return
// expect-error: MS2001 4:18 unknown type Node; run 'ms search Node' to look up standard or project types
