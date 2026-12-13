import Bytes, BytesBuilder from "@std/bytes.ms"

fn read_text(s &String) UInt => s.length()

fn consume_text(s String) UInt => s.length()

fn read_bytes(b &Bytes) UInt => b.length()

fn consume_bytes(b Bytes) UInt => b.length()

fn build_lists(xs &List[Int]) UInt {
	var unreserved = List[Int]()

	for x in xs {
		y := x * 2
		unreserved.append(y)
	}

	var reserved = List[Int](reserve: xs.length())

	for x in xs {
		y := x * 2
		reserved.append(y)
	}

	var filtered = List[Int]()

	for x in xs {
		if x <= 0 { continue }

		filtered.append(x)
	}

	var seen = Set[Int]()
	for x in xs {
		seen.add(x)
	}

	var buf = BytesBuilder()
	for i in 0..16 {
		buf.append(i.to_uint8() or 0)
	}
	return (
		unreserved.length() + reserved.length() + filtered.length() + seen.length()
		+ buf.build().length()
	)
}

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
	if counts.contains(s) {
		print(counts[s])
	}
	print(s.chars().length())
	var pieces = List[String]()
	pieces.append("a")
	pieces.append("b")
	print(pieces.join(""))
	var csv = List[String]()
	csv.append("a")
	csv.append("b")
	print(csv.join(","))
	print(build_lists(nums))
	print(xs.length())
	print(counts.length())
}
