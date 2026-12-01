import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';
import test from 'node:test';

async function source(name) {
  const text = await readFile(new URL(`web/${name}.js`, import.meta.url), 'utf8');
  return import(`data:text/javascript;base64,${Buffer.from(text).toString('base64')}`);
}
const { Network } = await source('network');
const { Board, rgbFrame, readBytes } = await source('board');

function event(type, id, payload) {
  const bytes = new Uint8Array(9 + payload.length);
  const view = new DataView(bytes.buffer);
  view.setUint32(0, 5 + payload.length, true);
  bytes[4] = type;
  view.setUint32(5, id, true);
  bytes.set(payload, 9);
  return bytes;
}

test('HTTP forwarding acknowledges incoming NAT flows and preserves host IDs through reset', () => {
  const calls = [], sent = [];
  let pending = new Uint8Array();
  const emu = {
    net_tcp_connect: port => { assert.equal(port, 80); return 7; },
    net_tcp_opened: (...args) => calls.push(args),
    net_event_drain: () => { const result = pending; pending = new Uint8Array(); return result; },
    restart: () => { pending = event(3, 7, [1]); },
  };
  const network = new Network(emu, message => sent.push(message), assert.fail);
  network.receive({ type: 'accept', id: 0x80000001, port: 80 });
  assert.deepEqual(calls, [[7, true]]);
  pending = event(2, 7, [72, 84, 84, 80]);
  network.poll();
  assert.deepEqual(sent[0], { type: 'data', id: 0x80000001, data: [72, 84, 84, 80] });
  network.restart();
  assert.deepEqual(sent[1], { type: 'close', id: 0x80000001, abort: true });
  assert.equal(network.hostToGuest.size, 0);
});

test('completed HTTP flows release mappings only after both FINs in either order', () => {
  for (const guestFirst of [true, false]) {
    const sent = [], received = [];
    let pending = new Uint8Array();
    const emu = {
      net_tcp_connect: () => 7,
      net_tcp_opened: () => {},
      net_tcp_send: (_id, bytes) => received.push([...bytes]),
      net_tcp_close: (id, abort) => received.push([id, abort]),
      net_event_drain: () => { const result = pending; pending = new Uint8Array(); return result; },
    };
    const network = new Network(emu, message => sent.push(message), assert.fail);
    const host = 0x80000001;
    network.receive({ type: 'accept', id: host, port: 80 });
    network.receive({ type: 'data', id: host, data: [1, 2, 3] });
    network.receive({ type: 'close', id: host, abort: false });
    if (guestFirst) pending = new Uint8Array([...event(2, 7, [42]), ...event(3, 7, [0])]);
    network.poll();
    assert.deepEqual(received, [[1, 2, 3]]);
    assert.equal(network.hostToGuest.get(host), 7);
    if (guestFirst) {
      assert.deepEqual(sent.slice(-2), [
        { type: 'data', id: host, data: [42] }, { type: 'close', id: host, abort: false },
      ]);
    }
    network.poll();
    assert.deepEqual(received, [[1, 2, 3], [7, false]]);
    if (!guestFirst) {
      assert.equal(network.hostToGuest.get(host), 7);
      pending = new Uint8Array([...event(2, 7, [42]), ...event(3, 7, [0])]);
      network.poll();
      assert.deepEqual(sent.slice(-2), [
        { type: 'data', id: host, data: [42] }, { type: 'close', id: host, abort: false },
      ]);
    }
    assert.equal(network.hostToGuest.size, 0);
    assert.equal(network.guestToHost.size, 0);
    assert.equal(network.pending.size, 0);
  }
});

test('host abort drops incoming HTTP flow mappings and queued data', () => {
  const calls = [];
  const network = new Network({
    net_tcp_connect: () => 7,
    net_tcp_opened: () => {},
    net_tcp_close: (...args) => calls.push(args),
    net_event_drain: () => new Uint8Array(),
  }, assert.fail, assert.fail);
  network.receive({ type: 'accept', id: 0x80000001, port: 80 });
  network.receive({ type: 'data', id: 0x80000001, data: [1] });
  network.receive({ type: 'close', id: 0x80000001, abort: true });
  assert.deepEqual(calls, [[7, true]]);
  assert.equal(network.pending.size, 0);
  assert.equal(network.hostToGuest.size, 0);
  assert.equal(network.guestToHost.size, 0);
});

test('repeated completed HTTP flows do not accumulate mappings', () => {
  let pending = new Uint8Array();
  const network = new Network({
    net_tcp_connect: () => 7,
    net_tcp_opened: () => {},
    net_tcp_close: () => {},
    net_event_drain: () => { const result = pending; pending = new Uint8Array(); return result; },
  }, () => {}, assert.fail);
  for (let i = 1; i <= 25; i++) {
    const host = 0x80000000 + i;
    network.receive({ type: 'accept', id: host, port: 80 });
    network.receive({ type: 'close', id: host, abort: false });
    network.poll();
    pending = event(3, 7, [0]);
    network.poll();
    assert.equal(network.hostToGuest.size, 0);
    assert.equal(network.guestToHost.size, 0);
  }
});

