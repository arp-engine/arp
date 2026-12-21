// Verify the installed bundle first. The test origin serves only game requests.
const assert = require('node:assert/strict');
const { createHash } = require('node:crypto');
const fs = require('node:fs');
const http = require('node:http');
const path = require('node:path');

const [release, evidence, executablePath] = process.argv.slice(2);
if (!release || !evidence) throw Error('usage: verify_skyrelay.cjs RELEASE (--check | NEW_EVIDENCE_DIR [CHROME])');
const files = new Map([
  ['/MyGame.html', 'text/html; charset=utf-8'],
  ['/MyGame.js', 'text/javascript'],
  ['/MyGame.wasm', 'application/wasm'],
  ['/MyGame.data', 'application/octet-stream'],
]);
function checkRelease() {
  const required = [...files.keys()].map(name => name.slice(1)).concat('NOTICE.txt', 'Apache-2.0.txt');
  function read(name) {
    const file = path.join(release, name);
    const stat = fs.lstatSync(file, { throwIfNoEntry: false });
    if (!stat || !stat.isFile() || !stat.size) throw Error('ARP-WEB-RELEASE-FILE ' + name);
    return fs.readFileSync(file);
  }
  const bytes = read('web-release.json');
  let manifest;
  try {
    manifest = JSON.parse(bytes.toString('utf8'));
  } catch {
    throw Error('ARP-WEB-RELEASE-MANIFEST');
  }
  if (manifest?.type !== 'arp.skyrelay-web' || manifest.contractVersion !== 1 ||
      !manifest.sha256 || Object.keys(manifest.sha256).length !== required.length ||
      !required.every(name => typeof manifest.sha256[name] === 'string' &&
        /^[a-f0-9]{64}$/.test(manifest.sha256[name]))) {
    throw Error('ARP-WEB-RELEASE-MANIFEST');
  }
  for (const name of required) {
    if (createHash('sha256').update(read(name)).digest('hex') !== manifest.sha256[name]) {
      throw Error('ARP-WEB-RELEASE-HASH ' + name);
    }
  }
  return { type: 'arp.web-release-check/1', files: required.length,
    manifestSha256: createHash('sha256').update(bytes).digest('hex') };
}

let receipt;
try {
  receipt = checkRelease();
} catch (error) {
  console.error(error.message);
  process.exitCode = 1;
  return;
}
if (evidence === '--check') {
  console.log(JSON.stringify(receipt));
  return;
}
const { chromium } = require('playwright');
fs.mkdirSync(evidence);
fs.writeFileSync(path.join(evidence, 'release.json'), JSON.stringify(receipt, null, 2));
const server = http.createServer((request, response) => {
  const name = request.url.split('?')[0];
  if (!files.has(name)) return response.writeHead(404).end();
  response.writeHead(200, { 'Content-Type': files.get(name) });
  fs.createReadStream(path.join(release, name)).on('error', () => response.destroy()).pipe(response);
});

