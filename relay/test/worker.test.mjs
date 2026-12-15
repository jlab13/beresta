// The relay Worker against in-memory R2 and Durable Object mocks: `node --test` in relay/ (Node 18
// or newer). Covers docs/relay.md: auth, paths, conditional GET and PUT, DELETE, LIST and its
// pages, notify and the WebSockets.

import { test } from "node:test";
import assert from "node:assert/strict";
import { installWorkersGlobals, MockBucket, MockNamespace, MockSocket } from "./mock.mjs";

await installWorkersGlobals();
const { default: worker, Hub } = await import("../worker.js");

const SECRET = "Zm9vYmFyLXNlY3JldC1mb3ItdGVzdHMtMDEyMzQ1Ng";

function setup({ prefix = "relay/", secret = SECRET } = {}) {
	const env = { BUCKET: new MockBucket() };
	if (prefix !== null) env.PREFIX = prefix; // null: not set at all
	if (secret !== null) env.RELAY_SECRET = secret;
	env.HUB = new MockNamespace(Hub, env);
	// body: a string or bytes; Content-Length is set unless length: false
	const call = (method, path, { body, headers = {}, auth = SECRET, length = true } = {}) => {
		const h = new Headers(headers);
		if (auth !== null && !h.has("authorization")) h.set("authorization", `Bearer ${auth}`);
		if (body !== undefined && length && !h.has("content-length"))
			h.set("content-length", String(typeof body === "string" ? new TextEncoder().encode(body).length : body.length));
		return worker.fetch(new Request(`https://relay.test${path}`, { method, headers: h, body }), env);
	};
	return { env, call };
}

const put = (call, path, body, headers) => call("PUT", `/v1/o/${path}`, { body, headers });

async function listAll(call, dir, limit) {
	const lines = [];
	let cursor = null;
	let pages = 0;
	do {
		const q = new URLSearchParams();
		if (limit) q.set("limit", String(limit));
		if (cursor) q.set("cursor", cursor);
		const res = await call("GET", `/v1/l/${dir}${String(q) ? `?${q}` : ""}`);
		assert.equal(res.status, 200);
		lines.push(...(await res.text()).split("\n").filter(Boolean));
		cursor = res.headers.get("relay-cursor");
		pages++;
	} while (cursor);
	return { lines, pages };
}


// --- Authentication -------------------------------------------------------------------------

test("requests without the secret get 401 before any route", async () => {
	const { env, call } = setup();
	for (const [path, auth, headers] of [
		["/v1/o/v1/keycheck", null, {}],
		["/v1/o/v1/keycheck", "wrong-secret-of-some-length", {}],
		["/v1/o/v1/keycheck", SECRET.slice(0, -1), {}],
		["/v1/o/v1/keycheck", SECRET + "x", {}],
		["/v1/o/v1/keycheck", null, { authorization: `Basic ${SECRET}` }],
		["/v1/o/v1/keycheck", null, { authorization: `Bearer` }],
		["/v1/o/v1/keycheck", null, { authorization: `Bearer ${SECRET} extra` }],
		["/nowhere", null, {}],
		["/v1/ws", null, { upgrade: "websocket" }],
	]) {
		const res = await call("GET", path, { auth, headers });
		assert.equal(res.status, 401, `${path} ${auth} ${JSON.stringify(headers)}`);
		assert.equal(res.headers.get("www-authenticate"), "Bearer");
	}
	assert.equal(env.HUB.instances.size, 0, "the Durable Object is not reached without the secret");
});

test("the secret is accepted with any case of Bearer", async () => {
	const { call } = setup();
	assert.equal((await call("GET", "/v1/o/a", { headers: { authorization: `bearer ${SECRET}` } })).status, 404);
	assert.equal((await call("GET", "/v1/o/a")).status, 404);
});

test("crypto.subtle.timingSafeEqual is used where the runtime has it", async () => {
	const { call } = setup();
	const subtle = crypto.subtle;
	let calls = 0;
	subtle.timingSafeEqual = (a, b) => {
		calls++;
		assert.equal(a.byteLength, 32);
		assert.equal(b.byteLength, 32);
		const x = new Uint8Array(a);
		const y = new Uint8Array(b);
		return x.every((v, i) => v === y[i]);
	};
	try {
		assert.equal((await call("GET", "/v1/o/a")).status, 404);
		assert.equal((await call("GET", "/v1/o/a", { auth: "not-the-secret-at-all" })).status, 401);
		assert.equal(calls, 2);
	} finally {
		delete subtle.timingSafeEqual;
	}
});

