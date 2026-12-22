// conform: tags=stdlib,tier-stdlib
// conform: phase=run
import (
	panic from "@std/core.ms",
	CsvOptions, each_cell from "@std/data/csv.ms",
	hex_decode from "@std/data/encoding.ms",
	hex_decoded from "@std/data/encoding_stream.ms",
	parse as json_parse from "@std/data/json.ms",
	parse as toml_parse from "@std/data/toml.ms",
	YamlOptions, parse as yaml_parse from "@std/data/yaml.ms",
	decode_image from "@std/image/image.ms",
	collect, from_list from "@std/io/streams.ms",
	DnsOptions, lookup from "@std/net/net.ms",
	compile as regex_compile from "@std/regex.ms",
)

fn check(cond Bool, label String) Void {
	if not cond { panic(label) }
}

fn test_yaml_flow_key_props() Void {
	r1 := yaml_parse("{!str a: 1}")
	check(r1.is_ok(), "yaml tagged key")

	r2 := yaml_parse("{&a k: 1}")
	check(r2.is_ok(), "yaml anchored key")

	// Tagged flow keys must not decrement the value counter to bypass max_values.
	r3 := yaml_parse(
		"{!a !b !c !d !e k1: 1, k2: 2, k3: 3}", options: YamlOptions(max_values: 3)
	)
	check(r3.is_error(), "yaml max_values enforced")
}

fn test_regex_posix_bypass() Void {
	r1 := regex_compile("[[:]\\1")
	check(r1.is_error(), "regex backref after unclosed posix")

	r2 := regex_compile("[[:](?=a)")
	check(r2.is_error(), "regex lookahead after unclosed posix")
}

fn test_hex_decoded_utf8() Void {
	s1 := hex_decoded(from_list(["61€"]))
	r1 := collect(s1)
	check(r1.is_error(), "hex_decoded rejects trailing 3-byte utf8")

	s2 := hex_decoded(from_list(["€"]))
	r2 := collect(s2)
	check(r2.is_error(), "hex_decoded rejects 3-byte utf8 only")
}

fn test_toml_date_comment() Void {
	r := toml_parse("d = 2024-01-01 #a:b\n")
	check(r.is_ok(), "toml date with colon in trailing comment")
}

fn test_csv_each_cell_budget() Void {
	var seen_rows UInt = 0
	r1 := each_cell(
		"a,b\nc,d\n", (row, col, cell) => { seen_rows += 1 }, CsvOptions(max_rows: 1)
	)
	check(r1.is_error(), "csv max_rows fails")
	check(seen_rows == 2, "csv max_rows delivered zero over-budget cells")

	var seen_cells UInt = 0
	r2 := each_cell(
		"a,b,c,d\n", (row, col, cell) => { seen_cells += 1 }, CsvOptions(max_cells: 2)
	)
	check(r2.is_error(), "csv max_cells fails")
	check(seen_cells == 2, "csv max_cells delivered zero over-budget cells")
}

fn test_json_unsigned_neg_zero() Void {
	check(json_parse[UInt8]("-0").is_error(), "json UInt8 -0")
	check(json_parse[UInt16]("-0").is_error(), "json UInt16 -0")
	check(json_parse[UInt32]("-0").is_error(), "json UInt32 -0")
	check(json_parse[UInt64]("-0").is_error(), "json UInt64 -0")
}

fn test_dns_max_records_zero() Void {
	r := lookup("127.0.0.1", DnsOptions(max_records: 0))
	check(r.is_ok(), "dns lookup max_records 0 succeeds")
	if r.is_ok() { check(r.get().is_empty(), "dns lookup max_records 0 empty") }
}

fn test_jpeg_non_divisible_sampling() Void {
	// 24x1 baseline JPEG with 3x1 Y and 2x1 Cb/Cr sampling factors (non-divisible 3:2).
	dqt := "ffdb004300" + "01".repeat(64)
	sof := "ffc00011080001001803013100022100032100"
	dht_dc := "ffc400140001" + "00".repeat(16)
	dht_ac := "ffc400141001" + "00".repeat(16)
	sos := "ffda000c03010002000300003f000000ffd9"
	raw := hex_decode("ffd8" + dqt + sof + dht_dc + dht_ac + sos)
	check(raw.is_ok(), "jpeg hex_decode")

	if raw.is_ok() {
		img := decode_image(raw.get())
		check(img.is_ok(), "jpeg 3:2 sampling decodes without OOB")
		if img.is_ok() {
			check(
				img.get().width == 24 and img.get().height == 1, "jpeg 3:2 dimensions"
			)
		}
	}
}

fn main() Void {
	test_yaml_flow_key_props()
	test_regex_posix_bypass()
	test_hex_decoded_utf8()
	test_toml_date_comment()
	test_csv_each_cell_budget()
	test_json_unsigned_neg_zero()
	test_dns_max_records_zero()
	test_jpeg_non_divisible_sampling()
	print("ok")
}
