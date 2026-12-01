#!/usr/bin/env node
// Collab Presence relay: lets two editors meet over the internet without opening any port on their side.
//
// Every editor connects OUT to the relay, so NAT and firewalls don't matter. The relay never reads the
// session traffic, it only pairs sockets by session code and copies bytes both ways.
//
// Each connection starts with one frame, same framing as the plugin ([uint32 LE length][UTF-8 JSON]):
//
//   {"type":"relay_host","code":C,"version":1}    host control link. Relay answers relay_ok or reject.
//                                                  Then, per guest: {"type":"relay_guest","ticket":T}
//                                                  Pings both ways: {"type":"relay_ping"}
//   {"type":"relay_join","code":C}                guest. If no host has this code: reject, close.
//                                                  Otherwise held until the host's accept, then piped.
//   {"type":"relay_accept","code":C,"ticket":T}   host, one new link per guest. Piped to that guest.
//
// After pairing, the guest's own hello/welcome flow runs end to end through the pipe, unchanged.
//
// Usage: node collab-relay.js [--port 7780] [--host 0.0.0.0]

'use strict';

const net = require('net');
const crypto = require('crypto');

const args = process.argv.slice(2);
const arg = (name, fallback) => {
	const i = args.indexOf(name);
	return i >= 0 && args[i + 1] ? args[i + 1] : fallback;
};

const PORT = Number(arg('--port', process.env.COLLAB_RELAY_PORT || 7780));
const HOST = arg('--host', process.env.COLLAB_RELAY_HOST || '0.0.0.0');
const QUIET = args.includes('--quiet');

const RELAY_VERSION = 1;
const MAX_HANDSHAKE_BYTES = 4096;		// the first frame is tiny
const HANDSHAKE_TIMEOUT_MS = 10_000;	// to send the first frame
const PAIR_TIMEOUT_MS = 10_000;			// for the host to answer a guest
const HOST_IDLE_TIMEOUT_MS = 60_000;	// control link silent this long = gone (host pings every 10 s)
const MAX_PENDING_BYTES = 1 << 20;		// guest data held before pairing (its hello)
const MAX_SESSIONS = 500;
const MAX_GUESTS_PER_SESSION = 7;		// plugin limit: 8 participants
const MAX_CONNECTIONS_PER_IP = 32;
const CODE_RE = /^[A-Z0-9]{4,32}$/;

const log = (...m) => { if (!QUIET) console.log(new Date().toISOString(), ...m); };

/** code -> { control: Socket, guests: Map<ticket, { socket, pending: Buffer[], timer }>, paired: number } */
const sessions = new Map();
const perIp = new Map();

function frame(obj) {
	const body = Buffer.from(JSON.stringify(obj), 'utf8');
	const head = Buffer.alloc(4);
	head.writeUInt32LE(body.length, 0);
	return Buffer.concat([head, body]);
}

/** Pops one frame; null if incomplete, throws if invalid. */
function popFrame(state) {
	if (state.buf.length < 4) return null;
	const len = state.buf.readUInt32LE(0);
	if (len === 0 || len > MAX_HANDSHAKE_BYTES) throw new Error('bad frame size');
	if (state.buf.length < 4 + len) return null;
	const json = state.buf.subarray(4, 4 + len).toString('utf8');
	state.buf = state.buf.subarray(4 + len);
	const msg = JSON.parse(json);
	if (!msg || typeof msg !== 'object' || typeof msg.type !== 'string') throw new Error('bad message');
	return msg;
}

/** Sends a plugin "reject" (the guest shows its reason) and closes gracefully. */
function reject(socket, reason, kind = 'relay') {
	if (!socket.destroyed) {
		socket.end(frame({ type: 'reject', source: 'relay', kind, reason }));
		setTimeout(() => socket.destroy(), 2000).unref();
	}
}

function normCode(code) {
	return typeof code === 'string' ? code.toUpperCase() : '';
}

function handleHost(socket, msg, state) {
	const code = normCode(msg.code);
	if (!CODE_RE.test(code)) return reject(socket, 'invalid session code');
	if (msg.version !== RELAY_VERSION) return reject(socket, `relay protocol ${RELAY_VERSION} expected, update the plugin`, 'version');
	if (sessions.has(code)) return reject(socket, 'this session code is already in use on the relay, host again');
	if (sessions.size >= MAX_SESSIONS) return reject(socket, 'the relay is full, try again later');

	const session = { control: socket, guests: new Map(), paired: 0 };
	sessions.set(code, session);
	state.role = 'host';
	socket.setTimeout(HOST_IDLE_TIMEOUT_MS);
	socket.write(frame({ type: 'relay_ok', version: RELAY_VERSION }));
	log(`session ${code} opened by ${state.ip} (${sessions.size} open)`);

	// Control link after registration: only pings
	const onControlData = () => {
		try {
			let m;
			while ((m = popFrame(state))) {
				if (m.type === 'relay_ping') socket.write(frame({ type: 'relay_ping' }));
			}
		} catch {
			socket.destroy();
		}
	};
	state.onData = onControlData;

	socket.on('close', () => {
		if (sessions.get(code) !== session) return;
		sessions.delete(code);
		for (const guest of session.guests.values()) {
			clearTimeout(guest.timer);
			reject(guest.socket, 'the host closed the session', 'code');
		}
		log(`session ${code} closed (${sessions.size} open)`);
	});
}

