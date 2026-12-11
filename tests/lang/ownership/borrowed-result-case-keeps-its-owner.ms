// conform: tags=ownership,tier-core
// conform: phase=run
// `ok(self.data)` in a `var hold` method that returns `&Bytes!` builds the result around a part
// of the receiver. It once moved the field out, so the second call read an empty value.
import Bytes from "@std/bytes.ms"

type Holder {
	data Bytes
	has Bool
}

fn var hold Holder.get() &Bytes! {
	if not self.has {
		self.data = "hello".to_bytes()
		self.has = true
	}

	return ok(self.data)
}

fn main() Void! {
	var holder = Holder(data: Bytes(), has: false)
	print(holder.get()?.length())
	print(holder.get()?.length())
}
// expect-exit: 0
// expect-stdout: 5
// expect-stdout: 5
