// Real headless-browser checks against a local fake ESP32 API.
// Never opens the user's regular browser profile or uses real Wi-Fi/PIN settings.
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import http from 'node:http';
import {spawn} from 'node:child_process';
import {fileURLToPath} from 'node:url';

const root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
const browserExe = process.argv[2] || 'C:/Program Files (x86)/Microsoft/Edge/Application/msedge.exe';
const html = fs.readFileSync(path.join(root, 'main/lights.html'), 'utf8');
const state = {on:false,r:255,g:255,b:255,brightness:13,name:'OFF',owner:'LIGHTS',emitted:[0,0,0],
  generation:0,applied_generation:0,web_changes:0,key_changes:0,posting_enabled:true,gpio:17,uptime_s:1};
const palette = [[255,0,0],[0,255,0],[0,0,255],[255,255,0],[0,255,255],[255,0,255],[255,255,255]];
let postCount = 0, nextCount = 0, delayPost = 0, failNextOnce = false;
const delay = ms => new Promise(resolve => setTimeout(resolve, ms));
function apply() {
  if (state.owner === 'LIGHTS') {
    state.emitted = state.on ? [state.r,state.g,state.b].map(v => Math.round(v * state.brightness / 100)) : [0,0,0];
    state.applied_generation = state.generation;
  }
}
function next() {
  const index = state.on ? palette.findIndex(rgb => rgb.join(',') === [state.r,state.g,state.b].join(',')) + 1 : 0;
  if (index === palette.length) state.on = false;
  else {state.on = true; [state.r,state.g,state.b] = palette[index];}
  state.generation++; apply();
}
const server = http.createServer(async (request, response) => {
  const reply = (code, body, type = 'application/json') => {response.writeHead(code, {'Content-Type':type,'Cache-Control':'no-store'}); response.end(body);};
  if (request.method === 'GET' && request.url === '/lights') return reply(200, html, 'text/html; charset=utf-8');
  if (request.method === 'GET' && request.url === '/api/lights/status') return reply(200, JSON.stringify(state));
  if (request.method === 'POST') {
    postCount++;
    if (request.headers['x-inbox-pin'] !== '2468') return reply(403, 'PIN 错误', 'text/plain; charset=utf-8');
    if (request.url === '/api/lights/next') {
      nextCount++; state.web_changes++; next();
      if (failNextOnce) {failNextOnce = false; return reply(500, '模拟执行后响应失败');}
      return reply(200, JSON.stringify(state));
    }
    if (request.url === '/api/lights/settings') {
      let body = ''; for await (const part of request) body += part;
      const value = JSON.parse(body);
      assert.equal(typeof value.on, 'boolean');
      for (const key of ['r','g','b','brightness']) assert.ok(Number.isInteger(value[key]) && value[key] >= 0 && value[key] <= (key === 'brightness' ? 100 : 255));
      Object.assign(state, value); state.generation++; state.web_changes++;
      const saved = JSON.stringify(state), wait = delayPost; delayPost = 0;
      setTimeout(apply, 25);
      if (wait) await delay(wait);
      return reply(200, saved);
    }
  }
  reply(404, 'not found', 'text/plain');
});
await new Promise(resolve => server.listen(0, '127.0.0.1', resolve));
const address = `http://127.0.0.1:${server.address().port}/lights`;
const profile = path.join(root, 'build', `lights_web_profile_${Date.now()}`);
const browser = spawn(browserExe, ['--headless=new','--disable-gpu','--no-first-run','--no-default-browser-check',
  '--disable-background-networking','--remote-debugging-port=0',`--user-data-dir=${profile}`,'about:blank'], {windowsHide:true});
