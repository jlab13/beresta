// In-memory stand-ins for what the Workers runtime gives worker.js: an R2 bucket binding, a
// Durable Object namespace with the WebSocket Hibernation API, WebSocketPair and a Response that
// takes status 101. Only the parts worker.js uses, with R2's semantics as documented (and as
// workerd implements them): onlyIf with "*" as a wildcard, null from a put whose condition fails,
// an object without body from a get whose condition fails, opaque list cursors.

export class MockBucket {
	constructor() {
		this.objects = new Map(); // key -> { data: Uint8Array, etag, uploaded }
		this.puts = []; // { key, streamed }: what put() was handed
		this.lists = []; // the options of every list()
		this.cursors = []; // every cursor list() gave out
		this.failNext = null; // an Error the next call throws
	}

	meta(key) {
		const o = this.objects.get(key);
		return { key, size: o.data.length, etag: o.etag, httpEtag: `"${o.etag}"`, uploaded: o.uploaded, version: o.etag };
	}

	fail() {
		const err = this.failNext;
		this.failNext = null;
		if (err) throw err;
	}

	async head(key) {
		this.fail();
		return this.objects.has(key) ? this.meta(key) : null;
	}

	async get(key, options = {}) {
		this.fail();
		const o = this.objects.get(key);
		if (!o) return null;
		if (!passes(options.onlyIf, o)) return this.meta(key);
		const data = o.data.slice();
		const body = new ReadableStream({
			start(c) {
				if (data.length) c.enqueue(data);
				c.close();
			},
		});
		return { ...this.meta(key), body, bodyUsed: false };
	}

	async put(key, value, options = {}) {
		this.fail();
		this.puts.push({ key, streamed: value instanceof ReadableStream });
		const data = await bytes(value);
		const etag = await md5ish(data);
		// checked and written in one step once the body is in, as R2 commits it: one of two racing
		// creators wins
		if (!passes(options.onlyIf, this.objects.get(key))) return null;
		this.objects.set(key, { data, etag, uploaded: new Date() });
		return this.meta(key);
	}

	async delete(keys) {
		this.fail();
		for (const k of [].concat(keys)) this.objects.delete(k);
	}

	async list(options = {}) {
		this.fail();
		this.lists.push(options);
		const { prefix = "", delimiter, cursor, limit = 1000 } = options;
		if (limit < 1 || limit > 1000) throw new Error("list: bad limit");
		let after = "";
		if (cursor !== undefined) {
			try {
				after = JSON.parse(atob(cursor)).after;
			} catch {
				throw new Error("list: invalid cursor");
			}
		}
		const keys = [...this.objects.keys()].filter((k) => k.startsWith(prefix) && k > after).sort();
		const objects = [];
		const delimitedPrefixes = [];
		let last = after;
		let truncated = false;
		for (let i = 0; i < keys.length; i++) {
			if (objects.length + delimitedPrefixes.length === limit) {
				truncated = true;
				break;
			}
			const rest = keys[i].slice(prefix.length);
			const d = delimiter ? rest.indexOf(delimiter) : -1;
			if (d < 0) {
				objects.push(this.meta(keys[i]));
				last = keys[i];
				continue;
			}
			const p = prefix + rest.slice(0, d + delimiter.length);
			delimitedPrefixes.push(p);
			while (i + 1 < keys.length && keys[i + 1].startsWith(p)) i++;
			last = keys[i];
		}
		// opaque, with '+', '/' and '=' as R2's may have, and a JSON inside, not a key
		const next = truncated ? btoa(JSON.stringify({ after: last, pad: "??>>" })) : undefined;
		if (next) this.cursors.push(next);
		return { objects, delimitedPrefixes, truncated, ...(truncated && { cursor: next }) };
	}
}

// R2Conditional in its object form, with the checks workerd makes
function passes(onlyIf, o) {
	if (onlyIf === undefined) return true;
	if (onlyIf instanceof Headers) throw new Error("mock: onlyIf as Headers is not mocked");
	for (const v of [onlyIf.etagMatches, onlyIf.etagDoesNotMatch])
		if (typeof v === "string" && v.length > 1 && v.startsWith('"') && v.endsWith('"'))
			throw new TypeError(`Conditional ETag should not be wrapped in quotes (${v}).`);
	if (onlyIf.etagMatches !== undefined && !(o && (onlyIf.etagMatches === "*" || onlyIf.etagMatches === o.etag))) return false;
	if (onlyIf.etagDoesNotMatch !== undefined && o && (onlyIf.etagDoesNotMatch === "*" || onlyIf.etagDoesNotMatch === o.etag))
		return false;
	return true;
}

async function bytes(value) {
	if (value === null || value === undefined) return new Uint8Array(0);
	if (typeof value === "string") return new TextEncoder().encode(value);
	if (value instanceof ArrayBuffer) return new Uint8Array(value.slice(0));
	if (ArrayBuffer.isView(value)) return new Uint8Array(value.buffer.slice(value.byteOffset, value.byteOffset + value.byteLength));
	if (value instanceof ReadableStream) return new Uint8Array(await new Response(value).arrayBuffer());
	throw new TypeError("put: unsupported value");
}

