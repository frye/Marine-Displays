export class CosimBoard {
  constructor(emu, proto) {
    this.emu = emu;
    this.Message = proto.esp_cosim.v1.EmulatorMessage;
    this.protocol = proto.esp_cosim.v1;
  }

  register(name, claims) {
    this.emu.cosim_attach(1000);
    this.send({ register: { protoVersion: this.protocol.ProtoVersion.PROTO_VERSION_CURRENT, name, claims } });
    this.pumpBus();
    if (!this.ready) throw new Error('Virtual board registration did not complete');
  }

  send(message) {
    this.emu.cosim_push_inbound('board', this.Message.encode(message).finish());
  }

  pumpBus() {
    this.emu.cosim_service();
    for (let frame; (frame = this.emu.cosim_take_outbound()).length;) {
      const length = new DataView(frame.buffer, frame.byteOffset).getUint16(0, true);
      const message = this.Message.decode(frame.subarray(2 + length));
      if (message.registerAck) {
        if (!message.registerAck.accepted) throw new Error(message.registerAck.rejectReason);
        this.ready = true;
      }
      if (message.busRequest) {
        const { correlationId, i2c, spi } = message.busRequest;
        if (i2c) {
          this.send({ busReply: { correlationId, ack: true, data: this.transact(i2c), op: 1 } });
        } else if (spi && this.transferSpi) {
          const data = this.transferSpi(spi);
          if (spi.rxLen) this.send({ busReply: { correlationId, ack: true, data, op: 2 } });
        } else throw new Error('Unexpected virtual board bus request');
      }
    }
  }
}

// Register-level devices on the Waveshare square board; the firmware keeps its drivers.
export class Board extends CosimBoard {
  constructor(emu, proto, version = 3) {
    super(emu, proto);
    this.version = version;
    this.expander = version === 4 ? 0x24 : 0x20;
    this.devices = new Map([this.expander, 0x51, 0x5d, 0x6b].map(address =>
      [address, { bytes: new Uint8Array(65536), pointer: 0 }]));
    this.devices.get(this.expander).bytes.set(version === 4 ? [0, 0, 0, 255, 255, 0] : [255, 255, 0, 255]);
    this.devices.get(0x5d).bytes.set([0x39, 0x31, 0x31], 0x8140);
    this.devices.get(0x6b).bytes[0] = 5;
    this.pressed = false;
    this.x = this.y = 0;
    this.lastTouch = -1;
    this.register('waveshare-board', [...this.devices.keys()].map(addr =>
      ({ i2c: { addr, sclPin: 7, sdaPin: 15 } })));
    this.pump();
  }

  get backlight() {
    const bytes = this.devices.get(this.expander).bytes;
    return this.version === 4 ? (255 - bytes[5]) / 255 : Number(Boolean(bytes[1] & 2));
  }

  touch(pressed, x, y) {
    if (!Number.isFinite(x) || !Number.isFinite(y)) throw new Error('Invalid touch coordinates');
    this.pressed = pressed;
    // LVGL rotates raw GT911 coordinates 180 degrees, like the mounted panel.
    this.x = 479 - Math.max(0, Math.min(479, Math.round(x)));
    this.y = 479 - Math.max(0, Math.min(479, Math.round(y)));
    this.publishTouch();
  }

  publishTouch() {
    const bytes = this.devices.get(0x5d).bytes;
    bytes[0x814e] = 0x80 | Number(this.pressed);
    bytes.set([0, this.x & 255, this.x >> 8, this.y & 255, this.y >> 8, 20, 0, 0], 0x814f);
    this.emu.gpio_set_input(16, !this.pressed);
  }

  transact(transaction) {
    const dev = this.devices.get(transaction.addr);
    if (!dev) throw new Error(`Unclaimed I2C device ${transaction.addr}`);
    const width = transaction.addr === 0x5d ? 2 : 1;
    if (transaction.write.length) {
      if (transaction.write.length < width) throw new Error('Incomplete I2C register address');
      dev.pointer = width === 2 ? (transaction.write[0] << 8) | transaction.write[1] : transaction.write[0];
      for (const byte of transaction.write.subarray(width)) dev.bytes[dev.pointer++ & 65535] = byte;
    }
    const data = new Uint8Array(transaction.readLen);
    for (let i = 0; i < data.length; i++) data[i] = dev.bytes[dev.pointer++ & 65535];
    return data;
  }

  pump() {
    const now = this.emu.cycles() / this.emu.cycles_per_us() * 1000;
    if (now - this.lastTouch >= 20000000 || now < this.lastTouch) {
      this.lastTouch = now;
      this.publishTouch();
      const date = new Date();
      const bcd = n => ((Math.floor(n / 10) << 4) | (n % 10));
      this.devices.get(0x51).bytes.set([
        bcd(date.getUTCSeconds()), bcd(date.getUTCMinutes()), bcd(date.getUTCHours()),
        bcd(date.getUTCDate()), date.getUTCDay(), bcd(date.getUTCMonth() + 1),
        // RTC_PCF85063.h interprets the year register relative to 1970.
        bcd((date.getUTCFullYear() - 1970) % 100),
      ], 4);
    }
    this.pumpBus();
  }
}

export function word(emu, address) {
  const bytes = emu.read_memory(address >>> 0, 4);
  return new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength).getUint32(0, true);
}

export function readBytes(emu, address, length) {
  const result = new Uint8Array(length);
  // The released debug API caps each read to 4096 bytes.
  for (let offset = 0; offset < length; offset += 4096) {
    const bytes = emu.read_memory(address + offset, Math.min(4096, length - offset));
    if (bytes.length !== Math.min(4096, length - offset)) throw new Error('Incomplete emulator memory read');
    result.set(bytes, offset);
  }
  return result;
}

export function rgbFrame(emu) {
  for (let channel = 0; channel < 5; channel++) {
    const base = 0x6003f000 + channel * 0xc0;
    if ((word(emu, base + 0xa8) & 63) !== 5) continue;
    const link = word(emu, base + 0x80) & 0xfffff;
    if (!link) continue;
    let descriptor = (0x3fc00000 | link) >>> 0;
    const pixels = new Uint8Array(480 * 480 * 2);
    const visited = new Set();
    let offset = 0;
    while (offset < pixels.length) {
      if (visited.has(descriptor) || descriptor < 0x3fc80000 || descriptor > 0x3fd00000 - 12) {
        throw new Error('Invalid or incomplete RGB DMA chain');
      }
      visited.add(descriptor);
      const size = (word(emu, descriptor) >>> 12) & 4095;
      const buffer = word(emu, descriptor + 4);
      if (!size || buffer < 0x3d000000 || buffer + size > 0x3e000000) {
        throw new Error('Unsupported RGB DMA buffer');
      }
      const count = Math.min(size, pixels.length - offset);
      pixels.set(readBytes(emu, buffer, count), offset);
      offset += count;
      descriptor = word(emu, descriptor + 8);
    }
    const rgba = new Uint8ClampedArray(480 * 480 * 4);
    for (let pixel = 0; pixel < 480 * 480; pixel++) {
      const color = pixels[pixel * 2] | (pixels[pixel * 2 + 1] << 8);
      // The physical panel is mounted opposite the firmware's software rotation.
      const out = (480 * 480 - 1 - pixel) * 4;
      rgba[out] = Math.round(((color >> 11) & 31) * 255 / 31);
      rgba[out + 1] = Math.round(((color >> 5) & 63) * 255 / 63);
      rgba[out + 2] = Math.round((color & 31) * 255 / 31);
      rgba[out + 3] = 255;
    }
    return rgba;
  }
  return null;
}
