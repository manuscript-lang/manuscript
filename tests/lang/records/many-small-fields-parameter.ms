// conform: tags=records,tier-core
// conform: phase=run
// A record of nine Bool fields is nine leaves but nine bytes: it travels as registers, so a Release build must not
// hold it in a cell the caller never made.
type Flags {
	a Bool
	b Bool
	c Bool
	d Bool
	e Bool
	f Bool
	g Bool
	h Bool
	i Bool
}

fn weigh(flags Flags) Int {
	var total = 0
	if flags.a { total += 1 }
	if flags.e { total += 100 }
	if flags.i { total += 10 }
	return total
}

fn main() Void {
	flags := Flags(a: true, b: false, c: true, d: false, e: true, f: false, g: true, h: false, i: true)
	print(f"{weigh(flags)}")
}
