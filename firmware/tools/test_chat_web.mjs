// Real Edge checks against a fake localhost API; no real PIN or browser profile.
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import http from 'node:http';
import {spawn} from 'node:child_process';
import {fileURLToPath} from 'node:url';
const root=path.resolve(path.dirname(fileURLToPath(import.meta.url)),'..');
const html=fs.readFileSync(path.join(root,'main/chat.html'),'utf8');
const state={active:false,bound:true,busy:false,truncated:false,phase:'IDLE',code:'',hint:'等待进入',
 question:'',answer:'',request_id:0,characters:0,replies:0,page:1,pages:1,question_max_bytes:48,free_heap:100000};
let sends=0;
const delay=ms=>new Promise(r=>setTimeout(r,ms));
const server=http.createServer(async(req,res)=>{
 const reply=(code,text,type='text/plain; charset=utf-8')=>{res.writeHead(code,{'Content-Type':type});res.end(text);};
 if(req.url==='/chat')return reply(200,html,'text/html; charset=utf-8');
 if(req.headers['x-inbox-pin']!=='2468')return reply(403,'PIN 错误');
 if(req.method==='GET')return reply(200,JSON.stringify(state),'application/json; charset=utf-8');
 let body='';for await(const chunk of req)body+=chunk;
 if(req.url==='/api/chat/open'){state.active=true;state.phase='READY';}
 if(req.url==='/api/chat/send'){
  assert.ok(Buffer.byteLength(body)<=48);sends++;state.question=body;state.request_id++;
  state.busy=true;state.phase='REPLYING';state.answer='';state.pages=2;
  setTimeout(()=>{state.answer='你好，网页和 OLED 都能显示小智回复。'.repeat(3);state.characters=[...state.answer].length;
    state.busy=false;state.phase='READY';state.replies++;},300);
 }
 if(req.url==='/api/chat/page')state.page=body==='+'?2:1;
 if(req.url==='/api/chat/clear'){state.answer='';state.question='';state.request_id++;}
 reply(202,'已接收');
});
await new Promise(r=>server.listen(0,'127.0.0.1',r));
const address=`http://127.0.0.1:${server.address().port}/chat`;
const browser=spawn('C:/Program Files (x86)/Microsoft/Edge/Application/msedge.exe',[
 '--headless=new','--disable-gpu','--no-first-run','--no-default-browser-check','--disable-background-networking',
 '--remote-debugging-port=0',`--user-data-dir=${path.join(root,'build',`chat_web_profile_${Date.now()}`)}`,'about:blank'],{windowsHide:true});
