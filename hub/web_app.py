#!/usr/bin/env python3
"""
SENTRY Hub - web dashboard + management interface (v8.0 compatible).
Runs on http://<pi-ip>:8080
Reflects qualitative smoke, suppressed IAQ during smoke, and inHg pressure units.
"""
from flask import Flask, jsonify, request, Response

from store import store
import mqtt_ingest
import weather

app = Flask(__name__)

PAGE = r"""<!DOCTYPE html>
<html lang="en"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>SENTRY Hub</title>
<style>
:root{--bg:#0A0A0B;--panel:#141519;--panel2:#1C1E23;--gold:#C8A24B;--gold-hi:#E6C478;--gold-dk:#8A7538;
--text:#E8E9EC;--muted:#8A8F98;--line:#2A2D33;--ok:#5BB87A;--alert:#D45B43;--warn:#D9A441;
--c-temp:#E0913A;--c-hum:#57A9C9;--c-pres:#5BB87A;--c-aqi:#C8A24B;--c-smoke:#E05353;}
*{box-sizing:border-box;margin:0;padding:0}
body{background:var(--bg);color:var(--text);font-family:-apple-system,Segoe UI,Roboto,sans-serif;padding-bottom:50px}
.top{display:flex;align-items:center;justify-content:space-between;padding:16px 24px;border-bottom:2px solid var(--gold)}
.brandwrap{display:flex;align-items:center;gap:16px}
.wm1{font-family:Georgia,'Times New Roman',serif;font-size:20px;font-weight:bold;color:var(--gold-hi);letter-spacing:3px;line-height:1}
.wm2{font-size:8px;color:var(--gold-dk);letter-spacing:4px;margin-top:2px}
.prod{font-size:13px;color:var(--gold);letter-spacing:3px;border-left:1px solid var(--line);padding-left:16px}
.prod span{color:var(--muted);letter-spacing:1px;font-size:11px}
.sub{font-size:12px;color:var(--muted)}
.tabs{display:flex;gap:6px}
.tab{background:transparent;color:var(--muted);border:1px solid transparent;border-radius:8px;
padding:8px 16px;cursor:pointer;font-size:14px}
.tab.on{color:var(--gold-hi);border-color:var(--line);background:var(--panel)}
.wrap{max-width:1150px;margin:0 auto;padding:24px}
.grid{display:grid;grid-template-columns:repeat(auto-fit,minmax(330px,1fr));gap:18px}
.card{background:var(--panel);border:1px solid var(--line);border-radius:14px;padding:18px}
.card.off{border-color:var(--alert)} .card.pend{border:1px dashed var(--warn)} .card.alarm{border-color:var(--alert);box-shadow:0 0 12px rgba(212,91,67,0.3)}
.chead{display:flex;justify-content:space-between;align-items:flex-start;margin-bottom:14px}
.cname{font-size:19px;font-weight:bold;color:var(--gold-hi)}
.cloc{font-size:11px;color:var(--muted);margin-top:2px}
.dot{font-size:12px;font-weight:bold;white-space:nowrap}
.on{color:var(--ok)} .offc{color:var(--alert)} .pd{color:var(--warn)} .al{color:var(--alert);animation:blink 1s infinite}
@keyframes blink{50%{opacity:0.4}}
.vals{display:grid;grid-template-columns:repeat(auto-fit,minmax(95px,1fr));gap:10px}
.v .l{font-size:10px;color:var(--muted);letter-spacing:1px}
.v .n{font-size:20px;font-weight:bold}
.pred{margin-top:12px;padding:8px 10px;border-radius:8px;font-size:13px;
background:rgba(212,91,67,.15);border:1px solid var(--alert);color:var(--alert);font-weight:bold}
.ips{margin-top:14px;padding-top:12px;border-top:1px solid var(--line);display:flex;gap:10px;flex-wrap:wrap;font-size:12px}
.ip{background:var(--panel2);border:1px solid var(--line);border-radius:8px;padding:6px 10px}
.ip b{color:var(--muted);font-weight:normal;font-size:10px;letter-spacing:1px;display:block}
.ip a{color:var(--gold-hi);text-decoration:none}

.chart-sec{margin-top:14px;padding-top:12px;border-top:1px solid var(--line)}
.chart-header-row{display:flex;justify-content:space-between;align-items:center;margin-bottom:6px}
.chart-toggle-btn{background:var(--panel2);color:var(--muted);border:1px solid var(--line);border-radius:6px;
padding:4px 10px;font-size:11px;cursor:pointer}
.chart-toggle-btn.on{background:var(--gold);color:#000;font-weight:bold;border-color:var(--gold)}
.chart-title{font-size:11px;color:var(--muted);letter-spacing:2px;margin:10px 0 2px;font-weight:bold}
.chart-stats{font-size:10px;color:var(--gold-hi);margin-bottom:4px;font-weight:bold}
.chart-box{background:var(--panel2);border:1px solid var(--line);border-radius:8px;padding:8px;height:75px;position:relative}
svg.chart{width:100%;height:100%;overflow:visible}
.no-hist{font-size:11px;color:var(--muted);text-align:center;line-height:55px}

details{margin-top:12px;border-top:1px solid var(--line);padding-top:10px}
summary{cursor:pointer;font-size:12px;color:var(--gold);letter-spacing:1px}
table{width:100%;margin-top:8px;font-size:12px;border-collapse:collapse}
td{padding:4px 0} td.k{color:var(--muted);width:44%}
h2{font-size:13px;color:var(--gold);letter-spacing:2px;margin:30px 0 12px}
.ev{background:var(--panel);border:1px solid var(--line);border-radius:12px;overflow:hidden}
.ev div.r{padding:9px 14px;border-bottom:1px solid var(--line);font-size:13px;display:flex;gap:12px}
.ev div.r:last-child{border:none}
.ts{color:var(--muted);min-width:150px}
.kind{font-weight:bold;min-width:80px}
.empty{color:var(--muted);text-align:center;padding:50px;grid-column:1/-1}
.row{display:flex;gap:10px;flex-wrap:wrap;margin-bottom:10px}
input{flex:1;min-width:150px;background:var(--panel2);color:var(--text);border:1px solid var(--line);
border-radius:8px;padding:11px;font-size:14px}
button.sm{background:var(--panel2);color:var(--gold);border:1px solid var(--line);
border-radius:8px;padding:9px 14px;font-size:13px;cursor:pointer}
button.rm{background:transparent;color:var(--alert);border:1px solid var(--alert);
border-radius:8px;padding:9px 14px;font-size:13px;cursor:pointer}
.nrow{background:var(--panel);border:1px solid var(--line);border-radius:10px;padding:14px;margin-bottom:10px}
.nrow .h{display:flex;align-items:center;gap:12px;margin-bottom:10px}
.nid{color:var(--gold);font-weight:bold;font-size:14px;min-width:90px}
.msg{font-size:13px;padding:10px 14px;border-radius:8px;margin-bottom:14px;display:none}
.msg.ok{background:rgba(79,180,119,.15);border:1px solid var(--ok);color:var(--ok);display:block}
.msg.err{background:rgba(224,86,59,.15);border:1px solid var(--alert);color:var(--alert);display:block}
.hide{display:none}
</style></head><body>
<div class="top">
  <div class="brandwrap">
    <div class="wm"><div class="wm1">SENTRY</div><div class="wm2">CENTRAL HUB</div></div>
    <div class="prod">SENTRY <span>Central Hub</span></div>
  </div>
  <div class="tabs">
    <button class="tab on" id="t-dash" onclick="tab('dash')">Dashboard</button>
    <button class="tab" id="t-nodes" onclick="tab('nodes')">Nodes</button>
  </div>
  <div style="text-align:right">
    <div id="greet" class="sub" style="color:var(--gold-hi);font-size:14px;font-weight:bold"></div>
    <div id="wx" class="sub"></div>
    <div class="sub" id="clock"></div>
  </div>
</div>

<div class="wrap">
  <div id="dash">
    <div id="grid" class="grid"></div>
    <h2>EVENT LOG</h2>
    <div id="events" class="ev"></div>
  </div>

  <div id="nodes" class="hide">
    <div id="msg" class="msg"></div>
    <h2>REGISTERED NODES</h2>
    <div id="nodelist"></div>
  </div>
</div>

<script>
let view='dash';
let historyCache={};
let stats10mCache={};
let chartViewMode = '10m';

function tab(v){
  view=v;
  document.getElementById('dash').className  = v==='dash'?'':'hide';
  document.getElementById('nodes').className = v==='nodes'?'':'hide';
  document.getElementById('t-dash').className  = 'tab'+(v==='dash'?' on':'');
  document.getElementById('t-nodes').className = 'tab'+(v==='nodes'?' on':'');
  tick();
}
function setChartMode(mode){
  chartViewMode = mode;
  tick();
}
function flash(text,ok){
  const m=document.getElementById('msg');
  m.className='msg '+(ok?'ok':'err'); m.textContent=text;
  setTimeout(()=>{m.className='msg';},4000);
}
function n(v,d,s){if(v===null||v===undefined)return'--';
  const f=parseFloat(v);return isNaN(f)?'--':f.toFixed(d)+(s||'');}

function ipchip(label,ip){
  if(!ip) return `<div class="ip"><b>${label}</b><span style="color:#5A5F68">—</span></div>`;
  return `<div class="ip"><b>${label}</b><a href="http://${ip}" target="_blank">${ip}</a></div>`;
}

function renderSparklineSvg(pts, color){
  const valid = pts.filter(v => v !== null && v !== undefined && !isNaN(parseFloat(v)));
  if(valid.length < 2) return `<div class="no-hist">collecting history…</div>`;
  const min = Math.min(...valid);
  const max = Math.max(...valid);
  const range = (max - min) < 1e-4 ? 1 : (max - min);
  const w = 300, h = 55;
  const step = w / (valid.length - 1);
  const coords = valid.map((v, i) => {
    const x = (i * step).toFixed(1);
    const y = (h - ((v - min) / range) * (h - 10) - 5).toFixed(1);
    return `${x},${y}`;
  }).join(' ');

  const last = valid[valid.length - 1];
  return `<svg class="chart" viewBox="0 0 ${w} ${h}" preserveAspectRatio="none">
    <polyline fill="none" stroke="${color}" stroke-width="2.5" points="${coords}" />
  </svg>
  <div style="position:absolute;right:8px;bottom:4px;font-size:10px;color:var(--muted)">Min: ${min.toFixed(2)} | Max: ${max.toFixed(2)}</div>`;
}

function card(x){
  const pend = !x.seen_ever;
  const off  = x.seen_ever && !x.online;
  const smoke = x.smoke_detected === true;
  const cls  = pend ? 'pend' : (smoke ? 'alarm' : (off ? 'off' : ''));
  const badge= pend ? '<div class="dot pd">○ PENDING</div>'
             : smoke ? '<div class="dot al">● ALARM: SMOKE</div>'
             : off ? '<div class="dot offc">● OFFLINE</div>'
                   : '<div class="dot on">● ONLINE</div>';
                   
  const t=parseFloat(x.temp), h=parseFloat(x.hum), p=parseFloat(x.pres);
  const cT=(!isNaN(t)&&(t>86||t<41))?'var(--alert)':'var(--c-temp)';
  const cH=(!isNaN(h)&&(h>70||h<20))?'var(--alert)':'var(--c-hum)';
  const cP=(!isNaN(p)&&(p<29.50||p>30.50))?'var(--alert)':'var(--c-pres)';

  const hist = historyCache[x.node] || [];
  const s10m = stats10mCache[x.node] || {};

  let tPts, hPts, pPts, aPts, smPts;
  let tSub = '', hSub = '', pSub = '', aSub = '', smSub = '';

  if(chartViewMode === '10m'){
    const getStatsStr = (st, dec, unit) => {
      if(!st || st.min === null || st.min === undefined) return 'Collecting history…';
      return `MIN: ${st.min.toFixed(dec)}${unit}   AVG: ${st.avg.toFixed(dec)}${unit}   MAX: ${st.max.toFixed(dec)}${unit}`;
    };
    tPts  = (s10m.temp && s10m.temp.pts) || [];
    hPts  = (s10m.hum && s10m.hum.pts) || [];
    pPts  = (s10m.pres && s10m.pres.pts) || [];
    aPts  = (s10m.iaq && s10m.iaq.pts) || [];
    smPts = (s10m.smoke && s10m.smoke.pts) || [];
    tSub  = getStatsStr(s10m.temp, 1, '°F');
    hSub  = getStatsStr(s10m.hum, 0, '%');
    pSub  = getStatsStr(s10m.pres, 2, ' inHg');
    aSub  = smoke ? 'STATUS: POOR (Smoke in area)' : getStatsStr(s10m.iaq, 0, ' IAQ');
    const hasSmoke = smPts.some(v => v !== null && v > 0);
    smSub = `NOW: ${smoke ? 'SMOKE' : 'CLEAR'}   |   10 MIN: ${hasSmoke ? 'Seen' : 'Clear'}`;
  } else {
    tPts  = hist.map(r => r.temp);
    hPts  = hist.map(r => r.hum);
    pPts  = hist.map(r => r.pres);
    aPts  = hist.map(r => r.aqi);
    smPts = hist.map(r => (r.smoke !== null && r.smoke > 0 ? 1 : 0));
  }

  const hubLatStr = (x.hub_lat_ms !== undefined && x.hub_lat_ms !== null) ? `${x.hub_lat_ms} ms` : '--';
  const nodeLatStr = (x.latency_ms !== undefined && x.latency_ms !== null) ? `${x.latency_ms} ms` : '--';

  return `<div class="card ${cls}">
   <div class="chead">
     <div><div class="cname">${x.name||x.node}</div>
       <div class="cloc">${x.location||x.node}</div></div>
     ${badge}
   </div>
   ${pend?'<div style="color:var(--muted);font-size:13px;padding:14px 0">Registered — waiting for this node to connect.</div>':`
   <div class="vals">
     <div class="v"><div class="l">TEMPERATURE</div><div class="n" style="color:${cT}">${n(x.temp,1,'°F')}</div></div>
     <div class="v"><div class="l">HUMIDITY</div><div class="n" style="color:${cH}">${n(x.hum,0,'%')}</div></div>
     <div class="v"><div class="l">PRESSURE</div><div class="n" style="color:${cP}">${n(p,2,' inHg')}</div></div>
     <div class="v"><div class="l">AIR QUALITY</div><div class="n" style="color:${smoke?'var(--alert)':'var(--c-aqi)'}">${smoke ? 'POOR' : n(x.iaq,0,' IAQ')}</div></div>
     <div class="v"><div class="l">SMOKE</div><div class="n" style="color:${smoke?'var(--alert)':'var(--ok)'}">${smoke ? 'SMOKE' : 'CLEAR'}</div></div>
   </div>
   ${smoke ? `<div class="pred">⚠ CRITICAL: SMOKE DETECTED — Air quality IAQ paused.</div>` : (x.predict ? `<div class="pred">${x.predict}</div>` : '')}
   
   <div class="chart-sec">
     <div class="chart-header-row">
       <span style="font-size:11px;color:var(--muted);letter-spacing:1px;font-weight:bold">CHARTS:</span>
       <div>
         <button class="chart-toggle-btn ${chartViewMode==='10m'?'on':''}" onclick="setChartMode('10m')">10 Min (Node)</button>
         <button class="chart-toggle-btn ${chartViewMode==='24h'?'on':''}" onclick="setChartMode('24h')">24 Hours</button>
       </div>
     </div>

     <div class="chart-title">TEMPERATURE (${chartViewMode==='10m'?'10M':'24H'})</div>
     ${chartViewMode==='10m'?`<div class="chart-stats">${tSub}</div>`:''}
     <div class="chart-box">${renderSparklineSvg(tPts, 'var(--c-temp)')}</div>

     <div class="chart-title">HUMIDITY (${chartViewMode==='10m'?'10M':'24H'})</div>
     ${chartViewMode==='10m'?`<div class="chart-stats">${hSub}</div>`:''}
     <div class="chart-box">${renderSparklineSvg(hPts, 'var(--c-hum)')}</div>

     <div class="chart-title">PRESSURE (${chartViewMode==='10m'?'10M':'24H'})</div>
     ${chartViewMode==='10m'?`<div class="chart-stats">${pSub}</div>`:''}
     <div class="chart-box">${renderSparklineSvg(pPts, 'var(--c-pres)')}</div>

     <div class="chart-title">AIR QUALITY (${chartViewMode==='10m'?'10M':'24H'})</div>
     ${chartViewMode==='10m'?`<div class="chart-stats">${aSub}</div>`:''}
     <div class="chart-box">${renderSparklineSvg(aPts, 'var(--c-aqi)')}</div>

     <div class="chart-title">SMOKE EVENTS (${chartViewMode==='10m'?'10M':'24H'})</div>
     ${chartViewMode==='10m'?`<div class="chart-stats">${smSub}</div>`:''}
     <div class="chart-box">${renderSparklineSvg(smPts, 'var(--c-smoke)')}</div>
   </div>`}

   <div class="ips">
     ${ipchip('ETHERNET', x.eth_ip)}
     ${ipchip('WIFI', x.wifi_ip)}
     <div class="ip"><b>HUB LATENCY</b><span style="color:var(--gold-hi);font-weight:bold">${hubLatStr}</span></div>
     <div class="ip"><b>NODE LATENCY</b><span style="color:var(--ok);font-weight:bold">${nodeLatStr}</span></div>
   </div>`}
  </div>`;
}

function nodeRow(x){
  return `<div class="nrow">
    <div class="h"><span class="nid">${x.node}</span>
      <span style="font-size:12px;color:${x.seen_ever?(x.online?'var(--ok)':'var(--alert)'):'var(--warn)'}">
        ${x.seen_ever?(x.online?'● online':'● offline'):'○ pending — never connected'}</span>
      <span style="flex:1"></span>
      <button class="rm" onclick="rmNode('${x.node}')">Remove</button>
    </div>
    <div class="row">
      <input id="e_${x.node}_name" value="${x.name||''}" placeholder="Name">
      <input id="e_${x.node}_loc"  value="${x.location||''}" placeholder="Location">
      <input id="e_${x.node}_eth"  value="${x.eth_ip||''}" placeholder="Ethernet IP">
      <input id="e_${x.node}_wifi" value="${x.wifi_ip||''}" placeholder="WiFi IP">
      <button class="sm" onclick="saveNode('${x.node}')">Save</button>
    </div>
  </div>`;
}

async function saveNode(id){
  const g=k=>document.getElementById(`e_${id}_${k}`).value;
  const r=await fetch(`/api/node/${id}`,{method:'PUT',
    headers:{'Content-Type':'application/json'},
    body:JSON.stringify({name:g('name'),location:g('loc'),eth_ip:g('eth'),wifi_ip:g('wifi')})});
  const j=await r.json(); flash(j.message,j.ok); tick();
}
async function rmNode(id){
  if(!confirm(`Remove ${id}? This deletes its history and events.`))return;
  const r=await fetch(`/api/node/${id}`,{method:'DELETE'});
  const j=await r.json(); flash(j.message,j.ok); tick();
}

async function updateHistories(nodes){
  for(let n of nodes){
    try{
      const res = await fetch(`/api/history/${n.node}?hours=24`);
      historyCache[n.node] = await res.json();
    }catch(e){}
    try{
      const res10 = await fetch(`/api/10m/${n.node}`);
      stats10mCache[n.node] = await res10.json();
    }catch(e){}
  }
}

async function tick(){
  document.getElementById('clock').textContent=new Date().toLocaleTimeString();
  try{
    const nodes=await (await fetch('/api/nodes')).json();
    if(view==='dash'){
      document.getElementById('grid').innerHTML = nodes.length
        ? nodes.map(card).join('')
        : '<div class="empty">No nodes reporting yet.<br><br>A node appears automatically when it starts publishing.</div>';
      const e=await (await fetch('/api/events')).json();
      document.getElementById('events').innerHTML = e.length ? e.map(v=>{
        const d=new Date(v.ts*1000).toLocaleString();
        const c=v.kind==='smoke'||v.kind==='offline'?'var(--alert)':v.kind==='online'?'var(--ok)':
                v.kind==='predict'?'var(--warn)':'var(--gold-hi)';
        return `<div class="r"><span class="ts">${d}</span>
          <span class="kind" style="color:${c}">${v.kind.toUpperCase()}</span>
          <span>${v.message}</span></div>`;}).join('')
        : '<div class="r" style="color:var(--muted)">No events yet.</div>';
    }else{
      const focused=document.activeElement;
      if(focused && focused.tagName==='INPUT' && focused.id.startsWith('e_')) return;
      document.getElementById('nodelist').innerHTML = nodes.length
        ? nodes.map(nodeRow).join('')
        : '<div style="color:var(--muted);padding:20px">No nodes registered yet.</div>';
    }
  }catch(err){}
}

async function wxTick(){
  try{
    const w=await (await fetch('/api/weather')).json();
    document.getElementById('greet').textContent = w.greeting || '';
    if(w.ok){
      document.getElementById('wx').textContent =
        `${w.temp}\u00B0F  \u00B7  ${(w.desc||w.cond)}  \u00B7  ${w.city}`;
    } else { document.getElementById('wx').textContent=''; }
  }catch(e){}
}

async function initLoop(){
  await wxTick();
  const nodes = await (await fetch('/api/nodes')).json();
  await updateHistories(nodes);
  await tick();
  setInterval(async ()=>{
    const n = await (await fetch('/api/nodes')).json();
    await updateHistories(n);
  }, 10000);
  setInterval(tick, 2000);
  setInterval(wxTick, 60000);
}
initLoop();
</script></body></html>"""


