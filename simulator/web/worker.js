import init, { WasmEmulator } from '/runtime/pkg/esp_emu.js';
import proto from '/runtime/vendor/esp_cosim_pb.js';
import { Board, rgbFrame } from './board.js';
import { KnobBoard } from './knob-board.js';
import { Network } from './network.js';

let emu, board, socket, network;
let running = false;
let timer = null;
let lastFrame = 0;
let lastSeconds = 0;
let speed = null;
let lastSave = 0;
let saving = null;
let loaded = false;
let knob = false;
const post = (type, extra = {}) => postMessage({ type, ...extra });
const channel = new MessageChannel();
channel.port1.onmessage = run;

function fail(error) {
  running = false;
  post('error', { message: String(error.message || error) });
}

function restartKnob() {
  emu.restart();
  board.resetInputs();
}
self.onerror = event => fail(event.message);
self.onunhandledrejection = event => fail(event.reason);

function send(message) {
  if (socket.readyState !== WebSocket.OPEN || socket.bufferedAmount > 262144) {
    throw new Error('Network bridge unavailable or send queue full');
  }
  socket.send(JSON.stringify(message));
}

async function get(path) {
  const response = await fetch(path);
  if (!response.ok) throw new Error(`${path}: ${await response.text()}`);
  return new Uint8Array(await response.arrayBuffer());
}

function save() {
  if (!emu) return Promise.reject(new Error('Firmware is not loaded'));
  if (saving) return saving;
  saving = (async () => {
    for (const [name, data] of [['flash.bin', emu.flash_state()], ['sd.img', emu.sd_image()]]) {
      if (!data) throw new Error(`No ${name} to save`);
      const response = await fetch(`/state/${name}`, { method: 'PUT', body: data });
      if (!response.ok) throw new Error(`Saving ${name}: ${await response.text()}`);
    }
    lastSave = performance.now();
    post('saved', { at: new Date().toLocaleTimeString() });
  })().finally(() => { saving = null; });
  return saving;
}

async function load() {
  if (loaded) throw new Error('Reload the simulator page to load another image');
  const response = await fetch('/api/config');
  if (!response.ok) throw new Error(`Board configuration: ${await response.text()}`);
  const config = await response.json();
  knob = config.profile === 'knob';
  await init();
  emu = new WasmEmulator('esp32s3');
  emu.load_default_rom();
  emu.set_boot_from_rom(true);
  if (knob) {
    emu.sd_attach(await get('/state/sd.img'), '');
    emu.load_firmware(await get('/state/flash.bin'));
    board = new KnobBoard(emu, proto);
  } else {
    await loadSquare(config);
  }
  loaded = true;
  running = true;
  post('loaded');
  channel.port2.postMessage(null);
}

async function loadSquare(config) {
  emu.set_wifi_config('MarineSimulator', 'simulator-only');
  emu.net_enable(true);
  emu.sd_attach(await get('/state/sd.img'), '');
  emu.load_firmware(await get('/state/flash.bin'));
  board = new Board(emu, proto, config.board);
  network = new Network(emu, send, message => post('warning', { message }));
  socket = new WebSocket(`${location.origin.replace('http:', 'ws:')}/bridge`);
  socket.onmessage = event => {
    try {
      network.receive(JSON.parse(event.data));
    } catch (error) { fail(error); }
  };
  await new Promise((resolve, reject) => {
    const timeout = setTimeout(() => reject(new Error('Bridge connection timed out')), 5000);
    socket.onopen = () => { clearTimeout(timeout); resolve(); };
    socket.onerror = () => { clearTimeout(timeout); reject(new Error('Bridge connection failed')); };
  });
  socket.onclose = () => fail(new Error('Network bridge disconnected; reload to reconnect'));
}

function run() {
  if (!running || !emu) return;
  try {
    for (let i = 0; i < 5; i++) {
      const text = emu.run_batch(50000);
      if (text) post('log', { text });
      board.pump();
      network?.poll();
      if (emu.faulted()) throw new Error(emu.fault_report());
      if (emu.needs_restart()) {
        if (knob) restartKnob();
        else network.restart();
        post('log', { text: '\n[Simulator] Firmware restarted\n' });
      }
    }
    const now = performance.now();
    if (now - lastFrame > 200) {
      const rgba = knob ? board.panel.frame() : rgbFrame(emu);
      if (rgba) postMessage({ type: 'frame', rgba, backlight: knob ? 1 : board.backlight }, [rgba.buffer]);
      const seconds = emu.cycles() / emu.cycles_per_us() / 1e6;
      if (lastFrame && now > lastFrame && seconds >= lastSeconds) {
        const sample = (seconds - lastSeconds) * 1000 / (now - lastFrame);
        speed = speed === null ? sample : speed * 0.9 + sample * 0.1;
      }
      post('status', { seconds, speed, traffic: network?.traffic });
      lastFrame = now;
      lastSeconds = seconds;
    }
    if (!knob && now - lastSave > 3000 && !saving) void save().catch(fail);
    const wait = Math.min(20, emu.throttle_delay_ms(now));
    if (wait > 0) timer = setTimeout(() => channel.port2.postMessage(null), wait);
    else channel.port2.postMessage(null);
  } catch (error) { fail(error); }
}

self.onmessage = async ({ data }) => {
  try {
    if (data.type === 'load') await load();
    else if (data.type === 'touch') board?.touch(data.pressed, data.x, data.y);
    else if (data.type === 'turn' && knob) {
      if (!board.turn(data.direction)) post('warning', { message: 'Encoder queue full; wait for the pending turns.' });
    } else if (data.type === 'pause') {
      running = false;
      clearTimeout(timer);
      if (!knob) {
        if (saving) await saving;
        await save();
      }
      post('paused');
    } else if (data.type === 'resume') {
      if (running) return;
      running = true;
      lastFrame = 0;
      channel.port2.postMessage(null);
    } else if (data.type === 'reset') {
      if (knob) {
        restartKnob();
        post('log', { text: '\n[Simulator] Reset; in-memory flash retained\n' });
      } else {
        network.restart();
        post('log', { text: '\n[Simulator] Reset; flash and SD retained\n' });
      }
    } else if (data.type === 'save') await save();
    else throw new Error(`Unknown simulator command: ${data.type}`);
  } catch (error) { fail(error); }
};
