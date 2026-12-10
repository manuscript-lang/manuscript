// conform: tags=closures,diagnostics,formatter,generics,optional,strings,tier-core
// conform: phase=check,parse
// conform: origin=pkg/tooling/lsp/contextual_generics_test.go:10 TestExpectedGenericResultEditorInformation
fn absent[T]() T? => null

fn transform[T, U](move callback fn(&T) U) fn(&T) U => callback

fn answer() Void {
	empty Int? := absent()
	void empty

	callback fn(Int) String := transform(item => item.to_string())
	void callback
}
// expect-exit: 0
