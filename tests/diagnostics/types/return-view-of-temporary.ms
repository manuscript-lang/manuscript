// conform: tags=testing,tier-core
// conform: phase=check
// `slice` answers a new String, so `trim` of it borrows a temporary that is gone when the
// function returns; returning that view would hand the caller freed memory. Copy it
// with
// `.clone()`.
fn header(source &String) String {
	for line in source.lines() {
		if line.starts_with("// removed") {
			return line.slice(3, line.length()).trim()
		}
	}
	return ""
}

export fn main() UInt {
	return header("// removed: a long long long long value here").length()
}
// expect-error: MS3000 10:49 `line.slice(..).trim(..)` borrows a temporary value that is gone when this function returns; return the owner itself or build the result directly, or declare the result `&` with a `hold` parameter so the caller keeps the owner
