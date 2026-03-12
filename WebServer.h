#pragma once
// VDisplay embedded HTTP control panel
// Included by Driver.cpp — not a standalone compilation unit.
// Expects: VD_GetDisplays, VD_AddDisplay, VD_RemoveDisplay, VD_GetEdid,
//          VD_GetGPUs, VD_SetMonitorGpu, VDDisplayInfo, VDGpuInfo,
//          VD_MAX_MONITORS to be declared before #include.

#include <winsock2.h>
#include <ws2tcpip.h>

// ============================================================================
// Embedded HTML UI
// ============================================================================

static const char VD_HTML[] = R"html(<!DOCTYPE html>
<html lang="en"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>VDisplay Control Panel</title>
<style>
*{margin:0;padding:0;box-sizing:border-box}
:root{--bg:#0b0e14;--surface:#141922;--surface2:#1a2030;--border:#252d3a;--accent:#3b82f6;--accent-hover:#2563eb;--green:#10b981;--green-hover:#059669;--red:#ef4444;--red-hover:#dc2626;--text:#e2e8f0;--text2:#94a3b8;--text3:#64748b}
body{font-family:-apple-system,BlinkMacSystemFont,"Segoe UI",Roboto,sans-serif;background:var(--bg);color:var(--text);min-height:100vh}
.container{max-width:960px;margin:0 auto;padding:32px 24px}
.header{display:flex;justify-content:space-between;align-items:center;margin-bottom:8px;flex-wrap:wrap;gap:12px}
.logo{display:flex;align-items:center;gap:12px}
.logo svg{width:32px;height:32px}
.logo h1{font-size:22px;font-weight:600;letter-spacing:-0.5px}
.logo span{font-size:12px;color:var(--text3);font-weight:400;background:var(--surface2);padding:2px 8px;border-radius:4px;margin-left:4px}
.actions{display:flex;gap:8px}
.btn{border:none;padding:9px 18px;border-radius:8px;cursor:pointer;font-size:13px;font-weight:500;transition:all .15s ease;display:inline-flex;align-items:center;gap:6px}
.btn-primary{background:var(--green);color:#fff}.btn-primary:hover{background:var(--green-hover)}
.btn-secondary{background:var(--surface2);color:var(--text2);border:1px solid var(--border)}.btn-secondary:hover{background:var(--border);color:var(--text)}
.btn-danger{background:transparent;color:var(--red);border:1px solid color-mix(in srgb,var(--red) 30%,transparent)}.btn-danger:hover{background:color-mix(in srgb,var(--red) 12%,transparent)}
.btn-ghost{background:transparent;color:var(--text2);border:1px solid var(--border);padding:7px 12px;font-size:12px}.btn-ghost:hover{background:var(--surface2);color:var(--text)}
.subtitle{font-size:13px;color:var(--text3);margin-bottom:28px}
.stats{display:flex;gap:16px;margin-bottom:24px}
.stat{background:var(--surface);border:1px solid var(--border);border-radius:10px;padding:16px 20px;flex:1;min-width:0}
.stat-label{font-size:11px;color:var(--text3);text-transform:uppercase;letter-spacing:.5px;margin-bottom:4px}
.stat-value{font-size:20px;font-weight:600}
.stat-value.online{color:var(--green)}
.grid{display:grid;grid-template-columns:repeat(auto-fill,minmax(420px,1fr));gap:14px}
.card{background:var(--surface);border:1px solid var(--border);border-radius:12px;padding:20px;transition:border-color .15s}
.card:hover{border-color:color-mix(in srgb,var(--accent) 40%,var(--border))}
.card-header{display:flex;justify-content:space-between;align-items:center;margin-bottom:14px}
.card-title{font-size:15px;font-weight:600;display:flex;align-items:center;gap:8px}
.badge{font-size:10px;padding:2px 8px;border-radius:99px;font-weight:500;background:color-mix(in srgb,var(--green) 15%,transparent);color:var(--green);border:1px solid color-mix(in srgb,var(--green) 25%,transparent)}
.card-id{font-size:12px;color:var(--text3);font-weight:400;background:var(--surface2);padding:1px 6px;border-radius:4px;font-family:"SF Mono",Consolas,monospace}
.props{display:grid;grid-template-columns:1fr 1fr;gap:8px 16px;margin-bottom:14px}
.prop{display:flex;flex-direction:column;gap:2px}
.prop-label{font-size:11px;color:var(--text3);text-transform:uppercase;letter-spacing:.3px}
.prop-value{font-size:13px;font-weight:500}
.gpu-row{margin-bottom:14px}
.gpu-row label{font-size:11px;color:var(--text3);text-transform:uppercase;letter-spacing:.3px;display:block;margin-bottom:4px}
select{-webkit-appearance:none;appearance:none;background:var(--surface2) url("data:image/svg+xml,%3Csvg xmlns='http://www.w3.org/2000/svg' width='12' height='12' fill='%2394a3b8'%3E%3Cpath d='M2 4l4 4 4-4'/%3E%3C/svg%3E") no-repeat right 10px center;color:var(--text);border:1px solid var(--border);padding:8px 28px 8px 10px;border-radius:8px;font-size:12px;width:100%;cursor:pointer;transition:border-color .15s}
select:hover{border-color:var(--accent)}select:focus{outline:none;border-color:var(--accent);box-shadow:0 0 0 3px color-mix(in srgb,var(--accent) 20%,transparent)}
.card-footer{display:flex;gap:8px;justify-content:flex-end;padding-top:14px;border-top:1px solid var(--border)}
.empty{color:var(--text3);padding:60px 20px;text-align:center;background:var(--surface);border:1px dashed var(--border);border-radius:12px}
.empty p{margin-bottom:4px}.empty .hint{font-size:12px}
input[type=file]{display:none}
.toast{position:fixed;bottom:20px;right:20px;background:var(--surface2);border:1px solid var(--border);color:var(--text);padding:10px 16px;border-radius:8px;font-size:13px;opacity:0;transition:opacity .3s;pointer-events:none;z-index:99}
.toast.show{opacity:1}
.toast.err{border-color:var(--red);color:var(--red)}
@media(max-width:500px){.grid{grid-template-columns:1fr}.props{grid-template-columns:1fr}.header{flex-direction:column;align-items:flex-start}.stats{flex-direction:column}}
</style></head><body>
<div class="container">
<div class="header">
 <div class="logo">
  <svg viewBox="0 0 32 32" fill="none"><rect x="2" y="6" width="28" height="18" rx="3" stroke="#3b82f6" stroke-width="2"/><rect x="6" y="10" width="20" height="10" rx="1" fill="#3b82f6" opacity=".15"/><line x1="12" y1="26" x2="20" y2="26" stroke="#3b82f6" stroke-width="2" stroke-linecap="round"/></svg>
  <h1>VDisplay <span>v1.0</span></h1>
 </div>
 <div class="actions">
  <input type="file" id="edidFile" accept=".bin,.edid,.dat">
  <button class="btn btn-secondary" onclick="addDisplay(true)">Upload EDID</button>
  <button class="btn btn-primary" onclick="addDisplay(false)">+ Add Display</button>
 </div>
</div>
<p class="subtitle">Virtual display driver for Parsec/Moonlight streaming. Displays clone your primary monitor's EDID.</p>

<div class="stats" id="stats"></div>
<div class="grid" id="displays"></div>
<div class="toast" id="toast"></div>
</div>
<script>
const API='/api/displays';
let gpus=[],displays=[];

function b64(buf){const b=new Uint8Array(buf);let s='';b.forEach(c=>s+=String.fromCharCode(c));return btoa(s)}
function fmtVram(b){return(b/1073741824).toFixed(0)+'GB'}
function gpuShort(luid){
 if(!luid||luid==='0000000000000000')return'Auto (Best GPU)';
 const g=gpus.find(x=>x.luid===luid);
 return g?g.name:'Unknown';
}
function toast(msg,err){
 const t=document.getElementById('toast');
 t.textContent=msg;t.className='toast'+(err?' err':'')+' show';
 setTimeout(()=>t.className='toast',2500);
}

async function loadGpus(){
 try{const r=await fetch('/api/gpus');gpus=await r.json();}catch(e){gpus=[];}
}

async function load(){
 await loadGpus();
 const r=await fetch(API);displays=await r.json();
 renderStats();renderCards();
}

function renderStats(){
 const el=document.getElementById('stats');
 const active=displays.length;
 const gpu=gpus.length?gpus[0].name:'N/A';
 el.innerHTML=`
  <div class="stat"><div class="stat-label">Active Displays</div><div class="stat-value online">${active} / 4</div></div>
  <div class="stat"><div class="stat-label">Primary GPU</div><div class="stat-value">${gpu}</div></div>
  <div class="stat"><div class="stat-label">Server</div><div class="stat-value online">Online</div></div>`;
}

function renderCards(){
 const el=document.getElementById('displays');
 if(!displays.length){el.innerHTML='<div class="empty"><p>No virtual displays</p><p class="hint">Click "+ Add Display" to create one.</p></div>';return}
 el.innerHTML=displays.map(m=>`<div class="card">
  <div class="card-header">
   <div class="card-title"><span class="card-id">#${m.id}</span> Virtual Display <span class="badge">Active</span></div>
  </div>
  <div class="props">
   <div class="prop"><span class="prop-label">Resolution</span><span class="prop-value">${m.w} x ${m.h}</span></div>
   <div class="prop"><span class="prop-label">Refresh Rate</span><span class="prop-value">${m.hz} Hz</span></div>
   <div class="prop"><span class="prop-label">Modes</span><span class="prop-value">${m.modeCount} pre-exposed</span></div>
   <div class="prop"><span class="prop-label">GPU</span><span class="prop-value">${gpuShort(m.gpu)}</span></div>
  </div>
  <div class="gpu-row">
   <label>GPU Assignment</label>
   <select onchange="setGpu(${m.id},this.value)">
    <option value="0000000000000000" ${(!m.gpu||m.gpu==='0000000000000000')?'selected':''}>Auto (Best GPU)</option>
    ${gpus.map(g=>`<option value="${g.luid}" ${m.gpu===g.luid?'selected':''}>${g.name} (${fmtVram(g.vram)})</option>`).join('')}
   </select>
  </div>
  <div class="card-footer">
   <button class="btn btn-ghost" onclick="dlEdid(${m.id})">Download EDID</button>
   <button class="btn btn-danger" onclick="removeDisplay(${m.id})">Remove</button>
  </div></div>`).join('');
}

async function addDisplay(withEdid){
 if(displays.length>=4){toast('Maximum 4 displays',true);return}
 let body='{}';
 if(withEdid){
  const inp=document.getElementById('edidFile');
  inp.onchange=async()=>{
   if(!inp.files.length)return;
   const buf=await inp.files[0].arrayBuffer();
   body=JSON.stringify({edid:b64(buf)});
   const r=await fetch(API,{method:'POST',headers:{'Content-Type':'application/json'},body});
   const j=await r.json();
   inp.value='';
   if(j.ok)toast('Display added with custom EDID');else toast(j.error||'Failed',true);
   load();
  };
  inp.click();return;
 }
 const r=await fetch(API,{method:'POST',headers:{'Content-Type':'application/json'},body});
 const j=await r.json();
 if(j.ok)toast('Display added');else toast(j.error||'Failed',true);
 load();
}

async function removeDisplay(id){
 const r=await fetch(API+'/'+id,{method:'DELETE'});
 const j=await r.json();
 if(j.ok)toast('Display #'+id+' removed');else toast(j.error||'Failed',true);
 load();
}

async function setGpu(id,luid){
 await fetch(API+'/'+id+'/gpu',{method:'PUT',headers:{'Content-Type':'application/json'},body:JSON.stringify({luid})});
 toast('GPU preference updated (applies on next mode change)');
 load();
}

async function dlEdid(id){
 const r=await fetch(API+'/'+id+'/edid');const j=await r.json();
 if(!j.edid){toast('No EDID available',true);return}
 const bin=atob(j.edid);const arr=new Uint8Array(bin.length);
 for(let i=0;i<bin.length;i++)arr[i]=bin.charCodeAt(i);
 const a=document.createElement('a');
 a.href=URL.createObjectURL(new Blob([arr]));
 a.download=`vdisplay_${id}.edid`;a.click();
 toast('EDID downloaded');
}

load();setInterval(load,5000);
</script></body></html>)html";

// ============================================================================
// HTTP helpers
// ============================================================================

struct VD_HttpReq {
    char method[8];
    char path[256];
    char body[4096];
    int  bodyLen;
};

static bool VD_ParseHttp(SOCKET s, VD_HttpReq& req)
{
    char buf[8192];
    int total = 0;
    while (total < (int)sizeof(buf) - 1) {
        int n = recv(s, buf + total, 1, 0);
        if (n <= 0) return false;
        total++;
        if (total >= 4 && buf[total-4]=='\r' && buf[total-3]=='\n' &&
            buf[total-2]=='\r' && buf[total-1]=='\n') break;
    }
    buf[total] = 0;

    memset(&req, 0, sizeof(req));
    sscanf(buf, "%7s %255s", req.method, req.path);

    const char* cl = strstr(buf, "Content-Length:");
    if (!cl) cl = strstr(buf, "content-length:");
    if (cl) {
        int len = atoi(cl + 15);
        if (len > 0 && len < (int)sizeof(req.body)) {
            int got = 0;
            while (got < len) {
                int n = recv(s, req.body + got, len - got, 0);
                if (n <= 0) break;
                got += n;
            }
            req.bodyLen = got;
            req.body[got] = 0;
        }
    }
    return true;
}

static void VD_Send(SOCKET s, int code, const char* ctype, const char* body, int blen = -1)
{
    if (blen < 0) blen = (int)strlen(body);
    const char* reason = code==200?"OK":code==201?"Created":code==204?"No Content":
                         code==400?"Bad Request":"Not Found";
    char hdr[512];
    int hlen = snprintf(hdr, sizeof(hdr),
        "HTTP/1.1 %d %s\r\n"
        "Content-Type: %s\r\n"
        "Content-Length: %d\r\n"
        "Connection: close\r\n\r\n",
        code, reason, ctype, blen);
    send(s, hdr, hlen, 0);
    if (blen > 0) send(s, body, blen, 0);
}

static int VD_JsonInt(const char* json, const char* key)
{
    char search[64];
    snprintf(search, sizeof(search), "\"%s\":", key);
    const char* p = strstr(json, search);
    if (!p) return -1;
    p += strlen(search);
    while (*p == ' ') p++;
    return atoi(p);
}

// Extract a JSON string value into out. Returns length, 0 if not found.
static int VD_JsonStr(const char* json, const char* key, char* out, int maxOut)
{
    char search[64];
    snprintf(search, sizeof(search), "\"%s\":\"", key);
    const char* p = strstr(json, search);
    if (!p) return 0;
    p += strlen(search);
    int len = 0;
    while (*p && *p != '"' && len < maxOut - 1) {
        out[len++] = *p++;
    }
    out[len] = 0;
    return len;
}

// Minimal base64 decoder
static int VD_Base64Decode(const char* in, int inLen, BYTE* out, int maxOut)
{
    static const BYTE T[128] = {
        64,64,64,64,64,64,64,64,64,64,64,64,64,64,64,64,
        64,64,64,64,64,64,64,64,64,64,64,64,64,64,64,64,
        64,64,64,64,64,64,64,64,64,64,64,62,64,64,64,63,
        52,53,54,55,56,57,58,59,60,61,64,64,64,64,64,64,
        64, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9,10,11,12,13,14,
        15,16,17,18,19,20,21,22,23,24,25,64,64,64,64,64,
        64,26,27,28,29,30,31,32,33,34,35,36,37,38,39,40,
        41,42,43,44,45,46,47,48,49,50,51,64,64,64,64,64,
    };
    int pos = 0;
    DWORD buf = 0;
    int bits = 0;
    for (int i = 0; i < inLen && pos < maxOut; i++) {
        BYTE c = (BYTE)in[i];
        if (c == '=' || c == '\n' || c == '\r' || c == ' ') continue;
        if (c >= 128 || T[c] == 64) continue;
        buf = (buf << 6) | T[c];
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out[pos++] = (BYTE)(buf >> bits);
        }
    }
    return pos;
}