test("a missing, short or misplaced configuration is 503", async () => {
	assert.equal((await setup({ secret: null }).call("GET", "/v1/o/a")).status, 503);
	assert.equal((await setup({ secret: "short" }).call("GET", "/v1/o/a", { auth: "short" })).status, 503);
	assert.equal((await setup({ prefix: "Bad Prefix/" }).call("GET", "/v1/o/a")).status, 503);
	assert.equal((await setup({ prefix: "no-slash" }).call("GET", "/v1/o/a")).status, 503);
	assert.equal((await setup({ prefix: null }).call("GET", "/v1/o/a")).status, 404);
});


// --- Paths ----------------------------------------------------------------------------------

test("paths outside the protocol's grammar are 400", async () => {
	const { env, call } = setup();
	const bad = [
		"", "/a", "a/", "a//b", "A", "a/B", "a%20b", "a b", "a..b", "..a", "a/..b", "...", "%2e", "é", "a%2fb",
		"a+b", "a:b", "a~b", "a@b", "a,b", "x".repeat(513), `${"x".repeat(511)}/y`,
	];
	for (const p of bad) {
		for (const method of ["GET", "PUT", "DELETE"]) {
			const res = await call(method, `/v1/o/${p}`, method === "PUT" ? { body: "x" } : {});
			assert.equal(res.status, 400, `${method} ${JSON.stringify(p)}`);
		}
	}
	for (const d of ["a", "a/b", "A/", "a//", "a..b/", "/"]) assert.equal((await call("GET", `/v1/l/${d}`)).status, 400, d);
	assert.equal(env.BUCKET.objects.size, 0);
	assert.equal(env.BUCKET.puts.length, 0);
});

test("dot segments are resolved by the URL parser before the check, never reaching R2", async () => {
	const { env, call } = setup();
	// /v1/o/a/../b is /v1/o/b by then; /v1/o/../../x is /x
	assert.equal((await put(call, "a/../b", "1")).status, 200);
	assert.deepEqual([...env.BUCKET.objects.keys()], ["relay/b"]);
	assert.equal((await call("GET", "/v1/o/../../x")).status, 404);
	assert.equal((await call("GET", "/v1/o/%2e%2e/%2e%2e/x")).status, 404);
});

test("paths at the limits of the grammar are fine", async () => {
	const { env, call } = setup();
	const good = ["a", "v1/keycheck", "v1/d/0123456789abcdef/s/42", "a.b_c-d", ".a.b.", "-", "_/x/_", "x".repeat(512), `${"x".repeat(510)}/y`];
	for (const p of good) assert.equal((await put(call, p, "1")).status, 200, p);
	assert.equal(env.BUCKET.objects.size, good.length);
	for (const p of good) assert.ok(env.BUCKET.objects.has(`relay/${p}`), p);
});


// --- Objects --------------------------------------------------------------------------------

test("PUT, then GET with the ETag, then 304 for the same ETag", async () => {
	const { env, call } = setup();
	const body = new Uint8Array([0, 1, 2, 250, 251, 252]);
	const created = await put(call, "v1/d/abc/manifest", body);
	assert.equal(created.status, 200);
	const etag = created.headers.get("etag");
	assert.match(etag, /^"[0-9a-f]{32}"$/);
	assert.equal(env.BUCKET.puts.at(-1).streamed, true, "the request body is handed to R2 as a stream");

	const got = await call("GET", "/v1/o/v1/d/abc/manifest");
	assert.equal(got.status, 200);
	assert.equal(got.headers.get("etag"), etag);
	assert.equal(got.headers.get("content-type"), "application/octet-stream");
	assert.deepEqual(new Uint8Array(await got.arrayBuffer()), body);

	for (const inm of [etag, `W/${etag}`, etag.slice(1, -1), ` ${etag} `]) {
		const res = await call("GET", "/v1/o/v1/d/abc/manifest", { headers: { "if-none-match": inm } });
		assert.equal(res.status, 304, inm);
		assert.equal(res.headers.get("etag"), etag);
		assert.equal(await res.text(), "");
	}
	// another ETag, a list, "*" or garbage: the body comes
	for (const inm of ['"0123"', `${etag}, "x"`, "*", '"', "W/", ""]) {
		const res = await call("GET", "/v1/o/v1/d/abc/manifest", { headers: { "if-none-match": inm } });
		assert.equal(res.status, 200, inm);
		assert.deepEqual(new Uint8Array(await res.arrayBuffer()), body);
	}
});

