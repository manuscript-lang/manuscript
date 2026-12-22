// conform: tags=interfaces,generics,tier-core
// conform: phase=run
interface Show {
	fn show() Int
}

type Box[T] {
	val T
}

fn Box[Int].show() Int {
	return self.val
}

fn unwrap_box(x Show) Int {
	return match x {
		Box[Int](b) => b.val
		_ => 0
	}
}

interface Get {
	fn get() List[Int]
	fn nick() String?
	fn checked() String!
}

type Holder {
	xs List[Int]
	name String
	alias String?
}

fn hold Holder.get() &List[Int] {
	return self.xs
}

fn hold Holder.nick() &String? {
	return self.alias
}

fn hold Holder.checked() &String! {
	return ok(self.name)
}

fn read_ref(g &Get) Void {
	a := g.get()
	b := g.nick()
	c := g.checked()
	print(f"{a.length()}-{b or "none"}-{c.get_or("err")}")
}

fn read_owned(g Get) Void {
	a := g.get()
	b := g.nick()
	c := g.checked()
	print(f"{a.length()}-{b or "none"}-{c.get_or("err")}")
}

export fn main() Void {
	print(f"{unwrap_box(Box[Int](val: 7))}")

	h := Holder(xs: [1, 2, 3], name: "ok", alias: "hi")
	read_ref(h)
	read_owned(h)
}