// Minimal base64 encoder
static int VD_Base64Encode(const BYTE* in, int inLen, char* out, int maxOut)
{
    static const char T[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    int pos = 0;
    for (int i = 0; i < inLen && pos < maxOut - 4; i += 3) {
        DWORD n = ((DWORD)in[i]) << 16;
        if (i + 1 < inLen) n |= ((DWORD)in[i + 1]) << 8;
        if (i + 2 < inLen) n |= in[i + 2];
        out[pos++] = T[(n >> 18) & 63];
        out[pos++] = T[(n >> 12) & 63];
        out[pos++] = (i + 1 < inLen) ? T[(n >> 6) & 63] : '=';
        out[pos++] = (i + 2 < inLen) ? T[n & 63] : '=';
    }
    out[pos] = 0;
    return pos;
}

// ============================================================================
// RFC1918 / loopback filter
// ============================================================================

static bool VD_IsLocal(const struct sockaddr_in& a)
{
    DWORD ip = ntohl(a.sin_addr.s_addr);
    if ((ip & 0xFF000000) == 0x7F000000) return true;  // 127.0.0.0/8
    if ((ip & 0xFF000000) == 0x0A000000) return true;  // 10.0.0.0/8
    if ((ip & 0xFFF00000) == 0xAC100000) return true;  // 172.16.0.0/12
    if ((ip & 0xFFFF0000) == 0xC0A80000) return true;  // 192.168.0.0/16
    if ((ip & 0xFFFF0000) == 0xA9FE0000) return true;  // 169.254.0.0/16
    return false;
}

// ============================================================================
// Request router
// ============================================================================

static void VD_HandleClient(SOCKET s)
{
    // Set recv timeout to prevent hung connections
    DWORD timeout = 5000;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char*)&timeout, sizeof(timeout));

    VD_HttpReq req;
    if (!VD_ParseHttp(s, req)) { closesocket(s); return; }

    // CORS preflight — restricted to same-origin
    if (strcmp(req.method, "OPTIONS") == 0) {
        VD_Send(s, 204, "text/plain", "", 0);
        closesocket(s);
        return;
    }

    // GET / — serve UI
    if (strcmp(req.path, "/") == 0 && strcmp(req.method, "GET") == 0) {
        VD_Send(s, 200, "text/html", VD_HTML, (int)sizeof(VD_HTML) - 1);
        closesocket(s);
        return;
    }

    // GET /api/gpus — list available GPUs
    if (strcmp(req.path, "/api/gpus") == 0 && strcmp(req.method, "GET") == 0) {
        VDGpuInfo gpus[8];
        int count = VD_GetGPUs(gpus, 8);
        char json[4096] = "[";
        int pos = 1;
        for (int i = 0; i < count; i++) {
            if (i > 0) json[pos++] = ',';
            pos += snprintf(json + pos, sizeof(json) - pos,
                "{\"name\":\"%s\",\"vram\":%llu,\"luid\":\"%s\"}",
                gpus[i].name, (unsigned long long)gpus[i].vram, gpus[i].luid);
        }
        json[pos++] = ']'; json[pos] = 0;
        VD_Send(s, 200, "application/json", json, pos);
        closesocket(s);
        return;
    }

    // Route /api/displays...
    if (strncmp(req.path, "/api/displays", 13) != 0) {
        VD_Send(s, 404, "application/json", "{\"error\":\"not found\"}");
        closesocket(s);
        return;
    }

    const char* rest = req.path + 13;

    // GET /api/displays
    if ((*rest == 0 || strcmp(rest, "/") == 0) && strcmp(req.method, "GET") == 0) {
        VDDisplayInfo infos[VD_MAX_MONITORS];
        int count = VD_GetDisplays(infos, VD_MAX_MONITORS);
        char json[2048] = "[";
        int pos = 1;
        for (int i = 0; i < count; i++) {
            if (i > 0) json[pos++] = ',';
            pos += snprintf(json + pos, sizeof(json) - pos,
                "{\"id\":%d,\"w\":%lu,\"h\":%lu,\"hz\":%lu,\"modeCount\":%u,\"active\":%s,\"gpu\":\"%s\"}",
                infos[i].id, infos[i].w, infos[i].h, infos[i].hz, infos[i].modeCount,
                infos[i].active ? "true" : "false", infos[i].gpu);
        }
        json[pos++] = ']'; json[pos] = 0;
        VD_Send(s, 200, "application/json", json, pos);
        closesocket(s);
        return;
    }

    // POST /api/displays — add display (optionally with custom EDID)
    if ((*rest == 0 || strcmp(rest, "/") == 0) && strcmp(req.method, "POST") == 0) {
        BYTE edidBuf[256];
        DWORD edidLen = 0;
        char b64[512];
        if (VD_JsonStr(req.body, "edid", b64, sizeof(b64)) > 0) {
            edidLen = (DWORD)VD_Base64Decode(b64, (int)strlen(b64), edidBuf, sizeof(edidBuf));
        }
        bool ok = VD_AddDisplay(edidLen >= 128 ? edidBuf : nullptr, edidLen);
        VD_Send(s, ok ? 201 : 400, "application/json", ok ? "{\"ok\":true}" : "{\"ok\":false}");
        closesocket(s);
        return;
    }

    // Parse /:id and optional sub-path
    if (*rest != '/') { VD_Send(s, 404, "application/json", "{\"error\":\"not found\"}"); closesocket(s); return; }
    rest++;
    char* end;
    int id = (int)strtol(rest, &end, 10);
    if (end == rest) { VD_Send(s, 400, "application/json", "{\"error\":\"bad id\"}"); closesocket(s); return; }

    // DELETE /api/displays/:id
    if (*end == 0 && strcmp(req.method, "DELETE") == 0) {
        bool ok = VD_RemoveDisplay(id);
        VD_Send(s, ok ? 200 : 400, "application/json", ok ? "{\"ok\":true}" : "{\"ok\":false}");
        closesocket(s);
        return;
    }

    // GET /api/displays/:id/edid — download EDID as base64
    if (strcmp(end, "/edid") == 0 && strcmp(req.method, "GET") == 0) {
        BYTE edid[256];
        DWORD edidSize = 0;
        if (!VD_GetEdid(id, edid, &edidSize)) {
            VD_Send(s, 400, "application/json", "{\"error\":\"not found\"}");
            closesocket(s);
            return;
        }
        char b64[512];
        VD_Base64Encode(edid, (int)edidSize, b64, sizeof(b64));
        char resp[768];
        int rlen = snprintf(resp, sizeof(resp), "{\"edid\":\"%s\",\"size\":%lu}", b64, edidSize);
        VD_Send(s, 200, "application/json", resp, rlen);
        closesocket(s);
        return;
    }

    // PUT /api/displays/:id/gpu — change GPU assignment
    if (strcmp(end, "/gpu") == 0 && strcmp(req.method, "PUT") == 0) {
        char luidHex[32] = {};
        VD_JsonStr(req.body, "luid", luidHex, sizeof(luidHex));
        bool ok = VD_SetMonitorGpu(id, luidHex);
        VD_Send(s, ok ? 200 : 400, "application/json", ok ? "{\"ok\":true}" : "{\"ok\":false}");
        closesocket(s);
        return;
    }

    VD_Send(s, 404, "application/json", "{\"error\":\"not found\"}");
    closesocket(s);
}

