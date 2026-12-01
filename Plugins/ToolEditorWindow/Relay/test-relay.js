#!/usr/bin/env node
// Self-test for collab-relay.js: starts a relay on a free port and plays host + guests against it.
// Usage: node test-relay.js
'use strict';

const net = require('net');
const path = require('path');
const { spawn } = require('child_process');
const assert = require('assert');

const PORT = 47000 + Math.floor(Math.random() * 1000);

function frame(obj) {
	const body = Buffer.from(JSON.stringify(obj), 'utf8');
	const head = Buffer.alloc(4);
	head.writeUInt32LE(body.length, 0);
	return Buffer.concat([head, body]);
}

/** A client that collects frames; mirrors the plugin's FCollabTcpConnection. */
function client() {
	const socket = net.connect({ port: PORT, host: '127.0.0.1', allowHalfOpen: true });
	let buf = Buffer.alloc(0);
	const frames = [];
	const waiters = [];
	let ended = false;
	socket.on('data', (chunk) => {
		buf = Buffer.concat([buf, chunk]);
		while (buf.length >= 4 && buf.length >= 4 + buf.readUInt32LE(0)) {
			const len = buf.readUInt32LE(0);
			frames.push(JSON.parse(buf.subarray(4, 4 + len).toString('utf8')));
			buf = buf.subarray(4 + len);
		}
		flush();
	});
	socket.on('end', () => { ended = true; flush(); });
	socket.on('close', () => { ended = true; flush(); });
	socket.on('error', () => {});
	function flush() {
		for (let i = waiters.length - 1; i >= 0; i--) {
			if (waiters[i].check()) waiters.splice(i, 1);
		}
	}
	return {
		socket,
		send: (obj) => socket.write(frame(obj)),
		/** Next frame (in order). */
		next(timeout = 3000) {
			return new Promise((resolve, reject) => {
				const timer = setTimeout(() => reject(new Error('timeout waiting for a frame')), timeout);
				const w = { check: () => {
					if (frames.length) { clearTimeout(timer); resolve(frames.shift()); return true; }
					if (ended) { clearTimeout(timer); reject(new Error('closed')); return true; }
					return false;
				} };
				if (!w.check()) waiters.push(w);
			});
		},
		ended(timeout = 3000) {
			return new Promise((resolve, reject) => {
				const timer = setTimeout(() => reject(new Error('timeout waiting for end')), timeout);
				const w = { check: () => { if (ended) { clearTimeout(timer); resolve(); return true; } return false; } };
				if (!w.check()) waiters.push(w);
			});
		},
	};
}

async function main() {
	const relay = spawn(process.execPath, [path.join(__dirname, 'collab-relay.js'), '--port', String(PORT), '--host', '127.0.0.1', '--quiet'], { stdio: 'inherit' });
	await new Promise((r) => setTimeout(r, 300));
	let failed = 0;
	const test = async (name, fn) => {
		try { await fn(); console.log(`ok   ${name}`); }
		catch (e) { failed++; console.log(`FAIL ${name}: ${e.message}`); }
	};

	await test('host registers', async () => {
		const host = client();
		host.send({ type: 'relay_host', code: 'abcd2345', version: 1 });
		assert.strictEqual((await host.next()).type, 'relay_ok');
		host.send({ type: 'relay_ping' });
		assert.strictEqual((await host.next()).type, 'relay_ping');
		host.socket.destroy();
	});

	await test('guest pairs, data flows both ways, half-close delivers the last message', async () => {
		const host = client();
		host.send({ type: 'relay_host', code: 'PAIR2345', version: 1 });
		assert.strictEqual((await host.next()).type, 'relay_ok');

		// Guest sends join + hello right away, like the plugin does
		const guest = client();
		guest.socket.write(Buffer.concat([frame({ type: 'relay_join', code: 'pair2345' }), frame({ type: 'hello', name: 'g' })]));

		const announce = await host.next();
		assert.strictEqual(announce.type, 'relay_guest');
		const link = client();
		link.send({ type: 'relay_accept', code: 'PAIR2345', ticket: announce.ticket });
		assert.deepStrictEqual(await link.next(), { type: 'hello', name: 'g' });

		link.send({ type: 'welcome', id: 1 });
		assert.deepStrictEqual(await guest.next(), { type: 'welcome', id: 1 });

		// Big message (bigger than a TCP packet) goes through intact
		const big = 'x'.repeat(3 * 1024 * 1024);
		guest.send({ type: 'edit', big });
		assert.strictEqual((await link.next(5000)).big.length, big.length);

		// Host closes gracefully: last message then FIN; guest gets both, can still answer before closing
		link.socket.end(frame({ type: 'bye' }));
		assert.deepStrictEqual(await guest.next(), { type: 'bye' });
		await guest.ended();
		guest.socket.end();
		await link.ended();
		host.socket.destroy();
	});

	await test('unknown code is refused with a reason', async () => {
		const guest = client();
		guest.send({ type: 'relay_join', code: 'NOPE2345' });
		const m = await guest.next();
		assert.strictEqual(m.type, 'reject');
		assert.match(m.reason, /no session/);
	});

	await test('duplicate host code is refused', async () => {
		const a = client();
		a.send({ type: 'relay_host', code: 'DUPE2345', version: 1 });
		assert.strictEqual((await a.next()).type, 'relay_ok');
		const b = client();
		b.send({ type: 'relay_host', code: 'DUPE2345', version: 1 });
		assert.strictEqual((await b.next()).type, 'reject');
		a.socket.destroy();
	});

	await test('host leaving rejects waiting guests and frees the code', async () => {
		const host = client();
		host.send({ type: 'relay_host', code: 'GONE2345', version: 1 });
		await host.next();
		const guest = client();
		guest.send({ type: 'relay_join', code: 'GONE2345' });
		await host.next();	// relay_guest, never accepted
		host.socket.destroy();
		assert.strictEqual((await guest.next()).type, 'reject');
		const again = client();
		again.send({ type: 'relay_host', code: 'GONE2345', version: 1 });
		assert.strictEqual((await again.next()).type, 'relay_ok');
		again.socket.destroy();
	});

	await test('forged ticket is dropped', async () => {
		const host = client();
		host.send({ type: 'relay_host', code: 'TICK2345', version: 1 });
		await host.next();
		const forged = client();
		forged.send({ type: 'relay_accept', code: 'TICK2345', ticket: '00'.repeat(16) });
		await forged.ended();
		host.socket.destroy();
	});

	await test('garbage is dropped', async () => {
		const c = client();
		c.socket.write(Buffer.from('GET / HTTP/1.1\r\n\r\n'));
		await c.ended();
	});

	relay.kill('SIGTERM');
	console.log(failed ? `${failed} test(s) failed` : 'All relay tests passed.');
	process.exit(failed ? 1 : 0);
}

main();
