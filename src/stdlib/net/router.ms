// ms: allow_effect std.clock.read
// ms: allow_effect std.random.read

// Request routing and middleware over `HttpExchange`, implemented in Manuscript.
import (
	BytesBuilder from "@std/bytes.ms",
	panic from "@std/core.ms",
	uuid_v4 from "@std/data/uuid.ms",
	Logger from "@std/log.ms",
	HttpExchange,
	HttpHeaders,
	HttpMethod,
	HttpRequest,
	HttpResponse,
	headers,
	reply,
	text from "@std/net/http.ms",
	monotonic from "@std/time.ms",

	TapState,
	TestState,
	finished,
	new_slot,
	new_tap,
	release_slot,
	snapshot,
	test_exchange from "@std/internal/http/router_exchange.ms",
)

// Owns a slot: the scope that holds it releases the slot however the scope ends.
type SlotOwner {
	slot Int
}

fn move SlotOwner.close() Void! {
	release_slot(self.slot)
}

// The values a matched pattern captured, by name.
export type RouteParams {
	// Names in pattern order.
	names List[String]
	// The captured text for each name; a wildcard holds the remaining segments joined
	// by `/`.
	values List[String]
}

// Returns the text captured for `name` as a view, or null when the pattern has no such
// parameter.
fn hold RouteParams.get(name &String) &String? {
	index := self.names.index_of(name)
	if index != null { return self.values[index] }

	return null
}

// Returns the text captured for `name`, or `fallback` when the pattern has no such
// parameter.
fn RouteParams.get_or(name, fallback &String) String {
	return self.get(name).clone() or fallback.clone()
}

// One segment of a route pattern.
export enum Segment {
	// Matches exactly this text.
	Literal(
		// The exact text a request path segment must equal, case-sensitively.
		text String
	)
	// Matches one nonempty segment and captures it.
	Param(
		// The name `RouteParams.get` finds the captured segment under.
		name String
	)
	// Matches the rest of the path, possibly nothing, and captures it joined by `/`.
	Rest(
		// The name `RouteParams.get` finds the remaining path under.
		name String
	)
}

// A registered route: the method token and pattern it answers, and the handler that
// runs on a match.
export type Route {
	// The method token the route answers, such as `GET`.
	method String
	// The pattern text as registered.
	pattern String
	// The pattern split at `/` into segments, in path order.
	segments List[Segment]
	// The middleware groups of the routers this route was mounted through, outermost
	// first, as positions in `Router.groups`.
	around List[UInt]
	// Runs when the route matches, with the values the pattern captured.
	handler fn(var &HttpExchange, &RouteParams) Void!
}

// Routes requests by method and path and wraps them in middleware.
//
// Patterns are `/` followed by literal segments, `:name` parameters that match one
// segment, and a final `*name` that matches the rest of the path (possibly nothing).
// The first route registered that matches wins, and a trailing slash is part of the
// path.
export type Router {
	// Registered routes in registration order.
	routes List[Route] = []
	// Middleware in the order it wraps requests: the first one added runs outermost.
	middleware List[fn(var &HttpExchange, fn(var &HttpExchange) Void!) Void!] = []
	// The middleware of each mounted router, in mount order; a route names the groups
	// around it.
	groups List[List[fn(var &HttpExchange, fn(var &HttpExchange) Void!) Void!]] = []
}

// Registers `handler` for `method` and `pattern`. A route also answers HEAD when
// `method` is GET and no HEAD route matches. An invalid pattern returns `EINVAL`, and
// registering the same method and pattern shape twice returns `EEXIST`.
fn var Router.route(
	method &HttpMethod,
	pattern &String,
	move handler fn(var &HttpExchange, &RouteParams) Void!
) Void! {
	segments := parse_pattern(pattern)?
	return insert(
		self.routes,
		Route(
			method: method.to_string(), pattern: pattern.clone(), segments: segments,
			around: [], handler: handler
		),
	)
}

// Registers `handler` for GET requests to `pattern`; shorthand for
// `route(HttpMethod.Get, pattern, handler)`.
fn var Router.get(
	pattern &String,
	move handler fn(var &HttpExchange, &RouteParams) Void!
) Void! {
	return self.route(HttpMethod.Get, pattern, handler)
}

// Registers `handler` for HEAD requests to `pattern`; shorthand for
// `route(HttpMethod.Head, pattern, handler)`.
fn var Router.head(
	pattern &String,
	move handler fn(var &HttpExchange, &RouteParams) Void!
) Void! {
	return self.route(HttpMethod.Head, pattern, handler)
}

