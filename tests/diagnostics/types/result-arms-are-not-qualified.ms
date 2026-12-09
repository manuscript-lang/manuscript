// conform: tags=diagnostics,match,try-result,tier-core
// conform: phase=check
fn half(n Int) Int! => ok(n / 2)

fn main() Void {
	match half(4) {
		Result.ok(v) => print(v)
		Result[Int].error(e) => print(e.message)
	}
}
// expect-error: MS3000 7:9 a result has no qualified cases; match it with bare ok(value) and error(cause) arms
// expect-error: MS3000 8:9 a result has no qualified cases; match it with bare ok(value) and error(cause) arms