async function replay(browser, mode) {
  const page = await browser.newPage({ viewport: { width: 960, height: 540 } });
  const messages = [];
  const errors = [];
  let ready = false;
  const result = new Promise((resolve, reject) => {
    page.on('pageerror', error => { errors.push(String(error)); reject(error); });
    page.on('console', message => {
      const line = message.text();
      messages.push(line);
      if (line.startsWith('ARP-WEB-READY ')) ready = true;
      if (message.type() === 'error') {
        if (mode === 'invalid' && line.includes('RELAY-ERROR RELAY-REPLAY')) return resolve(null);
        errors.push(line);
        return reject(Error(line));
      }
      if (line.startsWith('{"phase":')) {
        try { resolve(JSON.parse(line)); } catch (error) { reject(error); }
      }
    });
  });
  let timer;
  try {
    const url = 'http://127.0.0.1:' + server.address().port + '/MyGame.html?replay=' + mode;
    const timeout = new Promise((_, reject) => {
      timer = setTimeout(() => reject(Error('ARP-WEB-TIMEOUT ' + mode)), 95000);
    });
    const [, report] = await Promise.all([page.goto(url), Promise.race([result, timeout])]);
    if (mode === 'invalid') {
      assert.equal(report, null);
      assert.equal(ready, false);
    } else {
      assert(ready);
      const clear = mode === 'clear';
      assert.deepEqual([report.phase, report.score, report.missed, report.frames],
        clear ? [2, 8, 0, 846] : [3, 2, 3, 558]);
      assert.deepEqual([report.pausedTicks, report.draws, report.device], [30, 2, false]);
      assert.deepEqual([report.bestBefore, report.best], [clear ? 0 : 8, 8]);
      assert.equal(report.particles, report.score * 12);
      assert.equal(report.chimes, report.score);
      assert.equal(report.audioFrames, report.frames * 800);
      await page.screenshot({ path: path.join(evidence, mode + '.png') });
    }
    assert.deepEqual(errors, []);
    console.log(JSON.stringify({ mode, report }));
  } finally {
    clearTimeout(timer);
    fs.writeFileSync(path.join(evidence, mode + '.json'), JSON.stringify({ messages, errors }, null, 2));
    await page.close();
  }
}

async function saves(context) {
  const page = await context.newPage();
  const base = 'http://127.0.0.1:' + server.address().port + '/MyGame.html';
  const messages = [];
  page.on('console', message => messages.push(message.text()));
  // Modify only the test context's storage. The production game has no test hooks.
  const record = (operation, text) => page.evaluate(async ({ operation, text }) => {
    const db = await new Promise((resolve, reject) => {
      const open = indexedDB.open('arp.saves', 1);
      open.onerror = () => reject(open.error);
      open.onsuccess = () => resolve(open.result);
    });
    try {
      return await new Promise((resolve, reject) => {
        const tx = db.transaction('records', operation === 'read' ? 'readonly' : 'readwrite');
        const table = tx.objectStore('records');
        const key = 'SkyRelay/replay.yaml';
        const request = operation === 'read' ? table.get(key)
          : operation === 'delete' ? table.delete(key) : table.put(new TextEncoder().encode(text), key);
        tx.oncomplete = () => resolve(operation === 'read' ? new TextDecoder().decode(request.result) : null);
        tx.onabort = () => reject(tx.error);
      });
    } finally { db.close(); }
  }, { operation, text });
  async function launch(expected) {
    const receipt = page.waitForEvent('console', {
      predicate: message => message.text().includes(expected), timeout: 15000
    });
    await Promise.all([receipt, page.goto(base + '?replay=idle')]);
  }
  try {
    await page.goto(base + '?replay=invalid');
    const original = await record('read');
    assert(original.length > 0);
    for (const [invalid, diagnostic] of [
      ['type: SkyRelay\ncontractVersion: 2\nbest: 6\n', 'ARP-SAVE-UNSUPPORTED-CONTRACT'],
      ['type: SkyRelay\ncontractVersion: 1\nbest: 9\n', 'RELAY-BEST-RANGE'],
      ['x'.repeat(4097), 'ARP-SAVE-CONTENT-BUDGET']
    ]) {
      await record('put', invalid);
      await launch(diagnostic);
      assert.equal(await record('read'), invalid);
    }
    await record('delete');
    await launch('ARP-WEB-READY ');
    const conflict = page.waitForEvent('console', {
      predicate: message => message.text().includes('ARP-FILE-PRECONDITION-CHANGED'), timeout: 15000
    });
    await record('put', original);
    await conflict;
    assert.equal(await record('read'), original);
    console.log(JSON.stringify({ mode: 'save', highScore: 8, preserved: 4 }));
  } finally {
    fs.writeFileSync(path.join(evidence, 'save.json'), JSON.stringify({ messages }, null, 2));
    await page.close();
  }
}

