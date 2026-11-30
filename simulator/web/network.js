// Translate host sockets to ESP-EMU NAT flows without changing the firmware.
const HOST_FIN = 1;
const GUEST_FIN = 2;

export class Network {
  constructor(emu, send, warn) {
    this.emu = emu;
    this.send = send;
    this.warn = warn;
    this.hostToGuest = new Map();
    this.guestToHost = new Map();
    this.incomingFin = new Map();
    this.pending = new Map();
    this.pendingUdp = [];
    this.waitingForNetwork = false;
    this.traffic = { fromHost: 0, fromFirmware: 0, accepts: 0, udp: 0, resets: 0 };
  }

  ready() {
    if (this.waitingForNetwork) {
      this.waitingForNetwork = false;
      this.warn('');
    }
  }

  forgetIncoming(guest) {
    const host = this.guestToHost.get(guest);
    if (host !== undefined) this.hostToGuest.delete(host);
    this.guestToHost.delete(guest);
    this.incomingFin.delete(guest);
  }

  markIncomingFin(guest, direction) {
    if (!this.incomingFin.has(guest)) return;
    const closed = this.incomingFin.get(guest) | direction;
    if (closed === (HOST_FIN | GUEST_FIN)) this.forgetIncoming(guest);
    else this.incomingFin.set(guest, closed);
  }

  receive(message) {
    if (message.id >= 0x80000000 && message.type !== 'accept' && !this.hostToGuest.has(message.id)) return;
    const id = this.hostToGuest.get(message.id) ?? message.id;
    if (message.type === 'accept') {
      let guest;
      try {
        guest = this.emu.net_tcp_connect(message.port);
      } catch (error) {
        if (String(error?.message ?? error) !== 'the guest has sent no frame yet') throw error;
        this.send({ type: 'close', id: message.id, abort: true });
        this.waitingForNetwork = true;
        this.warn('Firmware network is not ready; retry HTTP after boot.');
        return;
      }
      this.hostToGuest.set(message.id, guest);
      this.guestToHost.set(guest, message.id);
      this.incomingFin.set(guest, 0);
      // Incoming flows also hold firmware output until the host is ready.
      this.emu.net_tcp_opened(guest, true);
      this.traffic.accepts++;
      this.ready();
    } else if (message.type === 'opened') {
      this.emu.net_tcp_opened(id, message.ok);
      if (message.ok) this.ready();
    }
    else if (message.type === 'data') {
      if (!this.pending.has(id)) this.pending.set(id, []);
      this.pending.get(id).push({ bytes: new Uint8Array(message.data), offset: 0, host: message.id });
    } else if (message.type === 'close') {
      if (message.abort) {
        this.pending.delete(id);
        this.emu.net_tcp_close(id, true);
        this.forgetIncoming(id);
      } else {
        if (!this.pending.has(id)) this.pending.set(id, []);
        this.pending.get(id).push({ fin: true });
      }
    }
    else if (message.type === 'udp') {
      this.pendingUdp.push(message);
    } else if (message.type === 'dns-result') {
      this.emu.net_udp_send(message.port, new Uint8Array(message.ip.split('.').map(Number)),
        53, new Uint8Array(message.data));
      this.ready();
    } else if (message.type === 'error') {
      this.waitingForNetwork = false;
      this.warn(message.message);
    }
    else throw new Error('Unknown bridge response');
  }

  poll() {
    if (this.pendingUdp.length) {
      const message = this.pendingUdp.shift();
      try {
        this.emu.net_udp_send(message.port, new Uint8Array(message.ip.split('.').map(Number)),
          message.sourcePort, new Uint8Array(message.data));
        this.traffic.udp++;
        this.ready();
      } catch (error) {
        if (String(error?.message ?? error) !== 'the guest has sent no frame yet') throw error;
        this.waitingForNetwork = true;
        this.warn('Dropping UDP packet: firmware network is not ready yet.');
      }
      this.send({ type: 'udp-credit' });
    }
    // Let firmware/network tasks run between bounded chunks, including on uploads.
    for (const [id, queue] of this.pending) {
      const item = queue[0];
      if (item.fin) {
        this.emu.net_tcp_close(id, false);
        queue.shift();
        this.markIncomingFin(id, HOST_FIN);
      } else {
        const bytes = item.bytes.subarray(item.offset, item.offset + 4096);
        this.emu.net_tcp_send(id, bytes);
        this.traffic.fromHost += bytes.length;
        this.send({ type: 'credit', id: item.host, bytes: bytes.length });
        item.offset += bytes.length;
        if (item.offset === item.bytes.length) queue.shift();
      }
      if (!queue.length) this.pending.delete(id);
    }
    const bytes = this.emu.net_event_drain();
    for (let offset = 0; offset < bytes.length;) {
      if (bytes.length - offset < 5) throw new Error('Truncated NAT event');
      const view = new DataView(bytes.buffer, bytes.byteOffset + offset);
      const size = view.getUint32(0, true);
      const type = bytes[offset + 4];
      const minimum = { 1: 11, 2: 5, 3: 6, 4: 9 }[type];
      if (!minimum || size < minimum || offset + size + 4 > bytes.length) {
        throw new Error('Invalid NAT event');
      }
      if (type <= 3) {
        const guest = view.getUint32(5, true);
        const id = this.guestToHost.get(guest) ?? guest;
        if (type === 1) this.send({ type: 'open', id,
          ip: Array.from(bytes.subarray(offset + 9, offset + 13)).join('.'),
          port: view.getUint16(13, true) });
        if (type === 2) {
          const data = bytes.subarray(offset + 9, offset + 4 + size);
          this.traffic.fromFirmware += data.length;
          for (let start = 0; start < data.length; start += 16384) {
            this.send({ type: 'data', id, data: Array.from(data.subarray(start, start + 16384)) });
          }
        }
        if (type === 3) {
          const abort = Boolean(bytes[offset + 9]);
          this.send({ type: 'close', id, abort });
          if (abort) {
            this.traffic.resets++;
            this.forgetIncoming(guest);
            this.pending.delete(guest);
          } else this.markIncomingFin(guest, GUEST_FIN);
        }
      } else if (type === 4 && view.getUint16(11, true) === 53) {
        this.send({ type: 'dns', port: view.getUint16(5, true),
          ip: Array.from(bytes.subarray(offset + 7, offset + 11)).join('.'),
          data: Array.from(bytes.subarray(offset + 13, offset + 4 + size)) });
      } else {
        this.waitingForNetwork = false;
        this.warn('Outbound UDP other than configured-host DNS is not forwarded.');
      }
      offset += size + 4;
    }
  }

  restart() {
    this.pending.clear();
    while (this.pendingUdp.pop()) this.send({ type: 'udp-credit' });
    this.emu.restart();
    // Drain reset aborts while incoming flows still have their host IDs.
    this.poll();
    this.hostToGuest.clear();
    this.guestToHost.clear();
    this.incomingFin.clear();
  }
}
