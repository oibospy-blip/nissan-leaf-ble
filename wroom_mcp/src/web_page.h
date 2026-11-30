#pragma once
// SoftAP dashboard — offline (no CDN)

static const char INDEX_HTML[] PROGMEM = R"HTML(<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="utf-8"/>
<meta name="viewport" content="width=device-width,initial-scale=1,viewport-fit=cover"/>
<meta http-equiv="Cache-Control" content="no-store, no-cache, must-revalidate, max-age=0"/>
<meta http-equiv="Pragma" content="no-cache"/>
<meta http-equiv="Expires" content="0"/>
<title>LEAF</title>
<style>
:root{--bg:#0f1410;--panel:#182019;--ink:#e8f0e4;--muted:#8a9a86;--soc:#6dbf6a;--soh:#c4b06a;--amp:#6aa7c4;--tmp:#c48a6a;--wait:#c47a5a;--line:#2a352c;--ok:#9fd89a}
*{box-sizing:border-box}body{margin:0;min-height:100vh;background:radial-gradient(120% 80% at 50% -10%,#1c2a1e 0%,var(--bg) 55%);color:var(--ink);font-family:"Segoe UI",system-ui,sans-serif;padding:1rem 1rem 2rem}
header{text-align:center;margin:.4rem 0 .75rem}.brand{font-size:clamp(2.2rem,9vw,3.4rem);font-weight:700;letter-spacing:.18em;margin:0}
.sub{color:var(--muted);margin:.3rem 0 0;font-size:.9rem}
.toplink{display:inline-block;margin-top:.55rem;color:var(--soc);font-size:.9rem;font-weight:600;text-decoration:none;border-bottom:1px solid #3a5a3a}
.wrap{max-width:880px;margin:0 auto;display:grid;gap:.75rem}
.row{display:grid;gap:.75rem}@media(min-width:640px){.row2{grid-template-columns:1fr 1fr}.row3{grid-template-columns:1fr 1fr 1fr}.row4{grid-template-columns:1fr 1fr 1fr 1fr}}
.card{background:var(--panel);border:1px solid var(--line);border-radius:14px;padding:.9rem 1rem}
.card.cells{border-color:#3a5a3a;box-shadow:0 0 0 1px #243024 inset}
.lbl{color:var(--muted);font-size:.72rem;letter-spacing:.08em;text-transform:uppercase}
.big{font-size:clamp(2.2rem,10vw,3.4rem);font-weight:700;line-height:1.05;margin:.15rem 0}.soc{color:var(--soc)}.soh{color:var(--soh)}
.num{font-size:clamp(1.35rem,5vw,1.85rem);font-weight:700;margin:.1rem 0}.meta{color:var(--muted);font-size:.8rem}
.badge{display:inline-block;padding:.15rem .5rem;border-radius:999px;font-size:.72rem;border:1px solid var(--line);color:var(--muted)}.badge.ok{color:var(--ok);border-color:#3a5a3a}.badge.wait{color:var(--wait);border-color:#5a3a2a}
h2{font-size:.95rem;margin:0 0 .5rem;color:var(--ink);font-weight:700}
canvas{width:100%;height:180px;display:block;background:#121812;border-radius:10px}
#cCells{height:200px;min-height:200px;border:1px solid #2a352c}
.kv{display:flex;justify-content:space-between;gap:.5rem;padding:.28rem 0;border-bottom:1px solid #222a23;font-size:.9rem}.kv:last-child{border:0}.kv span:last-child{font-weight:600}
.btn{appearance:none;border:1px solid #3a5a3a;background:#1e2e20;color:var(--ink);border-radius:10px;padding:.45rem .9rem;font-weight:600;cursor:pointer}
.btn:active{opacity:.8}.foot{text-align:center;color:var(--muted);font-size:.75rem;margin-top:.5rem}
.rowhead{display:flex;justify-content:space-between;align-items:center;gap:.5rem;flex-wrap:wrap;margin-bottom:.45rem}
</style>
</head>
<body>
<header>
  <p class="brand">LEAF</p>
  <p class="sub">ZE1 EV-CAN · SoftAP dashboard</p>
  <a class="toplink" href="#raw">Raw CAN ↓</a>
  · <a class="toplink" href="#scans">Scans ↓</a>
  · <a class="toplink" href="#logs">Logs ↓</a>
</header>
<div class="wrap">
  <div class="card cells" id="raw">
    <div class="rowhead">
      <h2 style="margin:0">Raw CAN sniffer</h2>
      <span class="badge wait" id="rawBadge">RX 0</span>
    </div>
    <div class="meta" id="rawMeta">LISTEN · 500 kbps · waiting for any frame</div>
    <div class="kv"><span>RX total / last ID</span><span id="rawRx">0 / —</span></div>
    <div class="kv"><span>Recent IDs</span><span id="rawIds" style="font-size:.75rem;word-break:break-all">—</span></div>
    <div class="kv"><span>TEC / REC / bus_err</span><span id="rawErr">0 / 0 / 0</span></div>
    <div class="kv"><span>Bus-off</span><span id="rawOff">no</span></div>
    <div style="display:flex;flex-wrap:wrap;gap:.4rem;margin-top:.55rem">
      <button class="btn" type="button" id="btn500">500 kbps</button>
      <button class="btn" type="button" id="btn250">250 kbps</button>
      <button class="btn" type="button" id="btnListen">LISTEN</button>
      <button class="btn" type="button" id="btnNormal">NORMAL</button>
      <button class="btn" type="button" id="btnSwap">Swap TX/RX</button>
    </div>
    <div class="meta" style="margin-top:.45rem">Ignition/Ready ON. ZE1 OBD 6/14 may be gated CAR-CAN (not EV-CAN).</div>
  </div>

  <div class="card cells" id="scans">
    <div class="rowhead">
      <h2 style="margin:0">Timed bus scans (saved to flash)</h2>
      <span class="badge wait" id="scanBadge">idle</span>
    </div>
    <div class="meta" id="scanMeta">Pick bitrate/mode · each run lasts ~8s · results kept after reboot</div>
    <div class="kv"><span>Live RX this scan</span><span id="scanRx">—</span></div>
    <div class="kv"><span>Last saved</span><span id="scanLast">—</span></div>
    <div style="display:flex;flex-wrap:wrap;gap:.4rem;margin-top:.55rem">
      <button class="btn" type="button" data-scan="500,listen,0">Scan 500k LISTEN</button>
      <button class="btn" type="button" data-scan="250,listen,0">Scan 250k LISTEN</button>
      <button class="btn" type="button" data-scan="500,normal,0">Scan 500k NORMAL</button>
      <button class="btn" type="button" data-scan="250,normal,0">Scan 250k NORMAL</button>
      <button class="btn" type="button" data-scan="500,listen,1">Scan 500k LISTEN swap</button>
      <button class="btn" type="button" data-scan="250,listen,1">Scan 250k LISTEN swap</button>
    </div>
  </div>

  <div class="card" id="logs">
    <div class="rowhead">
      <h2 style="margin:0">Saved scan logs</h2>
      <button class="btn" type="button" id="btnLogsRefresh">Refresh</button>
    </div>
    <div class="meta">Download JSON to PC · survives reboot (LittleFS)</div>
    <div id="logList" class="meta" style="margin-top:.5rem">Loading…</div>
  </div>

  <div class="row row2">
    <div class="card"><div class="lbl">SOC (0x55B)</div><div class="big soc" id="soc">—</div><div class="meta" id="socMeta">waiting for CAN</div></div>
    <div class="card"><div class="lbl">SOH (0x5BC)</div><div class="big soh" id="soh">—</div><div class="meta" id="sohMeta">waiting for CAN</div></div>
  </div>

  <div class="card cells" id="cells">
    <div class="rowhead">
      <h2 style="margin:0">Cell pairs (UDS 0x79B / 96×)</h2>
      <button class="btn" id="scanBtn" type="button">Scan now</button>
    </div>
    <div class="meta" id="cellMeta">96-bar chart · UDS every 60s · empty until scan/CAN</div>
    <div class="meta" style="margin:.25rem 0 .4rem">min <span id="cellMmTop">—</span> · Δ <span id="cellDTop">—</span></div>
    <canvas id="cCells" width="960" height="200"></canvas>
  </div>

  <div class="row row3">
    <div class="card"><div class="lbl">Dash SOC</div><div class="num" id="dashSoc">—</div><div class="meta">0x59E</div></div>
    <div class="card"><div class="lbl">GIDS</div><div class="num" id="gids">—</div><div class="meta">0x5BC</div></div>
    <div class="card"><div class="lbl">Bus</div><div class="num" style="font-size:1.1rem"><span class="badge wait" id="canBadge">CAN: waiting</span></div><div class="meta" id="statusTxt">waiting for CAN</div></div>
  </div>
  <div class="row row4">
    <div class="card"><div class="lbl">Pack V</div><div class="num" id="packV">—</div></div>
    <div class="card"><div class="lbl">Pack A</div><div class="num" id="packA">—</div></div>
    <div class="card"><div class="lbl">Pack kW</div><div class="num" id="packKw">—</div></div>
    <div class="card"><div class="lbl">Relay</div><div class="num" id="relay">—</div></div>
  </div>
  <div class="row row2">
    <div class="card">
      <h2>Power limits / status</h2>
      <div class="kv"><span>Discharge limit</span><span id="pOut">—</span></div>
      <div class="kv"><span>Charge limit</span><span id="pIn">—</span></div>
      <div class="kv"><span>Charger max</span><span id="pChg">—</span></div>
      <div class="kv"><span>Power limit reason</span><span id="pReason">—</span></div>
      <div class="kv"><span>Failsafe / cut</span><span id="failsafe">—</span></div>
      <div class="kv"><span>Interlock</span><span id="interlock">—</span></div>
    </div>
    <div class="card">
      <h2>Temperatures / cells</h2>
      <div class="kv"><span>Pack temp (0x5C0)</span><span id="batTemp">—</span></div>
      <div class="kv"><span>Temp min / max / avg</span><span id="tempMma">—</span></div>
      <div class="kv"><span>Dash temp segment</span><span id="tempSeg">—</span></div>
      <div class="kv"><span>Cell mV min / max</span><span id="cellMm">—</span></div>
      <div class="kv"><span>Cell Δ mV</span><span id="cellD">—</span></div>
      <div class="kv"><span>Motor / inverter °C</span><span id="motInv">—</span></div>
    </div>
  </div>
  <div class="card"><h2>SOC history (~60 min)</h2><canvas id="cSoc" width="800" height="180"></canvas></div>
  <div class="card"><h2>Pack current (A)</h2><canvas id="cCur" width="800" height="180"></canvas></div>
  <div class="card"><h2>Pack temperature (°C)</h2><canvas id="cTmp" width="800" height="180"></canvas></div>
</div>
<p class="foot">build 20261129a · LISTEN boot · http://192.168.4.1/?v=20261129a</p>
<script>
const S=1500,H=5000,C=5000,V='?v=20261129a'; let hist={soc:[],current:[],temp:[]}, cells=[];
const $=id=>document.getElementById(id);
const api=p=>fetch(p+(p.indexOf('?')>=0?'&':'?')+'v=20261129a',{cache:'no-store'});
function age(ms){if(ms==null)return 'no data'; if(ms<2000)return 'just now'; if(ms<60000)return Math.round(ms/1000)+'s ago'; return Math.round(ms/60000)+'m ago';}
function n(v,d,u){return v==null||v===undefined?'—':Number(v).toFixed(d)+(u||'');}
function normPts(series){
  if(!series||!series.length)return [];
  return series.map(pt=>{
    if(pt&&typeof pt==='object'&&!Array.isArray(pt)) return {t:+pt.t,v:+pt.v};
    if(Array.isArray(pt)) return {t:+pt[0],v:+pt[1]};
    return null;
  }).filter(p=>p&&isFinite(p.t)&&isFinite(p.v));
}
function draw(id,series,color,ymin,ymax,unit){
  const c=$(id),ctx=c.getContext('2d'),W=c.width,H=c.height,p={l:40,r:10,t:12,b:22};
  ctx.clearRect(0,0,W,H); ctx.fillStyle='#121812'; ctx.fillRect(0,0,W,H);
  ctx.strokeStyle='#243024'; ctx.fillStyle='#6f7f6c'; ctx.font='11px sans-serif'; ctx.lineWidth=1;
  const spanY=ymax-ymin||1;
  for(let i=0;i<=4;i++){const v=ymin+spanY*i/4,y=p.t+(1-i/4)*(H-p.t-p.b); ctx.beginPath();ctx.moveTo(p.l,y);ctx.lineTo(W-p.r,y);ctx.stroke();ctx.fillText(v.toFixed(0)+unit,2,y+3);}
  const pts=normPts(series);
  if(pts.length<2){ctx.fillStyle='#8a9a86';ctx.fillText(pts.length?'Need 1 more sample…':'Waiting for samples…',p.l+8,H/2);return;}
  const t0=pts[0].t,t1=pts[pts.length-1].t,span=Math.max(1,t1-t0);
  const x=t=>p.l+((t-t0)/span)*(W-p.l-p.r), y=v=>p.t+(1-(Math.min(ymax,Math.max(ymin,v))-ymin)/spanY)*(H-p.t-p.b);
  ctx.strokeStyle=color; ctx.lineWidth=2; ctx.beginPath();
  pts.forEach((pt,i)=>{const X=x(pt.t),Y=y(pt.v); i?ctx.lineTo(X,Y):ctx.moveTo(X,Y);}); ctx.stroke();
}
function drawCells(arr,minv,maxv){
  const c=$('cCells'),ctx=c.getContext('2d'),W=c.width,H=c.height,p={l:8,r:8,t:18,b:14};
  ctx.clearRect(0,0,W,H); ctx.fillStyle='#121812'; ctx.fillRect(0,0,W,H);
  const empty=!arr||!arr.length;
  const data=empty?Array(96).fill(3600):arr;
  const lo=empty?3400:((minv!=null?minv:Math.min(...arr))-20);
  const hi=empty?3800:((maxv!=null?maxv:Math.max(...arr))+20);
  const span=Math.max(1,hi-lo), bw=(W-p.l-p.r)/data.length;
  for(let i=0;i<data.length;i++){
    const v=data[i], h=Math.max(4,((v-lo)/span)*(H-p.t-p.b));
    const hot=!empty&&maxv!=null&&v>=maxv-1, cold=!empty&&minv!=null&&v<=minv+1;
    ctx.fillStyle=empty?'#2a352c':(hot?'#c47a5a':(cold?'#6aa7c4':'#6dbf6a'));
    ctx.fillRect(p.l+i*bw, H-p.b-h, Math.max(1,bw*0.85), h);
  }
  ctx.fillStyle=empty?'#c4b06a':'#8a9a86';
  ctx.font='bold 13px sans-serif';
  ctx.fillText(empty?'96 slots (empty) — tap Scan now or wait for EV-CAN UDS':'96 cell pairs (mV)',p.l,14);
}
async function rawCan(){
  try{
    const j=await (await api('/api/can')).json();
    const ok=!!j.can_ok;
    const ids=j.last_ids||j.recent_ids||[];
    $('rawBadge').textContent='RX '+(j.rx_total!=null?j.rx_total:0);
    $('rawBadge').className='badge '+(ok?'ok':'wait');
    $('rawMeta').textContent=(j.mode||'?').toUpperCase()+' · '+j.bitrate_kbps+' kbps · '+j.tx_silk+'=TX '+j.rx_silk+'=RX'+(j.swap?' (swapped)':'')+(j.ever_rx?'':' · if this stays at RX 0 on ZE1 OBD, try 250k LISTEN or EV-CAN tap');
    $('rawRx').textContent=(j.rx_total!=null?j.rx_total:0)+' / '+(j.last_id!=null?('0x'+Number(j.last_id).toString(16).toUpperCase()):'—');
    $('rawIds').textContent=ids.length?ids.join(' '):'—';
    $('rawErr').textContent=(j.tec!=null?j.tec:'?')+' / '+(j.rec!=null?j.rec:'?')+' / '+(j.bus_errors!=null?j.bus_errors:'?');
    $('rawOff').textContent=j.bus_off?'YES':'no';
  }catch(e){$('rawBadge').textContent='API fail';$('rawBadge').className='badge wait';$('rawMeta').textContent='Open http://192.168.4.1/?v=20261129a (not captive sheet)';}
}
async function status(){
  try{
    const j=await (await api('/api/status')).json();
    $('soc').textContent=j.soc_valid?Number(j.soc).toFixed(1)+'%':'—';
    $('soh').textContent=j.soh_valid?Math.round(j.soh)+'%':'—';
    $('socMeta').textContent=j.soc_valid?('updated '+age(j.soc_age_ms)):'waiting for CAN';
    $('sohMeta').textContent=j.soh_valid?('updated '+age(j.soh_age_ms)):'waiting for CAN';
    $('dashSoc').textContent=j.dash_soc!=null?Number(j.dash_soc).toFixed(1)+'%':'—';
    $('gids').textContent=j.gids!=null?j.gids:'—';
    $('packV').textContent=n(j.pack_v,1,' V');
    $('packA').textContent=n(j.pack_a,1,' A');
    $('packKw').textContent=n(j.pack_kw,2,' kW');
    $('relay').textContent=j.relay_on==null?'—':(j.relay_on?'ON':'OFF');
    $('pOut').textContent=n(j.p_discharge_kw,2,' kW');
    $('pIn').textContent=n(j.p_charge_kw,2,' kW');
    $('pChg').textContent=n(j.p_charger_kw,2,' kW');
    $('pReason').textContent=j.power_limit_reason!=null?j.power_limit_reason:'—';
    $('failsafe').textContent=(j.failsafe!=null?j.failsafe:'—')+' / cut '+(j.relay_cut!=null?j.relay_cut:'—');
    $('interlock').textContent=j.interlock==null?'—':(j.interlock?'OK':'open');
    $('batTemp').textContent=n(j.bat_temp_c,1,' °C');
    $('tempMma').textContent=[j.temp_min,j.temp_max,j.temp_avg].every(x=>x==null)?'—':
      n(j.temp_min,1)+' / '+n(j.temp_max,1)+' / '+n(j.temp_avg,1);
    $('tempSeg').textContent=j.temp_seg_pct!=null?Number(j.temp_seg_pct).toFixed(0)+'%':'—';
    $('cellMm').textContent=(j.cell_min_mv!=null&&j.cell_max_mv!=null)?(j.cell_min_mv+' / '+j.cell_max_mv):'—';
    $('cellD').textContent=j.cell_delta_mv!=null?j.cell_delta_mv+' mV':'—';
    $('motInv').textContent=(j.motor_c!=null||j.inv_c!=null)?(n(j.motor_c,1)+' / '+n(j.inv_c,1)):'—';
    $('canBadge').textContent=j.can_ok?'CAN: ok':'CAN: waiting';
    $('canBadge').className='badge '+(j.can_ok?'ok':'wait');
    $('statusTxt').textContent=(j.status||'')+(j.uds_status?' · uds '+j.uds_status:'');
  }catch(e){$('canBadge').textContent='API fail';$('canBadge').className='badge wait';$('statusTxt').textContent='Open http://192.168.4.1/?v=20261128c in Safari/Chrome';}
}
async function history(){
  try{hist=await (await api('/api/history')).json();
    draw('cSoc',hist.soc,'#6dbf6a',0,100,'%');
    draw('cCur',hist.current,'#6aa7c4',-200,200,'A');
    draw('cTmp',hist.temp,'#c48a6a',-20,60,'°');
  }catch(e){}
}
async function cells(){
  try{
    const j=await (await api('/api/cells')).json();
    cells=j.cells||[];
    drawCells(cells,j.min_mv,j.max_mv);
    const next=j.next_poll_ms!=null?Math.round(j.next_poll_ms/1000)+'s':'?';
    $('cellMeta').textContent=j.ok
      ?('96 bars live · '+age(j.age_ms)+' · next '+next+' · '+j.status)
      :('96 bars placeholder · UDS '+j.status+' · next '+next);
    $('cellMmTop').textContent=j.ok?(j.min_mv+' / '+j.max_mv+' mV'):'—';
    $('cellDTop').textContent=j.ok?(j.delta_mv+' mV'):'—';
    if(j.ok){
      $('cellMm').textContent=j.min_mv+' / '+j.max_mv;
      $('cellD').textContent=j.delta_mv+' mV';
    }
  }catch(e){drawCells([],null,null);}
}
$('scanBtn').onclick=async()=>{
  $('scanBtn').disabled=true; $('cellMeta').textContent='Scan queued…';
  try{await api('/api/can?mode=normal'); await api('/api/cells/scan');}catch(e){}
  setTimeout(()=>{$('scanBtn').disabled=false;cells();rawCan();},1500);
};
async function canSet(q){try{await api('/api/can?'+q); rawCan();}catch(e){}}
$('btn500').onclick=()=>canSet('bitrate=500');
$('btn250').onclick=()=>canSet('bitrate=250');
$('btnListen').onclick=()=>canSet('mode=listen');
$('btnNormal').onclick=()=>canSet('mode=normal');
$('btnSwap').onclick=async()=>{
  try{const j=await (await api('/api/can')).json(); await canSet('swap='+(j.swap?0:1));}catch(e){}
};
async function pollScan(){
  try{
    const j=await (await api('/api/scan')).json();
    $('scanBadge').textContent=j.status||'idle';
    $('scanBadge').className='badge '+(j.busy?'ok':'wait');
    $('scanMeta').textContent=j.busy
      ?((j.mode||'').toUpperCase()+' · '+j.bitrate_kbps+' kbps · remain '+Math.ceil((j.remain_ms||0)/1000)+'s')
      :('Pick a scan · last file '+(j.last_file||'—'));
    $('scanRx').textContent=j.busy?j.rx_now:(j.last_rx!=null?j.last_rx:'—');
    $('scanLast').textContent=j.last_file||'—';
    if(!j.busy) rawCan();
  }catch(e){}
}
async function startScan(br,mode,swap){
  $('scanBadge').textContent='starting';
  try{await api('/api/scan?bitrate='+br+'&mode='+mode+'&swap='+swap+'&seconds=8');}catch(e){}
  pollScan(); refreshLogs();
}
document.querySelectorAll('[data-scan]').forEach(btn=>{
  btn.onclick=()=>{const p=btn.getAttribute('data-scan').split(','); startScan(p[0],p[1],p[2]);};
});
async function refreshLogs(){
  try{
    const j=await (await api('/api/logs')).json();
    const box=$('logList');
    if(!j.files||!j.files.length){box.textContent='No logs yet — run a timed scan.';return;}
    box.innerHTML=j.files.map(f=>{
      const n=f.name||'';
      return '<div class="kv"><span>'+n+' ('+f.size+' B)</span><span>'+
        '<a class="toplink" href="/api/log?name='+encodeURIComponent(n)+V+'">Download</a> · '+
        '<a class="toplink" href="#" data-del="'+n+'">Delete</a></span></div>';
    }).join('');
    box.querySelectorAll('[data-del]').forEach(a=>{
      a.onclick=async(ev)=>{ev.preventDefault();
        await api('/api/log/delete?name='+encodeURIComponent(a.getAttribute('data-del')));
        refreshLogs();};
    });
  }catch(e){$('logList').textContent='Logs unavailable';}
}
$('btnLogsRefresh').onclick=()=>refreshLogs();
drawCells([],null,null);
rawCan();status();history();cells();pollScan();refreshLogs();
setInterval(rawCan,1000);setInterval(pollScan,1000);
setInterval(status,S);setInterval(history,H);setInterval(cells,C);
</script>
</body>
</html>)HTML";
