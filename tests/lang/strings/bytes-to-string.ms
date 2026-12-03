// conform: tags=strings,bytes,tier-core
// conform: phase=run
import (
	Bytes from "@std/bytes.ms",
	panic from "@std/core.ms",
)

fn main() Void {
	b := Bytes([1, 255])
	if f"{b}" != "Bytes(1, 255)" { panic(f"bytes {b}") }
	if f"{[b.clone()]}" != "[Bytes(1, 255)]" { panic("bytes in a list") }
	if f"{Bytes([])}" != "Bytes()" { panic("empty bytes") }
}
