import Bytes from "@std/bytes.ms"

fn read_text(s &String) UInt => s.length()

fn consume_text(s String) UInt => s.length()

fn read_bytes(b &Bytes) UInt => b.length()

fn consume_bytes(b Bytes) UInt => b.length()

fn main() Void {
	s := "hello"
	n := 42
	var xs = ["a", "b"]
	xs.extend(xs.clone())
	print(read_text(s.clone()))
	print(consume_text(s.clone()))
	print(s.clone().length())
	print(n.clone())
	print(read_bytes(s.to_bytes()))
	print(consume_bytes(s.to_bytes()))
	print(s.to_bytes().length())
	nums := [3, 1, 2]
	print(nums.filter(x => x > 1).length())
	print(nums.filter(x => x > 1).is_empty())
	print(nums.filter(x => x > 1).first() or 0)
	print(nums.sorted().first() or 0)
	print(nums.sorted().last() or 0)
	var counts = Map[String, Int]()
	counts[s.clone()] = counts.get_or(s, 0) + 1
	counts.add(s.clone(), counts.get_or(s, 0) + 1)
	print(xs.length())
	print(counts.length())
}
