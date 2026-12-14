#include "AiApp.h"
#include "../../hw/SdManager.h"

#include <Arduino.h>
#include <NimBLEDevice.h>
#include <WiFi.h>
#include <esp_heap_caps.h>
#include <esp_netif.h>
#include <esp_wifi.h>
#include <freertos/FreeRTOS.h>
#include <freertos/portmacro.h>
#include <stdio.h>
#include <string.h>
#include <vector>

namespace {

static portMUX_TYPE g_rxMux = portMUX_INITIALIZER_UNLOCKED;

static bool hitRect(int px, int py, int x, int y, int w, int h) {
    return px >= x && px < (x + w) && py >= y && py < (y + h);
}

// Larger hit targets for classroom typing (miss keys).
static const char *kKbRu[3][11] = {
    {"Й","Ц","У","К","Е","Н","Г","Ш","Щ","З","Х"},
    {"Ф","Ы","В","А","П","Р","О","Л","Д","Ж","Э"},
    {"Я","Ч","С","М","И","Т","Ь","Б","Ю","Ё","Ъ"}
};
static const char *kKbLower[3][11] = {
    {"q","w","e","r","t","y","u","i","o","p","-"},
    {"a","s","d","f","g","h","j","k","l",":",","},
    {"z","x","c","v","b","n","m",".","!","?","/"}
};
static const char *kKbUpper[3][11] = {
    {"Q","W","E","R","T","Y","U","I","O","P","-"},
    {"A","S","D","F","G","H","J","K","L",":",","},
    {"Z","X","C","V","B","N","M",".","!","?","/"}
};
static const char *kKbSym[3][11] = {
    {"1","2","3","4","5","6","7","8","9","0","№"},
    {"+","-","*","/","=","^","(",")","[","]","%"},
    {"×","÷","±","√","π","°","<",">",".",",","_"}
};

static constexpr int kKbCols   = 11;
static constexpr int kKbKeyW   = 37;
static constexpr int kKbKeyH   = 58;
static constexpr int kKbPitchX = 37;
static constexpr int kKbPitchY = 62;
static constexpr int kKbOriginX = 2;
static constexpr int kKbOriginY = 208;

static AiApp *g_ai = nullptr;
static NimBLEServer *g_server = nullptr;
static NimBLECharacteristic *g_tx = nullptr;
static NimBLECharacteristic *g_rx = nullptr;
static NimBLEAdvertising *g_adv = nullptr;

class AiBleServerCallbacks : public NimBLEServerCallbacks {
    void onConnect(NimBLEServer *pServer) override {
        (void)pServer;
        if (g_ai) g_ai->onBleConnect(true);
    }
    void onDisconnect(NimBLEServer *pServer) override {
        (void)pServer;
        if (g_ai) {
            g_ai->onBleConnect(false);
            if (g_adv && g_ai->allowAdvertise()) {
                g_adv->start();
            }
        }
    }
};

class AiBleRxCallbacks : public NimBLECharacteristicCallbacks {
    void onWrite(NimBLECharacteristic *pCharacteristic) override {
        if (!g_ai || !pCharacteristic) return;
        std::string v = pCharacteristic->getValue();
        if (v.empty()) return;
        g_ai->onBleRx(reinterpret_cast<const uint8_t *>(v.data()), v.size());
    }
};

static AiBleServerCallbacks g_serverCb;
static AiBleRxCallbacks g_rxCb;

// SoftAP Chrome portal. Selective captive DNS only — never * → SoftAP for LLM hosts.
static const char kCaptiveSheetHtml[] PROGMEM = R"rawliteral(<!DOCTYPE html>
<html lang="ru"><head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<meta http-equiv="refresh" content="0;url=http://192.168.4.1/">
<title>CGB AI</title>
<style>
body{background:#000;color:#fff;font-family:monospace;padding:24px;text-align:center}
a{display:block;margin:14px 0;padding:16px;background:#fff;color:#000;text-decoration:none;font-weight:700;letter-spacing:.08em}
.s{margin-top:18px;font-size:12px;color:#aaa;line-height:1.4}
</style></head><body>
<p>CGB AI</p>
<a href="intent://192.168.4.1/#Intent;scheme=http;package=com.android.chrome;end">OPEN IN CHROME</a>
<a href="http://192.168.4.1/">http://192.168.4.1/</a>
<p class="s">Wi‑Fi «без интернета» — нормально. Модель через мобильные данные.</p>
</body></html>
)rawliteral";

static const char kAiPortalHtml[] PROGMEM = R"rawliteral(<!DOCTYPE html>
<html lang="ru">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1,maximum-scale=1">
<meta http-equiv="Cache-Control" content="no-store">
<title>CGB AI</title>
<style>
*{box-sizing:border-box;margin:0;padding:0}
body{background:#000;color:#fff;font-family:ui-monospace,Menlo,Consolas,monospace;padding:16px 14px 40px;max-width:520px;margin:0 auto}
.hdr{text-align:center;padding:8px 0 14px;border-bottom:1px solid #333;margin-bottom:14px}
.logo{font-size:28px;letter-spacing:.2em;font-weight:700}
.sub{font-size:11px;color:#999;letter-spacing:.14em;margin-top:8px;text-transform:uppercase}
.hint{font-size:12px;color:#bbb;line-height:1.45;border:1px solid #444;padding:10px 12px;margin-bottom:14px}
.hint a{color:#fff}
.tip{display:none;font-size:12px;line-height:1.45;border:1px solid #a66;color:#fcc;padding:10px 12px;margin-bottom:14px}
.tip.on{display:block}
.card{border:1px solid #fff;padding:14px;margin-bottom:14px}
h2{font-size:12px;letter-spacing:.14em;margin-bottom:10px;text-transform:uppercase;border-bottom:1px solid #2a2a2a;padding-bottom:6px}
label{display:block;font-size:11px;color:#888;margin:0 0 6px;letter-spacing:.1em;text-transform:uppercase}
textarea{width:100%;background:#000;color:#fff;border:1px solid #666;padding:12px;font:inherit;font-size:17px;min-height:96px;resize:vertical;outline:none}
textarea:focus{border-color:#fff}
.btn{display:block;width:100%;margin-top:12px;background:#fff;color:#000;border:0;padding:14px;font:inherit;font-size:13px;font-weight:700;letter-spacing:.12em;text-transform:uppercase}
.btn:disabled{opacity:.4}
.ans{margin-top:12px;font-size:14px;line-height:1.45;white-space:pre-wrap;min-height:36px;color:#eee}
.msg{margin-top:8px;font-size:12px;color:#9a9a9a;min-height:16px}
.stat{font-size:11px;color:#888;margin-bottom:12px}
.pend{font-size:13px;line-height:1.4;color:#ccc;min-height:20px}
</style>
</head>
<body>
<div class="hdr"><div class="logo">CGB AI</div><div class="sub">SoftAP · Chrome</div></div>
<div class="hint">Wi‑Fi <b>CGB-WATCH</b> · <a id="aChrome" href="intent://192.168.4.1/#Intent;scheme=http;package=com.android.chrome;end">OPEN IN CHROME</a> · <a href="http://192.168.4.1/">192.168.4.1</a>. «Без интернета» на Wi‑Fi — нормально (LTE = модель).</div>
<div class="tip" id="tip">Модель недоступна. Мобильные данные ON · умный выбор сети. Откройте в Chrome: http://192.168.4.1/</div>
<div class="stat" id="st">…</div>
<div class="card">
  <h2>Вопрос</h2>
  <label for="q">Текст</label>
  <textarea id="q" autocomplete="off"></textarea>
  <button class="btn" id="ask" type="button">СПРОСИТЬ</button>
  <div class="msg" id="m"></div>
  <div class="ans" id="a"></div>
</div>
<div class="card">
  <h2>С часов</h2>
  <div class="pend" id="pend">—</div>
</div>
<script>
const $=id=>document.getElementById(id);
const TIP='Модель недоступна. Мобильные данные ON. Xiaomi: умный выбор сети / не запрещать интернет при Wi‑Fi без сети. URL: http://192.168.4.1/';
let busy=false, lastQid=-1;

function setMsg(t){$('m').textContent=t||'';}
function setAns(t){$('a').textContent=t||'';}
function showTip(on){$('tip').className=on?'tip on':'tip'; $('tip').textContent=TIP;}
function esc(s){return encodeURIComponent(s||'');}

function localMath(q){
  let s=(q||'').toLowerCase().replace(/[×÷−]/g,m=>({'×':'*','÷':'/','−':'-'}[m]));
  s=s.replace(/сколько будет|чему равно|посчитай|вычисли/g,' ').replace(/[=?!]/g,' ').replace(/\s+/g,'');
  if(!/^[0-9.+\-*/()]+$/.test(s)||!/[0-9]/.test(s)||!/[+\-*/]/.test(s)) return null;
  try{const v=Function('"use strict";return('+s+')')();
    if(typeof v!=='number'||!isFinite(v)) return null;
    return q.trim()+' = '+(Math.abs(v-Math.round(v))<1e-9?String(Math.round(v)):String(v));
  }catch(e){return null;}
}

async function llmGet(prompt){
  const u='https://text.pollinations.ai/'+esc(prompt)+'?model=openai';
  const r=await fetch(u,{method:'GET',mode:'cors',cache:'no-store',
    headers:{'Accept':'text/plain'}});
  if(!r.ok) throw new Error('LLM '+r.status);
  let t=(await r.text()||'').trim();
  if(t.length<2) throw new Error('empty LLM');
  if(t.length>900) t=t.slice(0,900);
  return t.replace(/\\\(|\\\)|\\\[|\\\]/g,'').replace(/\\times/g,'*').replace(/\\cdot/g,'*');
}

async function llmPost(prompt){
  const r=await fetch('https://text.pollinations.ai/openai',{
    method:'POST',mode:'cors',cache:'no-store',
    headers:{'Content-Type':'application/json','Accept':'application/json'},
    body:JSON.stringify({model:'openai',messages:[{role:'user',content:prompt}]})
  });
  if(!r.ok) throw new Error('LLM POST '+r.status);
  const j=await r.json();
  const t=(((j.choices||[])[0]||{}).message||{}).content;
  if(!t||!String(t).trim()) throw new Error('empty LLM');
  let s=String(t).trim();
  if(s.length>900) s=s.slice(0,900);
  return s;
}

async function wiki(q){
  const o=await fetch('https://ru.wikipedia.org/w/api.php?action=opensearch&search='+esc(q)+'&limit=5&namespace=0&format=json&origin=*',{mode:'cors'});
  if(!o.ok) throw new Error('wiki');
  const titles=(await o.json())[1]||[];
  for(const title of titles){
    const e=await fetch('https://ru.wikipedia.org/w/api.php?action=query&prop=extracts&exintro=1&explaintext=1&exchars=700&titles='+esc(title)+'&format=json&origin=*&redirects=1',{mode:'cors'});
    if(!e.ok) continue;
    const pages=((await e.json()).query||{}).pages||{};
    const p=pages[Object.keys(pages)[0]];
    if(p&&p.extract&&p.extract.length>20) return (p.title||title)+': '+p.extract.trim();
  }
  throw new Error('wiki empty');
}

async function answerQuery(q){
  q=(q||'').trim(); if(!q) throw new Error('empty');
  const math=localMath(q); if(math) return math;
  const prompt='Кратко по-русски 2-5 предложений для школы. Опечатки ок. Без markdown. Тема: '+q;
  try{return await llmPost(prompt);}catch(e1){}
  try{return await llmGet(prompt);}catch(e2){}
  try{return await wiki(q);}catch(e3){}
  if(q.length<48){ try{return await wiki('что такое '+q);}catch(e4){} }
  throw new Error('net');
}

async function postWatch(ans){
  await fetch('/api/ai/answer',{
    method:'POST',
    headers:{'Content-Type':'application/x-www-form-urlencoded;charset=UTF-8'},
    body:'answer='+esc(ans)
  });
}

async function runAsk(q,fromWatch){
  if(busy) return;
  busy=true; showTip(false);
  $('ask').disabled=true;
  setMsg('Генерация…'); setAns('');
  try{
    const ans=await answerQuery(q);
    setAns(ans);
    setMsg(fromWatch?'OK · на часы':'OK');
    try{await postWatch(ans);}catch(e){ setMsg('Ответ есть, часы не приняли'); }
  }catch(e){
    setMsg('Нет ответа');
    setAns('');
    showTip(true);
  }
  $('ask').disabled=false; busy=false;
}

$('ask').onclick=()=>{
  const q=$('q').value.trim();
  if(!q){setMsg('Введите вопрос');return;}
  runAsk(q,false);
};

async function refresh(){
  try{
    const r=await fetch('/api/ai/status'); const j=await r.json();
    $('st').textContent='CGB-WATCH · '+j.clients+' · '+(j.pending?'очередь':'готово');
    if(j.pending&&j.query){
      $('pend').textContent=j.query;
      if(!busy && j.qid!==lastQid){
        lastQid=j.qid;
        $('q').value=j.query;
        runAsk(j.query,true);
      }
    }else{
      $('pend').textContent='нет';
    }
  }catch(e){$('st').textContent='нет связи с часами';}
}
refresh(); setInterval(refresh,1600);
</script>
</body></html>
)rawliteral";

} // namespace

size_t AiApp::utf8CharLen(uint8_t lead) {
    if (lead < 0x80) return 1;
    if ((lead & 0xE0) == 0xC0) return 2;
    if ((lead & 0xF0) == 0xE0) return 3;
    if ((lead & 0xF8) == 0xF0) return 4;
    return 1;
}

size_t AiApp::utf8SafeCopyLen(const char *s, size_t maxBytes) {
    if (!s || maxBytes == 0) return 0;
    size_t i = 0;
    while (s[i] && i < maxBytes) {
        size_t cl = utf8CharLen(static_cast<uint8_t>(s[i]));
        if (i + cl > maxBytes) break;
        for (size_t k = 1; k < cl; ++k) {
            if (!s[i + k]) return i;
        }
        i += cl;
    }
    return i;
}

const char *AiApp::stripBom(const char *s) {
    if (!s) return s;
    const auto *u = reinterpret_cast<const uint8_t *>(s);
    if (u[0] == 0xEF && u[1] == 0xBB && u[2] == 0xBF) return s + 3;
    return s;
}

void AiApp::utf8Append(char *buf, size_t &len, size_t cap, const char *utf8Str) {
    if (!buf || !utf8Str || cap < 2) return;
    size_t room = cap - 1 - len;
    size_t add = utf8SafeCopyLen(utf8Str, room);
    if (add == 0) return;
    memcpy(buf + len, utf8Str, add);
    len += add;
    buf[len] = '\0';
}

void AiApp::utf8Del(char *buf, size_t &len) {
    if (!buf || len == 0) return;
    size_t i = len;
    while (i > 0) {
        --i;
        if ((static_cast<uint8_t>(buf[i]) & 0xC0) != 0x80) break;
    }
    buf[i] = '\0';
    len = i;
}

void AiApp::truncUtf8(char *dst, size_t dstCap, const char *src, int maxCp) {
    if (!dst || dstCap == 0) return;
    dst[0] = '\0';
    if (!src) return;
    size_t bi = 0;
    int cps = 0;
    for (size_t i = 0; src[i] && cps < maxCp;) {
        size_t cl = utf8CharLen(static_cast<uint8_t>(src[i]));
        if (bi + cl >= dstCap) break;
        memcpy(dst + bi, src + i, cl);
        bi += cl;
        i += cl;
        ++cps;
    }
    dst[bi] = '\0';
}

void AiApp::jsonEscapeAppend(String &out, const char *s) {
    if (!s) return;
    for (const char *p = s; *p; ++p) {
        char c = *p;
        if (c == '"' || c == '\\') { out += '\\'; out += c; }
        else if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else if (static_cast<uint8_t>(c) < 0x20) continue;
        else out += c;
    }
}

void AiApp::appendAnswerUtf8(const char *payload) {
    payload = stripBom(payload);
    if (!payload || !payload[0]) return;
    char tmp[512];
    size_t tlen = 0;
    const char *p = payload;
    while (*p && tlen + 4 < sizeof(tmp)) {
        size_t cl = utf8CharLen(static_cast<uint8_t>(*p));
        uint32_t cp = 0;
        if (cl == 1) {
            cp = static_cast<uint8_t>(*p);
        } else if (cl == 2 && p[1]) {
            cp = ((static_cast<uint8_t>(p[0]) & 0x1Fu) << 6) | (static_cast<uint8_t>(p[1]) & 0x3Fu);
        } else if (cl == 3 && p[1] && p[2]) {
            cp = ((static_cast<uint8_t>(p[0]) & 0x0Fu) << 12) |
                 ((static_cast<uint8_t>(p[1]) & 0x3Fu) << 6) |
                 (static_cast<uint8_t>(p[2]) & 0x3Fu);
        } else if (cl == 4 && p[1] && p[2] && p[3]) {
            cp = ((static_cast<uint8_t>(p[0]) & 0x07u) << 18) |
                 ((static_cast<uint8_t>(p[1]) & 0x3Fu) << 12) |
                 ((static_cast<uint8_t>(p[2]) & 0x3Fu) << 6) |
                 (static_cast<uint8_t>(p[3]) & 0x3Fu);
        } else {
            break;
        }
        p += cl;
        if (cp >= 0x0300 && cp <= 0x036F) continue;
        if (cp == 0x2013 || cp == 0x2014) { tmp[tlen++] = '-'; continue; }
        if (cp == 0x2018 || cp == 0x2019 || cp == 0x201A) { tmp[tlen++] = '\''; continue; }
        if (cp == 0x201C || cp == 0x201D || cp == 0x201E) { tmp[tlen++] = '"'; continue; }
        if (cp == 0x00A0 || cp == 0x202F) { tmp[tlen++] = ' '; continue; }
        if (cp == 0x2026) {
            if (tlen + 3 < sizeof(tmp)) { tmp[tlen++] = '.'; tmp[tlen++] = '.'; tmp[tlen++] = '.'; }
            continue;
        }
        if (cp < 0x80) {
            tmp[tlen++] = static_cast<char>(cp);
        } else if (cp < 0x800) {
            if (tlen + 2 >= sizeof(tmp)) break;
            tmp[tlen++] = static_cast<char>(0xC0 | (cp >> 6));
            tmp[tlen++] = static_cast<char>(0x80 | (cp & 0x3F));
        } else if (cp < 0x10000) {
            if (tlen + 3 >= sizeof(tmp)) break;
            tmp[tlen++] = static_cast<char>(0xE0 | (cp >> 12));
            tmp[tlen++] = static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
            tmp[tlen++] = static_cast<char>(0x80 | (cp & 0x3F));
        }
    }
    tmp[tlen] = '\0';
    utf8Append(_answer, _answerLen, sizeof(_answer), tmp);
}

void AiApp::applyAnswer(const char *payload, const char *source) {
    _answer[0] = '\0';
    _answerLen = 0;
    appendAnswerUtf8(payload);
    _answerStarted = true;
    _awaitingAnswer = false;
    _pendingFresh = false;
    _pendingQuery[0] = '\0';
    if (source) {
        strncpy(_source, source, sizeof(_source) - 1);
        _source[sizeof(_source) - 1] = '\0';
    }
    refreshStatus();
    _dirty = true;
}

void AiApp::onBleConnect(bool connected) {
    if (connected) _evtConnect = true;
    else _evtDisconnect = true;
}

void AiApp::onBleRx(const uint8_t *data, size_t len) {
    if (!data || len == 0) return;
    portENTER_CRITICAL(&g_rxMux);
    size_t room = sizeof(_rxPending) - 1 - _rxPendingLen;
    if (room > 0) {
        size_t n = (len < room) ? len : room;
        memcpy(_rxPending + _rxPendingLen, data, n);
        _rxPendingLen += n;
        _rxPending[_rxPendingLen] = '\0';
        _evtRx = true;
    }
    portEXIT_CRITICAL(&g_rxMux);
}

void AiApp::refreshStatus() {
    if (_awaitingAnswer) {
        snprintf(_status, sizeof(_status), "ASKING...");
        return;
    }
    if (_portalActive) {
        int n = WiFi.softAPgetStationNum();
        if (n > 0) snprintf(_status, sizeof(_status), "192.168.4.1 ·%d", n);
        else snprintf(_status, sizeof(_status), "192.168.4.1");
        return;
    }
    if (_bleConnected) {
        snprintf(_status, sizeof(_status), "BT OK");
        return;
    }
    if (_bleReady) {
        snprintf(_status, sizeof(_status), "BT WAIT");
        return;
    }
    snprintf(_status, sizeof(_status), "RADIO OFF");
}

void AiApp::softApSetupDnsForCaptiveOnly() {
    // Advertise SoftAP as DHCP DNS so captive probes hit our selective resolver.
    // Selective DNS answers ONLY captive hostnames; WAN/LLM names get NXDOMAIN
    // so the phone falls back to LTE DNS while SoftAP stays local.
    esp_netif_t *ap = esp_netif_get_handle_from_ifkey("WIFI_AP_DEF");
    if (!ap) {
        Serial.println("[AI] SoftAP netif WIFI_AP_DEF missing");
        return;
    }
    esp_netif_dns_info_t dns = {};
    dns.ip.type = ESP_IPADDR_TYPE_V4;
    dns.ip.u_addr.ip4.addr = static_cast<uint32_t>(IPAddress(192, 168, 4, 1));
    esp_err_t e1 = esp_netif_set_dns_info(ap, ESP_NETIF_DNS_MAIN, &dns);
    Serial.printf("[AI] SoftAP DHCP DNS=192.168.4.1 (selective) err=%d\n", static_cast<int>(e1));
}

bool AiApp::dnsNameIsCaptive(const char *nameLower) {
    if (!nameLower || !nameLower[0]) return false;
    // Exact / suffix match for OS captive portal detectors only — never "*.ai" / LLM hosts.
    static const char *kHosts[] = {
        "connectivitycheck.gstatic.com",
        "connectivitycheck.android.com",
        "www.gstatic.com",
        "clients3.google.com",
        "captive.apple.com",
        "www.msftconnecttest.com",
        "msftconnecttest.com",
        "dns.msftncsi.com",
        "www.msftncsi.com",
        "detectportal.firefox.com",
        "network-test.debian.org",
        nullptr
    };
    for (int i = 0; kHosts[i]; ++i) {
        if (strcmp(nameLower, kHosts[i]) == 0) return true;
    }
    // Android sometimes queries connectivitycheck.*.gstatic.com variants
    if (strstr(nameLower, "connectivitycheck") != nullptr &&
        strstr(nameLower, "gstatic.com") != nullptr) {
        return true;
    }
    if (strstr(nameLower, "captive.apple.com") != nullptr) return true;
    if (strstr(nameLower, "msftconnecttest.com") != nullptr) return true;
    return false;
}

bool AiApp::startSelectiveDns() {
    if (_dnsActive) return true;
    if (!_dnsUdp.begin(53)) {
        Serial.println("[AI] selective DNS bind :53 FAILED");
        return false;
    }
    _dnsActive = true;
    Serial.println("[AI] selective DNS on :53 (captive hosts only)");
    return true;
}

void AiApp::stopSelectiveDns() {
    if (!_dnsActive) return;
    _dnsUdp.stop();
    _dnsActive = false;
}

void AiApp::pumpSelectiveDns() {
    if (!_dnsActive) return;
    int packetSize = _dnsUdp.parsePacket();
    if (packetSize < 12) return;
    if (packetSize > 512) packetSize = 512;

    uint8_t buf[512];
    int len = _dnsUdp.read(buf, packetSize);
    if (len < 12) return;

    // Parse QNAME starting at offset 12
    char name[128];
    size_t ni = 0;
    int pos = 12;
    while (pos < len) {
        uint8_t lab = buf[pos++];
        if (lab == 0) break;
        if ((lab & 0xC0) == 0xC0) { // compression pointer — unusual in queries
            pos++;
            break;
        }
        if (pos + lab > len || ni + lab + 1 >= sizeof(name)) return;
        if (ni > 0) name[ni++] = '.';
        memcpy(name + ni, buf + pos, lab);
        ni += lab;
        pos += lab;
    }
    name[ni] = '\0';
    for (size_t i = 0; i < ni; ++i) {
        if (name[i] >= 'A' && name[i] <= 'Z') name[i] = static_cast<char>(name[i] - 'A' + 'a');
    }

    const bool captive = dnsNameIsCaptive(name);
    uint8_t resp[512];
    if (len > static_cast<int>(sizeof(resp))) return;
    memcpy(resp, buf, len);
    // Flags: QR=1, AA=1, copy RD from query
    resp[2] = static_cast<uint8_t>(0x84 | (buf[2] & 0x01));
    if (captive) {
        resp[3] = 0x80; // RA=1, RCODE=NoError
        resp[6] = 0;
        resp[7] = 1; // ANCOUNT
        resp[8] = 0;
        resp[9] = 0;
        resp[10] = 0;
        resp[11] = 0;
        int out = len;
        if (out + 16 > static_cast<int>(sizeof(resp))) return;
        resp[out++] = 0xC0;
        resp[out++] = 0x0C;
        resp[out++] = 0x00;
        resp[out++] = 0x01; // TYPE A
        resp[out++] = 0x00;
        resp[out++] = 0x01; // CLASS IN
        resp[out++] = 0x00;
        resp[out++] = 0x00;
        resp[out++] = 0x00;
        resp[out++] = 30;
        resp[out++] = 0x00;
        resp[out++] = 0x04;
        resp[out++] = 192;
        resp[out++] = 168;
        resp[out++] = 4;
        resp[out++] = 1;
        _dnsUdp.beginPacket(_dnsUdp.remoteIP(), _dnsUdp.remotePort());
        _dnsUdp.write(resp, out);
        _dnsUdp.endPacket();
    } else {
        // NXDOMAIN — pollinations/wiki must NOT resolve to SoftAP (LTE DNS next)
        resp[3] = 0x83; // RA + NXDOMAIN
        resp[6] = 0;
        resp[7] = 0;
        resp[8] = 0;
        resp[9] = 0;
        resp[10] = 0;
        resp[11] = 0;
        _dnsUdp.beginPacket(_dnsUdp.remoteIP(), _dnsUdp.remotePort());
        _dnsUdp.write(resp, len);
        _dnsUdp.endPacket();
    }
}

bool AiApp::startSoftAp() {
    if (_portalActive) return true;

    // SoftAP and NimBLE together are a reboot risk — stop BLE first.
    if (_bleReady) stopBle();

    WiFi.persistent(false);
    WiFi.disconnect(true, true);
    WiFi.mode(WIFI_OFF);
    delay(50);
    yield();

    WiFi.mode(WIFI_AP);
    delay(40);

    IPAddress ip(192, 168, 4, 1);
    IPAddress mask(255, 255, 255, 0);
    WiFi.softAPConfig(ip, ip, mask);
    bool apOk = WiFi.softAP(AP_SSID, nullptr, 6, 0, 4);
    if (!apOk) {
        Serial.println("[AI] SoftAP start failed");
        WiFi.mode(WIFI_OFF);
        return false;
    }

    softApSetupDnsForCaptiveOnly();
    startSelectiveDns();
    registerWebRoutes();
    _web.begin();

    _portalActive = true;
    _transport = Transport::SOFTAP;
    _lastClientCount = WiFi.softAPgetStationNum();
    _lastStatusMs = millis();
    refreshStatus();
    _dirty = true;
    Serial.printf("[AI] SoftAP ACTIVE SSID=%s IP=%s selective-DNS heap=%u\n",
                  AP_SSID, WiFi.softAPIP().toString().c_str(),
                  static_cast<unsigned>(ESP.getFreeHeap()));
    return true;
}

void AiApp::stopSoftAp() {
    if (!_portalActive) return;
    _web.stop();
    stopSelectiveDns();
    WiFi.softAPdisconnect(true);
    WiFi.mode(WIFI_OFF);
    _portalActive = false;
    _lastClientCount = -1;
    refreshStatus();
    _dirty = true;
    Serial.println("[AI] SoftAP STOPPED");
}

void AiApp::registerWebRoutes() {
    _web.on("/", HTTP_GET, [this]() { handleHttpRoot(); });
    _web.on("/api/ai/status", HTTP_GET, [this]() { handleHttpStatus(); });
    _web.on("/api/ai/pending", HTTP_GET, [this]() { handleHttpPending(); });
    _web.on("/api/ai/answer", HTTP_POST, [this]() { handleHttpAnswer(); });
    _web.on("/api/ai/ask_phone", HTTP_POST, [this]() { handleHttpAskPhone(); });

    // Captive detectors: HTTP 200 + HTML (NOT 204) → Xiaomi opens login sheet.
    // Selective DNS maps only these hostnames to SoftAP; LLM hosts stay on LTE DNS.
    auto sheet = [this]() { handleHttpCaptiveSheet(); };
    _web.on("/generate_204", HTTP_ANY, sheet);
    _web.on("/gen_204", HTTP_ANY, sheet);
    _web.on("/hotspot-detect.html", HTTP_ANY, sheet);
    _web.on("/library/test/success.html", HTTP_ANY, sheet);
    _web.on("/connecttest.txt", HTTP_ANY, sheet);
    _web.on("/ncsi.txt", HTTP_ANY, sheet);
    _web.on("/fwlink", HTTP_ANY, sheet);
    _web.on("/success.txt", HTTP_ANY, sheet);
    _web.on("/canonical.html", HTTP_ANY, sheet);
    _web.on("/redirect", HTTP_ANY, sheet);
    _web.onNotFound(sheet);
}

void AiApp::handleHttpCaptiveSheet() {
    _web.sendHeader("Cache-Control", "no-store, no-cache, must-revalidate, max-age=0");
    _web.sendHeader("Pragma", "no-cache");
    // 200 with body (not 204) triggers captive portal UI on Android/Xiaomi.
    _web.send_P(200, "text/html; charset=utf-8", kCaptiveSheetHtml);
}

void AiApp::handleHttpRoot() {
    _web.sendHeader("Cache-Control", "no-store, no-cache, must-revalidate, max-age=0");
    _web.sendHeader("Pragma", "no-cache");
    _web.send_P(200, "text/html; charset=utf-8", kAiPortalHtml);
}

void AiApp::handleHttpStatus() {
    String json;
    json.reserve(192);
    json += "{\"ok\":true,\"ssid\":\"";
    json += AP_SSID;
    json += "\",\"clients\":";
    json += String(WiFi.softAPgetStationNum());
    json += ",\"pending\":";
    json += (_pendingFresh && _pendingQuery[0]) ? "true" : "false";
    json += ",\"awaiting\":";
    json += _awaitingAnswer ? "true" : "false";
    json += ",\"qid\":";
    json += String(_pendingId);
    json += ",\"query\":\"";
    jsonEscapeAppend(json, _pendingQuery);
    json += "\"}";
    _web.send(200, "application/json; charset=utf-8", json);
}

void AiApp::handleHttpPending() {
    handleHttpStatus();
}

void AiApp::handleHttpAnswer() {
    String ans = _web.arg("answer");
    ans.trim();
    if (ans.length() == 0) {
        _web.send(400, "application/json", "{\"ok\":false,\"error\":\"empty\"}");
        return;
    }
    if (ans.length() > static_cast<int>(MAX_ANSWER - 1)) {
        ans = ans.substring(0, static_cast<int>(MAX_ANSWER - 1));
    }
    applyAnswer(ans.c_str(), "SOFTAP");
    Serial.printf("[AI] SoftAP answer len=%u\n", static_cast<unsigned>(ans.length()));
    _web.send(200, "application/json", "{\"ok\":true}");
}

void AiApp::handleHttpAskPhone() {
    // Phone-typed Q mirrored to watch query field (answer still comes via /answer).
    String q = _web.arg("q");
    q.trim();
    if (q.length() == 0) {
        _web.send(400, "application/json", "{\"ok\":false}");
        return;
    }
    if (q.length() > static_cast<int>(MAX_QUERY - 1)) {
        q = q.substring(0, static_cast<int>(MAX_QUERY - 1));
    }
    strncpy(_query, q.c_str(), sizeof(_query) - 1);
    _query[sizeof(_query) - 1] = '\0';
    _queryLen = strlen(_query);
    _dirty = true;
    _web.send(200, "application/json", "{\"ok\":true}");
}

void AiApp::pumpSoftAp() {
    if (!_portalActive) return;
    pumpSelectiveDns();
    _web.handleClient();

    uint32_t now = millis();
    if (now - _lastStatusMs >= 700) {
        _lastStatusMs = now;
        int n = WiFi.softAPgetStationNum();
        if (n != _lastClientCount) {
            _lastClientCount = n;
            refreshStatus();
            _dirty = true;
        }
    }
}

void AiApp::startBle() {
    if (_portalActive) {
        Serial.println("[AI] BLE blocked while SoftAP active");
        return;
    }
    g_ai = this;
    if (_bleReady && g_server && g_tx && g_rx) {
        _bleConnected = (g_server->getConnectedCount() > 0);
        if (g_adv && !_bleConnected) g_adv->start();
        refreshStatus();
        return;
    }

    if (!NimBLEDevice::getInitialized()) {
        NimBLEDevice::init(BLE_ADV_NAME);
        NimBLEDevice::setPower(ESP_PWR_LVL_P3);
        NimBLEDevice::setMTU(247);
    } else {
        NimBLEDevice::setPower(ESP_PWR_LVL_P3);
    }

    if (!g_server) {
        g_server = NimBLEDevice::createServer();
        g_server->setCallbacks(&g_serverCb);
    }

    NimBLEService *svc = g_server->getServiceByUUID(NUS_SERVICE_UUID);
    if (!svc) {
        svc = g_server->createService(NUS_SERVICE_UUID);
        g_tx = svc->createCharacteristic(
            NUS_TX_UUID, NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::NOTIFY);
        g_rx = svc->createCharacteristic(
            NUS_RX_UUID, NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_NR);
        g_rx->setCallbacks(&g_rxCb);
        svc->start();
    } else {
        g_tx = svc->getCharacteristic(NUS_TX_UUID);
        g_rx = svc->getCharacteristic(NUS_RX_UUID);
        if (g_rx) g_rx->setCallbacks(&g_rxCb);
    }

    g_adv = NimBLEDevice::getAdvertising();
    g_adv->addServiceUUID(NUS_SERVICE_UUID);
    g_adv->setName(BLE_ADV_NAME);
    g_adv->setScanResponse(true);
    g_adv->start();

    _bleReady = true;
    _transport = Transport::BLE;
    _bleConnected = (g_server && g_server->getConnectedCount() > 0);
    refreshStatus();
    Serial.println("[AI] BLE advertise (fallback)");
}

void AiApp::stopBle() {
    cancelAsk();
    g_ai = nullptr;
    _bleConnected = false;
    _awaitingAnswer = false;
    _rxAccLen = 0;
    _rxPendingLen = 0;
    _evtConnect = false;
    _evtDisconnect = false;
    _evtRx = false;

    if (g_adv) g_adv->stop();
    if (g_server) {
        std::vector<uint16_t> peers = g_server->getPeerDevices();
        for (uint16_t peer : peers) g_server->disconnect(peer);
    }
    _bleReady = false;
    refreshStatus();
    Serial.println("[AI] BLE soft-stop");
}

void AiApp::userToggleBle() {
    if (_portalActive) {
        // Leave SoftAP and try BLE fallback
        stopSoftAp();
        delay(40);
        startBle();
        snprintf(_status, sizeof(_status), "BT WAIT");
        _dirty = true;
        return;
    }
    if (_bleConnected || _bleReady) {
        stopBle();
        startSoftAp();
        return;
    }
    startBle();
}

bool AiApp::notifyTx(const char *utf8Line) {
    if (!_bleConnected || !g_tx || !utf8Line) return false;
    if (g_tx->getSubscribedCount() == 0) return false;
    size_t len = strlen(utf8Line);
    const size_t kChunk = 80;
    size_t off = 0;
    while (off < len) {
        size_t n = utf8SafeCopyLen(utf8Line + off, (len - off < kChunk) ? (len - off) : kChunk);
        if (n == 0) break;
        g_tx->setValue(reinterpret_cast<const uint8_t *>(utf8Line + off), n);
        g_tx->notify();
        off += n;
        delay(12);
    }
    return true;
}

void AiApp::onEnter(HardwareManager &hw) {
    _view = View::MAIN;
    _kbPage = KbPage::RU;
    _scrollY = 0;
    _dragLastY = -1;
    _dirty = true;
    _displayAsleep = false;

    // Free shared SPI before SoftAP (same failure mode as Chat + SD).
    SdManager::instance().releaseForRadio(hw);
    delay(30);
    yield();

    Serial.printf("[AI] enter SoftAP heap=%u\n", static_cast<unsigned>(ESP.getFreeHeap()));
    if (!startSoftAp()) {
        snprintf(_status, sizeof(_status), "WIFI FAIL");
        _dirty = true;
    }
}

void AiApp::onExit() {
    _view = View::MAIN;
    _dragLastY = -1;
    // SoftAP must stop when leaving AI so Chat/Notes can own the radio.
    stopSoftAp();
    if (_bleReady) stopBle();
    Serial.println("[AI] leave UI radios off");
}

void AiApp::stopAllRadios() {
    stopSoftAp();
    if (_bleReady) stopBle();
    WiFi.mode(WIFI_OFF);
    delay(20);
}

void AiApp::onDisplaySleep() {
    _displayAsleep = true;
    _sleepPeerSinceMs = millis();
    // SoftAP burns power — stop on sleep; user re-opens AI to restart.
    if (_portalActive) {
        Serial.println("[AI] display sleep → SoftAP off");
        stopSoftAp();
        return;
    }
    if (g_adv) g_adv->stop();
    if (_bleReady && g_server) {
        _bleConnected = (g_server->getConnectedCount() > 0);
    }
    if (!_bleReady) return;
    if (!_bleConnected) {
        stopBle();
        _displayAsleep = true;
        return;
    }
    if (NimBLEDevice::getInitialized()) {
        NimBLEDevice::setPower(ESP_PWR_LVL_N12);
    }
}

void AiApp::onDisplayWake() {
    _displayAsleep = false;
    _sleepPeerSinceMs = 0;
    if (_bleReady && NimBLEDevice::getInitialized()) {
        NimBLEDevice::setPower(ESP_PWR_LVL_P3);
    }
}

void AiApp::cancelAsk() {
    _awaitingAnswer = false;
    _answerStarted = false;
    _pendingFresh = false;
    refreshStatus();
}

void AiApp::startAsk(const char *query) {
    if (!query || !query[0]) {
        snprintf(_status, sizeof(_status), "EMPTY QUERY");
        _dirty = true;
        return;
    }
    if (_awaitingAnswer) {
        snprintf(_status, sizeof(_status), "BUSY...");
        _dirty = true;
        return;
    }

    _answer[0] = '\0';
    _answerLen = 0;
    _source[0] = '\0';
    _scrollY = 0;
    _answerStarted = false;
    _awaitingAnswer = true;
    _askStartedMs = millis();
    snprintf(_status, sizeof(_status), "ASKING...");
    _dirty = true;

    if (_portalActive) {
        strncpy(_pendingQuery, query, sizeof(_pendingQuery) - 1);
        _pendingQuery[sizeof(_pendingQuery) - 1] = '\0';
        _pendingFresh = true;
        ++_pendingId;
        snprintf(_status, sizeof(_status), "WAIT CHROME");
        Serial.printf("[AI] SoftAP pending Q id=%u len=%u\n",
                      static_cast<unsigned>(_pendingId),
                      static_cast<unsigned>(strlen(query)));
        return;
    }

    if (_bleConnected) {
        char line[MAX_QUERY + 8];
        snprintf(line, sizeof(line), "Q:%s\n", query);
        if (!notifyTx(line)) {
            _awaitingAnswer = false;
            snprintf(_status, sizeof(_status), "TX FAIL");
            _dirty = true;
            return;
        }
        Serial.printf("[AI] BLE Q len=%u\n", static_cast<unsigned>(strlen(query)));
        return;
    }

    _awaitingAnswer = false;
    snprintf(_status, sizeof(_status), "OPEN WIFI AI");
    _dirty = true;
}

void AiApp::handlePhoneLine(const char *line) {
    if (!line || !line[0]) return;
    if (line[0] == 'A' && line[1] == ':') {
        const char *payload = stripBom(line + 2);
        if (!_answerStarted) {
            _answer[0] = '\0';
            _answerLen = 0;
            _answerStarted = true;
            _scrollY = 0;
            strncpy(_source, "PHONE BT", sizeof(_source) - 1);
        }
        appendAnswerUtf8(payload);
        _awaitingAnswer = false;
        refreshStatus();
        _dirty = true;
        return;
    }
    if (line[0] == 'E' && line[1] == ':') {
        const char *payload = stripBom(line + 2);
        _answer[0] = '\0';
        _answerLen = 0;
        utf8Append(_answer, _answerLen, sizeof(_answer), "ERR: ");
        appendAnswerUtf8(payload[0] ? payload : "unknown");
        strncpy(_source, "ERROR", sizeof(_source) - 1);
        _awaitingAnswer = false;
        _answerStarted = true;
        refreshStatus();
        _dirty = true;
    }
}

void AiApp::pollIncoming() {
    if (_evtConnect) {
        _evtConnect = false;
        _bleConnected = true;
        refreshStatus();
        _dirty = true;
    }
    if (_evtDisconnect) {
        _evtDisconnect = false;
        _bleConnected = false;
        _awaitingAnswer = false;
        refreshStatus();
        _dirty = true;
    }

    char localRx[768];
    size_t localLen = 0;
    bool hadRx = false;
    portENTER_CRITICAL(&g_rxMux);
    if (_evtRx) {
        _evtRx = false;
        localLen = _rxPendingLen;
        if (localLen >= sizeof(localRx)) localLen = sizeof(localRx) - 1;
        memcpy(localRx, _rxPending, localLen);
        localRx[localLen] = '\0';
        _rxPendingLen = 0;
        _rxPending[0] = '\0';
        hadRx = true;
    }
    portEXIT_CRITICAL(&g_rxMux);

    if (hadRx && localLen > 0) {
        size_t room = RX_ACC_CAP - 1 - _rxAccLen;
        size_t n = (localLen < room) ? localLen : room;
        if (n > 0) {
            memcpy(_rxAcc + _rxAccLen, localRx, n);
            _rxAccLen += n;
            _rxAcc[_rxAccLen] = '\0';
        }
        size_t start = 0;
        for (size_t i = 0; i < _rxAccLen; ++i) {
            if (_rxAcc[i] != '\n') continue;
            _rxAcc[i] = '\0';
            size_t L = i - start;
            if (L > 0 && _rxAcc[start + L - 1] == '\r') _rxAcc[start + L - 1] = '\0';
            handlePhoneLine(_rxAcc + start);
            start = i + 1;
        }
        if (start > 0) {
            size_t left = _rxAccLen - start;
            memmove(_rxAcc, _rxAcc + start, left);
            _rxAccLen = left;
            _rxAcc[_rxAccLen] = '\0';
        }
    }

    if (_awaitingAnswer && (millis() - _askStartedMs) > 90000) {
        _awaitingAnswer = false;
        snprintf(_answer, sizeof(_answer),
                 "Timeout. Chrome 192.168.4.1 + mobile data ON, then SEND again.");
        _answerLen = strlen(_answer);
        strncpy(_source, "TIMEOUT", sizeof(_source) - 1);
        refreshStatus();
        _dirty = true;
    }
}

bool AiApp::update() {
    pumpSoftAp();
    pollIncoming();

    if (_displayAsleep && _bleReady) {
        if (g_server) _bleConnected = (g_server->getConnectedCount() > 0);
        if (!_bleConnected) {
            stopBle();
            _displayAsleep = true;
        } else if (_sleepPeerSinceMs != 0 &&
                   static_cast<int32_t>(millis() - _sleepPeerSinceMs) >=
                       static_cast<int32_t>(kSleepPeerTimeoutMs)) {
            stopBle();
            _displayAsleep = true;
        }
    }

    bool d = _dirty || _awaitingAnswer;
    _dirty = false;
    return d;
}

bool AiApp::handleTouch(const TouchEvent &ev) {
    if (_view == View::KEYBOARD) return handleKeyboardTouch(ev);
    return handleMainTouch(ev);
}

bool AiApp::handleMainTouch(const TouchEvent &ev) {
    if (ev.type == GestureType::SWIPE_RIGHT) {
        cancelAsk();
        return true;
    }
    if (ev.type == GestureType::SWIPE_UP) {
        _scrollY += 3;
        _dirty = true;
        return false;
    }
    if (ev.type == GestureType::SWIPE_DOWN) {
        _scrollY -= 3;
        if (_scrollY < 0) _scrollY = 0;
        _dirty = true;
        return false;
    }
    if (ev.type == GestureType::DRAG) {
        if (_dragLastY < 0) _dragLastY = ev.startY;
        int dy = ev.y - _dragLastY;
        if (abs(dy) >= 8) {
            _scrollY -= dy / 10;
            if (_scrollY < 0) _scrollY = 0;
            _dragLastY = ev.y;
            _dirty = true;
        }
        return false;
    }
    if (ev.type == GestureType::RELEASE) {
        _dragLastY = -1;
        return false;
    }
    if (ev.type != GestureType::TAP) return false;

    if (hitRect(ev.x, ev.y, 10, 10, 90, 52)) {
        cancelAsk();
        return true;
    }

    // Header transport chip: SoftAP ↔ BLE fallback
    if (hitRect(ev.x, ev.y, 300, 10, 100, 52)) {
        userToggleBle();
        return false;
    }

    if (hitRect(ev.x, ev.y, 14, 70, 382, 70)) {
        if (_awaitingAnswer) return false;
        memcpy(_draft, _query, sizeof(_draft));
        _draftLen = _queryLen;
        if (_draftLen >= sizeof(_draft)) _draftLen = sizeof(_draft) - 1;
        _kbPage = KbPage::RU;
        _view = View::KEYBOARD;
        _dirty = true;
        return false;
    }

    if (hitRect(ev.x, ev.y, 14, 150, 186, 52)) {
        if (_awaitingAnswer) {
            snprintf(_status, sizeof(_status), "BUSY — WAIT");
            _dirty = true;
            return false;
        }
        startAsk(_query);
        return false;
    }

    if (hitRect(ev.x, ev.y, 210, 150, 186, 52)) {
        if (_awaitingAnswer) {
            cancelAsk();
            snprintf(_status, sizeof(_status), "CANCEL");
        } else {
            _answer[0] = '\0';
            _answerLen = 0;
            _source[0] = '\0';
            _scrollY = 0;
            refreshStatus();
            snprintf(_status, sizeof(_status), "CLEARED");
        }
        _dirty = true;
        return false;
    }

    if (hitRect(ev.x, ev.y, 14, 448, 120, 44)) {
        _scrollY -= 4;
        if (_scrollY < 0) _scrollY = 0;
        _dirty = true;
        return false;
    }
    if (hitRect(ev.x, ev.y, 276, 448, 120, 44)) {
        _scrollY += 4;
        _dirty = true;
        return false;
    }
    return false;
}

bool AiApp::handleKeyboardTouch(const TouchEvent &ev) {
    if (ev.type == GestureType::SWIPE_RIGHT) {
        _view = View::MAIN;
        _dirty = true;
        return false;
    }
    if (ev.type != GestureType::TAP) return false;

    if (hitRect(ev.x, ev.y, 8, 8, 100, 48)) {
        _view = View::MAIN;
        _dirty = true;
        return false;
    }
    if (hitRect(ev.x, ev.y, 302, 8, 100, 48)) {
        memcpy(_query, _draft, sizeof(_query));
        _queryLen = _draftLen;
        _query[sizeof(_query) - 1] = '\0';
        _view = View::MAIN;
        _dirty = true;
        if (_queryLen > 0) startAsk(_query);
        return false;
    }

    const char *(*grid)[11] = kKbRu;
    if (_kbPage == KbPage::LOWER) grid = kKbLower;
    else if (_kbPage == KbPage::UPPER) grid = kKbUpper;
    else if (_kbPage == KbPage::SYM) grid = kKbSym;

    for (int r = 0; r < 3; ++r) {
        int ky = kKbOriginY + r * kKbPitchY;
        for (int col = 0; col < kKbCols; ++col) {
            int kx = kKbOriginX + col * kKbPitchX;
            if (hitRect(ev.x, ev.y, kx, ky, kKbKeyW, kKbKeyH)) {
                utf8Append(_draft, _draftLen, sizeof(_draft), grid[r][col]);
                _dirty = true;
                return false;
            }
        }
    }
    if (hitRect(ev.x, ev.y, 4, 398, 110, 72)) {
        _kbPage = static_cast<KbPage>((static_cast<uint8_t>(_kbPage) + 1) % 4);
        _dirty = true;
        return false;
    }
    if (hitRect(ev.x, ev.y, 120, 398, 170, 72)) {
        utf8Append(_draft, _draftLen, sizeof(_draft), " ");
        _dirty = true;
        return false;
    }
    if (hitRect(ev.x, ev.y, 296, 398, 110, 72)) {
        utf8Del(_draft, _draftLen);
        _dirty = true;
        return false;
    }
    return false;
}

void AiApp::render(Canvas &c, const ColorTheme &theme) {
    if (_view == View::KEYBOARD) {
        renderKeyboard(c, theme);
        return;
    }
    renderMain(c, theme);
}

void AiApp::renderMain(Canvas &c, const ColorTheme &theme) {
    const uint16_t pri  = Canvas::rgb(theme.primary);
    const uint16_t mid  = Canvas::rgbScaled(theme.primary, 165);
    const uint16_t dim  = Canvas::rgbScaled(theme.primary, 80);
    const uint16_t dark = Canvas::rgbScaled(theme.primary, 24);

    c.fillChamferRect(14, 14, 76, 44, 6, dark);
    c.drawChamferRect(14, 14, 76, 44, 6, 1, dim);
    c.drawTextCentered(52, 29, "ESC", 2, pri, 1);

    c.drawTextCentered(198, 29, "AI WIFI", 2, pri, 1);

    c.fillChamferRect(300, 14, 96, 44, 6, dark);
    c.drawChamferRect(300, 14, 96, 44, 6, 1, _portalActive ? pri : dim);
    c.drawTextCentered(348, 29, _portalActive ? "AP" : (_bleReady ? "BT" : "OFF"), 2, pri, 1);

    c.fillChamferRect(14, 70, 382, 70, 8, dark);
    c.drawChamferRect(14, 70, 382, 70, 8, 1, pri);
    if (_query[0]) {
        char qline[48];
        truncUtf8(qline, sizeof(qline), _query, 22);
        c.drawText(28, 86, qline, 2, pri, 1);
        c.drawText(28, 112, "TAP TO EDIT", 1, dim, 1);
    } else {
        c.drawText(28, 96, "TAP OR CHROME ASK", 2, dim, 1);
    }

    c.fillChamferRect(14, 150, 186, 52, 7, _awaitingAnswer ? dark : pri);
    c.drawTextCentered(107, 168, _awaitingAnswer ? "..." : "SEND", 2,
                       _awaitingAnswer ? mid : 0x0000, 1);

    c.fillChamferRect(210, 150, 186, 52, 7, dark);
    c.drawChamferRect(210, 150, 186, 52, 7, 1, dim);
    c.drawTextCentered(303, 168, _awaitingAnswer ? "STOP" : "CLR", 2, mid, 1);

    const int statusY = 214;
    const int sourceY = 238;
    const int answerY = 258;
    const int answerH = 180;

    char st[44];
    truncUtf8(st, sizeof(st), _status, 28);
    c.drawText(18, statusY, st, 2, mid, 1);
    if (_source[0]) {
        char src[28];
        snprintf(src, sizeof(src), "SRC %s", _source);
        c.drawText(18, sourceY, src, 1, dim, 1);
    } else if (_portalActive) {
        c.drawText(18, sourceY, "OPEN http://192.168.4.1", 1, dim, 1);
    } else {
        c.drawText(18, sourceY, "SOFTAP OFF", 1, dim, 1);
    }

    c.fillChamferRect(14, answerY, 382, answerH, 8, dark);
    c.drawChamferRect(14, answerY, 382, answerH, 8, 1, dim);

    static constexpr int kAnsMaxCp = 29;
    static constexpr int kAnsMaxLines = 64;
    static char lines[kAnsMaxLines][96];
    int lineCount = 0;
    if (_answer[0]) {
        size_t i = 0;
        size_t alen = strlen(_answer);
        while (i < alen && lineCount < kAnsMaxLines) {
            size_t bi = 0;
            int cps = 0;
            while (i < alen && cps < kAnsMaxCp && bi + 4 < sizeof(lines[0])) {
                size_t cl = utf8CharLen(static_cast<uint8_t>(_answer[i]));
                if (i + cl > alen) break;
                if (bi + cl >= sizeof(lines[0])) break;
                memcpy(lines[lineCount] + bi, _answer + i, cl);
                bi += cl;
                i += cl;
                ++cps;
            }
            lines[lineCount][bi] = '\0';
            ++lineCount;
        }
    }
    _answerLines = lineCount;
    const int vis = 7;
    int maxScroll = (lineCount > vis) ? (lineCount - vis) : 0;
    if (_scrollY > maxScroll) _scrollY = maxScroll;
    if (_scrollY < 0) _scrollY = 0;
    if (lineCount == 0) {
        c.drawTextCentered(205, answerY + answerH / 2 - 8,
                           _awaitingAnswer ? "WAITING CHROME..." : "ANSWER APPEARS HERE",
                           2, dim, 1);
    } else {
        for (int row = 0; row < vis; ++row) {
            int li = _scrollY + row;
            if (li >= lineCount) break;
            c.drawText(22, answerY + 14 + row * 22, lines[li], 2, pri, 1);
        }
    }

    c.fillChamferRect(14, 448, 120, 44, 6, dark);
    c.drawChamferRect(14, 448, 120, 44, 6, 1, dim);
    c.drawTextCentered(74, 463, "UP", 2, pri, 1);

    char pg[20];
    snprintf(pg, sizeof(pg), "%d/%d",
             maxScroll > 0 ? (_scrollY + 1) : 1,
             maxScroll > 0 ? (maxScroll + 1) : 1);
    c.drawTextCentered(205, 463, pg, 2, mid, 1);

    c.fillChamferRect(276, 448, 120, 44, 6, dark);
    c.drawChamferRect(276, 448, 120, 44, 6, 1, pri);
    c.drawTextCentered(336, 463, "DOWN", 2, pri, 1);
}

void AiApp::renderKeyboard(Canvas &c, const ColorTheme &theme) {
    const uint16_t pri  = Canvas::rgb(theme.primary);
    const uint16_t mid  = Canvas::rgbScaled(theme.primary, 160);
    const uint16_t dim  = Canvas::rgbScaled(theme.primary, 78);
    const uint16_t dark = Canvas::rgbScaled(theme.primary, 26);

    c.fillChamferRect(8, 8, 100, 48, 6, dark);
    c.drawChamferRect(8, 8, 100, 48, 6, 1, dim);
    c.drawTextCentered(58, 24, "НАЗАД", 2, pri, 1);
    c.drawTextCentered(205, 24, "ВОПРОС", 2, pri, 1);
    c.fillChamferRect(302, 8, 100, 48, 6, pri);
    c.drawTextCentered(352, 24, "ОТПР", 2, 0x0000, 1);

    c.fillChamferRect(8, 64, 394, 130, 8, dark);
    c.drawChamferRect(8, 64, 394, 130, 8, 1, pri);

    char lines[4][80] = {};
    int curL = 0, col = 0;
    size_t bi = 0;
    for (size_t i = 0; i < _draftLen;) {
        size_t cl = utf8CharLen(static_cast<uint8_t>(_draft[i]));
        if (i + cl > _draftLen) break;
        if (col >= 26 || bi + cl >= sizeof(lines[0]) - 2) {
            lines[curL][bi] = '\0';
            if (curL < 3) { ++curL; col = 0; bi = 0; }
            else {
                memcpy(lines[0], lines[1], sizeof(lines[0]));
                memcpy(lines[1], lines[2], sizeof(lines[0]));
                memcpy(lines[2], lines[3], sizeof(lines[0]));
                lines[3][0] = '\0';
                col = 0; bi = 0;
            }
        }
        memcpy(lines[curL] + bi, _draft + i, cl);
        bi += cl;
        i += cl;
        ++col;
    }
    if (bi + 1 < sizeof(lines[0])) lines[curL][bi++] = '_';
    lines[curL][bi] = '\0';
    for (int l = 0; l <= curL && l < 4; ++l) {
        c.drawText(20, 78 + l * 28, lines[l], 2, pri, 1);
    }

    const char *(*grid)[11] = kKbRu;
    const char *modeLabel = "АБВ";
    if (_kbPage == KbPage::LOWER) { grid = kKbLower; modeLabel = "abc"; }
    else if (_kbPage == KbPage::UPPER) { grid = kKbUpper; modeLabel = "ABC"; }
    else if (_kbPage == KbPage::SYM) { grid = kKbSym; modeLabel = "123"; }

    for (int r = 0; r < 3; ++r) {
        int ky = kKbOriginY + r * kKbPitchY;
        for (int colIdx = 0; colIdx < kKbCols; ++colIdx) {
            int kx = kKbOriginX + colIdx * kKbPitchX;
            c.fillChamferRect(kx, ky, kKbKeyW, kKbKeyH, 4, dark);
            c.drawChamferRect(kx, ky, kKbKeyW, kKbKeyH, 4, 1, dim);
            c.drawTextCentered(kx + kKbKeyW / 2, ky + (kKbKeyH - 14) / 2,
                               grid[r][colIdx], 2, pri, 1);
        }
    }

    c.fillChamferRect(4, 398, 110, 72, 6, dark);
    c.drawChamferRect(4, 398, 110, 72, 6, 1, pri);
    c.drawTextCentered(59, 424, modeLabel, 2, pri, 1);
    c.fillChamferRect(120, 398, 170, 72, 6, dark);
    c.drawChamferRect(120, 398, 170, 72, 6, 1, dim);
    c.drawTextCentered(205, 424, "ПРОБЕЛ", 2, mid, 1);
    c.fillChamferRect(296, 398, 110, 72, 6, dark);
    c.drawChamferRect(296, 398, 110, 72, 6, 1, pri);
    c.drawTextCentered(351, 424, "УДАЛ", 2, pri, 1);
}

void AiApp::runSelfTest() {
    Serial.println("=== AI SOFTAP SELF-TEST ===");
    Serial.printf("[TEST] SoftAP active=%d BLE=%d\n", _portalActive ? 1 : 0, _bleReady ? 1 : 0);
    Serial.printf("[TEST] SSID=%s\n", AP_SSID);
    Serial.printf("[TEST] heap=%u\n", static_cast<unsigned>(ESP.getFreeHeap()));
    Serial.println("=== AI SOFTAP SELF-TEST DONE ===");
}
