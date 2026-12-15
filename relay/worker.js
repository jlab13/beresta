// The Beresta relay (docs/relay.md): the storage of the sync engine in the R2 bucket BUCKET under
// the key prefix PREFIX, and realtime pokes through one Durable Object (Hub) with hibernatable
// WebSockets. One user, one Worker, one secret: every request carries RELAY_SECRET as a bearer
// token. The objects are encrypted on the devices, so the Worker sees opaque bytes under paths it
// checks strictly. Bodies are streamed both ways, never buffered.

const MAX_PATH = 512; // characters of an object or directory path
const LIST_LIMIT = 1000; // children per LIST page, R2's own maximum
const MAX_NOTIFY = 1024; // bytes of a notify body
const MIN_SECRET = 16; // a shorter RELAY_SECRET is a mistake, not a secret
const PATH = /^[a-z0-9._-]+(?:\/[a-z0-9._-]+)*$/;
const TAG = /^[a-z0-9._-]{1,64}$/; // the sender of a poke
const HUB_NAME = "hub"; // the one Durable Object of the Worker

export default {
	async fetch(request, env) {
		try {
			return await handle(request, env);
		} catch (err) {
			console.error(err);
			return text(500, "internal error");
		}
	},
};

async function handle(request, env) {
	const prefix = env.PREFIX ?? "";
	if (typeof env.RELAY_SECRET !== "string" || env.RELAY_SECRET.length < MIN_SECRET || !validPrefix(prefix))
		return text(503, "relay not configured");
	// before routing, so that nothing about the routes leaks without the secret
	if (!(await authorized(request, env.RELAY_SECRET))) return text(401, "unauthorized", { "www-authenticate": "Bearer" });

	const url = new URL(request.url);
	const route = url.pathname;
	if (route.startsWith("/v1/o/")) {
		const path = route.slice("/v1/o/".length);
		if (!validPath(path)) return text(400, "bad path");
		const key = prefix + path;
		switch (request.method) {
			case "GET":
				return getObject(request, env, key);
			case "PUT":
				return putObject(request, env, key);
			case "DELETE":
				await env.BUCKET.delete(key);
				return empty(204);
			default:
				return notAllowed("GET, PUT, DELETE");
		}
	}
	if (route.startsWith("/v1/l/")) {
		if (request.method !== "GET") return notAllowed("GET");
		const dir = route.slice("/v1/l/".length);
		if (dir !== "" && !(dir.endsWith("/") && validPath(dir.slice(0, -1)))) return text(400, "bad path");
		return listDir(url, env, prefix + dir);
	}
	if (route === "/v1/notify") {
		if (request.method !== "POST") return notAllowed("POST");
		return notify(request, env);
	}
	if (route === "/v1/ws") {
		if (request.method !== "GET") return notAllowed("GET");
		if ((request.headers.get("upgrade") ?? "").toLowerCase() !== "websocket")
			return text(426, "websocket upgrade expected", { upgrade: "websocket" });
		return hub(env).fetch(request);
	}
	return text(404, "not found");
}


// --- Authentication -------------------------------------------------------------------------

// Compares hashes, so the time depends neither on where the strings differ nor on their lengths
async function authorized(request, secret) {
	const m = /^Bearer +(\S+) *$/i.exec(request.headers.get("authorization") ?? "");
	if (!m) return false;
	const enc = new TextEncoder();
	const [a, b] = await Promise.all([m[1], secret].map((s) => crypto.subtle.digest("SHA-256", enc.encode(s))));
	if (typeof crypto.subtle.timingSafeEqual === "function") return crypto.subtle.timingSafeEqual(a, b);
	// outside Workers (the tests): the same in plain JS, no early exit
	const x = new Uint8Array(a);
	const y = new Uint8Array(b);
	let diff = 0;
	for (let i = 0; i < x.length; i++) diff |= x[i] ^ y[i];
	return diff === 0;
}


// --- Paths ----------------------------------------------------------------------------------

// Segments of [a-z0-9._-] joined by '/': nothing empty, no "." segment, no ".." anywhere. Percent
// escapes never pass, so what is checked is what reaches R2
function validPath(path) {
	return path.length <= MAX_PATH && PATH.test(path) && !path.includes("..") && !path.split("/").includes(".");
}

