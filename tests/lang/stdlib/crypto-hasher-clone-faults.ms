// conform: tags=stdlib-crypto,faults,tier-stdlib
// conform: phase=run
import HashAlgorithm, Hasher from "@std/crypto/crypto.ms"

fn consume(move h Hasher) UInt {
	var copy = h
	copy.update("b".to_bytes())
	return copy.finish().length()
}

fn main() Void {
	var h = HashAlgorithm.Sha256.hasher()
	h.update("a".to_bytes())

	n := consume(h.clone())
	if n == h.finish().length() { return }
}
// expect-exit: 134
// expect-stderr: copy of a value that has one owner
// expect-stderr:   at crypto-hasher-clone-faults.ms:15 in main
