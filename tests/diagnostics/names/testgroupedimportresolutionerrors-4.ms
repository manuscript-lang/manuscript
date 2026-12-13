// conform: tags=diagnostics,formatter,modules,stdlib-collections,tier-stdlib
// conform: phase=check,parse
// conform: origin=pkg/build/compiler_test.go:593 TestGroupedImportResolutionErrors
import missing from "@std/collections/collections.ms"
// expect-error: MS2002 4:8-4:15 module does not export missing; run 'ms search missing' to find it
