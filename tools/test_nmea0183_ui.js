// Exercise the script emitted by the shared Network form without an ESP32.
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const vm = require('node:vm');

const source = fs.readFileSync(
  path.join(__dirname, '..', 'shared', 'Nmea0183', 'src', 'nmea0183_network.cpp'), 'utf8');
const start = source.indexOf('"<script>function nmeaSourceChanged()');
assert(start >= 0);
const literals = source.slice(start, source.indexOf('return html;', start))
  .match(/"(?:\\.|[^"\\])*"/g);
const script = literals.map(text => JSON.parse(text)).join('')
  .replace(/^<script>/, '').replace(/<\/script>$/, '');

function form(n2k) {
  const elements = {};
  for (const id of ['datasrc', 'n0183fields', 'n0183hostrow', 'n0183status',
    n2k ? 'n2kgw' : 'skconfig']) {
    elements[id] = {
      style: {}, inputs: [{ disabled: false }, { disabled: false }],
      querySelectorAll() { return this.inputs; }
    };
  }
  const callbacks = [];
  const context = {
    document: {
      getElementById: id => elements[id] || null,
      addEventListener: (event, fn) => callbacks.push(fn)
    },
    fetch: async () => ({ json: async () => ({
      status: 'Receiving valid NMEA0183 (TCP)', accepted: 5, bad: 2, unsupported: 1, age_ms: 0
    }) }),
    setInterval() {}
  };
  vm.createContext(context);
  vm.runInContext(script, context);
  function select(value) {
    elements.datasrc.value = value;
    for (const fn of callbacks) fn();
  }
  select(n2k ? 'can' : 'sk');
  assert.equal(elements.n0183fields.style.display, 'none');
  assert(elements.n0183fields.inputs.every(input => input.disabled));
  select('tcp0183');
  assert.equal(elements.n0183fields.style.display, '');
  assert.equal(elements.n0183hostrow.style.display, '');
  assert(elements.n0183fields.inputs.every(input => !input.disabled));
  const original = elements[n2k ? 'n2kgw' : 'skconfig'];
  assert.equal(original.style.display, 'none');
  assert(original.inputs.every(input => input.disabled));
  select('udp0183');
  assert.equal(elements.n0183fields.style.display, '');
  assert.equal(elements.n0183hostrow.style.display, 'none');
  select(n2k ? 'wifi' : 'sk');
  assert.equal(original.style.display, '');
  assert(original.inputs.every(input => !input.disabled));
  assert(elements.n0183fields.inputs.every(input => input.disabled));
}

form(false);
form(true);
console.log('NMEA0183 Network form source selection tests passed for both builds');
