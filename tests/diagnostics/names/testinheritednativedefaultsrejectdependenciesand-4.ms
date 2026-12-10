// conform: tags=diagnostics,formatter,tier-core
// conform: phase=check,parse
// conform: origin=pkg/checker/native_defaults_test.go:54 TestInheritedNativeDefaultsRejectDependenciesAndEffects
fn f(value &Bytes = "".to_bytes()) Bytes { ... }
// expect-error: MS2001 4:13 unknown type Bytes; add: import Bytes from "@std/bytes.ms"
// expect-fix: 1:1-1:1 "import Bytes from \"@std/bytes.ms\"\n"
// expect-error: MS2001 4:36 unknown type Bytes; add: import Bytes from "@std/bytes.ms"
// expect-fix: 1:1-1:1 "import Bytes from \"@std/bytes.ms\"\n"
