const $ = selector => document.querySelector(selector);
const canvas = $('canvas');
const worker = new Worker('/web/worker.js', { type: 'module' });
let paused = false;
let pauseWaiter = null;
let busy = false;
function error(message) { $('#warning').textContent = message; }
worker.onerror = event => error(event.message);
worker.onmessage = ({ data }) => {
  if (data.type === 'frame') {
    canvas.getContext('2d').putImageData(new ImageData(data.rgba, 480, 480), 0, 0);
    canvas.style.filter = `brightness(${data.backlight})`;
  }
  if (data.type === 'status') {
    $('#status').textContent = `Running actual firmware - ${data.seconds.toFixed(1)} s emulated`;
    $('#traffic').textContent = `${data.traffic.fromHost} TCP bytes to firmware; ${data.traffic.fromFirmware} bytes from firmware; ${data.traffic.udp} UDP packets; ${data.traffic.accepts} HTTP connections; ${data.traffic.resets} TCP resets`;
  }
  if (data.type === 'log') {
    $('#log').textContent = ($('#log').textContent + data.text).slice(-60000);
    $('#log').scrollTop = $('#log').scrollHeight;
  }
  if (data.type === 'saved') $('#saved').textContent = `Flash and SD saved locally at ${data.at}`;
  if (data.type === 'warning' || data.type === 'error') error(data.message);
  if (data.type === 'error') {
    $('#status').textContent = 'Stopped - see error below';
    $('#status').classList.add('error');
    pauseWaiter?.reject(new Error(data.message));
    pauseWaiter = null;
  }
  if (data.type === 'paused') {
    paused = true;
    $('#pause').textContent = 'Resume';
    $('#status').textContent = 'Paused; state saved';
    pauseWaiter?.resolve();
    pauseWaiter = null;
  }
};
async function pauseAndSave() {
  if (pauseWaiter) throw new Error('Already waiting for state to save');
  await new Promise((resolve, reject) => {
    const timeout = setTimeout(() => {
      pauseWaiter = null;
      reject(new Error('Saving state timed out'));
    }, 15000);
    pauseWaiter = { resolve: () => { clearTimeout(timeout); resolve(); },
      reject: e => { clearTimeout(timeout); reject(e); } };
    worker.postMessage({ type: 'pause' });
  });
}
async function action(callback) {
  if (busy) return;
  busy = true;
  try { await callback(); } catch (e) { error(e.message); } finally { busy = false; }
}
$('#pause').onclick = () => action(async () => {
  if (paused) {
    paused = false;
    $('#pause').textContent = 'Pause';
    worker.postMessage({ type: 'resume' });
  } else await pauseAndSave();
});
$('#reset').onclick = () => worker.postMessage({ type: 'reset' });
$('#save').onclick = () => worker.postMessage({ type: 'save' });
$('#import-firmware').onclick = () => action(async () => {
  const file = $('#firmware').files[0];
  if (!file) throw new Error('Choose a normal merged firmware image first');
  await pauseAndSave();
  const response = await fetch(`/api/firmware?reset=${$('#fresh').checked}`, { method: 'POST', body: file });
  if (!response.ok) throw new Error(await response.text());
  location.reload();
});
$('#import-sd').onclick = () => action(async () => {
  const file = $('#sd').files[0];
  if (!file) throw new Error('Choose a FAT SD card image first');
  await pauseAndSave();
  const response = await fetch('/state/sd.img', { method: 'PUT', body: file });
  if (!response.ok) throw new Error(await response.text());
  location.reload();
});
$('#restore-flash').onclick = () => action(async () => {
  const file = $('#firmware').files[0];
  if (!file || file.size !== 16 * 1024 * 1024) throw new Error('Choose an exported 16 MiB flash snapshot first');
  await pauseAndSave();
  const response = await fetch('/state/flash.bin', { method: 'PUT', body: file });
  if (!response.ok) throw new Error(await response.text());
  location.reload();
});
function touch(event, pressed) {
  event.preventDefault();
  const bounds = canvas.getBoundingClientRect();
  worker.postMessage({ type: 'touch', pressed, x: (event.clientX - bounds.left) * 480 / bounds.width,
    y: (event.clientY - bounds.top) * 480 / bounds.height });
}
canvas.onpointerdown = event => { canvas.setPointerCapture(event.pointerId); touch(event, true); };
canvas.onpointermove = event => { if (event.buttons) touch(event, true); };
canvas.onpointerup = event => touch(event, false);
canvas.onpointercancel = event => touch(event, false);
try {
  const response = await fetch('/api/config');
  if (!response.ok) throw new Error(await response.text());
  const config = await response.json();
  $('#network').textContent = `V${config.board} board - allowed NMEA TCP endpoint ${config.gateway}`;
  $('#udp').textContent = `Host UDP listener ${config.udp}; firmware UDP port ${config.guestUdpPort}`;
  $('#settings').href = `http://127.0.0.1:${config.httpPort}/`;
  worker.postMessage({ type: 'load' });
} catch (e) { error(e.message); }
