#pragma once

#include <pgmspace.h>

namespace esphome::haspone_tft {

static const char PAGE[] PROGMEM = R"HASP(<!doctype html>
<html lang="en"><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>Nextion firmware · HASPone</title>
<style>
:root{color-scheme:light dark;--bg:#fff;--fg:#182333;--accent:#064a9a;--line:#78889a}
@media(prefers-color-scheme:dark){:root{--bg:#111823;--fg:#f0f5fb;--accent:#9cc8ff;--line:#9aa8b8}}
:root[data-theme=dark]{color-scheme:dark;--bg:#111823;--fg:#f0f5fb;--accent:#9cc8ff;--line:#9aa8b8}
:root[data-theme=light]{color-scheme:light;--bg:#fff;--fg:#182333;--accent:#064a9a;--line:#78889a}
body{background:var(--bg);color:var(--fg);font:1.05rem/1.5 system-ui,sans-serif;margin:0}
main{max-width:39rem;margin:2rem auto;padding:0 1rem}header{display:flex;justify-content:space-between;align-items:center}
a{color:var(--accent)} h1{font-size:1.8rem}h2{font-size:1.25rem}
section{border:1px solid var(--line);padding:.7rem 1rem 1rem;border-radius:.6rem;margin:1rem 0}
label{display:block;margin-bottom:.4rem}input,button{box-sizing:border-box;font:inherit;color:inherit;background:var(--bg);border:1px solid var(--line);border-radius:.35rem;padding:.45rem .7rem}
input{width:100%;margin-bottom:.7rem}button{cursor:pointer}button:disabled{opacity:.58;cursor:default}
progress{width:100%;height:1.25rem;accent-color:var(--accent)}:focus-visible{outline:3px solid var(--accent);outline-offset:2px}
</style>
<main>
<header><a href="/">ESPHome device</a><button id="theme" type="button">Change theme</button></header>
<h1>Nextion firmware</h1>
<section><h2>Upload a file</h2><form id="fileForm">
<label for="tft">Compiled TFT for this panel</label><input id="tft" type="file" accept=".tft" required>
<button type="submit">Upload TFT</button></form></section>
<section><h2>Install from a URL</h2><form id="urlForm">
<label for="url">HTTP or HTTPS file URL</label><input id="url" type="url" maxlength="1024" required>
<button type="submit">Fetch and install</button></form></section>
<progress id="progress" max="1" value="0" aria-label="Transfer progress"></progress>
<p id="status" role="status" aria-live="polite">Ready.</p><button id="cancel" type="button" hidden>Cancel transfer</button>
</main>
<script>
const get=id=>document.getElementById(id),status=get('status'),progress=get('progress'),cancel=get('cancel');
const controls=[...document.querySelectorAll('form button, form input')];
let token=0;
const savedTheme=localStorage.getItem('haspone-theme');
if(savedTheme)document.documentElement.dataset.theme=savedTheme;
get('theme').onclick=()=>{
  const current=document.documentElement.dataset.theme||(matchMedia('(prefers-color-scheme: dark)').matches?'dark':'light');
  const theme=current==='dark'?'light':'dark';document.documentElement.dataset.theme=theme;localStorage.setItem('haspone-theme',theme);
};
const sleep=ms=>new Promise(done=>setTimeout(done,ms));
async function request(path,body){
  const response=await fetch('/nextion/'+path,body===undefined?{cache:'no-store'}:{method:'POST',headers:{'X-HASPone-TFT':'1'},body});
  if(!response.ok)throw new Error(await response.text()||'Request failed');
  return response;
}
function show(data){
  progress.max=data.total||1;progress.value=data.received;
  if(data.state==='complete'){status.textContent='TFT sent successfully. The display and ESPHome will restart.';return;}
  if(data.state==='failed')throw new Error(data.error);
  status.textContent=data.total?`${Math.floor(100*data.received/data.total)}% · ${data.received.toLocaleString()} of ${data.total.toLocaleString()} bytes acknowledged`:'Contacting the file server…';
}
async function waitFor(predicate){
  for(;;){
    const data=await (await request('status')).json();
    if(data.token!==token)throw new Error('The device started another transfer or restarted.');
    show(data);
    if(predicate(data))return;
    await sleep(75);
  }
}
async function run(transfer){
  controls.forEach(control=>control.disabled=true);progress.value=0;
  try{await transfer();}catch(error){status.textContent=error.message;}
  finally{controls.forEach(control=>control.disabled=false);cancel.hidden=true;token=0;}
}
get('fileForm').onsubmit=event=>{
  event.preventDefault();const file=get('tft').files[0];
  if(!file)return;
  run(async()=>{
    token=(await (await request('start?size='+file.size,new Blob())).json()).token;cancel.hidden=false;
    for(let offset=0;offset<file.size;offset+=4096){
      const end=Math.min(offset+4096,file.size);
      await request('block?token='+token+'&offset='+offset,file.slice(offset,end,'application/octet-stream'));
      await waitFor(data=>end===file.size?data.state==='complete':data.received===end&&data.state==='ready');
    }
  });
};
get('urlForm').onsubmit=event=>{
  event.preventDefault();const url=get('url').value;
  run(async()=>{
    token=(await (await request('fetch?url='+encodeURIComponent(url),new Blob())).json()).token;cancel.hidden=false;
    await waitFor(data=>data.state==='complete');
  });
};
cancel.onclick=async()=>{
  try{await request('cancel?token='+token,new Blob());}catch(error){status.textContent=error.message;}
};
request('status').then(response=>response.json()).then(data=>{
  if(data.state==='busy'||data.state==='ready')run(async()=>{token=data.token;cancel.hidden=false;await waitFor(current=>current.state==='complete');});
}).catch(()=>{});
</script></html>)HASP";

}  // namespace esphome::haspone_tft