// Registers `handler` for POST requests to `pattern`; shorthand for
// `route(HttpMethod.Post, pattern, handler)`.
fn var Router.post(
	pattern &String,
	move handler fn(var &HttpExchange, &RouteParams) Void!
) Void! {
	return self.route(HttpMethod.Post, pattern, handler)
}

// Registers `handler` for PUT requests to `pattern`; shorthand for
// `route(HttpMethod.Put, pattern, handler)`.
fn var Router.put(
	pattern &String,
	move handler fn(var &HttpExchange, &RouteParams) Void!
) Void! {
	return self.route(HttpMethod.Put, pattern, handler)
}

// Registers `handler` for PATCH requests to `pattern`; shorthand for
// `route(HttpMethod.Patch, pattern, handler)`.
fn var Router.patch(
	pattern &String,
	move handler fn(var &HttpExchange, &RouteParams) Void!
) Void! {
	return self.route(HttpMethod.Patch, pattern, handler)
}

// Registers `handler` for DELETE requests to `pattern`; shorthand for
// `route(HttpMethod.Delete, pattern, handler)`.
fn var Router.delete(
	pattern &String,
	move handler fn(var &HttpExchange, &RouteParams) Void!
) Void! {
	return self.route(HttpMethod.Delete, pattern, handler)
}

// Registers `handler` for OPTIONS requests to `pattern`; shorthand for
// `route(HttpMethod.Options, pattern, handler)`.
fn var Router.options(
	pattern &String,
	move handler fn(var &HttpExchange, &RouteParams) Void!
) Void! {
	return self.route(HttpMethod.Options, pattern, handler)
}

// Moves every route of `routes` under `prefix`, wrapped in that router's own
// middleware. The prefix is `/` followed by segments with no trailing slash, and it
// may hold parameters. The mounted router's `/` route answers `prefix` itself. A
// router holds functions, which have one owner, so `routes` is taken: build it
// again to mount it elsewhere. An invalid prefix returns `EINVAL`, and a route that
// duplicates an existing method and pattern shape returns `EEXIST`.
fn var Router.mount(prefix &String, routes Router) Void! {
	if prefix.ends_with("/") and prefix != "/" { return error(invalid_pattern(prefix)) }

	var mounted = routes
	base := if prefix == "/" { "" } else { prefix.clone() }
	offset := self.groups.length()
	var groups = drain(mounted.groups)
	while not groups.is_empty() {
		self.groups.append(groups.pop() or panic("called get() on null"))
	}

	own := self.groups.length()
	self.groups.append(in_order(mounted.middleware))

	var sources = drain(mounted.routes)

	while not sources.is_empty() {
		var route = sources.pop() or panic("called get() on null")
		remount(route, base, own, offset)?
		insert(self.routes, route)?
	}
}

// Adds middleware around every route and around the 404, 405 and OPTIONS answers.
// It receives the exchange and a continuation that runs the rest of the chain with
// the exchange it is given, so a middleware can pass on a wrapped one (see
// `request_id` and `access_log`).
fn var Router.use(
	move middleware fn(var &HttpExchange, fn(var &HttpExchange) Void!) Void!
) Void {
	self.middleware.append(middleware)
}

// Returns the function to pass to `serve`; it takes the router, so register every route
// first. Unmatched paths answer 404. A path matched only under other methods answers
// 405 with `Allow`, and OPTIONS on a known path answers 204 with `Allow`. `OPTIONS *`
// answers 204 with the `Allow` of every registered method.
//
// <!-- manuscript-example: {"mode":"fragment","given":[]} -->
// ```manuscript
// import Router from "@std/net/router.ms"
// import reply, text from "@std/net/http.ms"
// import serve from "@std/net/net.ms"
//
// var router = Router()
// router.get("/users/:id", (var exchange, params) => {
//     id := params.get_or("id", "?")
//     return reply(exchange, text(200, f"user {id}"))
// })?
// server := serve("127.0.0.1:0", router.handler())?
// server.close()?
// ```
fn move Router.handler() fn(var &HttpExchange) Void! {
	return fn(var exchange &HttpExchange) => dispatch(
		self.routes, self.middleware, self.groups, exchange
	)
}

