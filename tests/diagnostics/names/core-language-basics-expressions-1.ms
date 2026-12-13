// conform: tags=diagnostics,formatter,strings,tier-core,try-result
// conform: phase=check,parse
// conform: origin=documentation/core-language/basics/expressions.md:73
fn load(path &String) Config! {
	config := (validate(normalize(parse(read(path)?)?))?)
	return ok(config)
}
// expect-error: MS2001 4:23 unknown type Config
// expect-error: MS2001 5:16 unknown binding validate