async function audio(browser) {
  const page = await browser.newPage();
  const url = 'http://127.0.0.1:' + server.address().port + '/MyGame.html';
  const errors = [];
  page.on('pageerror', error => errors.push(String(error)));
  page.on('console', msg => { if (msg.type() === 'error') errors.push(msg.text()); });
  // Observe the shipped Web Audio output after the engine fills each buffer.
  // Do not synthesize samples, resume the context or replace the audio callback.
  await page.addInitScript(() => {
    const probe = window.audioProbe = { frames: 0, nonzero: 0, silent: 0, peak: 0, invalid: 0 };
    const connect = AudioNode.prototype.connect;
    AudioNode.prototype.connect = function (...args) {
      const result = connect.apply(this, args);
      if (args[0] === this.context.destination && this instanceof ScriptProcessorNode) {
        this.addEventListener('audioprocess', event => {
          const buffer = event.outputBuffer;
          if (this.context.state !== 'running') return;
          probe.sampleRate = buffer.sampleRate;
          probe.channels = buffer.numberOfChannels;
          let peak = 0;
          for (let c = 0; c < buffer.numberOfChannels; c++) {
            for (const value of buffer.getChannelData(c)) {
              if (!Number.isFinite(value)) ++probe.invalid;
              else peak = Math.max(peak, Math.abs(value));
            }
          }
          probe.frames += buffer.length;
          probe.peak = Math.max(probe.peak, peak);
          if (peak > 0) probe.nonzero = probe.frames;
          probe.silent = probe.frames - probe.nonzero;
        });
      }
      return result;
    };
  });
  const report = {};
  async function observe(condition) {
    await page.waitForFunction(condition, null, { timeout: 10000 });
    return page.evaluate(() => window.audioProbe);
  }
  async function event(text, act) {
    const ready = page.waitForEvent('console', {
      predicate: msg => msg.text().includes(text), timeout: 15000
    });
    await Promise.all([ready, act()]);
  }
  try {
    await event('ARP-WEB-READY', () => page.goto(url));
    await event('phase=1', () => page.keyboard.press('Space'));
    await page.locator('#canvas').click();
    // The original intro + bar is 120000 frames. Keep gameplay paused while
    // proving the music continues beyond the end without a scoring cue.
    report.music = await observe(() => window.audioProbe.nonzero > 120000);
    await event('RELAY-MUSIC muted=1', () => page.keyboard.press('m'));
    report.muted = await observe(() => window.audioProbe.silent >= 4800);
    await event('phase=0', () => page.keyboard.press('Space'));
    await page.waitForFunction(last => window.audioProbe.nonzero > last, report.muted.frames,
                               { timeout: 10000 });
    report.effect = await observe(() => window.audioProbe.silent >= 4800);
    assert(report.effect.peak > report.music.peak, 'expected the stock scoring cue above the music peak');
    await event('RELAY-MUSIC muted=0', () => page.keyboard.press('m'));
    await page.waitForFunction(last => window.audioProbe.nonzero > last, report.effect.frames,
                               { timeout: 10000 });
    report.resumed = await page.evaluate(() => window.audioProbe);
    for (const sample of Object.values(report)) {
      assert.deepEqual([sample.sampleRate, sample.channels, sample.invalid], [48000, 2, 0]);
      assert(sample.peak > 0 && sample.peak <= 1);
    }
    assert.deepEqual(errors, []);
    // Reload a fresh document without Web Audio. Live mode must not report
    // a ready device or quietly substitute the replay mixer.
    await page.addInitScript(() => {
      Object.defineProperty(window, 'AudioContext', { value: undefined });
      Object.defineProperty(window, 'webkitAudioContext', { value: undefined });
    });
    let started = false;
    page.on('console', msg => { if (msg.text().startsWith('ARP-WEB-READY ')) started = true; });
    await event('RELAY-ERROR RELAY-DEVICE-AUDIO', () => page.reload());
    assert.equal(started, false);
    assert.deepEqual(errors, ['RELAY-ERROR RELAY-DEVICE-AUDIO']);
    console.log(JSON.stringify({ mode: 'audio', report }));
  } finally {
    fs.writeFileSync(path.join(evidence, 'audio.json'), JSON.stringify({ report, errors }, null, 2));
    await page.close();
  }
}