// Runs `request` through the router without a socket and returns the response it
// produced. A handler error is returned as is; the server would answer it with a
// 500. A handler that sends nothing answers 204.
fn Router.call(request &HttpRequest) HttpResponse! {
	owner := SlotOwner(
		slot: new_slot(TestState(
			status: 0, sent: false, complete: false, closed: false, head: headers(),
			body: BytesBuilder(), unread: request.body.clone()
		))
	)
	state := owner.slot
	var exchange = test_exchange(request.clone(), state)
	ran := dispatch(self.routes, self.middleware, self.groups, exchange)
	outcome := finished(state)
	if ran.is_error() { return error(ran.into_err()) }

	return outcome
}

// Adds a route unless one with the same method and shape exists.
fn insert(var routes &List[Route], route Route) Void! {
	shape := shape_of(route.segments)
	for existing in routes {
		if existing.method == route.method and shape_of(existing.segments) == shape {
			return error(Error(
				f"router: duplicate route {route.method} {route.pattern}",
				kind: "EEXIST",
				details: {
					"method": route.method.clone(), "pattern": route.pattern.clone()
				},
			))
		}
	}
	routes.append(route)
}

// Rewrites a route moved out of a mounted router: its pattern under `base`, the mounted
// router's middleware group `own` outermost, and its own groups moved up by `offset`.
fn remount(var route &Route, base &String, own, offset UInt) Void! {
	tail := if route.pattern == "/" { "" } else { route.pattern }
	pattern := if not (base + tail).is_empty() { base + tail } else { "/" }
	route.segments = parse_pattern(pattern)?
	route.pattern = pattern

	var around List[UInt] = [own]
	for group in route.around {
		around.append(group + offset)
	}
	route.around = around
}

// Empties `from` into a new list, last element first; popping the result walks `from`
// in order.
fn drain[T](var from &List[T]) List[T] {
	var stack List[T] = []
	while not from.is_empty() {
		stack.append(from.pop() or panic("called get() on null"))
	}
	return stack
}

// Empties `from` into a new list in the same order.
fn in_order[T](var from &List[T]) List[T] {
	var stack = drain(from)
	return drain(stack)
}

fn invalid_pattern(pattern &String) Error {
	return Error(
		f"router: invalid pattern {pattern}", kind: "EINVAL",
		details: {"pattern": pattern.clone()}
	)
}

// Parses `pattern` into segments, rejecting empty or repeated names and a wildcard that
// is not last.
fn parse_pattern(pattern &String) List[Segment]! {
	if not pattern.starts_with("/") { return error(invalid_pattern(pattern)) }

	var segments List[Segment] = []
	var names List[String] = []
	parts := split_path(pattern)

	for entry in parts.entries() {
		segment := segment_of(entry.value)
		last := entry.index == parts.length() - 1
		if not valid_segment(segment, names, last) {
			return error(invalid_pattern(pattern))
		}

		name := segment_name(segment)
		if name != null { names.append(name) }
		segments.append(segment)
	}

	return ok(segments)
}

// The segments of an absolute path; "/" has none.
fn split_path(path &String) List[String] {
	if path == "/" { return [] }
	return path.view(1, path.length()).split("/").clone()
}

fn segment_of(part &String) Segment {
	if part.starts_with(":") {
		return Segment.Param(part.view(1, part.length()).clone())
	}
	if part.starts_with("*") {
		return Segment.Rest(part.view(1, part.length()).clone())
	}

	return Segment.Literal(part.clone())
}

fn segment_name(segment &Segment) String? {
	match segment {
		Literal(_) => return null
		Param(name) => return name.clone()
		Rest(name) => return name.clone()
	}
}

fn valid_segment(segment &Segment, names &List[String], last Bool) Bool {
	match segment {
		Literal(text) => return not text.is_empty() or last
		Param(name) => return not name.is_empty() and not names.contains(name)
		Rest(name) => return (last and not name.is_empty() and not names.contains(name))
	}
}

// Patterns with the same shape match the same paths, whatever their parameter names.
fn shape_of(segments &List[Segment]) String {
	return segments.map(segment => shape_text(segment)).join("/")
}

fn shape_text(segment &Segment) String {
	match segment {
		Literal(text) => return f"={text}"
		Param(_) => return ":"
		Rest(_) => return "*"
	}
}

// What the routes say about one request path.
type Lookup {
	// Captures of that route.
	params RouteParams
	// Methods that have a route for the path, for `Allow`.
	allow List[String]
	// The matching route for the method, if any.
	found UInt?
}

// The lookup for a path that is not absolute (such as `*` or an empty path): no route
// matches it.
fn unrouted() Lookup {
	return Lookup(params: RouteParams(names: [], values: []), allow: [], found: null)
}

