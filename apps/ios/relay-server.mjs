// Test only: the relay Worker (relay/worker.js, unchanged) under Node on 127.0.0.1, over the
// in-memory R2 and Durable Object of relay/test/mock.mjs, for the iOS app's integration tests
// (sync-test.sh). Every bearer secret gets a relay of its own (its own bucket and Hub), as if each
// test library had its own Worker. WebSocket upgrades are bridged to the Hub with a minimal
// RFC 6455 framing (text, close, ping/pong; no fragments, no extensions).
//
//   node relay-server.mjs [port]      prints "PORT <n>" once it listens

import http from "node:http";
import { createHash } from "node:crypto";
import { installWorkersGlobals, MockBucket, MockNamespace, MockSocket } from "../../relay/test/mock.mjs";

await installWorkersGlobals();
const { default: worker, Hub } = await import("../../relay/worker.js");

const relays = new Map(); // secret -> env

function envFor(headers) {
	const m = /^Bearer (.+)$/.exec(headers.authorization ?? "");
	// no secret: a relay with a secret nobody has, which answers 401 as the Worker would
	const secret = m ? m[1] : "no-secret-was-given-0123456789";
	let env = relays.get(secret);
	if (!env) {
		env = { BUCKET: new MockBucket(), PREFIX: "relay/", RELAY_SECRET: secret };
		env.HUB = new MockNamespace(Hub, env);
		relays.set(secret, env);
	}
	return env;
}

function toRequest(req, body) {
	const headers = new Headers();
	for (const [k, v] of Object.entries(req.headers)) headers.set(k, Array.isArray(v) ? v.join(", ") : v);
	const init = { method: req.method, headers };
	if (body && body.length) init.body = body;
	return new Request(`http://${req.headers.host ?? "127.0.0.1"}${req.url}`, init);
}

function readBody(req) {
	return new Promise((resolve, reject) => {
		const parts = [];
		req.on("data", (d) => parts.push(d));
		req.on("end", () => resolve(Buffer.concat(parts)));
		req.on("error", reject);
	});
}

const server = http.createServer(async (req, res) => {
	try {
		const body = await readBody(req);
		const answer = await worker.fetch(toRequest(req, body), envFor(req.headers));
		const out = Buffer.from(await answer.arrayBuffer());
		const headers = Object.fromEntries(answer.headers);
		if (req.method !== "HEAD" && answer.status !== 204 && answer.status !== 304) headers["content-length"] = String(out.length);
		res.writeHead(answer.status, headers);
		res.end(req.method === "HEAD" ? undefined : out);
	} catch (err) {
		console.error(err);
		res.writeHead(500);
		res.end();
	}
});


// --- WebSockets -----------------------------------------------------------------------------

function frame(opcode, payload) {
	const n = payload.length;
	const head = n < 126 ? Buffer.from([0x80 | opcode, n]) : n < 65536 ? Buffer.alloc(4) : Buffer.alloc(10);
	if (n >= 126 && n < 65536) {
		head[0] = 0x80 | opcode;
		head[1] = 126;
		head.writeUInt16BE(n, 2);
	} else if (n >= 65536) {
		head[0] = 0x80 | opcode;
		head[1] = 127;
		head.writeBigUInt64BE(BigInt(n), 2);
	}
	return Buffer.concat([head, payload]);
}

// the client's frames, unmasked; returns [frames, rest]
function parseFrames(buf) {
	const frames = [];
	for (;;) {
		if (buf.length < 2) break;
		const opcode = buf[0] & 0x0f;
		const masked = (buf[1] & 0x80) !== 0;
		let len = buf[1] & 0x7f;
		let at = 2;
		if (len === 126) {
			if (buf.length < 4) break;
			len = buf.readUInt16BE(2);
			at = 4;
		} else if (len === 127) {
			if (buf.length < 10) break;
			len = Number(buf.readBigUInt64BE(2));
			at = 10;
		}
		const mask = masked ? buf.subarray(at, at + 4) : null;
		if (masked) at += 4;
		if (buf.length < at + len) break;
		const payload = Buffer.from(buf.subarray(at, at + len));
		if (mask) for (let i = 0; i < payload.length; i++) payload[i] ^= mask[i & 3];
		frames.push({ opcode, payload });
		buf = buf.subarray(at + len);
	}
	return [frames, buf];
}

server.on("upgrade", async (req, socket) => {
	try {
		const answer = await worker.fetch(toRequest(req, null), envFor(req.headers));
		if (answer.status !== 101 || !answer.webSocket) {
			const out = Buffer.from(await answer.arrayBuffer());
			socket.end(`HTTP/1.1 ${answer.status} ${http.STATUS_CODES[answer.status] ?? ""}\r\ncontent-length: ${out.length}\r\nconnection: close\r\n\r\n${out}`);
			return;
		}
		const accept = createHash("sha1")
			.update(`${req.headers["sec-websocket-key"]}258EAFA5-E914-47DA-95CA-C5AB0DC85B11`)
			.digest("base64");
		socket.write(`HTTP/1.1 101 Switching Protocols\r\nupgrade: websocket\r\nconnection: Upgrade\r\nsec-websocket-accept: ${accept}\r\n\r\n`);
		const ws = answer.webSocket; // the client's end: what the Hub sends to it goes on the wire
		ws.received = { push: (m) => socket.writable && socket.write(frame(typeof m === "string" ? 1 : 2, Buffer.from(m))) };
		let rest = Buffer.alloc(0);
		socket.on("data", (d) => {
			let frames;
			[frames, rest] = parseFrames(Buffer.concat([rest, d]));
			for (const f of frames) {
				if (f.opcode === 1) ws.send(f.payload.toString("utf8"));
				else if (f.opcode === 9) socket.write(frame(10, f.payload));
				else if (f.opcode === 8) {
					const code = f.payload.length >= 2 ? f.payload.readUInt16BE(0) : undefined;
					try {
						if (ws.readyState === MockSocket.OPEN) ws.close(code);
					} catch {
						ws.close(); // a code the runtime refuses: closed without one
					}
					socket.end(frame(8, f.payload.subarray(0, 2)));
				}
			}
		});
		const gone = () => {
			if (ws.readyState === MockSocket.OPEN) ws.close();
		};
		socket.on("close", gone);
		socket.on("error", gone);
	} catch (err) {
		console.error(err);
		socket.destroy();
	}
});

server.listen(Number(process.argv[2] ?? 0), "127.0.0.1", () => {
	console.log(`PORT ${server.address().port}`);
});
