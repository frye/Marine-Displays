import { CosimBoard } from './board.js';

export const SIZE = 360;
const TOUCH = 0x15;
const HAPTIC = 0x5a;
const TOUCH_IRQ = 9;
const ENCODER_A = 8;
const ENCODER_B = 7;
const CW = [1, 0, 2, 3];
const CCW = [2, 0, 1, 3];
const LEVEL5 = Uint8ClampedArray.from({ length: 32 }, (_, v) => v * 255 / 31);
const LEVEL6 = Uint8ClampedArray.from({ length: 64 }, (_, v) => v * 255 / 63);

export class KnobPanel {
  constructor() {
    this.rgba = new Uint8ClampedArray(SIZE * SIZE * 4);
    for (let i = 3; i < this.rgba.length; i += 4) this.rgba[i] = 255;
    this.columns = this.rows = [0, SIZE - 1];
  }

  transfer({ tx, txLines, csKeepActive, rxLen }) {
    // esp_lcd sends the four-byte opcode and the data as separate SPI transfers.
    if (txLines === 1 && tx.length === 4 && !csKeepActive &&
        (this.command === 0x2a || this.command === 0x2b)) {
      const range = [(tx[0] << 8) | tx[1], (tx[2] << 8) | tx[3]];
      if (this.command === 0x2a) this.columns = range;
      else this.rows = range;
    } else if (txLines === 1 && tx.length === 4 && tx[1] === 0 && tx[3] === 0 &&
        (tx[0] === 0x02 || tx[0] === 0x32 || tx[0] === 0x03)) {
      this.command = csKeepActive ? tx[2] : undefined;
      if (tx[0] === 0x32 && tx[2] === 0x2c) {
        this.x = this.columns[0];
        this.y = this.rows[0];
      }
    } else if (txLines === 4 && (this.command === 0x2c || this.command === 0x3c)) {
      this.writePixels(tx);
    }
    if (!csKeepActive) {
      this.command = undefined;
      this.highByte = undefined;
    }
    if (rxLen) return new Uint8Array(rxLen).fill(0xff);
  }

  writePixels(bytes) {
    for (const byte of bytes) {
      if (this.highByte === undefined) {
        this.highByte = byte;
        continue;
      }
      const color = (this.highByte << 8) | byte;
      this.highByte = undefined;
      if (this.y > this.rows[1]) break;
      if (this.x < SIZE && this.y < SIZE) {
        const offset = (this.y * SIZE + this.x) * 4;
        this.rgba[offset] = LEVEL5[color >> 11];
        this.rgba[offset + 1] = LEVEL6[(color >> 5) & 63];
        this.rgba[offset + 2] = LEVEL5[color & 31];
        this.dirty = true;
      }
      if (++this.x > this.columns[1]) {
        this.x = this.columns[0];
        this.y++;
      }
    }
  }

  frame() {
    if (!this.dirty) return null;
    this.dirty = false;
    return this.rgba.slice();
  }
}

export class KnobBoard extends CosimBoard {
  constructor(emu, proto) {
    super(emu, proto);
    this.resetInputs();
    this.register('waveshare-knob', [
      ...[TOUCH, HAPTIC].map(addr => ({ i2c: { addr, sclPin: 12, sdaPin: 11 } })),
      { spi: { csPin: 14, clkPin: 13, mosiPin: 15, misoPin: 16, wpPin: 17, hdPin: 18 } },
    ]);
  }

  resetInputs() {
    this.panel = new KnobPanel();
    this.devices = new Map([TOUCH, HAPTIC].map(addr => [addr, { bytes: new Uint8Array(256), pointer: 0 }]));
    this.devices.get(TOUCH).bytes[0xa7] = 0xb6;
    this.samples = [];
    this.turns = [];
    this.nextSample = this.nextPhase = this.irqUntil = 0;
    for (const pin of [TOUCH_IRQ, ENCODER_A, ENCODER_B]) this.emu.gpio_set_input(pin, true);
  }

  touch(pressed, x, y) {
    if (!Number.isFinite(x) || !Number.isFinite(y)) throw new Error('Invalid touch coordinates');
    // Stock firmware rotates CST816 coordinates 180 degrees relative to the LCD writes.
    const raw = n => SIZE - 1 - Math.max(0, Math.min(SIZE - 1, Math.round(n)));
    const last = this.samples.at(-1);
    const sample = { pressed, x: raw(x), y: raw(y) };
    if (last?.pressed === pressed && this.samples.length >= 2 &&
        this.samples.at(-2).pressed === pressed) this.samples[this.samples.length - 1] = sample;
    else this.samples.push(sample);
  }

  turn(direction) {
    if (direction !== 1 && direction !== -1) throw new Error('Invalid encoder direction');
    if (this.turns.length >= 32) return false;
    this.turns.push(...(direction === 1 ? CW : CCW));
    return true;
  }

  transact({ addr, write, readLen }) {
    const device = this.devices.get(addr);
    if (!device) throw new Error(`Unclaimed knob I2C device ${addr}`);
    if (write.length) {
      device.pointer = write[0];
      for (const byte of write.subarray(1)) device.bytes[device.pointer++ & 255] = byte;
    }
    return Uint8Array.from({ length: readLen }, () => device.bytes[device.pointer++ & 255]);
  }

  transferSpi(transfer) {
    return this.panel.transfer(transfer);
  }

  pump() {
    const ms = this.emu.cycles() / this.emu.cycles_per_us() / 1000;
    if (this.irqUntil && ms >= this.irqUntil) {
      this.emu.gpio_set_input(TOUCH_IRQ, true);
      this.irqUntil = 0;
    }
    if (this.samples.length && ms >= this.nextSample) {
      const { pressed, x, y } = this.samples.shift();
      // The stock driver uses the finger count for press/release and expects
      // coordinate bytes without event flags, including on the release sample.
      this.devices.get(TOUCH).bytes.set([+pressed, x >> 8, x & 255, y >> 8, y & 255], 2);
      this.emu.gpio_set_input(TOUCH_IRQ, false);
      this.irqUntil = ms + 2;
      this.nextSample = ms + 24;
    }
    if (this.turns.length && ms >= this.nextPhase) {
      const phase = this.turns.shift();
      this.emu.gpio_set_input(ENCODER_A, Boolean(phase & 2));
      this.emu.gpio_set_input(ENCODER_B, Boolean(phase & 1));
      this.nextPhase = ms + 12;
    }
    this.pumpBus();
  }
}
