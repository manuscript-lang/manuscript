// conform: tags=stdlib,stdlib-json,stdlib-cli,stdlib-text,stdlib-net,tier-stdlib
// conform: phase=test
// Regression tests for Batch 17B:
// 1. Typed JSON parse[T] decodes IpAddress and Cidr (including embedded/optional layouts) from strings
//    and rejects write-only SH_FLAG_JSON_FORM / opaque SH_FLAG_NAME_ONLY shapes with EBADMSG.
// 2. CLI negated boolean flags reject `--no-flag=value` with EINVAL.
// 3. Template parser counts newlines before `-}}` trim on unterminated actions and validates full loop names.
// 4. mail.parse_address rejects unterminated and malformed quoted display names.
import (
	Command, Flag, FlagKind, Parsed from "@std/cli/command.ms",
	JsonValue, parse, stringify from "@std/data/json.ms",
	Cidr, IpAddress, parse_cidr, parse_ip from "@std/net/ip.ms",
	parse_address from "@std/net/mail.ms",
	Url, parse_url from "@std/net/url.ms",
	expect_equal, expect_error, expect_true from "@std/test/test.ms",
	compile, to_data from "@std/text/template.ms",
	CalendarDate, Duration, Timestamp, seconds from "@std/time.ms",
)

type NetRule {
	tag UInt8
	addr IpAddress
	net Cidr
	opt_addr IpAddress? = null
	opt_net Cidr? = null
}

enum NetTarget {
	Host(ip IpAddress)
	Subnet(cidr Cidr)
}

type CustomJson {
	x Int
}

fn CustomJson.to_json() JsonValue {
	return JsonValue.StringValue(f"custom:{self.x}")
}

test "json parse supports IpAddress and Cidr including embedded layouts" {
	ip := parse[IpAddress]("\"127.0.0.1\"")?
	expect_equal(ip.to_string(), "127.0.0.1")?
	expect_equal(stringify(ip)?, "\"127.0.0.1\"")?

	mapped := parse[IpAddress]("\"::ffff:10.0.0.5\"")?
	expect_equal(mapped.to_string(), "10.0.0.5")?

	cidr := parse[Cidr]("\"10.1.2.3/8\"")?
	expect_equal(cidr.to_string(), "10.0.0.0/8")?
	expect_true(cidr.contains(mapped))?

	rule := parse[NetRule](
		"{\"tag\":7,\"addr\":\"2001:db8::1\",\"net\":\"2001:db8::9/64\",\"opt_addr\":\"192.168.1.2\",\"opt_net\":\"192.168.1.9/24\"}"
	)?
	expect_equal(rule.tag, 7)?
	expect_equal(rule.addr.to_string(), "2001:db8::1")?
	expect_equal(rule.net.to_string(), "2001:db8::/64")?

	oa := rule.opt_addr
	on := rule.opt_net
	expect_true(oa != null and on != null)?

	if oa != null and on != null {
		expect_equal(oa.to_string(), "192.168.1.2")?
		expect_equal(on.to_string(), "192.168.1.0/24")?
		expect_true(on.contains(oa))?
	}

	expect_true(rule.net.contains(rule.addr))?

	target := parse[NetTarget]("{\"Subnet\":{\"cidr\":\"10.9.8.7/16\"}}")?

	match target {
		Subnet(c) => expect_equal(c.to_string(), "10.9.0.0/16")?
		Host(_) => expect_true(false)?
	}
}

