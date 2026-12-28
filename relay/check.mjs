// Checks a deployed relay against docs/relay.md: what the mocks of the tests can only assume of the
// real R2, Durable Object and edge (a second creator gets 412, ETags survive the way, a poke arrives).
// Writes only under test/<random>/, which no library uses, and deletes it.
//
//   node check.mjs https://<host> [secret file]      Node >= 22 (WebSocket with headers)

import { randomBytes } from "node:crypto";
import { readFileSync } from "node:fs";
import { homedir } from "node:os";

const [base, file = `${homedir()}/.config/beresta/relay-secret`] = process.argv.slice(2);
if (!/^https?:\/\/[^/]+$/.test(base ?? "")) {
	console.error("usage: node check.mjs https://<host> [secret file]");
	process.exit(2);
}
const auth = { authorization: `Bearer ${readFileSync(file, "utf8").trim()}` };
const dir = `test/${randomBytes(6).toString("hex")}`;
const TIMEOUT = 15000; // ms for one answer or message

let failed = 0;
function check(what, ok, got) {
	console.log(`${ok ? "ok  " : "FAIL"}  ${what}${ok ? "" : `: got ${got}`}`);
	if (!ok) failed++;
	return ok;
}

function call(method, path, { headers = {}, body, secret = auth } = {}) {
	return fetch(base + path, { method, body, headers: { ...secret, ...headers }, redirect: "error", signal: AbortSignal.timeout(TIMEOUT) });
}

async function status(what, want, ...args) {
	const res = await call(...args);
	check(`${what}: ${want}`, res.status === want, res.status);
	return res;
}

async function objects() {
	const o = `/v1/o/${dir}/`;
	const create = { "if-none-match": "*" };
	const etag = (await status("PUT of a new object", 200, "PUT", `${o}a`, { headers: create, body: "first" })).headers.get("etag");
	check("PUT gives a strong ETag", /^"[^"]+"$/.test(etag ?? ""), etag);
	// R2 takes about one write a second to a key and answers more with an error (the relay: 500)
	await new Promise((resolve) => setTimeout(resolve, 1500));
	await status("PUT of the same object with If-None-Match: *", 412, "PUT", `${o}a`, { headers: create, body: "second" });

	const got = await status("GET", 200, "GET", `${o}a`);
	const text = await got.text();
	check("the first creator's bytes stayed", text === "first", JSON.stringify(text));
	check("GET gives the ETag of the PUT", got.headers.get("etag") === etag, got.headers.get("etag"));
	await status("GET with that ETag", 304, "GET", `${o}a`, { headers: { "if-none-match": etag } });
	await status("GET of nothing", 404, "GET", `${o}none`);

	const race = await Promise.all([1, 2, 3, 4].map((n) => call("PUT", `${o}race`, { headers: create, body: `creator ${n}` })));
	const codes = race.map((r) => r.status).sort();
	check("of four creators at once one wins", codes[0] === 200 && codes.slice(1).every((c) => c === 412 || c === 500), codes.join(" "));

	const big = randomBytes(5 << 20);
	await status("PUT of 5 MiB", 200, "PUT", `${o}big`, { body: big });
	const back = Buffer.from(await (await call("GET", `${o}big`)).arrayBuffer());
	check("5 MiB come back the same", back.equals(big), `${back.length} bytes`);

	const list = await (await status("LIST", 200, "GET", `/v1/l/${dir}/`)).text();
	check("LIST has the names, sizes and ETags", list.startsWith(`a\t5\t${etag}\nbig\t${big.length}\t`) && list.split("\n").length === 4, JSON.stringify(list));
	const page = await call("GET", `/v1/l/${dir}/?limit=1`);
	const cursor = page.headers.get("relay-cursor");
	if (check("a short page of LIST has a cursor", cursor, cursor)) {
		const next = await (await call("GET", `/v1/l/${dir}/?limit=1&cursor=${cursor}`)).text();
		check("the cursor gives the next page", next.startsWith("big\t"), JSON.stringify(next));
	}
}

async function realtime() {
	const ws = new WebSocket(`${base.replace(/^http/, "ws")}/v1/ws`, { headers: auth });
	const queue = [];
	let wake = () => {};
	const push = (m) => (queue.push(m), wake());
	ws.onopen = () => push("(open)");
	ws.onmessage = (e) => push(e.data);
	ws.onerror = () => push("(error)");
	ws.onclose = () => push("(closed)");
	const next = async () => {
		const end = Date.now() + TIMEOUT;
		while (!queue.length) {
			if (Date.now() >= end) return "(nothing)";
			await new Promise((resolve) => {
				const t = setTimeout(resolve, end - Date.now());
				wake = () => (clearTimeout(t), resolve());
			});
		}
		return queue.shift();
	};
	try {
		let m = await next();
		if (!check("the WebSocket opens", m === "(open)", m)) return;
		ws.send("ping");
		m = await next();
		check("ping is answered with pong", m === "pong", m);
		const start = Date.now();
		await status("notify", 204, "POST", "/v1/notify", { body: '{"from":"check"}' });
		m = await next();
		check(`the poke arrives (${Date.now() - start} ms)`, m === '{"type":"poke","from":"check"}', m);
	} finally {
		ws.close();
	}
}

try {
	await status("LIST without the secret", 401, "GET", "/v1/l/", { secret: {} });
	await status("LIST with a wrong secret", 401, "GET", "/v1/l/", { secret: { authorization: `Bearer ${"0".repeat(64)}` } });
	const res = await status("LIST with the secret", 200, "GET", "/v1/l/");
	if (res.status === 200) {
		try {
			await objects();
		} finally {
			for (const name of ["a", "race", "big"]) await status(`DELETE ${name}`, 204, "DELETE", `/v1/o/${dir}/${name}`);
		}
		const left = await (await call("GET", `/v1/l/${dir}/`)).text();
		check("nothing is left", left === "", JSON.stringify(left));
		await realtime();
	}
} catch (err) {
	check("the relay answers", false, err.cause?.message ?? err.message);
}
console.log(failed ? `${failed} failed` : "the relay works as docs/relay.md says");
process.exitCode = failed ? 1 : 0;
