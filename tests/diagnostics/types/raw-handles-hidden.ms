// conform: tags=types,tier-core
// conform: phase=check
// HttpClient and Connection.native do not expose raw foreign pointer handles outside
// stdlib.
import (
	HttpClient from "@std/net/http.ms",
	Connection from "@std/net/net.ms",
)

fn raw_handles_hidden(c &HttpClient, conn &Connection) Void {
	void c.raw
	void conn.native.raw
}