test "json parse rejects forged opaque Cidr/IpAddress and write-only JSON_FORM types" {
	forged_cidr := expect_error(
		parse[Cidr]("{\"v6\":true,\"prefix\":200,\"hi\":0,\"lo\":0}")
	)?
	expect_equal(forged_cidr.kind, "EBADMSG")?

	forged_ip := expect_error(parse[IpAddress]("{\"v6\":false,\"hi\":0,\"lo\":0}"))?
	expect_equal(forged_ip.kind, "EBADMSG")?

	bad_ip := expect_error(parse[IpAddress]("\"not-an-ip\""))?
	expect_equal(bad_ip.kind, "EBADMSG")?

	bad_cidr := expect_error(parse[Cidr]("\"10.0.0.0/99\""))?
	expect_equal(bad_cidr.kind, "EBADMSG")?

	ts := Timestamp(seconds: 1700000000, nanos: 0)
	expect_equal((expect_error(parse[Timestamp](stringify(ts)?))?).kind, "EBADMSG")?
	expect_equal(
		(expect_error(parse[Timestamp]("{\"seconds\":1700000000,\"nanos\":0}"))?).kind,
		"EBADMSG"
	)?

	dur := seconds(5)
	expect_equal((expect_error(parse[Duration](stringify(dur)?))?).kind, "EBADMSG")?
	expect_equal(
		(expect_error(parse[Duration]("{\"nanoseconds\":5000000000}"))?).kind, "EBADMSG"
	)?

	cd := CalendarDate(year: 2026, month: 1, day: 2)
	expect_equal((expect_error(parse[CalendarDate](stringify(cd)?))?).kind, "EBADMSG")?
	expect_equal(
		(
			expect_error(
				parse[CalendarDate](
					"{\"year\":2026,\"month\":1,\"day\":2}"
				)
			)?
		).kind,
		"EBADMSG",
	)?

	u := parse_url("https://example.com/a")?
	expect_equal((expect_error(parse[Url](stringify(u)?))?).kind, "EBADMSG")?
	expect_equal((expect_error(parse[CustomJson]("{\"x\":1}"))?).kind, "EBADMSG")?
	expect_equal((expect_error(parse[CustomJson]("\"custom:1\""))?).kind, "EBADMSG")?
	expect_equal(parse_ip("127.0.0.1")?.to_string(), "127.0.0.1")?
	expect_equal(parse_cidr("10.0.0.0/8")?.to_string(), "10.0.0.0/8")?
}

test "cli negated boolean flags reject =value" {
	cmd := Command(name: "tool", flags: [Flag(name: "verbose", kind: FlagKind.Bool)])
	expect_equal((expect_error(cmd.parse(["--no-verbose=true"]))?).kind, "EINVAL")?
	expect_equal((expect_error(cmd.parse(["--no-verbose=false"]))?).kind, "EINVAL")?
	expect_equal((expect_error(cmd.parse(["--no-verbose=bogus"]))?).kind, "EINVAL")?

	parsed := cmd.parse(["--no-verbose"])?

	match parsed {
		Run(m) => expect_equal(m.bool("verbose"), false)?
		Help(_) => expect_true(false)?
	}
}

test "template unterminated action after trim reports real line and rejects bad loop vars" {
	unterm := expect_error(compile("{{- \"hi\" -}}\n\n{{ oops"))?
	expect_true(unterm.message.contains("line 3"))?

	bad_loop1 := expect_error(compile("{{ for x+1 in items }}{{ end }}"))?
	expect_equal(bad_loop1.kind, "EBADMSG")?

	bad_loop2 := expect_error(compile("{{ for a-b in items }}{{ end }}"))?
	expect_equal(bad_loop2.kind, "EBADMSG")?

	ok_tpl := compile("{{ for item_1 in items }}{{ item_1 }}{{ end }}")?
	data := to_data({"items": ["a", "b"]})?
	expect_equal(ok_tpl.render(data)?, "ab")?
}

test "mail parse_address rejects malformed quoted display names" {
	expect_equal(
		(expect_error(parse_address("\"Ada\\\" <ada@example.com>"))?).kind, "EBADMSG"
	)?
	expect_equal(
		(expect_error(parse_address("\"Ada\" \"Lovelace\" <ada@example.com>"))?).kind,
		"EBADMSG"
	)?
	expect_equal(
		(expect_error(parse_address("Ada \"Bob\" <ada@example.com>"))?).kind, "EBADMSG"
	)?
	expect_equal((expect_error(parse_address("\"Ada\\"))?).kind, "EBADMSG")?

	valid := parse_address("\"Ada \\\"The\\\" Lovelace\" <ada@example.com>")?
	expect_equal(valid.name, "Ada \"The\" Lovelace")?
	expect_equal(valid.address, "ada@example.com")?
}
