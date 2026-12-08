// conform: tags=numbers,types,tier-core
// conform: phase=run
// conform: origin=UInt alias, ranges over any integer type, literals adopting the other bound
import stdout from "@std/io/io.ms"

fn sum_to(n UInt) UInt {
	var total UInt = 0
	for i in 0..n { total += i }
	return total
}

fn main() Void {
	var count UInt64 = 4
	var small UInt8 = 3
	var signed Int8 = 2
	var seen = List[UInt8]()
	for b in 0..small { seen.append(b) }

	var back = List[Int8]()
	for s in -2..signed { back.append(
		s
	) }
	void stdout().write(
		f"{sum_to(count)} {sum_to(0)} {seen} {back} {(0..count).length()}\n"
	)
}