let stderr = '', websocket;
try {
  const endpoint = await new Promise((resolve, reject) => {
    const timer = setTimeout(() => reject(new Error('Browser did not start: '+stderr)), 15000);
    browser.stderr.on('data', chunk => {stderr += chunk; const match = stderr.match(/DevTools listening on (ws:\/\/[^\s]+)/); if (match) {clearTimeout(timer); resolve(match[1]);}});
    browser.once('error', error => {clearTimeout(timer); reject(error);});
    browser.once('exit', code => {clearTimeout(timer); reject(new Error('Browser exited: '+code+' '+stderr));});
  });
  websocket = new WebSocket(endpoint);
  await new Promise((resolve, reject) => {websocket.addEventListener('open',resolve,{once:true}); websocket.addEventListener('error',reject,{once:true});});
  let sequence = 0;
  const pending = new Map();
  websocket.addEventListener('message', event => {
    const message = JSON.parse(event.data);
    if (message.id && pending.has(message.id)) {
      const item = pending.get(message.id); pending.delete(message.id); clearTimeout(item.timer);
      if (message.error) item.reject(new Error(JSON.stringify(message.error))); else item.resolve(message.result);
    }
  });
  function call(method, params = {}, sessionId) {
    return new Promise((resolve, reject) => {
      const id = ++sequence, timer = setTimeout(() => {pending.delete(id); reject(new Error('CDP timeout: '+method));},10000);
      pending.set(id,{resolve,reject,timer}); websocket.send(JSON.stringify({id,method,params,sessionId}));
    });
  }
  const {targetId} = await call('Target.createTarget',{url:'about:blank'});
  const {sessionId} = await call('Target.attachToTarget',{targetId,flatten:true});
  await call('Page.enable',{},sessionId);
  await call('Runtime.enable',{},sessionId);
  await call('Emulation.setDeviceMetricsOverride',{width:1080,height:1100,deviceScaleFactor:1,mobile:false},sessionId);
  const pageErrors = [];
  websocket.addEventListener('message', event => {const message=JSON.parse(event.data); if (message.method==='Runtime.exceptionThrown') pageErrors.push(message.params.exceptionDetails);});
  const evaluate = async expression => {
    const result = await call('Runtime.evaluate',{expression,returnByValue:true,awaitPromise:true},sessionId);
    if (result.exceptionDetails) throw new Error(JSON.stringify(result.exceptionDetails));
    return result.result.value;
  };
  async function until(predicate, label, timeout = 5500) {
    const deadline = Date.now()+timeout;
    while (Date.now()<deadline) {if (await predicate()) return; await delay(70);}
    throw new Error('Timed out: '+label);
  }
  const input = (id,value,event='input') => evaluate(`(() => {const e=document.getElementById(${JSON.stringify(id)}); e.value=${JSON.stringify(String(value))}; e.dispatchEvent(new Event(${JSON.stringify(event)},{bubbles:true}));})()`);
  const click = id => evaluate(`document.getElementById(${JSON.stringify(id)}).click()`);
  const text = id => evaluate(`document.getElementById(${JSON.stringify(id)}).textContent`);
  await call('Page.navigate',{url:address},sessionId);
  await until(async () => (await text('connection')) === '已连接','initial state');
  assert.equal(await evaluate('document.getElementById("controls").disabled'),true);
  await input('pin','2468');
  assert.equal(await evaluate('document.getElementById("controls").disabled'),false);
  await evaluate(`document.querySelector(${JSON.stringify('[data-preset="255,0,0"]')}).click()`);
  await until(() => state.on && state.r===255 && state.g===0 && state.b===0,'red preset');
  await input('brightness',50);
  await until(() => state.brightness===50 && state.emitted[0]===128,'brightness');
  await input('hex','#1A80FF');
  await until(() => state.r===26 && state.g===128 && state.b===255,'HEX color');
  await input('gn',64);
  await until(() => state.g===64,'numeric channel');
  await until(async () => !(await evaluate('document.getElementById("next").disabled')),'settled edits');

  delayPost = 350;
  const beforeBurst = postCount;
  await input('r',10);
  await until(() => postCount>beforeBurst,'first delayed POST');
  await input('r',20); await input('b',30);
  await until(() => state.r===20 && state.b===30,'latest edit after old response');
  await until(async () => (await text('previewHex')) === '#14401E','draft not overwritten');
  assert.ok(postCount-beforeBurst <= 3,'Slider requests should coalesce');

  state.on=true; [state.r,state.g,state.b]=[0,255,0]; state.generation++; state.key_changes++; apply();
  await until(async () => (await text('previewHex')) === '#00FF00','physical key reflected in web UI');
  state.owner='MUSIC'; state.emitted=[7,22,33];
  await until(async () => (await text('owner')) === 'MUSIC','ownership');
  await input('hex','#123456');
  await until(() => state.r===18 && state.g===52 && state.b===86,'saved under override');
  assert.deepEqual(state.emitted,[7,22,33],'Web settings must not replace MUSIC output');
  await until(async () => (await text('ownerHint')).includes('暂由 MUSIC'),'override explanation');
  state.owner='LIGHTS'; apply();
  await until(async () => (await text('ownerHint')).includes('LIGHTS 正在控制'),'restored LIGHTS');
  await click('off');
  await until(() => !state.on && state.emitted.every(v => v===0),'off');
  assert.deepEqual([state.r,state.g,state.b,state.brightness],[18,52,86,50]);
  await click('power'); await until(() => state.on && state.emitted.join(',')==='9,26,43','restore retained settings');

  await input('pin','0000'); await input('pin','0000','change');
  const beforeBadPin = postCount;
  await input('hex','#0000FF');
  await until(async () => (await text('status')).includes('PIN 错误'),'bad PIN');
  await delay(1300);
  assert.equal(postCount-beforeBadPin,1,'Do not repeatedly send a rejected PIN');
  assert.deepEqual([state.r,state.g,state.b],[18,52,86]);
  await input('pin','2468'); await input('pin','2468','change');
  await until(() => state.r===0 && state.g===0 && state.b===255,'retry saved draft with correct PIN');
  await until(async () => !(await evaluate('document.getElementById("next").disabled')),'next enabled');

  const beforeNext = nextCount; failNextOnce=true;
  await click('next');
  await until(() => nextCount===beforeNext+1,'next executed');
  await delay(2800);
  assert.equal(nextCount,beforeNext+1,'Uncertain non-idempotent next must never auto-replay');
  await until(async () => (await text('previewHex'))=== '#FFFF00','resync uncertain next');
  assert.equal(pageErrors.length,0,JSON.stringify(pageErrors));

  const desktop = await call('Page.captureScreenshot',{format:'png',captureBeyondViewport:true},sessionId);
  fs.writeFileSync(path.join(root,'build/lights_web_desktop.png'),Buffer.from(desktop.data,'base64'));
  await call('Emulation.setDeviceMetricsOverride',{width:390,height:844,deviceScaleFactor:1,mobile:true},sessionId);
  await delay(150);
  assert.ok(await evaluate('document.documentElement.scrollWidth <= window.innerWidth'),'mobile horizontal overflow');
  const mobile = await call('Page.captureScreenshot',{format:'png',captureBeyondViewport:true},sessionId);
  fs.writeFileSync(path.join(root,'build/lights_web_mobile.png'),Buffer.from(mobile.data,'base64'));
  console.log('PASS: real browser; RGB/HEX/brightness, rapid edit ordering, physical key sync, ownership restoration, off retention, PIN and no duplicate next; desktop/mobile screenshots saved.');
  await call('Browser.close').catch(() => {});
} catch (error) {
  console.error('Browser diagnostics:', stderr);
  throw error;
} finally {
  if (websocket) websocket.close();
  browser.kill();
  server.closeAllConnections();
  await new Promise(resolve => server.close(resolve));
}