fn lookup(routes &List[Route], method &String, parts &List[String]) Lookup {
	var found UInt? = null
	var fallback = false
	var params = RouteParams(names: [], values: [])
	var allow List[String] = []
	var index UInt = 0

	while index < routes.length() {
		route := routes[index]
		captured := capture(route.segments, parts)

		if captured != null {
			allow.append(route.method.clone())

			if (
				serves(route.method, method)
				and (found == null or (fallback and route.method == method))
			) {
				found = index
				fallback = route.method != method
				params = RouteParams(names: names_of(route.segments), values: captured)
			}
		}

		index += 1
	}

	return Lookup(found: found, params: params, allow: allow)
}

// A GET route also serves HEAD.
fn serves(registered, requested &String) Bool {
	return registered == requested or (registered == "GET" and requested == "HEAD")
}

fn names_of(segments &List[Segment]) List[String] {
	return segments.flat_map(segment => name_list(segment))
}

fn name_list(segment &Segment) List[String] {
	name := segment_name(segment)
	if name != null { return [name] }

	return []
}

// The captured values when `parts` match `segments`.
fn capture(segments &List[Segment], parts &List[String]) List[String]? {
	var values List[String] = []

	for index in 0..segments.length() {
		segment := segments[index]

		if take_rest(segment) {
			values.append(parts.drop(index).join("/"))
			return values
		}

		if index >= parts.length() { return null }
		if not accepts(segment, parts[index], values) { return null }
	}

	if parts.length() != segments.length() { return null }

	return values
}

fn take_rest(segment &Segment) Bool {
	match segment {
		Rest(_) => return true
		_ => return false
	}
}

// Whether `segment` matches `part`; a parameter adds the text to `values`.
fn accepts(segment &Segment, part &String, var values &List[String]) Bool {
	match segment {
		Literal(text) => return text == part
		Param(_) => {
			if part.is_empty() { return false }

			values.append(part.clone())
			return true
		}
		Rest(_) => return true
	}
}

// What `finish` needs from the routes: the method, the lookup, and, for `OPTIONS *`,
// the method of every registered route. These are copies of the little the request
// uses, so the continuation handed to middleware owns it.
type Target {
	method String
	found Lookup
	every List[String]
}

// Runs one request through the router's middleware and into `finish`. The continuations
// borrow the routing table: each is called once by the middleware before it and owns
// nothing.
fn dispatch(
	routes &List[Route],
	middleware &List[fn(var &HttpExchange, fn(var &HttpExchange) Void!) Void!],
	groups &List[List[fn(var &HttpExchange, fn(var &HttpExchange) Void!) Void!]],
	var exchange &HttpExchange,
) Void! {
	method := exchange.method().to_string()
	found := if exchange.path().starts_with("/") {
		lookup(routes, method, split_path(exchange.path()))
	} else {
		unrouted()
	}
	var every List[String] = []
	if method == "OPTIONS" and exchange.path() == "*" {
		every = routes.map(route => route.method.clone())
	}

	target := Target(method: method, found: found, every: every)
	return chain(
		middleware,
		0,
		exchange,
		fn(var last &HttpExchange) => finish(routes, groups, target, last)
	)
}

// Runs `middleware` from `at` on, then `last`.
fn chain(
	middleware &List[fn(var &HttpExchange, fn(var &HttpExchange) Void!) Void!],
	at UInt,
	var exchange &HttpExchange,
	last fn(var &HttpExchange) Void!
) Void! {
	if at >= middleware.length() { return last(exchange) }
	return middleware[at](
		exchange,
		fn(var next &HttpExchange) => chain(middleware, at + 1, next, last)
	)
}

// Runs the middleware groups `around` from `at` on, then `last`.
fn chain_groups(
	groups &List[List[fn(var &HttpExchange, fn(var &HttpExchange) Void!) Void!]],
	around &List[UInt],
	at UInt,
	var exchange &HttpExchange,
	last fn(var &HttpExchange) Void!
) Void! {
	if at >= around.length() { return last(exchange) }
	return chain(
		groups[around[at]],
		0,
		exchange,
		fn(var next &HttpExchange) => chain_groups(
			groups, around, at + 1, next, last
		)
	)
}

