// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// The serial console page, served at /serial.
//
// It fetches /serial-token (which needs the password), then opens
// ws://<host>:81/<token>. Binary messages are the PIC's serial bytes, both
// ways. Text messages from the board: "baud N", "busy", "idle <result>",
// "reset". Text messages to it: "reset", "baud N".
#pragma once

#include <Arduino.h>

const char CONSOLE_PAGE[] PROGMEM = R"PAGE(<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>PIC serial console</title>
<style>
:root { color-scheme: light dark; --bg:#f6f7f5; --panel:#fff; --ink:#1d2420;
  --dim:#66706a; --line:#ccd2cd; --sent:#0a62a8; --note:#8a5300; --ok:#1c7a3d; --bad:#b3261e; }
@media (prefers-color-scheme: dark) { :root { --bg:#141816; --panel:#0c0f0d;
  --ink:#d9e2dc; --dim:#8b978f; --line:#333c36; --sent:#7cbcf2; --note:#e2b05e; --ok:#62c987; --bad:#f2857d; } }
* { box-sizing: border-box; }
html, body { height: 100%; margin: 0; }
body { display: flex; flex-direction: column; gap: 8px; padding: 10px;
  background: var(--bg); color: var(--ink); font: 14px system-ui, sans-serif; }
.bar { display: flex; flex-wrap: wrap; gap: 8px 14px; align-items: center; }
h1 { font-size: 15px; margin: 0; }
#state { color: var(--bad); }
#state.on { color: var(--ok); }
.gap { flex: 1; }
#log { flex: 1; min-height: 0; overflow: auto; margin: 0; padding: 8px;
  background: var(--panel); border: 1px solid var(--line); border-radius: 4px;
  font: 13px/1.45 ui-monospace, Menlo, Consolas, monospace;
  white-space: pre-wrap; overflow-wrap: anywhere; }
#log .t { color: var(--dim); }
#log .sent { color: var(--sent); }
#log .note { color: var(--note); }
#log div { min-height: 1.45em; }
button, select, input[type=text] { font: inherit; color: inherit;
  background: var(--panel); border: 1px solid var(--line); border-radius: 4px; padding: 5px 9px; }
button { cursor: pointer; }
button[aria-pressed=true] { border-color: var(--note); color: var(--note); }
#text { flex: 1; min-width: 12em; font-family: ui-monospace, Menlo, Consolas, monospace; }
</style>
</head>
<body>
<div class="bar">
  <h1>PIC serial console</h1>
  <span id="state" role="status">connecting</span>
  <span class="gap"></span>
  <label>Baud <select id="baud"></select></label>
  <button id="reset">Restart PIC</button>
</div>
<div id="log" tabindex="0" aria-label="Serial output"></div>
<form class="bar" id="form">
  <input type="text" id="text" autocomplete="off" autocapitalize="off" spellcheck="false" aria-label="Text to send">
  <select id="ending" aria-label="What to send">
    <option value="cr">text + CR</option>
    <option value="lf">text + LF</option>
    <option value="crlf">text + CR LF</option>
    <option value="none">text only</option>
    <option value="hex">hex bytes</option>
  </select>
  <button>Send</button>
</form>
<div class="bar">
  <label><input type="checkbox" id="hex"> Show as hex</label>
  <label><input type="checkbox" id="times"> Times</label>
  <label><input type="checkbox" id="mine" checked> Show what I send</label>
  <span class="gap"></span>
  <button id="pause" aria-pressed="false">Pause</button>
  <button id="clear">Clear</button>
</div>
<script>
'use strict';
const $ = id => document.getElementById(id);
const log = $('log'), MAX_LINES = 5000, MAX_HELD = 20000;
let socket = null, line = null, held = [], paused = false, decoder = new TextDecoder();
let history = [], at = 0;

for (const id of ['hex', 'times', 'mine', 'ending']) {
  const box = $(id), key = box.type === 'checkbox' ? 'checked' : 'value';
  try {
    const old = localStorage.getItem('console-' + id);
    if (old !== null) box[key] = key === 'checked' ? old === 'true' : old;
  } catch (e) {}
  box.addEventListener('change', () => {
    line = null;
    try { localStorage.setItem('console-' + id, box[key]); } catch (e) {}
  });
}

function setBaud(rate) {
  const list = $('baud'), rates = [1200, 9600, 19200, 38400, 57600, 115200, 230400, 416666, 420000];
  if (!rates.includes(rate)) rates.push(rate);
  rates.sort((a, b) => a - b);
  list.replaceChildren(...rates.map(r => new Option(r, r, false, r === rate)));
}

function span(kind, text) {
  const s = document.createElement('span');
  if (kind) s.className = kind;
  s.textContent = text;
  return s;
}
function startLine(when) {
  line = document.createElement('div');
  if ($('times').checked) {
    const p = (n, w) => String(n).padStart(w, '0');
    line.append(span('t', p(when.getHours(), 2) + ':' + p(when.getMinutes(), 2) + ':' +
      p(when.getSeconds(), 2) + '.' + p(when.getMilliseconds(), 3) + '  '));
  }
  log.append(line);
  while (log.childElementCount > MAX_LINES) log.firstChild.remove();
}
function wholeLine(kind, text, when) {
  startLine(when);
  line.append(span(kind, text));
  line = null;
}
function hexLines(bytes, kind, when) {
  for (let i = 0; i < bytes.length; i += 16) {
    const part = [...bytes.slice(i, i + 16)];
    const hex = part.map(b => b.toString(16).padStart(2, '0').toUpperCase()).join(' ');
    const text = part.map(b => b > 31 && b < 127 ? String.fromCharCode(b) : '.').join('');
    wholeLine(kind, hex.padEnd(49) + text, when);
  }
}
function draw(item) {
  const follow = log.scrollHeight - log.scrollTop - log.clientHeight < 30;
  if (item.note !== undefined) {
    wholeLine('note', item.note, item.when);
  } else if ($('hex').checked || item.asHex) {
    hexLines(item.bytes, item.sent ? 'sent' : '', item.when);
  } else if (item.sent) {
    wholeLine('sent', '> ' + new TextDecoder().decode(item.bytes).replace(/[\r\n]+$/, ''), item.when);
  } else {
    // A lone CR counts as a line end, as does CR LF or LF.
    const text = decoder.decode(item.bytes, {stream: true});
    for (const c of text.split(/(\r\n|\r|\n)/)) {
      if (c === '') continue;
      if (c === '\n' && draw.afterCr) { draw.afterCr = false; continue; }
      draw.afterCr = c === '\r';
      if (/^[\r\n]/.test(c)) {
        if (!line) startLine(item.when);
        line = null;
      } else {
        if (!line) startLine(item.when);
        line.append(c);
      }
    }
  }
  if (follow) log.scrollTop = log.scrollHeight;
}
function show(item) {
  item.when = new Date();
  if (!paused) return draw(item);
  held.push(item);
  if (held.length > MAX_HELD) held.shift();
  $('pause').textContent = 'Resume (' + held.length + ')';
}

function state(text, on) {
  $('state').textContent = text;
  $('state').className = on ? 'on' : '';
}
async function connect() {
  let token;
  try {
    const reply = await fetch('/serial-token', {cache: 'no-store'});
    if (!reply.ok) throw new Error(reply.status);
    token = (await reply.text()).trim();
  } catch (e) {
    state('no answer, retrying');
    setTimeout(connect, 2000);
    return;
  }
  const s = new WebSocket('ws://' + location.hostname + ':' + (window.WS_PORT || 81) + '/' + token);
  s.binaryType = 'arraybuffer';
  s.onopen = () => { socket = s; state('connected', true); };
  s.onclose = () => {
    if (socket === s) show({note: '--- connection lost ---'});
    socket = null;
    state('disconnected, retrying');
    setTimeout(connect, 2000);
  };
  s.onmessage = m => {
    if (typeof m.data !== 'string') return show({bytes: new Uint8Array(m.data)});
    const cut = m.data.indexOf(' '), word = cut < 0 ? m.data : m.data.slice(0, cut);
    const rest = cut < 0 ? '' : m.data.slice(cut + 1);
    if (word === 'baud') setBaud(Number(rest));
    else if (word === 'busy') { state('programming the PIC', true); show({note: '--- programming the PIC ---'}); }
    else if (word === 'idle') { state('connected', true); show({note: '--- ' + rest + ' ---'}); }
    else if (word === 'reset') show({note: '--- PIC restarted ---'});
    else show({note: '--- ' + m.data + ' ---'});
  };
}

$('form').addEventListener('submit', e => {
  e.preventDefault();
  const box = $('text'), how = $('ending').value;
  let bytes;
  if (how === 'hex') {
    const digits = box.value.replace(/0x/gi, '').replace(/[\s,]/g, '');
    if (!digits || digits.length % 2 || /[^0-9a-f]/i.test(digits)) {
      show({note: '--- not sent: hex needs pairs of digits, such as C8 04 1F ---'});
      return;
    }
    bytes = Uint8Array.from(digits.match(/../g), h => parseInt(h, 16));
  } else {
    bytes = new TextEncoder().encode(box.value + {cr: '\r', lf: '\n', crlf: '\r\n', none: ''}[how]);
  }
  if (!bytes.length) return;
  if (!socket) { show({note: '--- not sent: no connection ---'}); return; }
  if (bytes.length > 256) { show({note: '--- not sent: 256 bytes at most ---'}); return; }
  socket.send(bytes);
  if ($('mine').checked) show({bytes, sent: true, asHex: how === 'hex'});
  if (box.value && history[history.length - 1] !== box.value) history.push(box.value);
  at = history.length;
  box.value = '';
});
$('text').addEventListener('keydown', e => {
  const step = e.key === 'ArrowUp' ? -1 : e.key === 'ArrowDown' ? 1 : 0;
  if (!step || !history.length) return;
  e.preventDefault();
  at = Math.max(0, Math.min(history.length, at + step));
  e.target.value = history[at] || '';
});
$('baud').addEventListener('change', e => { if (socket) socket.send('baud ' + e.target.value); });
$('reset').addEventListener('click', () => { if (socket) socket.send('reset'); });
$('clear').addEventListener('click', () => { log.replaceChildren(); line = null; held = [];
  if (paused) $('pause').textContent = 'Resume'; });
$('pause').addEventListener('click', () => {
  paused = !paused;
  $('pause').setAttribute('aria-pressed', paused);
  $('pause').textContent = paused ? 'Resume' : 'Pause';
  if (!paused) { held.forEach(draw); held = []; }
});
setBaud(115200);
connect();
$('text').focus();
</script>
</body>
</html>
)PAGE";
