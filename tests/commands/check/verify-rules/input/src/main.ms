import given, require, prove from "@std/test/verify.ms"

type Account {
	balance Int
}

fn Account.invariant() Bool {
	return self.balance >= 0
}

fn bad_fn(var a &Account) Void {
	a.balance = -5
	prove(a.balance >= 0)
}

fn mid_require(x Int) Int {
	y := x + 1
	require(x >= 0)
	return y
}

verify "non symbolic" {
	f := given[fn() Void]()
	void f
}

fn main() Void {
	a := Account(balance: 10)
	void a
}
