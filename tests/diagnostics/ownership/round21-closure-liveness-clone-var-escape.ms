// conform: tags=ownership,tier-core
// conform: phase=check

// Bug 4: borrow-freeze must track call-returned borrows captured in closures.
fn borrow_captured_in_closure() Void {
	var owner = "abcdefghijklmnopqrstuvwxyz-1234567890"
	v := owner.trim()
	owner = "zzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzz"

	f := () => print(v)
	f()
}

// Bug 5: user-defined `fn hold T.clone() &U` must not bypass borrow origin/freeze
// checks.
type Vault {
	s String
}

fn hold Vault.clone() &String {
	return self.s
}

fn leak_via_custom_clone() &String {
	v := Vault(s: "abcdefghijklmnopqrstuvwxyz-1234567890")
	return v.clone()
}

fn mutate_while_custom_clone_live() Void {
	var v = Vault(s: "abcdefghijklmnopqrstuvwxyz-1234567890")
	r := v.clone()
	v = Vault(s: "zzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzz")
	print(r)
}

// Bug 6: escaping closures cannot mutate captured non-resource var bindings.
fn escaping_mutates_str() fn() String {
	var s = "initial-long-heap-string-1234567890"

	return () => {
		s += "!"
		return s.clone()
	}
}

fn escaping_mutates_list() fn() UInt {
	var xs = ["initial"]

	return () => {
		xs.append("x")
		return xs.length()
	}
}
