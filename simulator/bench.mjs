// Headless knob speed check: how fast the firmware runs and where host time goes.
// Usage: node bench.mjs <flash.bin> [sd.img] [wall seconds]
import fs from 'node:fs';
import { performance } from 'node:perf_hooks';
import init, { WasmEmulator } from './.runtime/pkg/esp_emu.js';
import proto from './.runtime/vendor/esp_cosim_pb.js';
import { KnobBoard } from './web/knob-board.js';

const [firmware, sd, wallLimit = '45'] = process.argv.slice(2);
if (!firmware) throw new Error('Usage: node bench.mjs <flash.bin> [sd.img] [wall seconds]');
await init({ module_or_path: fs.readFileSync(new URL('./.runtime/pkg/esp_emu_bg.wasm', import.meta.url)) });
const emu = new WasmEmulator('esp32s3');
emu.load_default_rom();
emu.set_boot_from_rom(true);
emu.sd_attach(sd ? fs.readFileSync(sd) : new Uint8Array(16 * 1024 * 1024), '');
emu.load_firmware(fs.readFileSync(firmware));
const board = new KnobBoard(emu, proto);

const time = { run: 0, bus: 0 };
const pumpBus = board.pumpBus.bind(board);
board.pumpBus = () => {
  const start = performance.now();
  pumpBus();
  time.bus += performance.now() - start;
};
const emulated = () => emu.cycles() / emu.cycles_per_us() / 1e6;
const start = performance.now();
let lastReport = start;
let lastEmulated = 0;
while (performance.now() - start < Number(wallLimit) * 1000) {
  const before = performance.now();
  emu.run_batch(50000);
  time.run += performance.now() - before;
  board.pump();
  if (emu.faulted()) throw new Error(emu.fault_report());
  const now = performance.now();
  if (now - lastReport >= 10000) {
    const seconds = emulated();
    console.log(`${((now - start) / 1000).toFixed(0)} s wall: ${seconds.toFixed(2)} s emulated, ` +
      `${((seconds - lastEmulated) * 1000 / (now - lastReport)).toFixed(2)}x over the last 10 s`);
    lastReport = now;
    lastEmulated = seconds;
  }
}
const wall = (performance.now() - start) / 1000;
console.log(`Total: ${emulated().toFixed(2)} s emulated in ${wall.toFixed(1)} s, ${(emulated() / wall).toFixed(2)}x real time`);
console.log(`Host time: emulator ${(time.run / 10 / wall).toFixed(0)}%, panel and bus ${(time.bus / 10 / wall).toFixed(0)}%`);
