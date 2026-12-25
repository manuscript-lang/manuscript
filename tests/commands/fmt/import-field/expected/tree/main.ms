type Config {
	import String
	port Int
}

fn load(c Config) String {
	return c.import
}