test("a rewritten object gets a new ETag and the old one no longer gives 304", async () => {
	const { call } = setup();
	const a = (await put(call, "m", "one")).headers.get("etag");
	const b = (await put(call, "m", "two")).headers.get("etag");
	assert.notEqual(a, b);
	const res = await call("GET", "/v1/o/m", { headers: { "if-none-match": a } });
	assert.equal(res.status, 200);
	assert.equal(await res.text(), "two");
});

test("GET of a missing object is 404, with or without If-None-Match", async () => {
	const { call } = setup();
	assert.equal((await call("GET", "/v1/o/v1/keycheck")).status, 404);
	assert.equal((await call("GET", "/v1/o/v1/keycheck", { headers: { "if-none-match": '"abc"' } })).status, 404);
});

test("PUT with If-None-Match: * creates once, then 412 and the object stays", async () => {
	const { env, call } = setup();
	const first = await put(call, "v1/keycheck", "first", { "if-none-match": "*" });
	assert.equal(first.status, 200);
	const second = await put(call, "v1/keycheck", "second", { "if-none-match": "*" });
	assert.equal(second.status, 412);
	assert.equal(second.headers.get("etag"), null);
	const got = await call("GET", "/v1/o/v1/keycheck");
	assert.equal(await got.text(), "first");
	assert.equal(got.headers.get("etag"), first.headers.get("etag"));
	// without the condition it overwrites
	assert.equal((await put(call, "v1/keycheck", "third")).status, 200);
	assert.equal(new TextDecoder().decode(env.BUCKET.objects.get("relay/v1/keycheck").data), "third");
});

test("of racing create-only PUTs exactly one wins", async () => {
	const { call } = setup();
	const results = await Promise.all(
		Array.from({ length: 8 }, (_, i) => put(call, "v1/keycheck", `writer ${i}`, { "if-none-match": "*" })),
	);
	const statuses = results.map((r) => r.status).sort();
	assert.deepEqual(statuses, [200, 412, 412, 412, 412, 412, 412, 412]);
});

test("PUT with other preconditions is 400 and writes nothing", async () => {
	const { env, call } = setup();
	for (const headers of [
		{ "if-none-match": '"abc"' },
		{ "if-none-match": "*, \"abc\"" },
		{ "if-match": "*" },
		{ "if-match": '"abc"' },
		{ "if-unmodified-since": new Date().toUTCString() },
		{ "if-modified-since": new Date().toUTCString() },
	]) {
		const res = await put(call, "a", "x", headers);
		assert.equal(res.status, 400, JSON.stringify(headers));
	}
	assert.equal(env.BUCKET.objects.size, 0);
});

test("PUT without Content-Length is 411", async () => {
	const { env, call } = setup();
	const res = await call("PUT", "/v1/o/a", { body: "abc", length: false });
	assert.equal(res.status, 411);
	assert.equal((await call("PUT", "/v1/o/a", { body: "abc", headers: { "content-length": "-1" } })).status, 411);
	assert.equal(env.BUCKET.objects.size, 0);
});

test("an empty object is an object", async () => {
	const { call } = setup();
	const res = await call("PUT", "/v1/o/empty", { headers: { "content-length": "0" } });
	assert.equal(res.status, 200);
	const got = await call("GET", "/v1/o/empty");
	assert.equal(got.status, 200);
	assert.equal((await got.arrayBuffer()).byteLength, 0);
});

test("a big body goes through as a stream", async () => {
	const { env, call } = setup();
	const big = new Uint8Array(3 * 1024 * 1024).map((_, i) => (i * 7) & 0xff);
	assert.equal((await put(call, "v1/b/blob", big)).status, 200);
	assert.equal(env.BUCKET.puts.at(-1).streamed, true);
	const got = await call("GET", "/v1/o/v1/b/blob");
	assert.ok(got.body instanceof ReadableStream);
	assert.deepEqual(new Uint8Array(await got.arrayBuffer()), big);
});

test("DELETE is 204 whether or not the object was there", async () => {
	const { env, call } = setup();
	await put(call, "v1/d/abc/s/1", "seg");
	assert.equal((await call("DELETE", "/v1/o/v1/d/abc/s/1")).status, 204);
	assert.equal(env.BUCKET.objects.size, 0);
	assert.equal((await call("DELETE", "/v1/o/v1/d/abc/s/1")).status, 204);
	assert.equal((await call("GET", "/v1/o/v1/d/abc/s/1")).status, 404);
});