let websocket,stderr='';
try{
 const endpoint=await new Promise((resolve,reject)=>{
  const timer=setTimeout(()=>reject(new Error('Browser start timeout: '+stderr)),15000);
  browser.stderr.on('data',chunk=>{stderr+=chunk;const match=stderr.match(/DevTools listening on (ws:\/\/[^\s]+)/);if(match){clearTimeout(timer);resolve(match[1]);}});
  browser.once('error',e=>{clearTimeout(timer);reject(e);});
  browser.once('exit',code=>{clearTimeout(timer);reject(new Error('Browser exited: '+code));});
 });
 websocket=new WebSocket(endpoint);
 await new Promise((r,j)=>{websocket.addEventListener('open',r,{once:true});websocket.addEventListener('error',j,{once:true});});
 let sequence=0;const pending=new Map(),errors=[];
 websocket.addEventListener('message',event=>{
  const m=JSON.parse(event.data);
  if(m.method==='Runtime.exceptionThrown')errors.push(m.params.exceptionDetails);
  if(m.id&&pending.has(m.id)){const p=pending.get(m.id);pending.delete(m.id);clearTimeout(p.timer);m.error?p.reject(new Error(JSON.stringify(m.error))):p.resolve(m.result);}
 });
 function call(method,params={},sessionId){return new Promise((resolve,reject)=>{const id=++sequence,timer=setTimeout(()=>reject(new Error(method+' timeout')),10000);pending.set(id,{resolve,reject,timer});websocket.send(JSON.stringify({id,method,params,sessionId}));});}
 const {targetId}=await call('Target.createTarget',{url:'about:blank'});
 const {sessionId}=await call('Target.attachToTarget',{targetId,flatten:true});
 await call('Page.enable',{},sessionId);await call('Runtime.enable',{},sessionId);
 await call('Emulation.setDeviceMetricsOverride',{width:390,height:900,deviceScaleFactor:1,mobile:true},sessionId);
 const evaluate=async expression=>{const r=await call('Runtime.evaluate',{expression,returnByValue:true,awaitPromise:true},sessionId);if(r.exceptionDetails)throw new Error(JSON.stringify(r.exceptionDetails));return r.result.value;};
 const input=(id,value)=>evaluate(`(()=>{const e=document.getElementById(${JSON.stringify(id)});e.value=${JSON.stringify(value)};e.dispatchEvent(new Event('input',{bubbles:true}));})()`);
 const click=id=>evaluate(`document.getElementById(${JSON.stringify(id)}).click()`);
 const text=id=>evaluate(`document.getElementById(${JSON.stringify(id)}).textContent`);
 const disabled=id=>evaluate(`document.getElementById(${JSON.stringify(id)}).disabled`);
 async function until(check,label){const deadline=Date.now()+7000;while(Date.now()<deadline){if(await check())return;await delay(80);}throw new Error('Timed out: '+label);}
 await call('Page.navigate',{url:address},sessionId);
 await until(()=>disabled('send'),'initial controls');
 await input('pin','0000');await until(async()=>(await text('feedback')).includes('PIN 不正确'),'bad PIN');
 await input('pin','2468');await until(async()=>(await text('phase')).includes('IDLE'),'authenticated state');
 await click('open');await until(async()=>(await text('phase')).includes('READY'),'open screen');
 await input('question','请用一句话解释天空为什么是蓝色？');assert.equal(await text('length'),'48 / 48 字节');assert.equal(await disabled('send'),false);
 await input('question','你好，请用一句简短的中文介绍你自己。');assert.equal(await disabled('send'),true);await click('send');assert.equal(sends,0);
 await input('question','天空为什么是蓝色？');await click('send');await until(()=>sends===1,'single submission');
 await until(async()=>(await text('messages')).includes('网页和 OLED'),'streamed reply');assert.equal(sends,1);
 await click('next');await until(async()=>(await text('oled')).includes('2 / 2'),'OLED next');
 await click('prev');await until(async()=>(await text('oled')).includes('1 / 2'),'OLED previous');
 state.truncated=true;await until(async()=>(await text('hint')).includes('4096'),'truncation warning');
 assert.equal(await evaluate('document.documentElement.scrollWidth>window.innerWidth'),false,'mobile horizontal overflow');
 assert.deepEqual(errors,[],'browser exceptions');
 const screenshot=await call('Page.captureScreenshot',{format:'png',captureBeyondViewport:true},sessionId);
 fs.writeFileSync(path.join(root,'build/chat_web_mobile.png'),Buffer.from(screenshot.data,'base64'));
 await click('clear');await until(async()=>(await text('messages')).includes('最新回复'),'cleared placeholder');
 assert.equal(await evaluate('document.querySelectorAll(".bubble").length'),0,'clear browser history');
 await delay(1200);assert.equal(await evaluate('document.querySelectorAll(".bubble").length'),0,'clear stays cleared after poll');
 console.log('chat web: PIN, open, 48-byte limit, stream, pagination, truncation warning, clear, mobile layout passed');
}finally{
 if(websocket&&websocket.readyState===WebSocket.OPEN)websocket.close();
 browser.kill();server.closeAllConnections();await new Promise(r=>server.close(r));
}
