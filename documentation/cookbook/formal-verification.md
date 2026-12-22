+++
title = "Formal verification"
weight = 23
+++

# Formal verification

Prove invariants and state-machine transitions for all possible inputs, not just sample test cases. `verify` blocks and type laws (`invariant()`, `transition(next)`) check in Lean 4 and are stripped from compiled executables.

## Verify a stateful token bucket

Save as `rate_limiter.ms` and run `ms check --only verify rate_limiter.ms`. Every constructor and `fn var` method on `RateLimiter` is proved to keep `tokens` within `0..capacity` and preserve `capacity`, while the `verify` block proves end-to-end refill and acquire behavior for all symbolic inputs.

<!-- manuscript-example: {"mode":"check"} -->
```manuscript
import given, prove, require from "@std/test/verify.ms"

type RateLimiter {
	tokens Int
	capacity Int
}

fn RateLimiter.invariant() Bool {
	return self.capacity > 0 and self.capacity <= 1000000 and self.tokens >= 0 and self.tokens <= self.capacity
}

fn RateLimiter.transition(next RateLimiter) Bool {
	return next.capacity == self.capacity
}

fn new_limiter(capacity Int) RateLimiter? {
	if capacity <= 0 or capacity > 1000000 {
		return null
	}
	return RateLimiter(tokens: capacity, capacity: capacity)
}

fn var RateLimiter.refill(added Int) Void {
	require(added >= 0 and added <= 1000000)
	if added >= self.capacity - self.tokens {
		self.tokens = self.capacity
	} else {
		self.tokens = self.tokens + added
	}
}

fn var RateLimiter.try_acquire(cost Int) Bool {
	require(cost > 0 and cost <= 1000000)
	if self.tokens < cost {
		return false
	}
	self.tokens = self.tokens - cost
	return true
}

verify "refill saturates and acquire respects remaining tokens" {
	cap := given[Int]()
	cost := given[Int]()
	added := given[Int]()
	require(cap > 0 and cap <= 1000000)
	require(cost > 0 and cost <= cap)
	require(added >= 0 and added <= 1000000)
	lim := new_limiter(cap)
	if lim != null {
		var cur = lim
		ok := cur.try_acquire(cost)
		prove(ok)
		prove(cur.tokens == cap - cost)
		cur.refill(added)
		prove(cur.tokens >= cap - cost and cur.tokens <= cap)
	}
}
```

- External code cannot mutate `lim.tokens` or construct `RateLimiter(...)` directly; all updates go through constructors and `fn var` methods that Lean proves safe.
- If a proof fails (`MSV008`), tighten the function's `require(...)` bounds or inspect the generated Lean obligations with `ms build rate_limiter.ms --emit lean -o Verify.lean`.
- See [Formal verification](../core-language/verification.md) for Lean 4 installation, loop induction, symbolic collections, closures, interfaces, and diagnostic codes.