test('UDP injection preserves datagram bytes and source endpoint', () => {
  let received;
  const sent = [];
  const network = new Network({ net_event_drain: () => new Uint8Array(),
    net_udp_send: (...args) => { received = args; } }, message => sent.push(message), assert.fail);
  network.receive({ type: 'udp', port: 10110, ip: '192.168.1.25', sourcePort: 10111, data: [16, 2, 255] });
  network.poll();
  assert.deepEqual(received, [10110, new Uint8Array([192, 168, 1, 25]), 10111, new Uint8Array([16, 2, 255])]);
  assert.deepEqual(sent, [{ type: 'udp-credit' }]);
});

test('firmware DNS queries and replies preserve UDP ports without using NMEA packet credits', () => {
  const query = [123, 45, 1, 0, 0, 1, 0, 0, 0, 0, 0, 0];
  const bytes = new Uint8Array(13 + query.length);
  const view = new DataView(bytes.buffer);
  view.setUint32(0, bytes.length - 4, true);
  bytes[4] = 4;
  view.setUint16(5, 53910, true);
  bytes.set([192, 168, 4, 1], 7);
  view.setUint16(11, 53, true);
  bytes.set(query, 13);
  const sent = [], received = [];
  const network = new Network({ net_event_drain: () => bytes,
    net_udp_send: (...args) => received.push(args) }, message => sent.push(message), assert.fail);
  network.poll();
  assert.deepEqual(sent, [{ type: 'dns', port: 53910, ip: '192.168.4.1', data: query }]);
  network.receive({ type: 'dns-result', port: 53910, ip: '192.168.4.1', data: [123, 45, 129, 128] });
  assert.deepEqual(received, [[53910, new Uint8Array([192, 168, 4, 1]), 53,
    new Uint8Array([123, 45, 129, 128])]]);
  assert.equal(sent.length, 1);
});

test('network input before guest WiFi initialization does not stop firmware boot', () => {
  const sent = [], warnings = [];
  const notReady = () => { throw new Error('the guest has sent no frame yet'); };
  const emu = { net_tcp_connect: notReady, net_udp_send: notReady,
    net_event_drain: () => new Uint8Array() };
  const network = new Network(emu, message => sent.push(message), message => warnings.push(message));
  network.receive({ type: 'accept', id: 0x80000001, port: 80 });
  network.receive({ type: 'data', id: 0x80000001, data: [1, 2, 3] });
  network.receive({ type: 'udp', port: 10110, ip: '127.0.0.1', sourcePort: 10111, data: [1] });
  network.poll();
  assert.deepEqual(sent, [
    { type: 'close', id: 0x80000001, abort: true }, { type: 'udp-credit' },
  ]);
  assert.equal(network.pending.size, 0);
  assert.equal(warnings.length, 2);
  emu.net_tcp_connect = () => 7;
  emu.net_tcp_opened = () => {};
  network.receive({ type: 'accept', id: 0x80000002, port: 80 });
  assert.equal(warnings.at(-1), '');
  emu.net_tcp_connect = () => { throw new Error('unexpected NAT failure'); };
  assert.throws(() => network.receive({ type: 'accept', id: 0x80000003, port: 80 }), /unexpected NAT failure/);
});

test('reset discards queued UDP and releases host packet credits', () => {
  const sent = [];
  const network = new Network({ net_event_drain: () => new Uint8Array(), restart: () => {} },
    message => sent.push(message), assert.fail);
  network.receive({ type: 'udp', data: [1] });
  network.receive({ type: 'udp', data: [2] });
  network.restart();
  assert.equal(network.pendingUdp.length, 0);
  assert.deepEqual(sent, [{ type: 'udp-credit' }, { type: 'udp-credit' }]);
});

test('host TCP bytes are credited only after being handed to the emulator', () => {
  const calls = [];
  const network = new Network({ net_event_drain: () => new Uint8Array(),
    net_tcp_send: (id, bytes) => calls.push(['received', id, Array.from(bytes)]) },
  message => calls.push(message), assert.fail);
  network.receive({ type: 'data', id: 8, data: [1, 2, 3] });
  assert.deepEqual(calls, []);
  network.poll();
  assert.deepEqual(calls, [
    ['received', 8, [1, 2, 3]], { type: 'credit', id: 8, bytes: 3 },
  ]);
});

