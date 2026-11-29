import (
	Bytes from "@std/bytes.ms",
	fetch from "@std/net/fetch.ms",
	HttpHeaders,
	HttpMethod,
	HttpRequest,
	HttpResponse,
	buffered,
	headers,
	text from "@std/net/http.ms",
	serve from "@std/net/net.ms",
	expect_equal from "@std/test/test.ms",

	format_money from "./money.ms",
	parse_ledger, parse_line from "./parse.ms",
	quote, quote_batch from "./price.ms",
)

// Stateless routes. The process ledger lives in the CLI; the server only quotes
// what the request itself carries, so a handler never shares mutable state.
//
//   GET  /health
//   GET  /quote?line=boat,slip,nights,rate
//   POST /ledger   body is a ledger document; the response is the amount due

fn query_value(query, name String) String? {
	for part in query.split("&") {
		cut := part.split_once("=")
		if cut == null {
			continue
		}
		if cut.before == name {
			return cut.after.clone()
		}
	}

	return null
}

fn bad(message String) HttpResponse {
	return text(400, f"{message}\n")
}

fn quote_line(line String) HttpResponse {
	parsed := parse_line(line)
	if parsed.is_error() {
		return bad(parsed.err().message.clone())
	}

	total := quote(parsed.get())
	if total.is_error() {
		return bad(total.err().message.clone())
	}

	return text(200, f"{format_money(total.get())}\n")
}

fn quote_document(body String) HttpResponse {
	parsed := parse_ledger(body)
	if parsed.is_error() {
		return bad(parsed.err().message.clone())
	}

	total := quote_batch(parsed.get())
	if total.is_error() {
		return bad(total.err().message.clone())
	}

	return text(200, f"{format_money(total.get())}\n")
}

export fn handle(request HttpRequest) HttpResponse {
	if request.path == "/health" {
		return text(200, "ok\n")
	}

	if request.path == "/quote" {
		line := query_value(request.query, "line")
		if line == null or line.is_empty() {
			return bad("missing line")
		}

		return quote_line(line)
	}

	if request.path == "/ledger" and request.method == HttpMethod.Post {
		body := request.body.decode_utf8()
		if body == null {
			return bad("body is not utf-8")
		}

		return quote_document(body)
	}

	return text(404, "not found\n")
}

export fn quote_text(line String) String! {
	parsed := parse_line(line)?
	return ok(format_money(quote(parsed)?))
}

test "health and a quote do not need a stored ledger" {
	expect_equal(handle(request_get("/health", "")).status, 200)?

	quoted := handle(request_get("/quote", "line=Ada,A1,3,45.00"))
	expect_equal(quoted.status, 200)?
	expect_equal(quoted.body.decode_utf8() or "", "$146.88\n")?
}

test "a missing slip is a 400, not a 500" {
	response := handle(request_get("/quote", "line=Ada,Z9,1,10.00"))
	expect_equal(response.status, 400)?
}

test "posting a ledger returns the amount due" {
	body := "Ada,A1,1,10.00\nBea,B1,1,10.00\n".to_bytes()
	response := handle(request_post("/ledger", body))
	expect_equal(response.status, 200)?
}

fn request_get(path, query String) HttpRequest {
	return HttpRequest(
		method: HttpMethod.Get,
		path: path.clone(),
		query: query.clone(),
		headers: headers_empty(),
		body: Bytes(),
	)
}

fn request_post(path String, body Bytes) HttpRequest {
	return HttpRequest(
		method: HttpMethod.Post,
		path: path.clone(),
		query: "",
		headers: headers_empty(),
		body: body.clone(),
	)
}

fn headers_empty() HttpHeaders {
	return headers()
}

// ms: allow_effect std.net.listen
// ms: allow_effect std.net.connect
test "serve quotes one line on a free port" {
	server := serve("127.0.0.1:0", buffered(handle))?
	response := fetch(f"http://{server.address()}/quote?line=Ada,A1,1,10.00").wait()?
	expect_equal(response.head.status, 200)?
	expect_equal(response.text()?, "$10.88\n")?
	server.close()?
}
