// conform: tags=strings,tier-core
// conform: phase=test
// The methods the bundled core module declares on String (capitalize, title,
// contains_any) are available without an import.
import expect_equal, expect_true from "@std/test/test.ms"

test "core String methods need no import" {
	expect_equal("hello world".capitalize(), "Hello world")?
	expect_equal("hello world".title(), "Hello World")?
	expect_true("abc".contains_any("xcz"))?
}