test("objects live under PREFIX, and only there", async () => {
	const { env, call } = setup({ prefix: "beresta/relay/" });
	await put(call, "v1/keycheck", "k");
	assert.deepEqual([...env.BUCKET.objects.keys()], ["beresta/relay/v1/keycheck"]);
	// something else in the bucket stays invisible
	env.BUCKET.objects.set("other/v1/keycheck", { data: new Uint8Array(1), etag: "e", uploaded: new Date() });
	const { lines } = await listAll(call, "");
	assert.deepEqual(lines, ["v1/\t0\t-"]);

	const bare = setup({ prefix: "" });
	await put(bare.call, "v1/keycheck", "k");
	assert.deepEqual([...bare.env.BUCKET.objects.keys()], ["v1/keycheck"]);
});

test("other methods are 405 with Allow, other routes 404", async () => {
	const { call } = setup();
	for (const [method, path, allow] of [
		["POST", "/v1/o/a", "GET, PUT, DELETE"],
		["HEAD", "/v1/o/a", "GET, PUT, DELETE"],
		["PATCH", "/v1/o/a", "GET, PUT, DELETE"],
		["PUT", "/v1/l/", "GET"],
		["DELETE", "/v1/l/v1/", "GET"],
		["GET", "/v1/notify", "POST"],
		["POST", "/v1/ws", "GET"],
	]) {
		const res = await call(method, path);
		assert.equal(res.status, 405, `${method} ${path}`);
		assert.equal(res.headers.get("allow"), allow);
	}
	for (const path of ["/", "/v1", "/v1/", "/v1/o", "/v2/o/a", "/v1/x/a", "/v1/notify/", "/v1/ws/x"])
		assert.equal((await call("GET", path)).status, 404, path);
});

test("an R2 failure is 500, not a crash", async () => {
	const { env, call } = setup();
	const saved = console.error;
	console.error = () => {};
	try {
		env.BUCKET.failNext = new Error("R2 is down");
		const res = await call("GET", "/v1/o/a");
		assert.equal(res.status, 500);
		assert.equal(await res.text(), "internal error\n");
		env.BUCKET.failNext = new Error("R2 is down");
		assert.equal((await call("GET", "/v1/l/")).status, 500);
	} finally {
		console.error = saved;
	}
});


// --- Listing --------------------------------------------------------------------------------

async function fill(call) {
	const etags = {};
	for (const [path, body] of [
		["v1/keycheck", "kc"],
		["v1/d/aaaa/manifest", "m-a"],
		["v1/d/aaaa/s/1", "s1"],
		["v1/d/aaaa/s/2", "s22"],
		["v1/d/bbbb/manifest", "m-b"],
		["v1/b/blob1", "blob"],
	]) etags[path] = (await put(call, path, body)).headers.get("etag");
	return etags;
}

test("LIST gives the immediate children, directories with a slash", async () => {
	const { call } = setup();
	const etags = await fill(call);

	let res = await call("GET", "/v1/l/");
	assert.equal(res.status, 200);
	assert.equal(res.headers.get("content-type"), "text/plain; charset=utf-8");
	assert.equal(res.headers.get("relay-cursor"), null);
	assert.equal(await res.text(), "v1/\t0\t-\n");

	res = await call("GET", "/v1/l/v1/");
	assert.equal(await res.text(), `b/\t0\t-\nd/\t0\t-\nkeycheck\t2\t${etags["v1/keycheck"]}\n`);

	res = await call("GET", "/v1/l/v1/d/aaaa/");
	assert.equal(await res.text(), `manifest\t3\t${etags["v1/d/aaaa/manifest"]}\ns/\t0\t-\n`);

	res = await call("GET", "/v1/l/v1/d/aaaa/s/");
	assert.equal(await res.text(), `1\t2\t${etags["v1/d/aaaa/s/1"]}\n2\t3\t${etags["v1/d/aaaa/s/2"]}\n`);
});

test("the ETag of a LIST line is the one GET and PUT give", async () => {
	const { call } = setup();
	const etag = (await put(call, "v1/d/x/manifest", "abc")).headers.get("etag");
	const line = (await (await call("GET", "/v1/l/v1/d/x/")).text()).trim();
	assert.equal(line.split("\t")[2], etag);
	const res = await call("GET", "/v1/o/v1/d/x/manifest", { headers: { "if-none-match": line.split("\t")[2] } });
	assert.equal(res.status, 304);
});

