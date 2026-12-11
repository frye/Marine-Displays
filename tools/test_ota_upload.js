// node tools/test_ota_upload.js
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const vm = require('node:vm');

const root = path.join(__dirname, '..');
const script = fs.readFileSync(path.join(root, 'shared/ota_upload_script.h'), 'utf8')
  .split('<script>')[1].split('</script>')[0];
const boards = fs.readdirSync(root).filter(name => name.startsWith('ESP32-S3_'));
const checks = boards.map(board =>
  fs.readFileSync(path.join(root, board, 'src/ota_check.h'), 'utf8'));
assert(checks.every(text => text === checks[0]), 'all boards must emit the same upload script');
const source = checks[0];
const start = source.indexOf('h += F(\n        "var BASE');
assert(start >= 0);
const installScript = source.slice(start, source.indexOf('return h;', start))
  .match(/"(?:\\.|[^"\\])*"/g).map(text => JSON.parse(text)).join('')
  .replace(/<\/script>$/, '');
const tick = () => new Promise(resolve => setImmediate(resolve));

async function manual(ready) {
  let release, uploads = 0, alerts = 0;
  const holds = [];
  const button = { disabled: false };
  const form = { querySelector: () => button, submit: () => uploads++ };
  const context = vm.createContext({
    fetch: (url, options) => {
      assert.equal(url, '/update/prepare');
      assert.equal(options.method, 'POST');
      return new Promise(resolve => { release = resolve; });
    },
    alert: () => alerts++,
    setTimeout: (resume, ms) => { holds.push(ms); resume(); }
  });
  vm.runInContext(script, context);
  let prevented = false;
  context.uploadFirmware(form, { preventDefault() { prevented = true; } });
  assert(prevented);
  assert(button.disabled);
  assert.equal(uploads, 0, 'must not upload before the screen is ready');
  context.uploadFirmware(form, { preventDefault() {} });
  release({ ok: ready });
  await tick();
  assert.equal(uploads, ready ? 1 : 0);
  assert.equal(alerts, ready ? 0 : 1);
  assert.deepEqual(holds, ready ? [3000] : [], 'message stays up before the display goes dark');
  assert.equal(button.disabled, ready);
}

async function automatic(ready) {
  let release, uploads = 0;
  const buttons = [];
  const status = {};
  const context = vm.createContext({
    BOARD: 'square-nmea', CUR: 'v1.0.0',
    confirm: () => true,
    document: {
      getElementById: id => id === 'updst' ? status : {
        style: {}, appendChild() {}
      },
      createElement: tag => {
        const element = { style: {}, appendChild() {} };
        if (tag === 'button') buttons.push(element);
        return element;
      }
    },
    fetch: async url => {
      if (url.endsWith('.json')) return {
        ok: true, json: async () => ({
          version: 'v1.1.0', builds: [{ parts: [{ path: 'app.bin' }] }]
        })
      };
      if (url.endsWith('app.bin')) return { ok: true, blob: async () => ({}) };
      assert.equal(url, '/update/prepare');
      return new Promise(resolve => { release = resolve; });
    },
    setTimeout: resume => resume(),
    FormData: class { append() {} },
    XMLHttpRequest: class {
      constructor() { this.upload = {}; }
      open(method, url) {
        assert.equal(method, 'POST');
        assert.equal(url, '/update');
      }
      send() { uploads++; }
    }
  });
  vm.runInContext(script, context);
  vm.runInContext('(function(){' + installScript, context);
  await tick();
  buttons[0].onclick();
  await tick();
  assert.equal(uploads, 0);
  assert(release, 'automatic installs must prepare the display');
  release({ ok: ready });
  await tick();
  assert.equal(uploads, ready ? 1 : 0);
  if (!ready) assert.match(status.textContent, /Could not download or prepare/);
}

(async () => {
  await manual(true);
  await manual(false);
  await automatic(true);
  await automatic(false);
  console.log('OTA uploads wait for display preparation; preparation failures prevent uploads');
})().catch(error => { console.error(error); process.exitCode = 1; });
