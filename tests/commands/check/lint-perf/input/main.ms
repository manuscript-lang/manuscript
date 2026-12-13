import Bytes from "@std/bytes.ms"

fn read_text(s &String) UInt => s.length()

fn consume_text(s String) UInt => s.length()

fn read_bytes(b &Bytes) UInt => b.length()

fn consume_bytes(b Bytes) UInt => b.length()

fn main() Void {
	s := "hello"
	var xs = ["a", "b"]
	xs.extend(xs.clone())
	print(read_text(s.clone()))
	print(consume_text(s.clone()))
	print(read_bytes(s.to_bytes()))
	print(consume_bytes(s.to_bytes()))
	print(s.to_bytes().length())
	print(xs.length())
}