@app.route("/")
def index():
    return Response(PAGE, mimetype="text/html")


@app.route("/api/nodes", methods=["GET"])
def api_nodes():
    return jsonify(store.all_nodes())


@app.route("/api/node/<node_id>", methods=["GET"])
def api_node(node_id):
    d = store.get_node(node_id)
    return (jsonify(d), 200) if d else (jsonify({"error": "unknown node"}), 404)


@app.route("/api/history/<node_id>")
def api_history(node_id):
    return jsonify(store.history(node_id, int(request.args.get("hours", 24))))


@app.route("/api/10m/<node_id>")
def api_10m(node_id):
    res = {}
    for k in ("temp", "hum", "pres", "iaq", "smoke"):
        res[k] = store.get_10m_stats(node_id, k)
    return jsonify(res)


@app.route("/api/events")
def api_events():
    return jsonify(store.events(40))


@app.route("/api/nodes", methods=["POST"])
def api_add_node():
    b = request.json or {}
    ok, msg = store.add_node(
        b.get("node", ""), b.get("name", ""), b.get("location", ""),
        b.get("eth_ip", ""), b.get("wifi_ip", ""), b.get("notes", ""))
    return jsonify({"ok": ok, "message": msg}), (200 if ok else 400)


@app.route("/api/node/<node_id>", methods=["PUT"])
def api_update_node(node_id):
    b = request.json or {}
    ok, msg = store.update_node(
        node_id,
        display_name=b.get("name"),
        location=b.get("location"),
        eth_ip=b.get("eth_ip"),
        wifi_ip=b.get("wifi_ip"),
        notes=b.get("notes"))
    return jsonify({"ok": ok, "message": msg}), (200 if ok else 404)


@app.route("/api/node/<node_id>", methods=["DELETE"])
def api_remove_node(node_id):
    ok, msg = store.remove_node(node_id)
    return jsonify({"ok": ok, "message": msg})


@app.route("/api/weather")
def api_weather():
    w = weather.get()
    w["greeting"] = weather.greeting()
    w["icon"] = weather.icon_for(w.get("cond", ""))
    return jsonify(w)


if __name__ == "__main__":
    weather.start()
    mqtt_ingest.start()
    app.run(host="0.0.0.0", port=8080, threaded=True)