import assert from 'node:assert/strict';
import test from 'node:test';
import { KnobBoard, KnobPanel, SIZE } from './web/knob-board.js';

function inputs() {
  let time = 0;
  const board = Object.create(KnobBoard.prototype);
  const pins = new Map();
  board.emu = {
    cycles: () => time * 1000, cycles_per_us: () => 1,
    gpio_set_input: (pin, high) => pins.set(pin, high),
    cosim_service() {}, cosim_take_outbound: () => [],
  };
  board.resetInputs();
  return { board, pins, at: ms => { time = ms; board.pump(); } };
}

test('QSPI windows decode actual RGB565 data across split DMA transfers', () => {
  const panel = new KnobPanel();
  const tx = (bytes, txLines, csKeepActive) =>
    panel.transfer({ tx: Uint8Array.from(bytes), txLines, csKeepActive, rxLen: 0 });
  tx([0x02, 0, 0x2a, 0], 1, true);
  tx([0, 2, 0, 3], 1, false);
  tx([0x02, 0, 0x2b, 0], 1, true);
  tx([0, 1, 0, 2], 1, false);
  tx([0x32, 0, 0x2c, 0], 1, true);
  tx([0xf8, 0, 0x07], 4, true);
  tx([0xe0, 0, 0x1f, 0xff, 0xff], 4, false);
  const frame = panel.frame();
  const pixel = (x, y) => [...frame.slice((y * SIZE + x) * 4, (y * SIZE + x + 1) * 4)];
  assert.deepEqual(pixel(2, 1), [255, 0, 0, 255]);
  assert.deepEqual(pixel(3, 1), [0, 255, 0, 255]);
  assert.deepEqual(pixel(2, 2), [0, 0, 255, 255]);
  assert.deepEqual(pixel(3, 2), [255, 255, 255, 255]);
  assert.deepEqual(pixel(4, 1), [0, 0, 0, 255]);
  assert.equal(panel.frame(), null);
});

test('short touch delivers separate press and release IRQs and split I2C reads', () => {
  const { board, pins, at } = inputs();
  const read = (write, readLen) =>
    [...board.transact({ addr: 0x15, write: Uint8Array.from(write), readLen })];
  board.touch(true, 20, 81);
  board.touch(false, 20, 81);
  at(0);
  assert.equal(pins.get(9), false);
  assert.deepEqual(read([2], 4), [1, 1, 83, 1]);
  assert.deepEqual(read([], 1), [22]);
  at(2);
  assert.equal(pins.get(9), true);
  at(24);
  assert.equal(pins.get(9), false);
  assert.deepEqual(read([2], 5), [0, 65, 83, 1, 22]);
});

test('drag reports updated coordinates with the encoding accepted by stock firmware', () => {
  const { board, at } = inputs();
  board.touch(true, 180, 350);
  at(0);
  board.touch(true, 180, 70);
  at(24);
  const sample = board.transact({ addr: 0x15, write: Uint8Array.of(2), readLen: 5 });
  assert.deepEqual([...sample], [1, 0, 179, 1, 33]);
});

test('encoder queues both directions as opposing, paced quadrature on the S3 pins', () => {
  const { board, pins, at } = inputs();
  board.turn(1);
  board.turn(-1);
  const levels = ms => { at(ms); return [Number(pins.get(8)), Number(pins.get(7))].join(''); };
  assert.equal(levels(0), '01');
  assert.equal(levels(11), '01');
  assert.deepEqual([12, 24, 36, 48, 60, 72, 84].map(levels),
    ['00', '10', '11', '10', '00', '01', '11']);
});