function validSegment(name) {
	return name.length <= MAX_PATH && !name.includes("/") && validPath(name);
}

function validPrefix(prefix) {
	return prefix === "" || (prefix.endsWith("/") && validPath(prefix.slice(0, -1)));
}


// --- Objects --------------------------------------------------------------------------------

async function getObject(request, env, key) {
	const etag = conditionEtag(request.headers.get("if-none-match"));
	const obj = await env.BUCKET.get(key, etag === null ? {} : { onlyIf: { etagDoesNotMatch: etag } });
	if (!obj) return text(404, "not found");
	// a failed precondition gives the object without its body: the client has this version
	if (!("body" in obj)) return empty(304, { etag: obj.httpEtag });
	return new Response(obj.body, {
		headers: { etag: obj.httpEtag, "content-type": "application/octet-stream", "cache-control": "no-store" },
	});
}

// The ETag of an If-None-Match of one entity tag, strong or weak, quoted or not. Anything else (a
// list, "*", garbage) is ignored: the client then gets 200 with the body, which the protocol allows
function conditionEtag(header) {
	const v = (header ?? "").trim();
	const m = /^(?:W\/)?"([\x21\x23-\x7e]+)"$/.exec(v) ?? /^([\x21\x23-\x2b\x2d-\x7e]+)$/.exec(v);
	return m && m[1] !== "*" ? m[1] : null;
}

async function putObject(request, env, key) {
	const h = request.headers;
	// a precondition the relay cannot keep must not turn into a silent overwrite
	if (h.has("if-match") || h.has("if-unmodified-since") || h.has("if-modified-since"))
		return text(400, "unsupported precondition");
	const ifNoneMatch = h.get("if-none-match");
	if (ifNoneMatch !== null && ifNoneMatch.trim() !== "*") return text(400, "only If-None-Match: * is supported");
	// R2 takes the request body as a stream only when its length is known
	if (!/^\d+$/.test(h.get("content-length") ?? "")) return text(411, "content-length required");

	// R2 checks "does not exist yet" and writes in one step: of two racing creators one gets 412
	const options = ifNoneMatch === null ? {} : { onlyIf: { etagDoesNotMatch: "*" } };
	const obj = await env.BUCKET.put(key, request.body ?? new Uint8Array(0), options);
	if (obj === null) return text(412, "exists");
	return empty(200, { etag: obj.httpEtag });
}


// --- Listing --------------------------------------------------------------------------------

// One page of the immediate children of a directory, a line each: "<name>\t<size>\t<etag>\n" for an
// object, "<name>/\t0\t-\n" for a directory. Relay-Cursor names the next page, if there is one
async function listDir(url, env, prefix) {
	const q = url.searchParams;
	let limit = LIST_LIMIT;
	if (q.has("limit")) {
		limit = /^\d{1,4}$/.test(q.get("limit")) ? Number(q.get("limit")) : 0;
		if (limit < 1 || limit > LIST_LIMIT) return text(400, "bad limit");
	}
	let cursor;
	if (q.has("cursor")) {
		cursor = fromBase64url(q.get("cursor"));
		if (!cursor) return text(400, "bad cursor");
	}

	let page;
	try {
		page = await env.BUCKET.list({ prefix, delimiter: "/", cursor, limit });
	} catch (err) {
		// R2 rejects a cursor it did not make; any other failure is ours
		if (cursor !== undefined) return text(400, "bad cursor");
		throw err;
	}

	// keys written past the relay (by hand, by other tools) may be anything: they are left out
	// rather than allowed to break the line format
	const entries = [];
	for (const p of page.delimitedPrefixes) {
		const name = p.slice(prefix.length, -1);
		if (p.startsWith(prefix) && validSegment(name)) entries.push([name, `${name}/\t0\t-\n`]);
	}
	for (const o of page.objects) {
		const name = o.key.slice(prefix.length);
		if (o.key.startsWith(prefix) && validSegment(name)) entries.push([name, `${name}\t${o.size}\t${o.httpEtag}\n`]);
	}
	entries.sort((a, b) => (a[0] < b[0] ? -1 : a[0] > b[0] ? 1 : 0));

	const headers = { "content-type": "text/plain; charset=utf-8", "cache-control": "no-store" };
	// R2's cursor in base64url: the client puts it into the query as it is, no escaping
	if (page.truncated && page.cursor) headers["relay-cursor"] = toBase64url(page.cursor);
	return new Response(entries.map((e) => e[1]).join(""), { headers });
}