test("LIST of an empty or missing directory is an empty 200", async () => {
	const { call } = setup();
	for (const d of ["", "v1/", "v1/d/nobody/"]) {
		const res = await call("GET", `/v1/l/${d}`);
		assert.equal(res.status, 200, d);
		assert.equal(await res.text(), "");
	}
});

test("LIST pages follow Relay-Cursor and together give the whole directory", async () => {
	const { env, call } = setup();
	for (let i = 0; i < 23; i++) await put(call, `v1/d/aaaa/s/${String(i).padStart(3, "0")}`, "x".repeat(i));
	for (let i = 0; i < 4; i++) await put(call, `v1/d/aaaa/s/sub${i}/x`, "y");
	const whole = await listAll(call, "v1/d/aaaa/s/");
	assert.equal(whole.pages, 1);
	assert.equal(whole.lines.length, 27);
	for (const limit of [1, 2, 5, 10, 26, 27, 1000]) {
		const paged = await listAll(call, "v1/d/aaaa/s/", limit);
		assert.deepEqual(paged.lines, whole.lines, `limit ${limit}`);
		assert.equal(paged.pages, Math.ceil(27 / limit), `limit ${limit}`);
	}
	// the cursor is R2's, passed through base64url: no character that needs escaping
	const res = await call("GET", "/v1/l/v1/d/aaaa/s/?limit=3");
	const cursor = res.headers.get("relay-cursor");
	const raw = env.BUCKET.cursors.at(-1);
	assert.match(raw, /[+/=]/, "the mock's cursor has characters a query would need escaped");
	assert.match(cursor, /^[A-Za-z0-9_-]+$/);
	await call("GET", `/v1/l/v1/d/aaaa/s/?limit=3&cursor=${cursor}`);
	assert.equal(env.BUCKET.lists.at(-1).cursor, raw, "R2 gets its own cursor back");
	assert.equal(env.BUCKET.lists.at(-1).limit, 3);
	assert.equal(env.BUCKET.lists.at(-1).delimiter, "/");
	assert.equal(env.BUCKET.lists.at(-1).prefix, "relay/v1/d/aaaa/s/");
});

test("LIST rejects a bad limit or cursor with 400", async () => {
	const { call } = setup();
	await fill(call);
	for (const q of ["limit=0", "limit=1001", "limit=-1", "limit=x", "limit=", "limit=1.5", "limit=99999"])
		assert.equal((await call("GET", `/v1/l/v1/?${q}`)).status, 400, q);
	for (const q of ["cursor=", "cursor=a", "cursor=%2B%2F", "cursor=bm90LWpzb24", "cursor=" + "A".repeat(5000)])
		assert.equal((await call("GET", `/v1/l/v1/?${q}`)).status, 400, q);
});

test("LIST leaves out keys the protocol cannot name", async () => {
	const { env, call } = setup();
	await put(call, "v1/d/x/manifest", "m");
	const junk = { data: new Uint8Array(1), etag: "e", uploaded: new Date() };
	for (const k of ["relay/v1/d/x/Upper", "relay/v1/d/x/tab\there", "relay/v1/d/x/new\nline", "relay/v1/d/x/", "relay/v1/d/x//y", "relay/v1/d/x/Dir/y"])
		env.BUCKET.objects.set(k, junk);
	const { lines } = await listAll(call, "v1/d/x/");
	assert.equal(lines.length, 1);
	assert.match(lines[0], /^manifest\t1\t"[0-9a-f]{32}"$/);
});


// --- Realtime -------------------------------------------------------------------------------

async function connect(call) {
	const res = await call("GET", "/v1/ws", { headers: { upgrade: "websocket" } });
	assert.equal(res.status, 101);
	assert.ok(res.webSocket instanceof MockSocket);
	return res.webSocket;
}

test("notify pokes every open WebSocket, the sender's too", async () => {
	const { env, call } = setup();
	const a = await connect(call);
	const b = await connect(call);
	const c = await connect(call);
	const res = await call("POST", "/v1/notify", { body: JSON.stringify({ from: "0123456789abcdef" }) });
	assert.equal(res.status, 204);
	const poke = '{"type":"poke","from":"0123456789abcdef"}';
	for (const ws of [a, b, c]) assert.deepEqual(ws.received, [poke]);
	assert.deepEqual(new Set(env.HUB.names), new Set(["hub"]), "one Durable Object for the Worker");
	assert.equal(env.HUB.instances.size, 1);
	assert.equal(env.HUB.instances.get("hub").ctx.sockets.length, 3);
});

