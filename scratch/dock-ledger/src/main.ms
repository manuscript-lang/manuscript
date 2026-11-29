import (
	buffered from "@std/net/http.ms",
	serve from "@std/net/net.ms",
	arguments from "@std/os/env.ms",
	read_file from "@std/os/fs.ms",

	handle, quote_text from "./http.ms",
	due_by_boat, load_ledger from "./ledger.ms",
	format_money from "./money.ms",
)

fn usage() Error {
	return Error(
		"usage: slip quote <line> | total <file> | serve [address]",
		kind: "EINVAL",
	)
}

// ms: allow_effect std.net.listen
// ms: allow_effect std.console.write
fn run_serve(args List[String]) Void! {
	address := if args.length() >= 2 { args[1].clone() } else { "127.0.0.1:8080" }
	server := serve(address, buffered(handle))?
	print(f"listening on http://{server.address()}/")
	return server.wait()
}

// ms: allow_effect std.console.write
fn run_quote(args List[String]) Void! {
	if args.length() < 2 {
		return error(usage())
	}

	print(quote_text(args[1])?)
	return ok()
}

// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write
// ms: allow_effect std.console.write
fn run_total(args List[String]) Void! {
	if args.length() < 2 {
		return error(usage())
	}

	path := args[1].clone()
	bytes := read_file(path).wait()?
	document := bytes.decode_utf8()
	if document == null {
		return error(Error(f"{path} is not utf-8", kind: "EBADMSG"))
	}

	ledger := load_ledger(path, document)?
	print(format_money(ledger.due()?))
	for line in due_by_boat(ledger)? {
		print(line)
	}
	return ledger.snapshot()
}

fn main() Void! {
	args := arguments()
	if args.is_empty() or args[0] == "serve" {
		return run_serve(args)
	}
	if args[0] == "quote" {
		return run_quote(args)
	}
	if args[0] == "total" {
		return run_total(args)
	}

	print(usage().message)
	return error(usage())
}