// R2's etag is the MD5 of the content; any digest of it shows the same behaviour
async function md5ish(data) {
	const h = new Uint8Array(await crypto.subtle.digest("SHA-256", data));
	return [...h.slice(0, 16)].map((b) => b.toString(16).padStart(2, "0")).join("");
}


// --- Durable Objects ------------------------------------------------------------------------

// The namespace binding: one instance per name, created on first use, as the runtime does
export class MockNamespace {
	constructor(Class, env) {
		this.Class = Class;
		this.env = env;
		this.instances = new Map(); // name -> { ctx, obj }
		this.names = []; // every idFromName() call
	}

	idFromName(name) {
		this.names.push(name);
		return { name, toString: () => `id(${name})` };
	}

	instance(name) {
		let inst = this.instances.get(name);
		if (!inst) {
			const ctx = new MockState();
			inst = { ctx, obj: new this.Class(ctx, this.env) };
			ctx.obj = inst.obj;
			this.instances.set(name, inst);
		}
		return inst;
	}

	get(id) {
		const { obj } = this.instance(id.name);
		return {
			fetch: (input, init) => obj.fetch(input instanceof Request && init === undefined ? input : new Request(input, init)),
		};
	}
}

// DurableObjectState: the hibernatable sockets and the auto-response
class MockState {
	constructor() {
		this.sockets = [];
		this.autoResponse = null;
		this.autoResponses = 0; // how many pings the "runtime" answered without the object
		this.obj = null;
	}

	acceptWebSocket(ws, tags = []) {
		if (ws.accepted) throw new Error("acceptWebSocket: accepted already");
		ws.accepted = this;
		ws.tags = tags;
		this.sockets.push(ws);
	}

	getWebSockets(tag) {
		return this.sockets.filter((ws) => ws.readyState !== MockSocket.CLOSED && (tag === undefined || ws.tags.includes(tag)));
	}

	setWebSocketAutoResponse(pair) {
		this.autoResponse = pair ?? null;
	}
}

// One end of a WebSocketPair. A message to an accepted (server) end goes to the object's handler,
// or is answered by the auto-response; a message to the other (client) end is kept in received
export class MockSocket {
	static OPEN = 1;
	static CLOSED = 3;

	constructor() {
		this.peer = null;
		this.accepted = null;
		this.tags = [];
		this.received = [];
		this.readyState = MockSocket.OPEN;
		this.closedWith = null;
	}

	send(message) {
		if (this.readyState !== MockSocket.OPEN) throw new TypeError("send: the WebSocket is closed");
		return this.peer.deliver(message);
	}

	async deliver(message) {
		const ctx = this.accepted;
		if (!ctx) {
			this.received.push(message);
			return;
		}
		const auto = ctx.autoResponse;
		if (auto && typeof message === "string" && message === auto.request) {
			ctx.autoResponses++;
			this.send(auto.response);
			return;
		}
		await ctx.obj.webSocketMessage(this, message);
	}

	// closing one end tells the other: the object's webSocketClose for an accepted end
	close(code, reason) {
		if (this.readyState === MockSocket.CLOSED) throw new TypeError("close: the WebSocket is closed");
		// workerd's rule: a code in [1000, 5000) that is not one of the reserved ones
		if (code !== undefined && !(code >= 1000 && code < 5000 && ![1004, 1005, 1006, 1015].includes(code)))
			throw new RangeError(`close: bad code ${code}`);
		this.readyState = MockSocket.CLOSED;
		this.closedWith = { code: code ?? 1005, reason: reason ?? "" };
		const peer = this.peer;
		if (peer.readyState === MockSocket.CLOSED) return;
		if (peer.accepted) return peer.accepted.obj.webSocketClose(peer, code ?? 1005, reason ?? "", true);
		peer.readyState = MockSocket.CLOSED;
		peer.closedWith = this.closedWith;
	}
}

export class MockWebSocketPair {
	constructor() {
		const a = new MockSocket();
		const b = new MockSocket();
		a.peer = b;
		b.peer = a;
		this[0] = a;
		this[1] = b;
	}
}

export class MockWebSocketRequestResponsePair {
	constructor(request, response) {
		this.request = request;
		this.response = response;
	}
}

// Node's and Deno's Response refuse status 101 and know no webSocket; the runtime's take both
function workersResponse(Native) {
	return class Response extends Native {
		constructor(body, init = {}) {
			if (init.status !== 101) super(body, init);
			else {
				super(null, { ...init, status: 200 });
				// an own property in front of the prototype's getter
				Object.defineProperty(this, "status", { value: 101 });
			}
			this.webSocket = init.webSocket ?? null;
		}
	};
}

// The globals of the Workers runtime that Node lacks; idempotent
export async function installWorkersGlobals() {
	if (globalThis.WebSocketPair === MockWebSocketPair) return;
	// Node 18 (Ubuntu 24.04's) has Web Crypto only as a module
	if (!globalThis.crypto?.subtle) globalThis.crypto = (await import("node:crypto")).webcrypto;
	globalThis.WebSocketPair = MockWebSocketPair;
	globalThis.WebSocketRequestResponsePair = MockWebSocketRequestResponsePair;
	globalThis.Response = workersResponse(globalThis.Response);
}