function handleJoin(socket, msg, state) {
	const code = normCode(msg.code);
	const session = sessions.get(code);
	if (!session) return reject(socket, 'no session with this code on the relay (closed, or wrong link?)', 'code');
	if (session.guests.size + session.paired >= MAX_GUESTS_PER_SESSION) return reject(socket, 'the session is full', 'full');

	const ticket = crypto.randomBytes(16).toString('hex');
	// Whatever the guest already sent after its join frame (its hello) waits for the pairing
	const guest = { socket, state, pending: state.buf.length ? [state.buf] : [], pendingBytes: state.buf.length, timer: null };
	state.buf = Buffer.alloc(0);
	state.role = 'guest';
	socket.setTimeout(0);	// the pairing timer below takes over
	state.onData = (chunk) => {
		guest.pendingBytes += chunk.length;
		if (guest.pendingBytes > MAX_PENDING_BYTES) return socket.destroy();
		guest.pending.push(chunk);
	};
	guest.timer = setTimeout(() => {
		session.guests.delete(ticket);
		reject(socket, 'the host did not answer through the relay', 'relay');
	}, PAIR_TIMEOUT_MS);
	socket.on('close', () => {
		clearTimeout(guest.timer);
		session.guests.delete(ticket);
	});

	session.guests.set(ticket, guest);
	session.control.write(frame({ type: 'relay_guest', ticket }));
	log(`session ${code}: guest from ${state.ip} waiting`);
}

function handleAccept(socket, msg, state) {
	const code = normCode(msg.code);
	const session = sessions.get(code);
	const guest = session && typeof msg.ticket === 'string' ? session.guests.get(msg.ticket) : null;
	if (!guest || guest.socket.destroyed) return socket.destroy();

	clearTimeout(guest.timer);
	session.guests.delete(msg.ticket);
	session.paired++;
	state.role = 'pipe';
	guest.state.role = 'pipe';

	const g = guest.socket;
	const h = socket;
	// Guest bytes held so far, then whatever the host side already sent after its accept frame
	g.removeAllListeners('data');
	h.removeAllListeners('data');
	for (const chunk of guest.pending) h.write(chunk);
	if (state.buf.length) g.write(state.buf);
	state.buf = Buffer.alloc(0);

	// Half-close aware: the plugin closes gracefully (shutdown write, drain), keep that working end to end
	g.pipe(h);
	h.pipe(g);
	g.setTimeout(0);
	h.setTimeout(0);
	const onError = () => { g.destroy(); h.destroy(); };
	g.on('error', onError);
	h.on('error', onError);
	let closed = 0;
	const onClose = () => {
		g.destroy(); h.destroy();
		if (++closed === 1) session.paired--;
	};
	g.on('close', onClose);
	h.on('close', onClose);
	log(`session ${code}: guest paired (${session.paired} connected)`);
}

const server = net.createServer({ allowHalfOpen: true }, (socket) => {
	const ip = socket.remoteAddress || '?';
	const count = (perIp.get(ip) || 0) + 1;
	perIp.set(ip, count);
	socket.on('close', () => {
		const n = (perIp.get(ip) || 1) - 1;
		n > 0 ? perIp.set(ip, n) : perIp.delete(ip);
	});
	socket.on('error', () => {});
	if (count > MAX_CONNECTIONS_PER_IP) return socket.destroy();

	socket.setNoDelay(true);
	socket.setKeepAlive(true, 30_000);
	socket.setTimeout(HANDSHAKE_TIMEOUT_MS);
	socket.on('timeout', () => socket.destroy());
	// A peer that half-closes before being paired is done
	socket.on('end', () => { if (state.role !== 'pipe') socket.end(); });

	const state = { ip, buf: Buffer.alloc(0), role: null, onData: null };
	state.onData = () => {
		let msg;
		try {
			msg = popFrame(state);
		} catch {
			return socket.destroy();
		}
		if (!msg) {
			if (state.buf.length > MAX_HANDSHAKE_BYTES + 4) socket.destroy();
			return;
		}
		if (msg.type === 'relay_host') handleHost(socket, msg, state);
		else if (msg.type === 'relay_join') handleJoin(socket, msg, state);
		else if (msg.type === 'relay_accept') handleAccept(socket, msg, state);
		else reject(socket, 'this address is a Collab Presence relay: use a udcollab://relay@... link');
		// Host frames that came in the same packet as relay_host
		if (state.role === 'host' && state.buf.length) state.onData(Buffer.alloc(0));
	};
	socket.on('data', (chunk) => {
		if (state.role === 'pipe') return;
		if (state.role === 'guest') return state.onData(chunk);
		state.buf = Buffer.concat([state.buf, chunk]);
		state.onData(chunk);
	});
});

server.on('error', (err) => {
	console.error(err.message);
	process.exit(1);
});
server.listen(PORT, HOST, () => log(`Collab Presence relay listening on ${HOST}:${PORT}`));

const shutdown = () => {
	server.close(() => process.exit(0));
	setTimeout(() => process.exit(0), 1000).unref();
};
process.on('SIGINT', shutdown);
process.on('SIGTERM', shutdown);
