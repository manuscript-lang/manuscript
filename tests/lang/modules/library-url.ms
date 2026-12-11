// conform: tags=formatter,modules,stdlib-testing,stdlib-url,testing,tier-stdlib,try-result
// conform: phase=test,parse
// conform: origin=tests/e2e/testdata/accept/library-url.ms
import (
	decode_component, encode_component, parse_url from "@std/net/url.ms",
	expect_equal from "@std/test/test.ms",
)

fn verify_url() Void! {
	url := parse_url(text: "https://EXAMPLE.COM/a%2Fb?q=x#frag")?
	expect_equal(url.format()?, "https://example.com/a%2Fb?q=x#frag")?

	next := url.resolve(reference: "../next")?
	expect_equal(next.format()?, "https://example.com/next")?
	expect_equal(encode_component(text: "a+b/@"), "a%2Bb%2F%40")?
	expect_equal(decode_component(text: "%C3%A9")?, "é")?
}

test "URLs preserve escaped path structure" {
	verify_url()?
}
// expect-exit: 0
// expect-tests: passed=1 failed=0
