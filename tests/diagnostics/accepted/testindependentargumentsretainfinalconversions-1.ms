// conform: tags=control-flow,diagnostics,formatter,generics,interfaces,optional,records,strings,tier-core
// conform: phase=check,parse
// conform: origin=pkg/checker/argument_reuse_test.go:12 TestIndependentArgumentsRetainFinalConversions
fn identity[T](hold value &T) &T => value

fn consume[T](value &T, cause &Error, optional &T?) Void => return

fn first() Void => consume(
	value: 1, cause: identity(Error("two")), optional: identity(3)
)
// expect-exit: 0