// Runs the matched route, or answers 404, 405 or the OPTIONS listing.
fn finish(
	routes &List[Route],
	groups &List[List[fn(var &HttpExchange, fn(var &HttpExchange) Void!) Void!]],
	target &Target,
	var exchange &HttpExchange,
) Void! {
	method := target.method
	found := target.found
	index := found.found

	if index != null {
		route := routes[index]
		return chain_groups(
			groups,
			route.around,
			0,
			exchange,
			fn(var last &HttpExchange) => route.handler(last, found.params)
		)
	}

	if method == "OPTIONS" and exchange.path() == "*" {
		var server_wide = text(204, "")
		server_wide.headers.append("Allow", allow_text(target.every))?
		return reply(exchange, server_wide)
	}

	if found.allow.is_empty() { return reply(exchange, text(404, "not found\n")) }

	var response = text(if method != "OPTIONS" { 405 } else { 204 }, "")
	response.headers.append("Allow", allow_text(found.allow))?
	return reply(exchange, response)
}

// Methods with a route for the path, sorted and without repeats; GET adds HEAD, and
// OPTIONS is always answered.
fn allow_text(methods &List[String]) String {
	var all = methods.clone()
	if all.contains("GET") { all.append("HEAD") }
	all.append("OPTIONS")
	return all.distinct().sorted().join(", ")
}

// Replaces `exchange` with one whose `headers()` reports `request` and everything else
// passes through. Middleware uses it to hand later layers changed request headers,
// since a received header set is a copy.
export fn with_request_headers(var exchange &HttpExchange, request HttpHeaders) Void {
	exchange = new_tap(exchange, headers(), request)
}

// Middleware that gives every request an id: the request's own `X-Request-Id` when it
// is 1 to 128 visible ASCII characters (no spaces), otherwise a new UUID. The id is set
// on the request headers the wrapped exchange reports, where handlers and later
// middleware read it, and added to the response as `X-Request-Id`.
export fn request_id() fn(var &HttpExchange, fn(var &HttpExchange) Void!) Void! {
	return fn(
		var exchange &HttpExchange,
		next fn(var &HttpExchange) Void!
	) => with_request_id(exchange, next)
}

fn with_request_id(var exchange &HttpExchange, next fn(var &HttpExchange) Void!) Void! {
	var request = exchange.headers()
	var id = request.get("X-Request-Id") or ""

	if not usable_id(id) {
		id = new_id()?
		request.remove("X-Request-Id")
		request.append("X-Request-Id", id)?
	}

	var extra = headers()
	extra.append("X-Request-Id", id)?
	exchange = new_tap(exchange, extra, request)
	return next(exchange)
}

fn usable_id(id &String) Bool {
	if id.length() < 1 or id.length() > 128 { return false }

	bytes := id.view_bytes()

	for i in 0..bytes.length() {
		b := bytes.get(i).to_int()
		if b <= 32 or b >= 127 { return false }
	}

	return true
}

fn new_id() String! {
	made := uuid_v4()
	if made.is_error() { return error(Error(made.err().message.clone(), kind: "EIO")) }

	return ok(made.get())
}

// One request as `access_log` writes it.
type AccessEntry {
	method, path, protocol String
	status Int
	bytes UInt
	duration_ms Int
}

// Middleware that writes one Info record named `request` to `logger` after each
// request, with the method, path, protocol, response status, body bytes written and
// duration in milliseconds. A handler that sends nothing is logged as 204 and one that
// fails before sending as 500. A logging failure never fails the request.
export fn access_log(
	logger Logger
) fn(var &HttpExchange, fn(var &HttpExchange) Void!) Void! {
	return fn(
		var exchange &HttpExchange,
		next fn(var &HttpExchange) Void!
	) => with_access_log(logger, exchange, next)
}

fn with_access_log(
	logger &Logger,
	var exchange &HttpExchange,
	next fn(var &HttpExchange) Void!
) Void! {
	started := monotonic()
	method := exchange.method().to_string()
	path := exchange.path()
	protocol := exchange.protocol()
	request := exchange.headers()
	owner := SlotOwner(slot: new_slot(TapState(status: 0, bytes: 0)))
	state := owner.slot
	exchange = new_tap(exchange, headers(), request, state)

	result := next(exchange)
	sent := snapshot(state)
	status := answered(sent.status, result.is_ok())
	entry := AccessEntry(
		method: method, path: path, protocol: protocol, status: status,
		bytes: sent.bytes,
		duration_ms: monotonic().difference(started).to_milliseconds()
	)
	void logger.info("request", entry)
	return result
}

fn answered(status Int, succeeded Bool) Int {
	if status != 0 { return status }
	if succeeded { return 204 }

	return 500
}