function toBase64url(s) {
	const bytes = new TextEncoder().encode(s);
	let bin = "";
	for (const b of bytes) bin += String.fromCharCode(b);
	return btoa(bin).replace(/\+/g, "-").replace(/\//g, "_").replace(/=+$/, "");
}

// null for anything that is not base64url of UTF-8
function fromBase64url(s) {
	if (!/^[A-Za-z0-9_-]{1,4096}$/.test(s) || s.length % 4 === 1) return null;
	try {
		const bin = atob(s.replace(/-/g, "+").replace(/_/g, "/"));
		return new TextDecoder("utf-8", { fatal: true }).decode(Uint8Array.from(bin, (c) => c.charCodeAt(0)));
	} catch {
		return null;
	}
}


// --- Realtime -------------------------------------------------------------------------------

function hub(env) {
	return env.HUB.get(env.HUB.idFromName(HUB_NAME));
}

// {"from":"<tag>"} becomes {"type":"poke","from":"<tag>"} on every open WebSocket
async function notify(request, env) {
	if (Number(request.headers.get("content-length") ?? 0) > MAX_NOTIFY) return text(413, "notify body too large");
	const body = await request.text();
	if (body.length > MAX_NOTIFY) return text(413, "notify body too large");
	let from;
	try {
		from = JSON.parse(body).from;
	} catch {
		// not JSON, or null
	}
	if (typeof from !== "string" || !TAG.test(from)) return text(400, "bad notify");
	const res = await hub(env).fetch("https://hub/v1/notify", {
		method: "POST",
		body: JSON.stringify({ type: "poke", from }),
	});
	if (res.status !== 204) throw new Error(`hub answered notify with ${res.status}`);
	return empty(204);
}

// The listeners of the Worker. Accepted through the Hibernation API: with nothing to do, the object
// leaves memory while the sockets stay open, so idle listeners cost no duration. Reached only
// through the Worker above, so it trusts its requests
export class Hub {
	constructor(ctx) {
		this.ctx = ctx;
		// the runtime answers these itself, without waking the object
		ctx.setWebSocketAutoResponse(new WebSocketRequestResponsePair("ping", "pong"));
	}

	async fetch(request) {
		const route = new URL(request.url).pathname;
		if (route === "/v1/notify" && request.method === "POST") {
			const poke = await request.text();
			for (const ws of this.ctx.getWebSockets()) {
				try {
					ws.send(poke);
				} catch {
					// closing already: webSocketClose takes care of it
				}
			}
			return new Response(null, { status: 204 });
		}
		if (route === "/v1/ws") {
			const [client, server] = Object.values(new WebSocketPair());
			this.ctx.acceptWebSocket(server);
			return new Response(null, { status: 101, webSocket: client });
		}
		return new Response("not found", { status: 404 });
	}

	// "ping" gets here only if the auto-response did not take it; everything else is ignored
	async webSocketMessage(ws, message) {
		if (message === "ping") ws.send("pong");
	}

	// answers the peer's Close frame; 1005 and 1006 came without a code to echo
	async webSocketClose(ws, code, reason) {
		try {
			if (code >= 1000 && code < 5000 && ![1004, 1005, 1006, 1015].includes(code)) ws.close(code, reason);
			else ws.close();
		} catch {
			// closed already
		}
	}

	async webSocketError() {
		// the runtime drops the socket; nothing is kept per socket
	}
}


// --- Responses ------------------------------------------------------------------------------

function text(status, message, headers = {}) {
	return new Response(message + "\n", {
		status,
		headers: { "content-type": "text/plain; charset=utf-8", "cache-control": "no-store", ...headers },
	});
}

function empty(status, headers = {}) {
	return new Response(null, { status, headers: { "cache-control": "no-store", ...headers } });
}

function notAllowed(allow) {
	return text(405, "method not allowed", { allow });
}
