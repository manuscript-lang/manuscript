// conform: tags=diagnostics,faults,formatter,optional,tier-core
// conform: phase=check,parse
// conform: origin=pkg/compiler/optional_test.go:14 TestNullableArgumentsCompose
import panic from "@std/core.ms"

fn number(value Int?) Int => return value or panic("called get() on null")

fn call() Int => return
// expect-error: MS3000 8:18 bare return requires Void or Void!; this function returns Int, so write 'return <value>'
