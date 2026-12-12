// conform: tags=control-flow,faults,formatter,interfaces,interpolation,modules,parser,records,stdlib-http,stdlib-net,stdlib-testing,testing,tier-io,try-result
// conform: phase=parse
// conform: origin=tests/e2e/test_fixture_test.go:140 TestCLITestSharedRESTServer
import (
	HttpMethod,
	HttpRequest,
	HttpResponse,
	HttpServer,
	RequestOptions,
	buffered,
	headers from "@std/net/http.ms",
	request, serve from "@std/net/net.ms",
	TestHooks, expect_equal, expect_ok from "@std/test/test.ms",
)

type ApiFixture {
	server HttpServer
}

fn handle(request &HttpRequest) HttpResponse {
	return HttpResponse(status: 200, headers: headers(), body: "shared".to_bytes())
}

fn make_fixture() ApiFixture {
	return ApiFixture(
		server: serve(address: "127.0.0.1:0", handler: buffered(handle)).get()
	)
}

fn var ApiFixture.after_all() Void! {
	void self.server.close()
}

test "first request" {
	response := expect_ok(request(
		method: HttpMethod.Get, url: f"http://{fixture.server.address()}/",
		options: RequestOptions(headers: headers())
	))?
	expect_equal(response.metadata().status, 200)?
}

test "second request uses same server" {
	response := expect_ok(request(
		method: HttpMethod.Get, url: f"http://{fixture.server.address()}/",
		options: RequestOptions(headers: headers())
	))?
	expect_equal(response.body, "shared".to_bytes())?
}
// expect-format: rewritten
// expect-formatted: import (
// expect-formatted: \tHttpMethod, HttpRequest, HttpResponse, HttpServer, RequestOptions, buffered,
// expect-formatted: \theaders from "@std/net/http.ms",
// expect-formatted: \trequest, serve from "@std/net/net.ms",
// expect-formatted: \tTestHooks, expect_equal, expect_ok from "@std/test/test.ms",
// expect-formatted: )
// expect-formatted:
// expect-formatted: type ApiFixture {
// expect-formatted: \tserver HttpServer
// expect-formatted: }
// expect-formatted:
// expect-formatted: fn handle(request &HttpRequest) HttpResponse {
// expect-formatted: \treturn HttpResponse(status: 200, headers: headers(), body: "shared".to_bytes())
// expect-formatted: }
// expect-formatted:
// expect-formatted: fn make_fixture() ApiFixture {
// expect-formatted: \treturn ApiFixture(
// expect-formatted: \t\tserver: serve(address: "127.0.0.1:0", handler: buffered(handle)).get()
// expect-formatted: \t)
// expect-formatted: }
// expect-formatted:
// expect-formatted: fn var ApiFixture.after_all() Void! {
// expect-formatted: \tvoid self.server.close()
// expect-formatted: }
// expect-formatted:
// expect-formatted: test "first request" {
// expect-formatted: \tresponse := expect_ok(request(
// expect-formatted: \t\tmethod: HttpMethod.Get, url: f"http://{fixture.server.address()}/",
// expect-formatted: \t\toptions: RequestOptions(headers: headers())
// expect-formatted: \t))?
// expect-formatted: \texpect_equal(response.metadata().status, 200)?
// expect-formatted: }
// expect-formatted:
// expect-formatted: test "second request uses same server" {
// expect-formatted: \tresponse := expect_ok(request(
// expect-formatted: \t\tmethod: HttpMethod.Get, url: f"http://{fixture.server.address()}/",
// expect-formatted: \t\toptions: RequestOptions(headers: headers())
// expect-formatted: \t))?
// expect-formatted: \texpect_equal(response.body, "shared".to_bytes())?
// expect-formatted: }