test('TCP upload chunks yield to firmware and FIN stays behind all queued bytes', () => {
  const received = [], credits = [];
  const network = new Network({
    net_event_drain: () => new Uint8Array(),
    net_tcp_send: (_id, bytes) => received.push(bytes.length),
    net_tcp_close: () => received.push('FIN'),
  }, message => credits.push(message.bytes), assert.fail);
  network.receive({ type: 'data', id: 9, data: new Uint8Array(9000) });
  network.receive({ type: 'close', id: 9, abort: false });
  for (let turn = 0; turn < 4; turn++) network.poll();
  assert.deepEqual(received, [4096, 4096, 808, 'FIN']);
  assert.deepEqual(credits, [4096, 4096, 808]);
});

test('GT911 maps upright pointer input through panel rotation and little-endian coordinates', () => {
  const board = Object.create(Board.prototype);
  board.devices = new Map([[0x5d, { bytes: new Uint8Array(65536), pointer: 0 }]]);
  board.emu = { gpio_set_input: () => {} };
  board.touch(true, 350, 125);
  const read = (address, count) => board.transact({
    addr: 0x5d, write: new Uint8Array([address >> 8, address & 255]), readLen: count,
  });
  assert.deepEqual(Array.from(read(0x814e, 6)), [0x81, 0, 129, 0, 98, 1]);
  board.touch(false, 350, 125);
  assert.deepEqual(Array.from(read(0x814e, 1)), [0x80]);
});

test('held touches are refreshed on virtual time even without co-simulation clock publications', () => {
  const board = Object.create(Board.prototype);
  let time = 0;
  board.devices = new Map([0x51, 0x5d].map(address =>
    [address, { bytes: new Uint8Array(65536), pointer: 0 }]));
  board.emu = { cycles: () => time, cycles_per_us: () => 1,
    gpio_set_input: () => {}, cosim_service: () => {}, cosim_take_outbound: () => [] };
  board.lastTouch = -1;
  board.touch(true, 50, 100);
  board.devices.get(0x5d).bytes[0x814e] = 0; // Firmware acknowledged the sample.
  time = 20000;
  board.pump();
  assert.equal(board.devices.get(0x5d).bytes[0x814e], 0x81);
});

test('PCF85063 exposes host UTC using the firmware year epoch across New Year', t => {
  t.mock.timers.enable({ apis: ['Date'], now: Date.UTC(2026, 11, 31, 23, 59, 59) });
  const board = Object.create(Board.prototype);
  let time = 20000;
  board.devices = new Map([0x51, 0x5d].map(address =>
    [address, { bytes: new Uint8Array(65536), pointer: 0 }]));
  board.emu = { cycles: () => time, cycles_per_us: () => 1,
    gpio_set_input: () => {}, cosim_service: () => {}, cosim_take_outbound: () => [] };
  board.lastTouch = -1;
  const readClock = () => {
    board.pump();
    board.transact({ addr: 0x51, write: new Uint8Array([4]), readLen: 0 });
    return Array.from(board.transact({ addr: 0x51, write: new Uint8Array(), readLen: 7 }));
  };
  assert.deepEqual(readClock(), [0x59, 0x59, 0x23, 0x31, 4, 0x12, 0x56]);
  t.mock.timers.tick(1000);
  time += 20000;
  assert.deepEqual(readClock(), [0, 0, 0, 1, 5, 1, 0x57]);
});

test('RGB DMA decoding joins odd descriptor boundaries and rotates the physical panel', () => {
  const words = new Map([[0x6003f0a8, 5], [0x6003f080, 0x80000]]);
  const pixels = new Uint8Array(480 * 480 * 2);
  pixels.set([0, 248]); // Red first pixel, shown at bottom right.
  pixels.set([224, 7], pixels.length - 2); // Green last pixel, shown at top left.
  let offset = 0, descriptor = 0x3fc80000;
  while (offset < pixels.length) {
    const count = Math.min(4095, pixels.length - offset);
    words.set(descriptor, count << 12);
    words.set(descriptor + 4, 0x3d000000 + offset);
    words.set(descriptor + 8, descriptor + 12);
    offset += count;
    descriptor += 12;
  }
  const lengths = [];
  const emu = { read_memory: (address, size) => {
    lengths.push(size);
    if (address >= 0x3d000000 && address < 0x3e000000) {
      return pixels.slice(address - 0x3d000000, address - 0x3d000000 + Math.min(size, 4096));
    }
    const data = new Uint8Array(4);
    new DataView(data.buffer).setUint32(0, words.get(address) ?? 0, true);
    return data;
  } };
  const frame = rgbFrame(emu);
  assert.deepEqual(Array.from(frame.slice(0, 4)), [0, 255, 0, 255]);
  assert.deepEqual(Array.from(frame.slice(-4)), [255, 0, 0, 255]);
  assert.equal(readBytes(emu, 0x3d000000, 8193).length, 8193);
  assert.ok(lengths.every(length => length <= 4096));
});
