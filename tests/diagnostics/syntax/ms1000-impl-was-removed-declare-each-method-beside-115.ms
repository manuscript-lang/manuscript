// conform: tags=diagnostics
// conform: phase=check
import TestHooks, expect_equal, expect_ok from "@std/test/test.ms"
import HttpServer, HttpRequest, HttpResponse, HttpMethod, headers from "@std/net/http.ms"
import network from "@std/net/net.ms"
type ApiFixture {
    server HttpServer
}
fn handle(request &HttpRequest) HttpResponse {
    return HttpResponse(status: 200, headers: headers(), body: "shared".to_bytes())
}
fn make_fixture() ApiFixture {
    return ApiFixture(server: network().serve(address: "127.0.0.1:0", handler: handle).get())
}
impl TestHooks for ApiFixture {
    fn after_all() Void {
        self.server.close()
    }
}
test "first request" {
    response := expect_ok(network().request(method: HttpMethod.Get, url: f"http://{fixture.server.address()}/", headers: headers(), body: ""))?
    expect_equal(response.metadata().status, 200)?
}
test "second request uses same server" {
    response := expect_ok(network().request(method: HttpMethod.Get, url: f"http://{fixture.server.address()}/", headers: headers(), body: ""))?
    expect_equal(response.body, "shared".to_bytes())?
}
// expect-error: MS1000 15:1-15:5 'impl' was removed: declare each method beside its type as 'fn Type.name(...)' ('fn var Type.name(...)' when it changes self); a type satisfies an interface by having methods that match it, so nothing declares it
