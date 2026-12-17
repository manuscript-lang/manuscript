// conform: tags=stdlib-testing,strings,testing,tier-stdlib,try-result
// conform: phase=test
import (
	load_dotenv from "@std/data/dotenv.ms",
	env_vars, set_env, unset_env from "@std/os/env.ms",
	temporary, write_file from "@std/os/fs.ms",
	path from "@std/os/path.ms",
	expect_equal, expect_false from "@std/test/test.ms",
)

test "load_dotenv keeps existing values and takes the last duplicate" {
	dir := temporary("ms-env-")?
	path := path(dir.path()).join(["a.env"]).text
	write_file(path, "MS_LOAD_A=1\nMS_LOAD_B='two'\nMS_LOAD_D=1\nMS_LOAD_D='2'\n").wait()?
	set_env("MS_LOAD_A", "kept")?
	unset_env("MS_LOAD_B")?
	unset_env("MS_LOAD_D")?
	load_dotenv(path)?

	env := env_vars()?
	expect_equal(env.get_or("MS_LOAD_A", ""), "kept")?
	expect_equal(env.get_or("MS_LOAD_B", ""), "two")?
	expect_equal(env.get_or("MS_LOAD_D", ""), "2")?
}

test "load_dotenv errors change nothing" {
	dir := temporary("ms-env-")?
	path := path(dir.path()).join(["b.env"]).text
	write_file(path, "MS_LOAD_C=1\nexport  =bad\n").wait()?
	unset_env("MS_LOAD_C")?
	expect_equal(load_dotenv(path).err().kind.clone() or "", "EBADMSG")?
	expect_false((env_vars()?).contains("MS_LOAD_C"))?
	expect_equal(load_dotenv(path, 3).err().kind.clone() or "", "EOVERFLOW")?
	expect_equal(load_dotenv(dir.path()).err().kind.clone() or "", "EINVAL")?
}
// expect-exit: 0
// expect-tests: passed=2 failed=0
