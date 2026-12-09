#pragma once

#include <Arduino.h>

namespace web_pages {

const char dashboard[] PROGMEM =
R"HTML(<!doctype html>
<html lang="zh-CN">
<head>
<meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>T-2CAN 控制台</title>
<style>
*{box-sizing:border-box}
body{margin:0;background:#0c1016;color:#f0f2f6;font:15px/1.5 system-ui,-apple-system,"Microsoft YaHei",sans-serif}
main{max-width:450px;margin:auto;padding:20px 12px}
h1{font-size:20px;margin:0 0 4px}.sub{color:#8d99a8;font-size:12px;margin:0 0 18px}
.card{background:#151b22;border-radius:10px;padding:15px;margin-bottom:10px}
.heading{display:flex;justify-content:space-between;align-items:center;font-weight:600;margin-bottom:6px}
.badge{font-size:12px;color:#aeb9c6;background:#29323b;padding:3px 9px;border-radius:15px}
.badge.ok{color:#baf5c8;background:#1f3a29}.badge.warn{color:#f5dca8;background:#3a3220}.badge.err{color:#f5b8b8;background:#3a2323}
.row{display:flex;justify-content:space-between;align-items:center;gap:16px;padding:15px 0;border-top:1px solid #252c35}
.row:first-of-type{border-top:0}.row .lbl{font-weight:500}
.row .val{font-size:13px;color:#aab5c4;display:flex;align-items:center;gap:8px}
.dot{width:8px;height:8px;border-radius:50%;background:#3c4652;flex:none}.dot.ok{background:#4ade80}.dot.warn{background:#facc15}.dot.err{background:#f87171}
.muted{color:#8d99a8}.lock{color:#f5dca8}.sub2{font-size:11px;color:#7a8698;margin-top:2px}
.switch{position:relative;display:inline-block;width:52px;height:30px;flex:none}.switch input{opacity:0;width:0;height:0}
.slider{position:absolute;cursor:pointer;inset:0;background:#3c4652;transition:.2s;border-radius:30px}
.slider:before{content:"";position:absolute;height:22px;width:22px;left:4px;bottom:4px;background:#fff;transition:.2s;border-radius:50%}
.switch input:checked + .slider{background:#2f6fed}.switch input:checked + .slider:before{transform:translateX(22px)}
.switch input:disabled + .slider{opacity:.5;cursor:default}.footer{color:#5f6b7a;font-size:11px;margin-top:18px;text-align:center}
</style></head>
<body><main>
<h1>T-2CAN</h1><p class="sub">双路监视 · CAN A=Chassis · CAN B=Vehicle</p>
<section class="card">
  <div class="heading"><span>连接状态</span><span class="badge" id="linkBadge">未连接</span></div>
  <div class="row"><span class="lbl">CAN A · CHASSIS</span><span class="val"><span class="dot" id="dA"></span><span id="vA">—</span></span></div>
  <div class="row"><span class="lbl">CAN B · VEHICLE</span><span class="val"><span class="dot" id="dB"></span><span id="vB">—</span></span></div>
</section>
<section class="card">
  <div class="heading" style="margin-bottom:0"><span>功能开关</span></div>
  <div class="row"><span class="lbl">打灯自动变道设置</span><label class="switch"><input id="autoLc" type="checkbox" aria-label="打灯自动变道设置"><span class="slider"></span></label></div>
  <div id="autoMsg" class="muted" aria-live="polite"></div>
  <div class="row"><span><span class="lbl">AP 免打扰</span><span class="sub2" style="display:block">右滚轮 +1 / -1，每组后间隔约 2 秒</span></span><label class="switch"><input id="dnd" type="checkbox" aria-label="AP 免打扰"><span class="slider"></span></label></div>
  <div id="dndMsg" class="muted" aria-live="polite"></div>
</section>
<p class="footer">T-2CAN 控制台 · <a href="/update" style="color:#7aa7ff">OTA 固件更新</a></p>
</main>
<script>
(function(){
  var POLL_MS = 2000;
  function $(id){ return document.getElementById(id); }
  var els = {};
  ['linkBadge','vA','dA','vB','dB','autoLc','autoMsg','dnd','dndMsg'].forEach(function(id){ els[id] = $(id); });
  var messages = {autoMsg:'', dndMsg:''};
  var errors = {autoMsg:false, dndMsg:false};
  function message(id, text, error){ messages[id]=text; errors[id]=!!error; els[id].textContent=text; els[id].className=error?'lock':'muted'; }
  function displayMessage(id, fallback, storageBad){
    var text=messages[id] || fallback || '';
    if(storageBad) text+=(text?' · ':'')+'配置存储不可用，重启后状态可能不同';
    els[id].textContent=text; els[id].className=(errors[id] || storageBad)?'lock':'muted';
  }
  function level(txt){
    if(txt.indexOf('接收中')===0 || txt.indexOf('在线')===0) return 'ok';
    if(txt.indexOf('无近期')===0 || txt.indexOf('初始化')===0 || txt.indexOf('离线')===0) return 'warn';
    return 'err';
  }
  function setBadge(text, cls){ els.linkBadge.textContent=text; els.linkBadge.className='badge '+cls; }
  function apply(s){
    var a=typeof s.a==='string'?s.a:'未知', b=typeof s.b==='string'?s.b:'未知';
    els.vA.textContent=a; els.dA.className='dot '+level(a);
    els.vB.textContent=b; els.dB.className='dot '+level(b);
    els.autoLc.checked=!!s.autoLcEnabled; els.dnd.checked=!!s.dndEnabled;
    displayMessage('autoMsg','',s.autoLcNvsReady===false);
    displayMessage('dndMsg','',s.dndNvsReady===false);
    var anyOk=[a,b].some(function(x){return x.indexOf('接收中')===0 || x.indexOf('在线')===0;});
    setBadge(anyOk?'在线':'已连接 · 无数据',anyOk?'ok':'warn');
  }
  function disconnected(){ setBadge('未连接','err'); els.vA.textContent=els.vB.textContent='连接中断'; els.dA.className=els.dB.className='dot err'; }
  function poll(){ return fetch('/status',{cache:'no-store',credentials:'same-origin'}).then(function(r){if(!r.ok) throw new Error('HTTP '+r.status); return r.json();}).then(apply).catch(disconnected); }
  function post(url,params){
    var body=Object.keys(params).map(function(k){return encodeURIComponent(k)+'='+encodeURIComponent(params[k]);}).join('&');
    return fetch(url,{method:'POST',credentials:'same-origin',headers:{'Content-Type':'application/x-www-form-urlencoded'},body:body}).then(function(r){
      return r.json().then(function(result){if(!r.ok || result.ok!==true) throw new Error(result.error || ('请求失败 HTTP '+r.status)); return result;});
    });
  }
  function bindSwitch(id,url,param,msg){
    els[id].addEventListener('change',function(){
      var params={}; params[param]=this.checked?'1':'0';
      post(url,params).then(function(){ message(msg,'已保存请求，车辆效果未确认。',false); return poll(); })
        .catch(function(e){ message(msg,'操作失败：'+e.message,true); return poll(); });
    });
  }
  bindSwitch('autoLc','/auto-lane-change','enable','autoMsg');
  bindSwitch('dnd','/dnd','enable','dndMsg');
  poll(); setInterval(poll,POLL_MS);
})();
</script></body></html>)HTML";

const char otaUpload[] PROGMEM =
"<!doctype html><meta charset='utf-8'><meta name='viewport' content='width=device-width,initial-scale=1'>"
    "<body style='font-family:system-ui;max-width:420px;margin:auto;padding:20px;background:#0c1016;color:#f0f2f6'>"
    "<h3>OTA 固件更新</h3><p style='color:#8d99a8;font-size:13px'>选择 PlatformIO 生成的 <code>firmware.bin</code>，上传成功后自动重启。</p>"
    "<form method='POST' action='/update' enctype='multipart/form-data'>"
    "<input type='file' name='firmware' accept='.bin,application/octet-stream' required><br><br>"
    "<button type='submit' style='background:#2f6fed;color:#fff;border:0;border-radius:8px;padding:11px 16px;font-size:15px'>上传并刷写</button></form>"
    "<p><a style='color:#7aa7ff' href='/'>返回控制台</a></p></body>";

const char otaSuccess[] PROGMEM =
"<meta charset=utf-8><body style='font-family:system-ui;padding:24px'><h3>OTA 成功，正在重启…</h3></body>";

const char otaFailure[] PROGMEM =
"<meta charset=utf-8><body style='font-family:system-ui;padding:24px'><h3>OTA 失败，保持当前固件。</h3></body>";

}  // namespace web_pages
