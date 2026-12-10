// conform: tags=diagnostics,formatter,modules,stdlib-crypto,tier-stdlib
// conform: phase=check,parse
// conform: origin=pkg/compiler/codec_selectors_test.go:32 TestTypedCodecSelectorsRejectInvalidCasesAndTypes
import HashAlgorithm from "@std/crypto/crypto.ms"

fn choose(algorithm &HashAlgorithm) Void {
	return
}

fn wrong() Void {
	choose("sha256")
}
// expect-error: MS3001 11:12 expected HashAlgorithm, found String (in argument 'algorithm' of choose)