test("notify with nobody listening is still 204", async () => {
	const { call } = setup();
	assert.equal((await call("POST", "/v1/notify", { body: '{"from":"abc"}' })).status, 204);
});

test("a closed WebSocket gets no more pokes", async () => {
	const { env, call } = setup();
	const a = await connect(call);
	const b = await connect(call);
	await a.close(1000, "bye");
	const server = env.HUB.instances.get("hub").ctx.sockets[0];
	assert.equal(server.readyState, MockSocket.CLOSED, "the Hub answered the Close frame");
	assert.deepEqual(server.closedWith, { code: 1000, reason: "bye" });
	await call("POST", "/v1/notify", { body: '{"from":"abc"}' });
	assert.deepEqual(a.received, []);
	assert.equal(b.received.length, 1);
});

test("the Hub answers a Close without a code, and one with a reserved code, without one", async () => {
	const { env, call } = setup();
	const a = await connect(call);
	const b = await connect(call);
	const [sa, sb] = env.HUB.instances.get("hub").ctx.sockets;
	await a.close();
	assert.deepEqual(sa.closedWith, { code: 1005, reason: "" });
	const hub = env.HUB.instances.get("hub").obj;
	await hub.webSocketClose(sb, 1006, "", false);
	assert.deepEqual(sb.closedWith, { code: 1005, reason: "" });
	// closing a closed socket throws in the runtime; the Hub swallows it
	await hub.webSocketClose(sb, 1000, "", true);
	await hub.webSocketError(sb, new Error("x"));
	assert.equal(b.readyState, MockSocket.CLOSED);
});

test("ping is answered with pong by the auto-response, and by the Hub if it ever gets one", async () => {
	const { env, call } = setup();
	const ws = await connect(call);
	const ctx = env.HUB.instances.get("hub").ctx;
	assert.equal(ctx.autoResponse.request, "ping");
	assert.equal(ctx.autoResponse.response, "pong");
	await ws.send("ping");
	assert.deepEqual(ws.received, ["pong"]);
	assert.equal(ctx.autoResponses, 1);

	ctx.setWebSocketAutoResponse(null);
	await ws.send("ping");
	await ws.send("something else");
	await ws.send(new Uint8Array([1, 2]).buffer);
	assert.deepEqual(ws.received, ["pong", "pong"]);
});

test("/v1/ws wants a WebSocket upgrade", async () => {
	const { env, call } = setup();
	const res = await call("GET", "/v1/ws");
	assert.equal(res.status, 426);
	assert.equal(res.headers.get("upgrade"), "websocket");
	assert.equal(env.HUB.instances.size, 0);
	assert.equal((await call("GET", "/v1/ws", { headers: { upgrade: "WebSocket" } })).status, 101);
});

test("notify bodies outside the protocol are 400 or 413", async () => {
	const { env, call } = setup();
	const ws = await connect(call);
	for (const body of [
		"", "not json", "null", "[]", "{}", '{"from":1}', '{"from":""}', '{"from":"ABC"}', '{"from":"a b"}',
		'{"from":"a\\"b"}', `{"from":"${"a".repeat(65)}"}`, '{"from":"é"}', '{"from":null}',
	]) {
		const res = await call("POST", "/v1/notify", { body });
		assert.equal(res.status, 400, body);
	}
	const big = JSON.stringify({ from: "abc", pad: "x".repeat(2000) });
	assert.equal((await call("POST", "/v1/notify", { body: big })).status, 413);
	assert.equal((await call("POST", "/v1/notify", { body: big, length: false })).status, 413);
	assert.deepEqual(ws.received, []);
	// extra fields are fine; the poke carries only the sender
	assert.equal((await call("POST", "/v1/notify", { body: '{"from":"a.b_c-d","x":[1]}' })).status, 204);
	assert.deepEqual(ws.received, ['{"type":"poke","from":"a.b_c-d"}']);
});

test("the Hub refuses routes the Worker never sends it", async () => {
	const { env } = setup();
	const stub = env.HUB.get(env.HUB.idFromName("hub"));
	assert.equal((await stub.fetch("https://hub/elsewhere")).status, 404);
	assert.equal((await stub.fetch("https://hub/v1/notify")).status, 404);
});
