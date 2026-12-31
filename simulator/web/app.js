const $ = selector => document.querySelector(selector);
const canvas = $('canvas');
const knob = canvas.dataset.profile === 'knob';
const worker = new Worker('/web/worker.js', { type: 'module' });
let paused = false;
let loaded = false;
let pauseWaiter = null;
let busy = false;
function error(message) { $('#warning').textContent = message; }
worker.onerror = event => error(event.message);
worker.onmessage = ({ data }) => {
  if (data.type === 'frame') {
    canvas.getContext('2d').putImageData(new ImageData(data.rgba, canvas.width, canvas.height), 0, 0);
    canvas.style.filter = `brightness(${data.backlight})`;
  }
  if (data.type === 'status') {
    const pace = data.speed === null ? '' : `, ${data.speed.toFixed(2)}x real time`;
    $('#status').textContent = `Running actual firmware - ${data.seconds.toFixed(1)} s emulated${pace}`;
    if (data.traffic) $('#traffic').textContent = `${data.traffic.fromHost} TCP bytes to firmware; ${data.traffic.fromFirmware} bytes from firmware; ${data.traffic.udp} UDP packets; ${data.traffic.accepts} HTTP connections; ${data.traffic.resets} TCP resets`;
  }
  if (data.type === 'log') {
    $('#log').textContent = ($('#log').textContent + data.text).slice(-60000);
    $('#log').scrollTop = $('#log').scrollHeight;
  }
  if (data.type === 'saved') $('#saved').textContent = `Flash and SD saved locally at ${data.at}`;
  if (data.type === 'loaded') loaded = true;
  if (data.type === 'loaded' && knob) {
    for (const button of document.querySelectorAll('button')) button.disabled = false;
  }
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
    $('#status').textContent = knob ? 'Paused' : 'Paused; state saved';
    pauseWaiter?.resolve();
    pauseWaiter = null;
  }
};
async function pauseFirmware() {
  if (pauseWaiter) throw new Error('Already waiting for firmware to pause');
  await new Promise((resolve, reject) => {
    const timeout = setTimeout(() => {
      pauseWaiter = null;
      reject(new Error('Pausing firmware timed out'));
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
  } else await pauseFirmware();
});
$('#reset').onclick = () => worker.postMessage({ type: 'reset' });
if ($('#save')) $('#save').onclick = () => worker.postMessage({ type: 'save' });
if ($('#import-firmware')) $('#import-firmware').onclick = () => action(async () => {
  const file = $('#firmware').files[0];
  if (!file) throw new Error('Choose a normal merged firmware image first');
  await pauseFirmware();
  const response = await fetch(`/api/firmware?reset=${$('#fresh').checked}`, { method: 'POST', body: file });
  if (!response.ok) throw new Error(await response.text());
  location.reload();
});
if ($('#import-sd')) $('#import-sd').onclick = () => action(async () => {
  const file = $('#sd').files[0];
  if (!file) throw new Error('Choose a FAT SD card image first');
  await pauseFirmware();
  const response = await fetch('/state/sd.img', { method: 'PUT', body: file });
  if (!response.ok) throw new Error(await response.text());
  location.reload();
});
if ($('#restore-flash')) $('#restore-flash').onclick = () => action(async () => {
  const file = $('#firmware').files[0];
  if (!file || file.size !== 16 * 1024 * 1024) throw new Error('Choose an exported 16 MiB flash snapshot first');
  await pauseFirmware();
  const response = await fetch('/state/flash.bin', { method: 'PUT', body: file });
  if (!response.ok) throw new Error(await response.text());
  location.reload();
});
let pointerId = null;
let point;
function touch(event, pressed) {
  event.preventDefault();
  if (event.type !== 'lostpointercapture') {
    const bounds = canvas.getBoundingClientRect();
    point = { x: (event.clientX - bounds.left) * canvas.width / bounds.width,
      y: (event.clientY - bounds.top) * canvas.height / bounds.height };
  }
  worker.postMessage({ type: 'touch', pressed, ...point });
}
canvas.onpointerdown = event => {
  if (!event.isPrimary || event.button !== 0 || (knob && $('#reset').disabled)) return;
  pointerId = event.pointerId;
  canvas.setPointerCapture(event.pointerId);
  touch(event, true);
};
canvas.onpointermove = event => { if (event.pointerId === pointerId) touch(event, true); };
canvas.onpointerup = canvas.onpointercancel = canvas.onlostpointercapture = event => {
  if (event.pointerId !== pointerId) return;
  pointerId = null;
  touch(event, false);
};
if (knob) {
  $('#turn-left').onclick = () => worker.postMessage({ type: 'turn', direction: -1 });
  $('#turn-right').onclick = () => worker.postMessage({ type: 'turn', direction: 1 });
  // A forgotten background tab would otherwise keep a CPU core busy emulating.
  let autoPaused = false;
  document.addEventListener('visibilitychange', () => action(async () => {
    if (!loaded) return;
    if (document.hidden && !paused) {
      await pauseFirmware();
      autoPaused = true;
      $('#status').textContent = 'Paused while the tab is hidden';
    } else if (!document.hidden && autoPaused) {
      autoPaused = paused = false;
      $('#pause').textContent = 'Pause';
      worker.postMessage({ type: 'resume' });
    }
  }));
}
try {
  if (!knob) {
    const response = await fetch('/api/config');
    if (!response.ok) throw new Error(await response.text());
    const config = await response.json();
    $('#network').textContent = `V${config.board} board - allowed NMEA TCP endpoint ${config.gateway}`;
    $('#udp').textContent = `Host UDP listener ${config.udp}; firmware UDP port ${config.guestUdpPort}`;
    $('#settings').href = `http://127.0.0.1:${config.httpPort}/`;
  }
  worker.postMessage({ type: 'load' });
} catch (e) { error(e.message); }
