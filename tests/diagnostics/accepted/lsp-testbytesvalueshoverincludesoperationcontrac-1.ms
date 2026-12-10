// conform: tags=closures,diagnostics,formatter,lists,modules,stdlib-bytes,tier-stdlib
// conform: phase=check,parse
// conform: origin=pkg/tooling/lsp/features_test.go:242 TestBytesValuesHoverIncludesOperationContract
import Bytes from "@std/bytes.ms"

fn extract(data &Bytes) List[UInt8] {
	bound fn() List[UInt8] := data.values
	void bound
	return data.values()
}
// expect-exit: 0