// ============================================================================
// Server thread
// ============================================================================

static SOCKET  g_VDListenSock = INVALID_SOCKET;
static HANDLE  g_VDWebThread  = nullptr;
static volatile bool g_VDWebRunning = false;

static DWORD CALLBACK VD_WebThread(LPVOID)
{
    while (g_VDWebRunning) {
        sockaddr_in addr;
        int alen = sizeof(addr);
        SOCKET client = accept(g_VDListenSock, (sockaddr*)&addr, &alen);
        if (client == INVALID_SOCKET) break;
        if (!VD_IsLocal(addr)) { closesocket(client); continue; }
        VD_HandleClient(client);
    }
    return 0;
}

static void VD_WebServerStart()
{
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return;

    g_VDListenSock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (g_VDListenSock == INVALID_SOCKET) { WSACleanup(); return; }

    int yes = 1;
    setsockopt(g_VDListenSock, SOL_SOCKET, SO_REUSEADDR, (const char*)&yes, sizeof(yes));

    sockaddr_in sa = {};
    sa.sin_family = AF_INET;
    sa.sin_port = htons(51450);
    sa.sin_addr.s_addr = INADDR_ANY;

    if (bind(g_VDListenSock, (sockaddr*)&sa, sizeof(sa)) != 0 ||
        listen(g_VDListenSock, 4) != 0) {
        closesocket(g_VDListenSock);
        g_VDListenSock = INVALID_SOCKET;
        WSACleanup();
        return;
    }

    g_VDWebRunning = true;
    g_VDWebThread = CreateThread(nullptr, 0, VD_WebThread, nullptr, 0, nullptr);
}

static void VD_WebServerStop()
{
    g_VDWebRunning = false;
    if (g_VDListenSock != INVALID_SOCKET) {
        closesocket(g_VDListenSock);
        g_VDListenSock = INVALID_SOCKET;
    }
    if (g_VDWebThread) {
        WaitForSingleObject(g_VDWebThread, 3000);
        CloseHandle(g_VDWebThread);
        g_VDWebThread = nullptr;
    }
    WSACleanup();
}