async function touch(browser) {
  const page = await browser.newPage({ viewport: { width: 390, height: 844 }, hasTouch: true });
  const inputs = [], errors = [];
  page.on('pageerror', error => errors.push(String(error)));
  page.on('console', message => {
    if (message.type() === 'error') errors.push(message.text());
    if (message.text().startsWith('ARP-WEB-INPUT ')) inputs.push(message.text());
  });
  const canvas = page.locator('#canvas');
  async function action(run, lane, phase) {
    const next = page.waitForEvent('console', {
      predicate: message => message.text().startsWith('ARP-WEB-INPUT '), timeout: 5000
    });
    const [message] = await Promise.all([next, run()]);
    assert.equal(message.text(), 'ARP-WEB-INPUT lane=' + lane + ' phase=' + phase);
  }
  try {
    const ready = page.waitForEvent('console', {
      predicate: message => message.text().startsWith('ARP-WEB-READY '), timeout: 30000
    });
    await Promise.all([ready, page.goto('http://127.0.0.1:' + server.address().port + '/MyGame.html')]);
    let box = await canvas.boundingBox();
    assert(box.y > 0 && Math.abs(box.width / box.height - 16 / 9) < 0.01);
    const tap = y => () => page.touchscreen.tap(box.x + box.width / 2, box.y + box.height * y);
    await page.touchscreen.tap(10, 10); // page margin, outside the canvas
    await action(tap(0.1), 0, 0);
    await action(tap(0.5), 0, 1);
    await page.screenshot({ path: path.join(evidence, 'touch-portrait.png') });
    await page.setViewportSize({ width: 844, height: 390 });
    box = await canvas.boundingBox();
    assert(box.x > 0 && Math.abs(box.width / box.height - 16 / 9) < 0.01);
    await action(tap(0.5), 0, 0);
    const cdp = await page.context().newCDPSession(page);
    const dispatch = (type, y) => cdp.send('Input.dispatchTouchEvent', {
      type, touchPoints: y ? [{ x: 420, y: y * box.height + box.y, id: 0 }] : []
    });
    await action(() => dispatch('touchStart', 0.9), 1, 0);
    await dispatch('touchMove', 0.1);
    await dispatch('touchCancel');
    await action(() => dispatch('touchStart', 0.9), 2, 0);
    await page.evaluate(() => window.dispatchEvent(new Event('blur')));
    await dispatch('touchEnd');
    await page.evaluate(() => window.dispatchEvent(new Event('focus')));
    await action(tap(0.1), 1, 0);
    await action(tap(0.9), 2, 0);
    await action(() => page.keyboard.press('ArrowUp'), 1, 0);
    await action(() => page.keyboard.press('Space'), 1, 1);
    await page.screenshot({ path: path.join(evidence, 'touch-landscape.png') });
    assert.equal(inputs.length, 9);
    assert.deepEqual(errors, []);
    console.log(JSON.stringify({ mode: 'touch', inputs }));
  } finally {
    fs.writeFileSync(path.join(evidence, 'touch.json'), JSON.stringify({ inputs, errors }, null, 2));
    await page.close();
  }
}

server.listen(0, '127.0.0.1', async () => {
  let browser;
  try {
    browser = await chromium.launch(executablePath ? { executablePath } : { channel: 'chrome' });
    const context = await browser.newContext({ viewport: { width: 960, height: 540 } });
    for (const mode of ['clear', 'idle', 'invalid']) await replay(context, mode);
    await saves(context);
    await context.close();
    await touch(browser);
    await audio(browser);
  } catch (error) {
    console.error(error);
    process.exitCode = 1;
  } finally {
    if (browser) await browser.close();
    server.close();
  }
});
