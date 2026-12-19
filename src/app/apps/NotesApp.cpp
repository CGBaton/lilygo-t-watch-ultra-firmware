#include "NotesApp.h"
#include "../../hw/BoardConfig.h"
#include "../../hw/SdManager.h"

#include <Arduino.h>
#include <LittleFS.h>
#include <SD.h>
#include <SPI.h>
#include <WiFi.h>
#include <esp_heap_caps.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <algorithm>
#include <JPEGDEC.h>
#include <PNGdec.h>
#include <esp_task_wdt.h>

namespace {

static constexpr const char *kNotesDir = "/cgb_notes";
static constexpr const char *kUploadTmp = "/cgb_notes/_upload.bin";
static constexpr const char *kApSsid   = "CGB-WATCH";
static constexpr int kRowsPerPage      = 5;
static constexpr size_t kMaxTextRead   = 16384;
// SoftAP + SD + decode budget: client downscales to ~410px JPEG; keep server cap tight
static constexpr uint32_t kMaxUploadBytes = 512u * 1024u;
static constexpr int kMaxImgW = 410;
static constexpr int kMaxImgH = 1200;
static constexpr float kMinZoom = 1.0f;
static constexpr float kMaxZoom = 4.0f;

static void notesFeedWatchdog() {
    yield();
    delay(0);
#if defined(ESP_PLATFORM)
    esp_task_wdt_reset();
#endif
}

static bool hitRect(int px, int py, int x, int y, int w, int h) {
    return px >= x && px < (x + w) && py >= y && py < (y + h);
}

static size_t utf8CharLen(uint8_t lead) {
    if (lead < 0x80) return 1;
    if ((lead & 0xE0) == 0xC0) return 2;
    if ((lead & 0xF0) == 0xE0) return 3;
    if ((lead & 0xF8) == 0xF0) return 4;
    return 1;
}

static void jsonEscapeAppend(String &out, const char *s) {
    if (!s) return;
    for (const char *p = s; *p; ++p) {
        unsigned char c = static_cast<unsigned char>(*p);
        if (c == '"')       out += "\\\"";
        else if (c == '\\') out += "\\\\";
        else if (c == '\n') out += "\\n";
        else if (c == '\r') continue;
        else if (c == '\t') out += " ";
        else if (c < 0x20)  continue;
        else                out += static_cast<char>(c);
    }
}

// Keyboard layouts (3 rows x 11 keys = 33 keys, covers full 33-letter Russian alphabet!)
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

// SoftAP portal HTML v3 (PROGMEM). Captive WebViews (Xiaomi/MIUI etc.) often
// block <input type=file> entirely — show Chrome/intent escape + native visible
// Gallery/Camera inputs (no opacity:0 overlays, no clip-path/transform ancestors).
static const char kPortalHtml[] PROGMEM = R"rawliteral(<!DOCTYPE html>
<html lang="ru">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<meta http-equiv="Cache-Control" content="no-store, no-cache, must-revalidate">
<meta http-equiv="Pragma" content="no-cache">
<title>CGB NOTES v4</title>
<style>
*{box-sizing:border-box;margin:0;padding:0}
body{background:#000;color:#fff;font-family:ui-monospace,SFMono-Regular,Menlo,Consolas,monospace;padding:18px 14px 40px;max-width:520px;margin:0 auto;letter-spacing:.03em}
.hdr{display:flex;flex-direction:column;align-items:center;padding:8px 0 18px;border-bottom:1px solid #333;margin-bottom:14px}
.logo{width:210px;height:auto;display:block;margin-bottom:10px}
.sub{font-size:11px;color:#999;letter-spacing:.18em;text-transform:uppercase}
.banner{display:none;border:2px solid #fff;background:#111;padding:14px;margin:0 0 16px;font-size:13px;line-height:1.5}
.banner.on{display:block}
.banner b{display:block;margin-bottom:8px;letter-spacing:.12em;text-transform:uppercase}
.banner a,.banner button.link{display:block;width:100%;margin:8px 0 0;padding:14px;background:#fff;color:#000;border:0;font:inherit;font-weight:700;letter-spacing:.1em;text-transform:uppercase;text-align:center;text-decoration:none;cursor:pointer}
.hint{font-size:11px;color:#aaa;line-height:1.5;margin:0 0 14px;border:1px solid #444;padding:10px 12px}
.hint a{color:#fff}
.stat{display:flex;justify-content:space-between;align-items:center;border:1px solid #444;padding:10px 12px;margin-bottom:16px;font-size:12px}
.card{border:1px solid #fff;padding:14px;margin-bottom:16px;background:#000}
h2{font-size:13px;letter-spacing:.14em;margin-bottom:12px;text-transform:uppercase;border-bottom:1px solid #2a2a2a;padding-bottom:7px}
label{display:block;font-size:11px;color:#aaa;margin:10px 0 6px;text-transform:uppercase;letter-spacing:.1em}
input[type=text],textarea{width:100%;background:#000;color:#fff;border:1px solid #666;padding:10px;font-family:inherit;font-size:16px;outline:none}
input[type=text]:focus,textarea:focus{border-color:#fff}
textarea{min-height:110px;resize:vertical}
input[type=file]{display:block;width:100%;margin:0 0 10px;padding:12px 10px;background:#111;color:#fff;border:1px solid #fff;font-family:inherit;font-size:16px;line-height:1.4;-webkit-appearance:none;appearance:none}
.btn{display:block;width:100%;margin-top:12px;background:#fff;color:#000;border:1px solid #fff;padding:14px;font-family:inherit;font-size:13px;font-weight:700;letter-spacing:.14em;text-transform:uppercase;cursor:pointer;text-align:center;-webkit-appearance:none;appearance:none}
.btn:active{background:#ccc}
.btn:disabled{opacity:.45;cursor:default}
.btn-del{width:auto;margin:0;padding:6px 10px;font-size:11px;background:#000;color:#fff;border:1px solid #fff}
.btn-del:active{background:#fff;color:#000}
.msg{margin-top:8px;font-size:12px;color:#ccc;min-height:16px}
.row{display:flex;align-items:center;justify-content:space-between;gap:10px;border:1px solid #333;padding:10px;margin-bottom:8px}
.meta{min-width:0;flex:1}
.tag{display:inline-block;border:1px solid #fff;padding:1px 5px;font-size:10px;margin-right:6px;vertical-align:middle}
.ttl{font-size:13px;word-break:break-word;vertical-align:middle}
.sz{font-size:11px;color:#888;margin-top:3px}
.prev{width:100%;max-height:220px;object-fit:contain;border:1px solid #333;margin-top:8px;display:none;background:#000}
.fname{font-size:12px;color:#aaa;margin-top:4px;min-height:16px;word-break:break-all}
.ver{font-size:10px;color:#555;text-align:center;margin-top:8px}
</style>
</head>
<body>
<div class="hdr">
  <svg class="logo" viewBox="0 0 385.2 100" xmlns="http://www.w3.org/2000/svg" aria-label="CGB">
    <polygon fill="#FFFFFF" points="0,27.5 26,0 137.7,0 121.3,20.5 28,20.5 15,36.5 15,65.5 29,80.5 124.6,80.5 118,100 23,100 0,75.5"/>
    <polygon fill="#FFFFFF" points="121.3,27.5 145.9,0 257.4,0 241,20.5 150.8,20.5 137.7,36 137.7,66.5 150.8,80.5 237.7,80.5 244.3,72 244.3,60.5 177,60.5 185.2,41.5 247.5,41.5 262.3,57 262.3,77 242.6,100 144.3,100 121.3,75.5"/>
    <path fill="#FFFFFF" fill-rule="evenodd" d="M249.2,20.5 L265.6,0 L360.7,0 L380.3,22.5 L380.3,37.5 L375.4,44 L375.4,50.5 L385.2,59 L385.2,77 L367.2,100 L265.6,100 L264.8,55.5 L275.4,41.5 L357.4,41.5 L363.9,34.5 L363.9,26.5 L357.4,20.5 Z M282,60.5 L364,60.5 L368.8,70.5 L364,80.5 L282,80.5 Z"/>
  </svg>
  <div class="sub">CHEAT SHEETS PORTAL</div>
</div>

<div id="capBanner" class="banner">
  <b>PHOTO PICKER BLOCKED HERE</b>
  Xiaomi / Android captive login pages cannot open Gallery. Open this page in Chrome, then pick a photo.
  <a id="aChrome" href="intent://192.168.4.1/?v=4#Intent;scheme=http;package=com.android.chrome;end">OPEN IN CHROME</a>
  <a id="aBrowser" href="http://192.168.4.1/?v=4">OPEN http://192.168.4.1/?v=4</a>
  <button type="button" class="link" id="btnOpenWin">TRY WINDOW.OPEN</button>
</div>

<div class="hint" id="hintBox">
  For photos: use <b>Chrome</b>. URL: <a href="http://192.168.4.1/?v=4">http://192.168.4.1/?v=4</a>
  · Phone resizes to JPEG ≤410px before upload (HEIC must open in Chrome; else save as JPG).
  · Max after resize ~400KB · watch stores ≤410×1200.
</div>

<div class="stat">
  <span id="stStore">STORAGE: ...</span>
  <span id="stFree">-- MB FREE</span>
</div>

<div class="card">
  <h2>+ ADD TEXT CHEAT SHEET</h2>
  <label for="tTitle">TITLE (RU / EN)</label>
  <input id="tTitle" type="text" maxlength="56" placeholder="Формулы физика / Notes" autocomplete="off">
  <label for="tBody">TEXT</label>
  <textarea id="tBody" placeholder="Введите текст шпаргалки..."></textarea>
  <button type="button" class="btn" id="btnText" onclick="saveText()">SAVE TEXT</button>
  <div class="msg" id="mText"></div>
</div>

<div class="card">
  <h2>+ ADD PHOTO NOTE</h2>
  <label for="iTitle">TITLE (RU / EN)</label>
  <input id="iTitle" type="text" maxlength="56" placeholder="Таблица / Фото" autocomplete="off">

  <label for="iGallery">GALLERY (NO CAMERA FORCE)</label>
  <input id="iGallery" type="file" accept="image/*" name="gallery">

  <label for="iCamera">CAMERA (OPTIONAL)</label>
  <input id="iCamera" type="file" accept="image/*" capture="environment" name="camera">

  <div class="fname" id="iName">NO FILE SELECTED</div>
  <img id="iPrev" class="prev" alt="">
  <button type="button" class="btn" id="btnImg" onclick="uploadImg()">UPLOAD PHOTO</button>
  <div class="msg" id="mImg"></div>
  <div class="ver">PORTAL HTML v4 · CLIENT JPEG RESIZE</div>
</div>

<div class="card">
  <h2>SAVED NOTES (<span id="nCnt">0</span>)</h2>
  <div id="list">LOADING...</div>
</div>

<script>
const PORTAL_URL='http://192.168.4.1/?v=4';
const CHROME_INTENT='intent://192.168.4.1/?v=4#Intent;scheme=http;package=com.android.chrome;end';
const MAX_UPLOAD=450*1024;
const $=id=>document.getElementById(id);
function esc(s){return (s||'').replace(/[&<>"]/g,c=>({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;'}[c]));}

let activeFile=null;
let pickArmedAt=0;
let pickSawChange=false;

function likelyCaptive(){
  const ua=navigator.userAgent||'';
  // MIUI / Huawei / generic captive login WebViews often lack normal chrome
  if(/CaptiveNetworkSupport|ConnectivityCheck|PortalPage|Xiaomi|MiuiBrowser|HeyTapBrowser/i.test(ua)) return true;
  if(!window.chrome && /Android/i.test(ua) && !/Chrome\/\d+/i.test(ua)) return true;
  // Android WebView marker without Chrome brand
  if(/; wv\)/i.test(ua)) return true;
  return false;
}

function showCaptiveBanner(reason){
  const b=$('capBanner');
  b.className='banner on';
  if(reason) $('mImg').textContent=reason;
}

function openInChrome(){
  // 1) Chrome intent (Android)
  try{ location.href=CHROME_INTENT; }catch(e){}
  // 2) googlechrome scheme
  setTimeout(function(){
    try{ location.href='googlechrome://navigate?url='+encodeURIComponent(PORTAL_URL); }catch(e){}
  },250);
  // 3) plain URL / window
  setTimeout(function(){
    try{ window.open(PORTAL_URL,'_blank'); }catch(e){}
    try{ location.href=PORTAL_URL; }catch(e){}
  },600);
}

$('aChrome').href=CHROME_INTENT;
$('aBrowser').href=PORTAL_URL;
$('btnOpenWin').onclick=function(){
  try{ window.open(PORTAL_URL,'_blank'); }catch(e){}
  openInChrome();
};

if(likelyCaptive()){
  showCaptiveBanner('OPEN IN CHROME — CAPTIVE PAGE CANNOT PICK PHOTOS');
}

async function loadList(){
  try{
    const r=await fetch('/api/list?v=4');
    const d=await r.json();
    $('stStore').textContent='STORAGE: '+(d.storage==='SD'?'SD CARD':'INTERNAL FLASH');
    $('stFree').textContent=d.freeMB.toFixed(1)+' / '+d.totalMB.toFixed(1)+' MB FREE';
    $('nCnt').textContent=d.notes.length;
    if(!d.notes.length){$('list').innerHTML='<div style="color:#777;font-size:12px">EMPTY</div>';return;}
    $('list').innerHTML=d.notes.map(n=>
      '<div class="row"><div class="meta"><span class="tag">'+(n.type==='IMG'?'PIC':esc(n.type))+'</span><span class="ttl">'+esc(n.title)+'</span>'+
      '<div class="sz">'+(n.size/1024).toFixed(1)+' KB'+(n.type==='IMG'?' • PHOTO '+n.w+'x'+n.h:'')+'</div></div>'+
      '<button type="button" class="btn btn-del" onclick="delNote(\''+esc(n.id)+'\')">DELETE</button></div>'
    ).join('');
  }catch(e){$('list').textContent='ERROR LOADING LIST';}
}

async function saveText(){
  const title=$('tTitle').value.trim();
  const body=$('tBody').value;
  if(!title && !body.trim()){$('mText').textContent='ENTER TITLE OR TEXT';return;}
  $('btnText').disabled=true;$('mText').textContent='SAVING...';
  try{
    const fd=new URLSearchParams();
    fd.append('title',title||'UNTITLED');
    fd.append('body',body);
    const r=await fetch('/api/add_text',{method:'POST',headers:{'Content-Type':'application/x-www-form-urlencoded'},body:fd.toString()});
    if(!r.ok)throw new Error(await r.text());
    $('tTitle').value='';$('tBody').value='';
    $('mText').textContent='SAVED TO WATCH';
    await loadList();
  }catch(e){$('mText').textContent='ERR: '+e.message;}
  $('btnText').disabled=false;
}

function onFilePicked(ev){
  pickSawChange=true;
  const inp=ev&&ev.target?ev.target:null;
  const f=inp&&inp.files&&inp.files[0];
  if(!f){
    activeFile=null;
    $('iName').textContent='NO FILE SELECTED';
    $('iPrev').style.display='none';
    $('iPrev').removeAttribute('src');
    return;
  }
  activeFile=f;
  // Keep both inputs in sync visually: clear the other
  if(inp&&inp.id==='iGallery'){ try{$('iCamera').value='';}catch(e){} }
  if(inp&&inp.id==='iCamera'){ try{$('iGallery').value='';}catch(e){} }
  $('iName').textContent=f.name+' ('+Math.round(f.size/1024)+' KB)';
  if(!$('iTitle').value.trim()){$('iTitle').value=(f.name||'photo').replace(/\.[^.]+$/,'').slice(0,48);}
  try{
    const u=URL.createObjectURL(f);
    $('iPrev').onload=function(){try{URL.revokeObjectURL(u);}catch(e){}};
    $('iPrev').src=u;$('iPrev').style.display='block';
  }catch(e){$('iPrev').style.display='none';}
  $('mImg').textContent='READY TO UPLOAD';
}

function armPickWatchdog(){
  pickArmedAt=Date.now();
  pickSawChange=false;
  setTimeout(function(){
    if(pickSawChange) return;
    if(Date.now()-pickArmedAt<1400) return;
    if(activeFile) return;
    showCaptiveBanner('NO FILE PICKER OPENED — USE CHROME');
    $('mImg').textContent='CAPTIVE BLOCK: OPEN IN CHROME, THEN PICK PHOTO';
  },1500);
}

['iGallery','iCamera'].forEach(function(id){
  const el=$(id);
  el.addEventListener('change',onFilePicked);
  el.addEventListener('input',onFilePicked);
  el.addEventListener('click',armPickWatchdog);
  el.addEventListener('focus',armPickWatchdog);
});

function loadImageEl(file){
  return new Promise(function(resolve,reject){
    const url=URL.createObjectURL(file);
    const im=new Image();
    im.onload=function(){URL.revokeObjectURL(url);resolve(im);};
    im.onerror=function(){URL.revokeObjectURL(url);reject(new Error('CANNOT DECODE IMAGE (HEIC/WEBP?) — EXPORT JPG'));};
    im.src=url;
  });
}

async function fileToWatchJpeg(file){
  // Prefer createImageBitmap (Chrome); fall back to <img>
  let bmp=null;
  if(window.createImageBitmap){
    try{ bmp=await createImageBitmap(file); }catch(e){ bmp=null; }
  }
  let srcW=0,srcH=0,draw=null;
  if(bmp){
    srcW=bmp.width; srcH=bmp.height;
    draw=function(ctx,w,h){ ctx.drawImage(bmp,0,0,w,h); bmp.close&&bmp.close(); };
  }else{
    const im=await loadImageEl(file);
    srcW=im.naturalWidth||im.width; srcH=im.naturalHeight||im.height;
    draw=function(ctx,w,h){ ctx.drawImage(im,0,0,w,h); };
  }
  if(!srcW||!srcH) throw new Error('BAD IMAGE SIZE');
  let w=srcW,h=srcH;
  if(w>410){ h=Math.max(1,Math.round(h*410/w)); w=410; }
  if(h>1200){ w=Math.max(1,Math.round(w*1200/h)); h=1200; }
  const cv=document.createElement('canvas');
  cv.width=w; cv.height=h;
  const ctx=cv.getContext('2d',{alpha:false});
  ctx.fillStyle='#000'; ctx.fillRect(0,0,w,h);
  ctx.imageSmoothingEnabled=true;
  try{ ctx.imageSmoothingQuality='medium'; }catch(e){}
  draw(ctx,w,h);
  let q=0.72;
  let blob=await new Promise(function(res){ cv.toBlob(res,'image/jpeg',q); });
  if(!blob) throw new Error('JPEG ENCODE FAILED');
  while(blob.size>MAX_UPLOAD && q>0.35){
    q-=0.12;
    blob=await new Promise(function(res){ cv.toBlob(res,'image/jpeg',q); });
    if(!blob) throw new Error('JPEG ENCODE FAILED');
  }
  if(blob.size>MAX_UPLOAD) throw new Error('STILL TOO LARGE AFTER RESIZE');
  return {blob:blob,w:w,h:h,bytes:blob.size};
}

function parseErr(t){
  try{
    const j=JSON.parse(t);
    if(j&&j.error) return j.error;
  }catch(e){}
  return t||'UPLOAD FAILED';
}

async function uploadImg(){
  const f=activeFile||(($('iGallery').files&&$('iGallery').files[0])||($('iCamera').files&&$('iCamera').files[0]));
  if(!f){
    $('mImg').textContent='SELECT GALLERY OR CAMERA FIRST';
    if(likelyCaptive()) showCaptiveBanner('OPEN IN CHROME TO PICK A PHOTO');
    return;
  }
  const title=($('iTitle').value.trim()||(f.name||'photo').replace(/\.[^.]+$/,'')||'PHOTO').slice(0,56);
  $('btnImg').disabled=true;
  $('mImg').textContent='RESIZING TO JPEG...';
  try{
    const packed=await fileToWatchJpeg(f);
    $('mImg').textContent='UPLOADING '+packed.w+'x'+packed.h+' ('+Math.round(packed.bytes/1024)+'KB)...';
    const form=new FormData();
    form.append('title',title);
    form.append('file',packed.blob,'photo.jpg');
    const r=await fetch('/api/add_image',{method:'POST',body:form});
    const t=await r.text();
    if(!r.ok)throw new Error(parseErr(t));
    let okMsg='PHOTO SAVED TO WATCH';
    try{ const j=JSON.parse(t); if(j&&j.w) okMsg='SAVED '+j.w+'x'+j.h; }catch(e){}
    $('iTitle').value='';
    try{$('iGallery').value='';}catch(e){}
    try{$('iCamera').value='';}catch(e){}
    activeFile=null;
    $('iName').textContent='NO FILE SELECTED';
    $('iPrev').style.display='none';$('iPrev').removeAttribute('src');
    $('mImg').textContent=okMsg;
    await loadList();
  }catch(e){$('mImg').textContent='ERR: '+(e&&e.message?e.message:e);}
  $('btnImg').disabled=false;
}

async function delNote(id){
  try{
    await fetch('/api/delete?id='+encodeURIComponent(id),{method:'POST'});
    await loadList();
  }catch(e){}
}

loadList();
</script>
</body>
</html>)rawliteral";

struct JpegDecodeTarget {
    uint16_t *buf = nullptr;
    uint16_t width = 0;
    uint16_t height = 0;
};

static int jpegDrawRgb565(JPEGDRAW *pDraw) {
    // IMPORTANT: always return 1. Returning 0 aborts DecodeJPEG early but still
    // reports success — that left only one MCU strip ("fragment") on the watch.
    // JPEGDEC pads MCU blocks; use iWidthUsed for visible pixels and iWidth as stride.
    if (!pDraw || !pDraw->pUser) return 1;
    auto *tgt = static_cast<JpegDecodeTarget *>(pDraw->pUser);
    if (!tgt->buf || !pDraw->pPixels) return 1;

    int x = pDraw->x;
    int y = pDraw->y;
    if (x >= tgt->width || y >= tgt->height) return 1;

    const int srcStride = (pDraw->iWidth > 0) ? pDraw->iWidth : 1;
    int copyW = (pDraw->iWidthUsed > 0) ? pDraw->iWidthUsed : pDraw->iWidth;
    int copyH = pDraw->iHeight;
    if (copyW <= 0 || copyH <= 0) return 1;

    if (x < 0) {
        copyW += x;
        x = 0;
    }
    if (y < 0) {
        copyH += y;
        y = 0;
    }
    if (x + copyW > tgt->width) copyW = tgt->width - x;
    if (y + copyH > tgt->height) copyH = tgt->height - y;
    if (copyW <= 0 || copyH <= 0) return 1;

    const uint16_t *src = reinterpret_cast<const uint16_t *>(pDraw->pPixels);
    for (int row = 0; row < copyH; ++row) {
        uint16_t *dst = tgt->buf + static_cast<size_t>(y + row) * tgt->width + x;
        memcpy(dst, src + static_cast<size_t>(row) * srcStride, static_cast<size_t>(copyW) * 2u);
    }
    static uint8_t s_feed;
    if ((++s_feed & 0x07) == 0) {
        notesFeedWatchdog();
    }
    return 1;
}

// JPEGDEC is large — never put it on the HTTP-handler stack (camera reboot root cause)
static JPEGDEC s_jpegDec;
static PNG s_pngDec;

struct PngDecodeTarget {
    uint16_t *buf = nullptr;
    int width = 0;
    int height = 0;
    bool ok = true;
    PNG *png = nullptr;
};

static PngDecodeTarget *s_pngTgt = nullptr;

static int pngDrawRgb565(PNGDRAW *pDraw) {
    if (!pDraw || !s_pngTgt || !s_pngTgt->png) return 0;
    PngDecodeTarget *tgt = s_pngTgt;
    if (!tgt->ok || !tgt->buf) return 0;
    if (pDraw->y < 0 || pDraw->y >= tgt->height || pDraw->iWidth > kMaxImgW) {
        tgt->ok = false;
        return 0;
    }

    uint16_t line[kMaxImgW];
    // LITTLE_ENDIAN then byte-swap into wire-order for CO5300 blit path
    tgt->png->getLineAsRGB565(pDraw, line, PNG_RGB565_LITTLE_ENDIAN, 0xFFFFFFFF);
    uint16_t *dst = tgt->buf + static_cast<size_t>(pDraw->y) * static_cast<size_t>(tgt->width);
    const int copyW = (pDraw->iWidth < tgt->width) ? pDraw->iWidth : tgt->width;
    for (int x = 0; x < copyW; ++x) {
        const uint16_t c = line[x];
        dst[x] = static_cast<uint16_t>((c << 8) | (c >> 8));
    }
    for (int x = copyW; x < tgt->width; ++x) dst[x] = 0;
    static uint8_t s_pngFeed;
    if ((++s_pngFeed & 0x0F) == 0) notesFeedWatchdog();
    return 1;
}

static JpegDecodeTarget *s_jpegTgt = nullptr;

static int jpegDrawRgb565Static(JPEGDRAW *pDraw) {
    if (!pDraw || !s_jpegTgt) return 1;
    pDraw->pUser = s_jpegTgt;
    return jpegDrawRgb565(pDraw);
}

static NotesApp::UploadKind detectUploadKind(const String &name, const String &mime) {
    String n = name;
    n.toLowerCase();
    String m = mime;
    m.toLowerCase();
    if (n.endsWith(".heic") || n.endsWith(".heif") || m.indexOf("heic") >= 0 || m.indexOf("heif") >= 0) {
        return NotesApp::UploadKind::NONE;
    }
    if (n.endsWith(".webp") || m.indexOf("webp") >= 0) {
        return NotesApp::UploadKind::NONE;
    }
    if (n.endsWith(".png") || m.indexOf("png") >= 0) return NotesApp::UploadKind::PNG;
    if (n.endsWith(".jpg") || n.endsWith(".jpeg") || m.indexOf("jpeg") >= 0 || m.indexOf("jpg") >= 0) {
        return NotesApp::UploadKind::JPEG;
    }
    if (n.endsWith(".rgb565")) return NotesApp::UploadKind::RGB565;
    // Do NOT assume image/* is JPEG — Xiaomi HEIC often arrives as image/heic or empty name
    return NotesApp::UploadKind::NONE;
}

} // namespace

bool NotesApp::isSafeId(const char *id) {
    if (!id || !*id) return false;
    size_t n = 0;
    for (const char *p = id; *p; ++p, ++n) {
        char c = *p;
        bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') ||
                  (c >= 'A' && c <= 'Z') || c == '_' || c == '-';
        if (!ok || n >= 18) return false;
    }
    return n > 0;
}

void NotesApp::generateNoteId(char *out, size_t outLen) {
    ++_idSeq;
    snprintf(out, outLen, "%08lX%02X",
             static_cast<unsigned long>(millis()),
             static_cast<unsigned>(_idSeq & 0xFF));
}

bool NotesApp::syncFromSdManager() {
    SdManager &sd = SdManager::instance();
    if (!sd.isMounted() || !sd.fs()) {
        _storageMounted = false;
        _fs             = nullptr;
        _storage        = StorageKind::NONE;
        return false;
    }

    _fs             = sd.fs();
    _storageMounted = true;
    if (sd.backend() == SdManager::Backend::SD) {
        _storage = StorageKind::SD;
    } else if (sd.backend() == SdManager::Backend::FLASH) {
        _storage = StorageKind::FLASH;
    } else {
        _storage = StorageKind::NONE;
    }
    updateStorageStats();
    return true;
}

void NotesApp::updateStorageStats() {
    SdManager &sd = SdManager::instance();
    if (sd.isMounted()) {
        sd.refreshCapacity();
        _freeMB  = sd.freeMB();
        _totalMB = sd.totalMB();
        return;
    }
    _freeMB  = 0.0f;
    _totalMB = 0.0f;
}

void NotesApp::refreshList() {
    _noteCount = 0;
    if (!_fs) return;

    File dir = _fs->open(kNotesDir);
    if (!dir || !dir.isDirectory()) {
        if (dir) dir.close();
        updateStorageStats();
        return;
    }

    while (_noteCount < MAX_NOTES) {
        File entry = dir.openNextFile();
        if (!entry) break;
        if (entry.isDirectory()) {
            entry.close();
            continue;
        }

        const char *fullName = entry.name();
        const char *base = strrchr(fullName, '/');
        base = base ? (base + 1) : fullName;

        size_t nameLen = strlen(base);
        bool isTxt = (nameLen > 4 && strcmp(base + nameLen - 4, ".txt") == 0);
        bool isImg = (nameLen > 7 && strcmp(base + nameLen - 7, ".cgbimg") == 0);
        if (!isTxt && !isImg) {
            entry.close();
            continue;
        }

        NoteMeta &m = _notes[_noteCount];
        memset(&m, 0, sizeof(m));

        size_t idLen = isTxt ? (nameLen - 4) : (nameLen - 7);
        if (idLen >= sizeof(m.id)) idLen = sizeof(m.id) - 1;
        memcpy(m.id, base, idLen);
        m.id[idLen] = '\0';
        m.sizeBytes = static_cast<uint32_t>(entry.size());

        if (isTxt) {
            m.type = NoteType::TEXT;
            char line[64] = {};
            size_t i = 0;
            while (entry.available() && i + 1 < sizeof(line)) {
                int ch = entry.read();
                if (ch < 0 || ch == '\n') break;
                if (ch == '\r') continue;
                line[i++] = static_cast<char>(ch);
            }
            line[i] = '\0';
            if (line[0] == '\0') {
                snprintf(m.title, sizeof(m.title), "%s", m.id);
            } else {
                strncpy(m.title, line, sizeof(m.title) - 1);
            }
            ++_noteCount;
        } else {
            CgbImgHeader hdr = {};
            if (entry.read(reinterpret_cast<uint8_t *>(&hdr), sizeof(hdr)) == sizeof(hdr) &&
                memcmp(hdr.magic, "CGBI", 4) == 0 &&
                hdr.width > 0 && hdr.width <= 410 &&
                hdr.height > 0 && hdr.height <= 1200) {
                m.type = NoteType::IMAGE;
                m.imgW = hdr.width;
                m.imgH = hdr.height;
                hdr.title[sizeof(hdr.title) - 1] = '\0';
                strncpy(m.title, hdr.title[0] ? hdr.title : m.id, sizeof(m.title) - 1);
                ++_noteCount;
            }
        }
        entry.close();
    }
    dir.close();

    // Sort newest first by ID (lexicographically descending)
    for (int i = 0; i < _noteCount; ++i) {
        for (int j = i + 1; j < _noteCount; ++j) {
            if (strcmp(_notes[j].id, _notes[i].id) > 0) {
                NoteMeta tmp = _notes[i];
                _notes[i] = _notes[j];
                _notes[j] = tmp;
            }
        }
    }

    int maxPage = (_noteCount > 0) ? ((_noteCount - 1) / kRowsPerPage) : 0;
    if (_listPage > maxPage) _listPage = maxPage;
    updateStorageStats();
    SdManager::instance().setCachedNoteCount(_noteCount);
    _listCached = true;
    _dirty = true;
}

bool NotesApp::saveTextNote(const char *title, const char *body, char *outId, size_t outIdLen) {
    if (!_fs) return false;
    char id[20];
    generateNoteId(id, sizeof(id));

    char path[64];
    snprintf(path, sizeof(path), "%s/%s.txt", kNotesDir, id);

    File f = _fs->open(path, FILE_WRITE);
    if (!f) return false;

    const char *safeTitle = (title && title[0]) ? title : "NOTE";
    for (const char *p = safeTitle; *p; ++p) {
        if (*p == '\r' || *p == '\n') continue;
        f.write(static_cast<uint8_t>(*p));
    }
    f.write('\n');
    if (body && body[0]) {
        f.write(reinterpret_cast<const uint8_t *>(body), strlen(body));
    }
    f.close();

    if (outId && outIdLen > 0) {
        strncpy(outId, id, outIdLen - 1);
        outId[outIdLen - 1] = '\0';
    }
    SdManager::instance().markNotesChanged();
    refreshList();
    return true;
}

bool NotesApp::deleteNoteById(const char *id) {
    if (!_fs || !isSafeId(id)) return false;

    char pTxt[64], pImg[64];
    snprintf(pTxt, sizeof(pTxt), "%s/%s.txt", kNotesDir, id);
    snprintf(pImg, sizeof(pImg), "%s/%s.cgbimg", kNotesDir, id);

    bool removed = false;
    if (_fs->exists(pTxt)) removed |= _fs->remove(pTxt);
    if (_fs->exists(pImg)) removed |= _fs->remove(pImg);

    if (removed) {
        SdManager::instance().markNotesChanged();
        refreshList();
    }
    return removed;
}

void NotesApp::closeActiveNote() {
    if (_textBuf) {
        free(_textBuf);
        _textBuf = nullptr;
    }
    _textBufLen    = 0;
    _wrapLineCount = 0;
    if (_imgBuf) {
        free(_imgBuf);
        _imgBuf = nullptr;
    }
    _imgW          = 0;
    _imgH          = 0;
    resetImageViewTransform();
    _activeNoteIdx = -1;
}

void NotesApp::resetImageViewTransform() {
    _imgZoom           = 1.0f;
    _imgPanX           = 0.0f;
    _imgPanY           = 0.0f;
    _imgDragActive     = false;
    _imgPanAtDownX     = 0.0f;
    _imgPanAtDownY     = 0.0f;
    _imgDownX          = 0;
    _imgDownY          = 0;
    _imgPinching       = false;
    _imgPinchPrevDist  = 0.0f;
    _imgPinchPrevMidX  = 0.0f;
    _imgPinchPrevMidY  = 0.0f;
    _imgDidPanZoom     = false;
    _imgShowHud        = true;
}

void NotesApp::clampImagePan() {
    if (_imgW == 0 || _imgH == 0) {
        _imgPanX = 0;
        _imgPanY = 0;
        return;
    }
    const float dispW = static_cast<float>(_imgW) * _imgZoom;
    const float dispH = static_cast<float>(_imgH) * _imgZoom;
    const float maxX = std::max(0.0f, dispW - static_cast<float>(BoardConfig::SCREEN_WIDTH));
    const float maxY = std::max(0.0f, dispH - static_cast<float>(BoardConfig::SCREEN_HEIGHT));
    if (_imgPanX < 0) _imgPanX = 0;
    if (_imgPanY < 0) _imgPanY = 0;
    if (_imgPanX > maxX) _imgPanX = maxX;
    if (_imgPanY > maxY) _imgPanY = maxY;
}

void NotesApp::applyImageZoomAt(float newZoom, float focusX, float focusY) {
    if (newZoom < kMinZoom) newZoom = kMinZoom;
    if (newZoom > kMaxZoom) newZoom = kMaxZoom;
    if (_imgW == 0 || _imgH == 0) {
        _imgZoom = newZoom;
        return;
    }
    // Keep the image point under focusX/focusY stable across zoom changes
    const float imgX = (_imgPanX + focusX) / _imgZoom;
    const float imgY = (_imgPanY + focusY) / _imgZoom;
    _imgZoom = newZoom;
    _imgPanX = imgX * _imgZoom - focusX;
    _imgPanY = imgY * _imgZoom - focusY;
    clampImagePan();
}

bool NotesApp::openNote(int index) {
    if (!_fs || index < 0 || index >= _noteCount) return false;
    closeActiveNote();

    const NoteMeta &m = _notes[index];
    _activeNoteIdx = index;
    strncpy(_activeTitle, m.title, sizeof(_activeTitle) - 1);
    _activeTitle[sizeof(_activeTitle) - 1] = '\0';

    char path[64];
    if (m.type == NoteType::TEXT) {
        snprintf(path, sizeof(path), "%s/%s.txt", kNotesDir, m.id);
        File f = _fs->open(path, FILE_READ);
        if (!f) return false;

        // Skip title line
        while (f.available()) {
            int ch = f.read();
            if (ch < 0 || ch == '\n') break;
        }

        size_t rem = f.available();
        if (rem > kMaxTextRead) rem = kMaxTextRead;
        _textBuf = static_cast<char *>(heap_caps_malloc(rem + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (!_textBuf) _textBuf = static_cast<char *>(malloc(rem + 1));
        if (!_textBuf) {
            f.close();
            return false;
        }
        size_t got = (rem > 0) ? f.read(reinterpret_cast<uint8_t *>(_textBuf), rem) : 0;
        _textBuf[got] = '\0';
        _textBufLen   = got;
        f.close();

        _textScrollLine = 0;
        rebuildWrappedLines();
        _view  = View::VIEW_TEXT;
        _dirty = true;
        return true;
    } else {
        snprintf(path, sizeof(path), "%s/%s.cgbimg", kNotesDir, m.id);
        File f = _fs->open(path, FILE_READ);
        if (!f) return false;

        CgbImgHeader hdr = {};
        if (f.read(reinterpret_cast<uint8_t *>(&hdr), sizeof(hdr)) != sizeof(hdr) ||
            memcmp(hdr.magic, "CGBI", 4) != 0 ||
            hdr.width == 0 || hdr.width > 410 ||
            hdr.height == 0 || hdr.height > 1200) {
            f.close();
            return false;
        }

        const size_t pixBytes = static_cast<size_t>(hdr.width) * hdr.height * 2;
        _imgBuf = static_cast<uint16_t *>(heap_caps_malloc(pixBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (!_imgBuf) {
            f.close();
            return false;
        }
        size_t got = f.read(reinterpret_cast<uint8_t *>(_imgBuf), pixBytes);
        f.close();
        if (got < pixBytes) {
            memset(reinterpret_cast<uint8_t *>(_imgBuf) + got, 0, pixBytes - got);
        }

        _imgW = hdr.width;
        _imgH = hdr.height;
        resetImageViewTransform();
        // Tall images: start at top; shorter: center vertically via pan
        if (_imgH * _imgZoom < BoardConfig::SCREEN_HEIGHT) {
            _imgPanY = -((BoardConfig::SCREEN_HEIGHT - _imgH * _imgZoom) * 0.5f);
            // clampImagePan floors at 0 — allow letterbox by rendering offset instead
            _imgPanY = 0;
        }
        _view  = View::VIEW_IMAGE;
        _dirty = true;
        return true;
    }
}

void NotesApp::rebuildWrappedLines() {
    _wrapLineCount = 0;
    if (!_textBuf || _textBufLen == 0) return;

    // 410px screen, left/right 18px margins -> 374px printable width
    // Char advance = (5 + 1) * scale = 6 * scale
    const int maxChars = (_textScale == 2) ? 31 : 62;
    size_t i = 0;

    while (i < _textBufLen && _wrapLineCount < MAX_WRAP_LINES) {
        size_t lineStart = i;
        int col = 0;
        size_t lastSpaceByte = 0;
        bool hasSpace = false;

        while (i < _textBufLen) {
            char c = _textBuf[i];
            if (c == '\r') {
                ++i;
                continue;
            }
            if (c == '\n') {
                size_t lineLen = i - lineStart;
                _lineStarts[_wrapLineCount] = static_cast<uint16_t>(lineStart);
                _lineLens[_wrapLineCount]   = static_cast<uint16_t>(lineLen);
                ++_wrapLineCount;
                ++i;
                goto next_line;
            }

            size_t clen = utf8CharLen(static_cast<uint8_t>(c));
            if (i + clen > _textBufLen) clen = _textBufLen - i;

            if (col >= maxChars) {
                if (hasSpace && lastSpaceByte > lineStart) {
                    _lineStarts[_wrapLineCount] = static_cast<uint16_t>(lineStart);
                    _lineLens[_wrapLineCount]   = static_cast<uint16_t>(lastSpaceByte - lineStart);
                    ++_wrapLineCount;
                    i = lastSpaceByte + 1;
                } else {
                    _lineStarts[_wrapLineCount] = static_cast<uint16_t>(lineStart);
                    _lineLens[_wrapLineCount]   = static_cast<uint16_t>(i - lineStart);
                    ++_wrapLineCount;
                }
                goto next_line;
            }

            if (c == ' ') {
                lastSpaceByte = i;
                hasSpace = true;
            }
            i += clen;
            ++col;
        }

        // Flush final line
        _lineStarts[_wrapLineCount] = static_cast<uint16_t>(lineStart);
        _lineLens[_wrapLineCount]   = static_cast<uint16_t>(i - lineStart);
        ++_wrapLineCount;

    next_line:;
    }
}

void NotesApp::utf8PopBack(char *buf, size_t &len) {
    if (len == 0) return;
    while (len > 0) {
        --len;
        uint8_t b = static_cast<uint8_t>(buf[len]);
        buf[len] = '\0';
        if ((b & 0xC0) != 0x80) break; // Stopped on ASCII or UTF-8 lead byte
    }
}

void NotesApp::utf8Append(char *buf, size_t &len, size_t cap, const char *utf8Str) {
    if (!utf8Str) return;
    size_t add = strlen(utf8Str);
    if (len + add + 1 >= cap) return;
    memcpy(buf + len, utf8Str, add);
    len += add;
    buf[len] = '\0';
}

// =============================================================================
// Wi-Fi SoftAP ("CGB-WATCH") + Captive Portal Web Server
// =============================================================================

bool NotesApp::startPortal() {
    if (_portalActive) return true;
    if (!_softApAllowed) {
        Serial.println("[NOTES] SoftAP skipped — SOFTAP OFF in PROCESSES");
        return false;
    }

    WiFi.disconnect(true);
    WiFi.mode(WIFI_AP);
    delay(40);

    IPAddress ip(192, 168, 4, 1);
    IPAddress mask(255, 255, 255, 0);
    WiFi.softAPConfig(ip, ip, mask);
    bool apOk = WiFi.softAP(kApSsid, nullptr, 6, 0, 4);
    if (!apOk) {
        Serial.println("[NOTES] SoftAP start failed!");
        WiFi.mode(WIFI_OFF);
        return false;
    }

    _dns.setErrorReplyCode(DNSReplyCode::NoError);
    _dns.start(53, "*", ip);

    registerWebRoutes();
    _web.begin();

    _portalActive    = true;
    _lastClientCount = WiFi.softAPgetStationNum();
    _lastStatusMs    = millis();
    _dirty           = true;

    Serial.printf("[NOTES] Portal ACTIVE: SSID=%s IP=%s\n", kApSsid, WiFi.softAPIP().toString().c_str());
    return true;
}

void NotesApp::stopPortal() {
    if (!_portalActive) return;

    if (_uploadFile) {
        _uploadFile.close();
    }
    _web.stop();
    _dns.stop();
    WiFi.softAPdisconnect(true);
    WiFi.mode(WIFI_OFF);

    _portalActive    = false;
    _lastClientCount = -1;
    _dirty           = true;
    Serial.println("[NOTES] Portal STOPPED (Wi-Fi OFF)");
}

void NotesApp::registerWebRoutes() {
    _web.on("/", HTTP_GET, [this]() { handleHttpRoot(); });
    _web.on("/api/list", HTTP_GET, [this]() { handleHttpList(); });
    _web.on("/api/add_text", HTTP_POST, [this]() { handleHttpAddText(); });
    _web.on("/api/add_image", HTTP_POST,
            [this]() { handleHttpAddImageDone(); },
            [this]() { handleHttpAddImageUpload(); });
    _web.on("/api/delete", HTTP_POST, [this]() { handleHttpDelete(); });

    // Standard iOS / Android / Windows captive portal detection hooks
    _web.on("/generate_204", HTTP_ANY, [this]() { handleHttpCaptiveRedirect(); });
    _web.on("/gen_204", HTTP_ANY, [this]() { handleHttpCaptiveRedirect(); });
    _web.on("/hotspot-detect.html", HTTP_ANY, [this]() { handleHttpCaptiveRedirect(); });
    _web.on("/library/test/success.html", HTTP_ANY, [this]() { handleHttpCaptiveRedirect(); });
    _web.on("/connecttest.txt", HTTP_ANY, [this]() { handleHttpCaptiveRedirect(); });
    _web.on("/ncsi.txt", HTTP_ANY, [this]() { handleHttpCaptiveRedirect(); });
    _web.on("/fwlink", HTTP_ANY, [this]() { handleHttpCaptiveRedirect(); });
    _web.onNotFound([this]() { handleHttpCaptiveRedirect(); });
}

void NotesApp::handleHttpCaptiveRedirect() {
    // Cache-bust so phones do not keep a stale portal without native file inputs
    _web.sendHeader("Cache-Control", "no-store, no-cache, must-revalidate, max-age=0");
    _web.sendHeader("Pragma", "no-cache");
    _web.sendHeader("Location", "http://192.168.4.1/?v=4", true);
    _web.send(302, "text/plain", "");
}

void NotesApp::handleHttpRoot() {
    _web.sendHeader("Cache-Control", "no-store, no-cache, must-revalidate, max-age=0");
    _web.sendHeader("Pragma", "no-cache");
    _web.sendHeader("Expires", "0");
    Serial.println("[NOTES] Serving SoftAP portal HTML v4 (full-frame JPEG decode)");
    _web.send_P(200, "text/html; charset=utf-8", kPortalHtml);
}

void NotesApp::setUploadError(const char *msg) {
    if (!msg) msg = "UPLOAD FAILED";
    strncpy(_uploadError, msg, sizeof(_uploadError) - 1);
    _uploadError[sizeof(_uploadError) - 1] = '\0';
    Serial.printf("[NOTES] Upload error: %s\n", _uploadError);
}

void NotesApp::sendUploadJson(bool ok, const char *errorOrNull) {
    String json;
    json.reserve(128);
    json += "{\"ok\":";
    json += ok ? "true" : "false";
    if (errorOrNull && errorOrNull[0]) {
        json += ",\"error\":\"";
        jsonEscapeAppend(json, errorOrNull);
        json += "\"";
    }
    json += "}";
    _web.send(ok ? 200 : 400, "application/json; charset=utf-8", json);
}

NotesApp::UploadKind NotesApp::sniffUploadMagic(const uint8_t *data, size_t len) const {
    if (!data || len < 12) return UploadKind::NONE;
    // JPEG
    if (data[0] == 0xFF && data[1] == 0xD8 && data[2] == 0xFF) return UploadKind::JPEG;
    // PNG
    if (data[0] == 0x89 && data[1] == 'P' && data[2] == 'N' && data[3] == 'G') return UploadKind::PNG;
    // WEBP: RIFF....WEBP
    if (data[0] == 'R' && data[1] == 'I' && data[2] == 'F' && data[3] == 'F' &&
        data[8] == 'W' && data[9] == 'E' && data[10] == 'B' && data[11] == 'P') {
        return UploadKind::NONE;
    }
    // HEIC/HEIF: ....ftypheic / heif / mif1
    if (len >= 12 && data[4] == 'f' && data[5] == 't' && data[6] == 'y' && data[7] == 'p') {
        return UploadKind::NONE;
    }
    return UploadKind::NONE;
}

void NotesApp::handleHttpList() {
    updateStorageStats();
    String json;
    json.reserve(512 + _noteCount * 96);
    json += "{\"storage\":\"";
    json += storageBadge();
    json += "\",\"freeMB\":";
    json += String(_freeMB, 2);
    json += ",\"totalMB\":";
    json += String(_totalMB, 2);
    json += ",\"notes\":[";

    for (int i = 0; i < _noteCount; ++i) {
        if (i > 0) json += ',';
        const NoteMeta &m = _notes[i];
        json += "{\"id\":\"";
        json += m.id;
        json += "\",\"type\":\"";
        json += (m.type == NoteType::IMAGE) ? "IMG" : "TXT";
        json += "\",\"title\":\"";
        jsonEscapeAppend(json, m.title);
        json += "\",\"size\":";
        json += String(m.sizeBytes);
        json += ",\"w\":";
        json += String(m.imgW);
        json += ",\"h\":";
        json += String(m.imgH);
        json += "}";
    }
    json += "]}";
    _web.send(200, "application/json; charset=utf-8", json);
}

void NotesApp::handleHttpAddText() {
    String title = _web.arg("title");
    String body  = _web.arg("body");
    title.trim();
    if (title.length() == 0) title = "NOTE";
    if (title.length() > 60) title = title.substring(0, 60);

    if (saveTextNote(title.c_str(), body.c_str())) {
        _web.send(200, "application/json", "{\"ok\":true}");
    } else {
        _web.send(500, "text/plain", "WRITE FAILED");
    }
}

void NotesApp::handleHttpAddImageUpload() {
    HTTPUpload &up = _web.upload();
    if (up.status == UPLOAD_FILE_START) {
        _uploadOk       = false;
        _uploadWritten  = 0;
        _uploadExpected = 0;
        _uploadKind     = UploadKind::NONE;
        _uploadRgbW     = 0;
        _uploadRgbH     = 0;
        _uploadId[0]    = '\0';
        _uploadTitle[0] = '\0';
        _uploadError[0] = '\0';

        // SoftAP must keep SdManager mounted — refresh pointer before SD writes
        syncFromSdManager();

        if (_uploadFile) {
            _uploadFile.close();
        }
        if (_fs && _fs->exists(kUploadTmp)) {
            _fs->remove(kUploadTmp);
        }

        String title = _web.arg("title");
        title.trim();
        if (title.length() == 0) title = "PHOTO";
        if (title.length() > 60) title = title.substring(0, 60);
        strncpy(_uploadTitle, title.c_str(), sizeof(_uploadTitle) - 1);

        String fname = up.filename;
        String ftype = up.type;
        fname.toLowerCase();
        ftype.toLowerCase();
        if (fname.endsWith(".heic") || fname.endsWith(".heif") ||
            ftype.indexOf("heic") >= 0 || ftype.indexOf("heif") >= 0) {
            setUploadError("HEIC NOT SUPPORTED — USE JPG/PNG OR CAMERA");
            return;
        }
        if (fname.endsWith(".webp") || ftype.indexOf("webp") >= 0) {
            setUploadError("WEBP NOT SUPPORTED — EXPORT JPG");
            return;
        }

        _uploadKind = detectUploadKind(up.filename, up.type);
        // Portal v4 always sends resized JPEG named photo.jpg; default JPEG if name empty
        if (_uploadKind == UploadKind::NONE) {
            if (fname.length() == 0 || fname.endsWith(".jpg") || fname.endsWith(".jpeg") ||
                ftype.indexOf("octet-stream") >= 0) {
                _uploadKind = UploadKind::JPEG;
            }
        }

        int w = _web.arg("w").toInt();
        int h = _web.arg("h").toInt();
        if (w > 0 && h > 0) {
            _uploadKind = UploadKind::RGB565;
            _uploadRgbW = static_cast<uint16_t>(w);
            _uploadRgbH = static_cast<uint16_t>(h);
        }

        if (!_fs) {
            setUploadError("NO STORAGE MOUNTED");
            return;
        }
        if (_uploadKind == UploadKind::NONE) {
            setUploadError("UNSUPPORTED IMAGE TYPE");
            return;
        }
        if (!_fs->exists(kNotesDir)) {
            _fs->mkdir(kNotesDir);
        }
        if (_uploadKind == UploadKind::RGB565 &&
            (_uploadRgbW == 0 || _uploadRgbW > kMaxImgW ||
             _uploadRgbH == 0 || _uploadRgbH > kMaxImgH)) {
            setUploadError("BAD RGB565 SIZE");
            return;
        }

        _uploadFile = _fs->open(kUploadTmp, FILE_WRITE);
        if (!_uploadFile) {
            setUploadError("SD WRITE OPEN FAILED");
            return;
        }

        if (_uploadKind == UploadKind::RGB565) {
            generateNoteId(_uploadId, sizeof(_uploadId));
            CgbImgHeader hdr = {};
            memcpy(hdr.magic, "CGBI", 4);
            hdr.width  = _uploadRgbW;
            hdr.height = _uploadRgbH;
            strncpy(hdr.title, _uploadTitle, sizeof(hdr.title) - 1);
            if (_uploadFile.write(reinterpret_cast<const uint8_t *>(&hdr), sizeof(hdr)) != sizeof(hdr)) {
                _uploadFile.close();
                _fs->remove(kUploadTmp);
                setUploadError("SD HEADER WRITE FAILED");
                return;
            }
            _uploadExpected = static_cast<uint32_t>(_uploadRgbW) * _uploadRgbH * 2u;
        } else {
            _uploadExpected = kMaxUploadBytes;
        }
        _uploadOk = true;
        Serial.printf("[NOTES] Upload START kind=%u file=%s type=%s\n",
                      static_cast<unsigned>(_uploadKind),
                      up.filename.c_str(), up.type.c_str());
    } else if (up.status == UPLOAD_FILE_WRITE) {
        if (_uploadOk && _uploadFile) {
            size_t toWrite = up.currentSize;
            if (_uploadKind == UploadKind::RGB565) {
                if (_uploadWritten + toWrite > _uploadExpected) {
                    toWrite = (_uploadExpected > _uploadWritten) ? (_uploadExpected - _uploadWritten) : 0;
                }
            } else if (_uploadWritten + toWrite > kMaxUploadBytes) {
                setUploadError("FILE TOO LARGE (MAX 512KB)");
                _uploadOk = false;
                toWrite = 0;
            }
            if (toWrite > 0) {
                size_t wrote = _uploadFile.write(up.buf, toWrite);
                _uploadWritten += wrote;
                if (wrote != toWrite) {
                    setUploadError("SD WRITE FAILED");
                    _uploadOk = false;
                }
                // Yield so SoftAP + WDT stay alive during large SD writes
                if ((_uploadWritten & 0x3FFF) == 0) {
                    notesFeedWatchdog();
                }
            }
        }
    } else if (up.status == UPLOAD_FILE_END || up.status == UPLOAD_FILE_ABORTED) {
        if (_uploadFile) {
            _uploadFile.close();
        }
        if (up.status == UPLOAD_FILE_ABORTED) {
            if (_fs) _fs->remove(kUploadTmp);
            _uploadOk = false;
            if (_uploadError[0] == '\0') setUploadError("UPLOAD ABORTED");
            return;
        }
        if (!_uploadOk) {
            if (_fs) _fs->remove(kUploadTmp);
            if (_uploadError[0] == '\0') setUploadError("UPLOAD FAILED");
            return;
        }
        if (_uploadKind == UploadKind::RGB565 && _uploadWritten < _uploadExpected) {
            if (_fs) _fs->remove(kUploadTmp);
            _uploadOk = false;
            setUploadError("RGB565 INCOMPLETE");
            return;
        }
        if (_uploadKind != UploadKind::RGB565 && _uploadWritten < 32) {
            if (_fs) _fs->remove(kUploadTmp);
            _uploadOk = false;
            setUploadError("EMPTY UPLOAD");
        }
    }
}

void NotesApp::handleHttpAddImageDone() {
    notesFeedWatchdog();

    if (_web.hasArg("title")) {
        String title = _web.arg("title");
        title.trim();
        if (title.length() > 0) {
            if (title.length() > 60) title = title.substring(0, 60);
            strncpy(_uploadTitle, title.c_str(), sizeof(_uploadTitle) - 1);
            _uploadTitle[sizeof(_uploadTitle) - 1] = '\0';
        }
    }
    if (_uploadTitle[0] == '\0') {
        strncpy(_uploadTitle, "PHOTO", sizeof(_uploadTitle) - 1);
    }

    if (!_uploadOk) {
        if (_fs) _fs->remove(kUploadTmp);
        sendUploadJson(false, _uploadError[0] ? _uploadError : "IMAGE UPLOAD FAILED");
        return;
    }

    // Sniff magic before decode — reject HEIC/WEBP that slipped past MIME
    if (_uploadKind != UploadKind::RGB565 && _fs) {
        File probe = _fs->open(kUploadTmp, FILE_READ);
        if (probe) {
            uint8_t hdr[16] = {};
            size_t n = probe.read(hdr, sizeof(hdr));
            probe.close();
            UploadKind magic = sniffUploadMagic(hdr, n);
            if (magic == UploadKind::NONE) {
                // Distinguish known-bad containers
                if (n >= 12 && hdr[4] == 'f' && hdr[5] == 't' && hdr[6] == 'y' && hdr[7] == 'p') {
                    setUploadError("HEIC NOT SUPPORTED — EXPORT JPG");
                } else if (n >= 12 && hdr[0] == 'R' && hdr[8] == 'W') {
                    setUploadError("WEBP NOT SUPPORTED — EXPORT JPG");
                } else if (!(hdr[0] == 0xFF && hdr[1] == 0xD8) &&
                           !(hdr[0] == 0x89 && hdr[1] == 'P')) {
                    setUploadError("NOT JPEG/PNG — EXPORT JPG IN CHROME");
                }
                if (_uploadError[0]) {
                    _fs->remove(kUploadTmp);
                    _uploadOk = false;
                    sendUploadJson(false, _uploadError);
                    return;
                }
            } else {
                _uploadKind = magic;
            }
        }
    }

    char id[20] = {};
    if (finalizeImageUpload(_uploadTitle)) {
        // Prefer reporting saved dimensions from refreshed list head
        uint16_t w = 0, h = 0;
        for (int i = 0; i < _noteCount; ++i) {
            if (_notes[i].type == NoteType::IMAGE) {
                w = _notes[i].imgW;
                h = _notes[i].imgH;
                strncpy(id, _notes[i].id, sizeof(id) - 1);
                break;
            }
        }
        String json = "{\"ok\":true";
        if (w && h) {
            json += ",\"w\":";
            json += String(w);
            json += ",\"h\":";
            json += String(h);
        }
        if (id[0]) {
            json += ",\"id\":\"";
            json += id;
            json += "\"";
        }
        json += "}";
        _web.send(200, "application/json; charset=utf-8", json);
    } else {
        if (_fs) _fs->remove(kUploadTmp);
        sendUploadJson(false, _uploadError[0] ? _uploadError : "IMAGE DECODE FAILED");
    }
}

bool NotesApp::writeRgb565Note(const char *title, const uint16_t *pixels, uint16_t w, uint16_t h,
                               char *outId, size_t outIdLen) {
    if (!_fs || !pixels || w == 0 || h == 0 || w > kMaxImgW || h > kMaxImgH) return false;

    char id[20];
    generateNoteId(id, sizeof(id));
    char path[64];
    snprintf(path, sizeof(path), "%s/%s.cgbimg", kNotesDir, id);

    File f = _fs->open(path, FILE_WRITE);
    if (!f) return false;

    CgbImgHeader hdr = {};
    memcpy(hdr.magic, "CGBI", 4);
    hdr.width  = w;
    hdr.height = h;
    strncpy(hdr.title, (title && title[0]) ? title : "PHOTO", sizeof(hdr.title) - 1);

    const size_t pixBytes = static_cast<size_t>(w) * h * 2u;
    bool ok = f.write(reinterpret_cast<const uint8_t *>(&hdr), sizeof(hdr)) == sizeof(hdr) &&
              f.write(reinterpret_cast<const uint8_t *>(pixels), pixBytes) == pixBytes;
    f.close();
    if (!ok) {
        _fs->remove(path);
        return false;
    }
    if (outId && outIdLen > 0) {
        strncpy(outId, id, outIdLen - 1);
        outId[outIdLen - 1] = '\0';
    }
    return true;
}

bool NotesApp::decodeJpegFileToNote(const char *srcPath, const char *title, char *outId, size_t outIdLen) {
    if (!_fs || !srcPath) {
        setUploadError("NO FS FOR JPEG");
        return false;
    }
    File f = _fs->open(srcPath, FILE_READ);
    if (!f) {
        setUploadError("JPEG TEMP OPEN FAILED");
        return false;
    }
    const size_t sz = f.size();
    if (sz < 32 || sz > kMaxUploadBytes) {
        f.close();
        setUploadError(sz > kMaxUploadBytes ? "JPEG TOO LARGE (MAX 512KB)" : "JPEG TOO SMALL");
        return false;
    }

    uint8_t *raw = static_cast<uint8_t *>(heap_caps_malloc(sz, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!raw) {
        f.close();
        setUploadError("OOM READING JPEG");
        return false;
    }
    size_t got = f.read(raw, sz);
    f.close();
    notesFeedWatchdog();
    if (got != sz) {
        free(raw);
        setUploadError("JPEG READ FAILED");
        return false;
    }

    // Static decoder — avoids stack overflow that rebooted on camera JPEGs
    if (s_jpegDec.openRAM(raw, static_cast<int>(sz), jpegDrawRgb565Static) != 1) {
        free(raw);
        setUploadError("JPEG OPEN FAILED");
        return false;
    }

    int srcW = s_jpegDec.getWidth();
    int srcH = s_jpegDec.getHeight();
    if (srcW <= 0 || srcH <= 0 || srcW > 10000 || srcH > 10000) {
        s_jpegDec.close();
        free(raw);
        setUploadError("JPEG BAD DIMENSIONS");
        return false;
    }

    // Fit-contain into 410x1200 via JPEGDEC MCU scale (power-of-two), then optional nn shrink.
    // Client v4 already sends <=410-wide JPEG — usually scale=0 (full decode).
    int scale = 0;
    while (scale < 3 && ((srcW >> scale) > kMaxImgW || (srcH >> scale) > kMaxImgH)) {
        ++scale;
    }

    int scaledW = srcW >> scale;
    int scaledH = srcH >> scale;
    if (scaledW <= 0) scaledW = 1;
    if (scaledH <= 0) scaledH = 1;

    // Final note size: fit-contain (no crop) into max bounds
    uint16_t outW = static_cast<uint16_t>(scaledW);
    uint16_t outH = static_cast<uint16_t>(scaledH);
    if (scaledW > kMaxImgW || scaledH > kMaxImgH) {
        const float fit = std::min(static_cast<float>(kMaxImgW) / scaledW,
                                   static_cast<float>(kMaxImgH) / scaledH);
        outW = static_cast<uint16_t>(std::max(1, static_cast<int>(scaledW * fit + 0.5f)));
        outH = static_cast<uint16_t>(std::max(1, static_cast<int>(scaledH * fit + 0.5f)));
        if (outW > kMaxImgW) outW = kMaxImgW;
        if (outH > kMaxImgH) outH = kMaxImgH;
    }

    int opts = 0;
    if (scale == 1) opts = JPEG_SCALE_HALF;
    else if (scale == 2) opts = JPEG_SCALE_QUARTER;
    else if (scale >= 3) opts = JPEG_SCALE_EIGHTH;

    const size_t decBytes = static_cast<size_t>(scaledW) * static_cast<size_t>(scaledH) * 2u;
    uint16_t *decoded = static_cast<uint16_t *>(heap_caps_malloc(decBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!decoded) {
        s_jpegDec.close();
        free(raw);
        setUploadError("OOM DECODE BUFFER");
        return false;
    }
    memset(decoded, 0, decBytes);

    s_jpegDec.setPixelType(RGB565_BIG_ENDIAN);
    JpegDecodeTarget tgt;
    tgt.buf = decoded;
    tgt.width = static_cast<uint16_t>(std::min(scaledW, 65535));
    tgt.height = static_cast<uint16_t>(std::min(scaledH, 65535));
    s_jpegTgt = &tgt;
    notesFeedWatchdog();
    const bool ok = (s_jpegDec.decode(0, 0, opts) == 1);
    s_jpegTgt = nullptr;
    const int jpegErr = s_jpegDec.getLastError();
    s_jpegDec.close();
    free(raw);
    notesFeedWatchdog();

    if (!ok) {
        free(decoded);
        setUploadError("JPEG DECODE FAILED");
        Serial.printf("[NOTES] JPEG decode fail err=%d %dx%d scale=%d\n", jpegErr, srcW, srcH, scale);
        return false;
    }

    // Sanity: decoded buffer should not be almost empty (fragment detect)
    {
        size_t nonzero = 0;
        const size_t sampleN = decBytes / 2;
        const size_t step = (sampleN > 4096) ? (sampleN / 4096) : 1;
        for (size_t i = 0; i < sampleN; i += step) {
            if (decoded[i] != 0) ++nonzero;
        }
        if (nonzero < 8) {
            free(decoded);
            setUploadError("JPEG LOOKS EMPTY — RETRY");
            return false;
        }
    }

    uint16_t *pixels = decoded;
    uint16_t *fitted = nullptr;
    if (outW != static_cast<uint16_t>(scaledW) || outH != static_cast<uint16_t>(scaledH)) {
        const size_t outBytes = static_cast<size_t>(outW) * outH * 2u;
        fitted = static_cast<uint16_t *>(heap_caps_malloc(outBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (!fitted) {
            free(decoded);
            setUploadError("OOM SCALE BUFFER");
            return false;
        }
        for (int y = 0; y < outH; ++y) {
            const int sy = (y * scaledH) / outH;
            const uint16_t *srcRow = decoded + static_cast<size_t>(sy) * scaledW;
            uint16_t *dstRow = fitted + static_cast<size_t>(y) * outW;
            for (int x = 0; x < outW; ++x) {
                dstRow[x] = srcRow[(x * scaledW) / outW];
            }
            if ((y & 0x1F) == 0) notesFeedWatchdog();
        }
        pixels = fitted;
        free(decoded);
    }

    bool saved = writeRgb565Note(title, pixels, outW, outH, outId, outIdLen);
    free(pixels);
    if (!saved) setUploadError("SD SAVE FAILED");
    Serial.printf("[NOTES] JPEG decoded %dx%d scale=%d -> %ux%u saved=%d\n",
                  srcW, srcH, scale, outW, outH, saved ? 1 : 0);
    return saved;
}

bool NotesApp::decodePngFileToNote(const char *srcPath, const char *title, char *outId, size_t outIdLen) {
    if (!_fs || !srcPath) {
        setUploadError("NO FS FOR PNG");
        return false;
    }
    File f = _fs->open(srcPath, FILE_READ);
    if (!f) {
        setUploadError("PNG TEMP OPEN FAILED");
        return false;
    }
    const size_t sz = f.size();
    if (sz < 32 || sz > kMaxUploadBytes) {
        f.close();
        setUploadError(sz > kMaxUploadBytes ? "PNG TOO LARGE (MAX 512KB)" : "PNG TOO SMALL");
        return false;
    }

    uint8_t *raw = static_cast<uint8_t *>(heap_caps_malloc(sz, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!raw) {
        f.close();
        setUploadError("OOM READING PNG");
        return false;
    }
    size_t got = f.read(raw, sz);
    f.close();
    notesFeedWatchdog();
    if (got != sz) {
        free(raw);
        setUploadError("PNG READ FAILED");
        return false;
    }

    if (s_pngDec.openRAM(raw, static_cast<int>(sz), pngDrawRgb565) != PNG_SUCCESS) {
        free(raw);
        setUploadError("PNG OPEN FAILED");
        return false;
    }

    int srcW = s_pngDec.getWidth();
    int srcH = s_pngDec.getHeight();
    // PNG has no MCU scale — refuse anything that needs a huge decode buffer
    if (srcW <= 0 || srcH <= 0 || srcW > kMaxImgW || srcH > kMaxImgH) {
        s_pngDec.close();
        free(raw);
        setUploadError("PNG TOO BIG — USE JPG (MAX 410x1200)");
        return false;
    }

    const uint16_t outW = static_cast<uint16_t>(srcW);
    const uint16_t outH = static_cast<uint16_t>(srcH);
    const size_t decBytes = static_cast<size_t>(outW) * outH * 2u;
    uint16_t *decoded = static_cast<uint16_t *>(heap_caps_malloc(decBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!decoded) {
        s_pngDec.close();
        free(raw);
        setUploadError("OOM PNG BUFFER");
        return false;
    }
    memset(decoded, 0, decBytes);

    PngDecodeTarget tgt;
    tgt.buf = decoded;
    tgt.width = outW;
    tgt.height = outH;
    tgt.ok = true;
    tgt.png = &s_pngDec;
    s_pngTgt = &tgt;
    notesFeedWatchdog();
    int rc = s_pngDec.decode(nullptr, 0);
    s_pngTgt = nullptr;
    s_pngDec.close();
    free(raw);
    notesFeedWatchdog();

    if (rc != PNG_SUCCESS || !tgt.ok) {
        free(decoded);
        setUploadError("PNG DECODE FAILED");
        return false;
    }

    bool saved = writeRgb565Note(title, decoded, outW, outH, outId, outIdLen);
    free(decoded);
    if (!saved) setUploadError("SD SAVE FAILED");
    Serial.printf("[NOTES] PNG decoded %dx%d saved=%d\n", srcW, srcH, saved ? 1 : 0);
    return saved;
}

bool NotesApp::finalizeImageUpload(const char *title) {
    syncFromSdManager();
    if (!_fs || !_uploadOk) {
        if (_uploadError[0] == '\0') setUploadError("UPLOAD NOT READY");
        return false;
    }

    bool saved = false;
    char id[20] = {};

    if (_uploadKind == UploadKind::RGB565) {
        // Temp already contains header+pixels; rename into final note id
        if (!isSafeId(_uploadId) || _uploadId[0] == '\0') {
            generateNoteId(_uploadId, sizeof(_uploadId));
        }
        char finalPath[64];
        snprintf(finalPath, sizeof(finalPath), "%s/%s.cgbimg", kNotesDir, _uploadId);
        if (_fs->exists(finalPath)) _fs->remove(finalPath);
        // Rewrite title in header
        File tmp = _fs->open(kUploadTmp, FILE_READ);
        if (!tmp) return false;
        size_t sz = tmp.size();
        uint8_t *buf = static_cast<uint8_t *>(heap_caps_malloc(sz, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (!buf) {
            // Fallback: stream copy without title patch
            tmp.close();
            File out = _fs->open(finalPath, FILE_WRITE);
            File in  = _fs->open(kUploadTmp, FILE_READ);
            if (!out || !in) {
                if (out) out.close();
                if (in) in.close();
                return false;
            }
            uint8_t chunk[1024];
            while (in.available()) {
                size_t n = in.read(chunk, sizeof(chunk));
                if (n) out.write(chunk, n);
            }
            in.close();
            out.close();
            saved = true;
        } else {
            if (tmp.read(buf, sz) != sz) {
                free(buf);
                tmp.close();
                return false;
            }
            tmp.close();
            if (sz >= sizeof(CgbImgHeader)) {
                auto *hdr = reinterpret_cast<CgbImgHeader *>(buf);
                memset(hdr->title, 0, sizeof(hdr->title));
                strncpy(hdr->title, title ? title : "PHOTO", sizeof(hdr->title) - 1);
            }
            File out = _fs->open(finalPath, FILE_WRITE);
            if (out) {
                saved = out.write(buf, sz) == sz;
                out.close();
            }
            free(buf);
        }
        strncpy(id, _uploadId, sizeof(id) - 1);
    } else if (_uploadKind == UploadKind::JPEG) {
        notesFeedWatchdog();
        saved = decodeJpegFileToNote(kUploadTmp, title, id, sizeof(id));
    } else if (_uploadKind == UploadKind::PNG) {
        notesFeedWatchdog();
        saved = decodePngFileToNote(kUploadTmp, title, id, sizeof(id));
    } else {
        setUploadError("UNKNOWN UPLOAD KIND");
    }

    if (_fs && _fs->exists(kUploadTmp)) {
        _fs->remove(kUploadTmp);
    }

    if (saved) {
        SdManager::instance().markNotesChanged();
        refreshList();
        Serial.printf("[NOTES] Photo note saved id=%s\n", id);
    } else if (_uploadError[0] == '\0') {
        setUploadError("IMAGE DECODE FAILED");
    }
    _uploadOk = false;
    _uploadKind = UploadKind::NONE;
    return saved;
}

void NotesApp::handleHttpDelete() {
    String id = _web.arg("id");
    if (deleteNoteById(id.c_str())) {
        _web.send(200, "application/json", "{\"ok\":true}");
    } else {
        _web.send(404, "text/plain", "NOT FOUND");
    }
}

// =============================================================================
// App Lifecycle
// =============================================================================

void NotesApp::onEnter(HardwareManager &hw) {
    (void)hw;
    _view            = View::LIST;
    _confirmDelete   = false;
    _deleteTargetIdx = -1;
    closeActiveNote();
    _uiFrames = 0;
    _dirty    = true;

    // Instant enter: paint UI first. Remount/scan runs in update() after 1–2 frames.
    // Keep cached list visible when SdManager still holds the volume.
    if (syncFromSdManager() && _listCached && _noteCount >= 0) {
        updateStorageStats();
        _loadPhase = LoadPhase::READY;
    } else if (syncFromSdManager()) {
        _loadPhase = LoadPhase::SHOW_UI;
    } else {
        _loadPhase = LoadPhase::SHOW_UI;
    }
}

void NotesApp::onExit(HardwareManager &hw) {
    hw.setTouchDragOnly(false);
    stopPortal();
    closeActiveNote();
    _confirmDelete = false;
    // Keep SD mounted for fast re-entry + SD widgets. Radio apps / idle sleep
    // call SdManager::releaseForRadio() to free the shared SPI bus.
    _loadPhase = LoadPhase::READY;
}

void NotesApp::update(HardwareManager &hw) {
    // Keep drag-only armed for the whole image-viewer stay (not only after a touch)
    hw.setTouchDragOnly(_view == View::VIEW_IMAGE && !_confirmDelete);

    SdManager &sd = SdManager::instance();

    // Radio apps / idle sleep may have released the shared SD bus under us.
    if (_storageMounted && !sd.isMounted()) {
        _storageMounted = false;
        _fs             = nullptr;
        _storage        = StorageKind::NONE;
        if (_loadPhase == LoadPhase::READY && !_portalActive) {
            // Stay READY with cached list; next write/open remounts via onEnter path.
        }
    }

    if (_loadPhase == LoadPhase::SHOW_UI) {
        if (_uiFrames < 2) {
            ++_uiFrames;
            _dirty = true;
        } else {
            _loadPhase = LoadPhase::REQUEST_MOUNT;
        }
    }

    if (_loadPhase == LoadPhase::REQUEST_MOUNT) {
        sd.requestMount(hw);
        _loadPhase = LoadPhase::WAIT_MOUNT;
        _dirty = true;
    }

    if (_loadPhase == LoadPhase::WAIT_MOUNT) {
        if (sd.pump(hw)) {
            _dirty = true;
        }
        if (!sd.isBusy()) {
            if (syncFromSdManager()) {
                _loadPhase = _listCached ? LoadPhase::READY : LoadPhase::SCAN_LIST;
            } else {
                _loadPhase = LoadPhase::READY;
                _dirty = true;
            }
        }
    }

    if (_loadPhase == LoadPhase::SCAN_LIST) {
        refreshList();
        _listCached = true;
        _loadPhase  = LoadPhase::READY;
        _dirty      = true;
    }

    if (_portalActive) {
        _dns.processNextRequest();
        _web.handleClient();

        uint32_t now = millis();
        if (now - _lastStatusMs >= 600) {
            _lastStatusMs = now;
            int clients = WiFi.softAPgetStationNum();
            if (clients != _lastClientCount) {
                _lastClientCount = clients;
                _dirty = true;
            }
        }
    }
}

// =============================================================================
// Touch Handling
// =============================================================================

bool NotesApp::handleTouch(const TouchEvent &ev, HardwareManager &hw) {
    bool handled = false;
    if (_confirmDelete) {
        handled = handleDeleteConfirmTouch(ev);
    } else {
        switch (_view) {
            case View::LIST:       handled = handleListTouch(ev, hw); break;
            case View::AP_PORTAL:  handled = handlePortalTouch(ev, hw); break;
            case View::VIEW_TEXT:  handled = handleTextViewerTouch(ev); break;
            case View::VIEW_IMAGE: handled = handleImageViewerTouch(ev, hw); break;
            case View::NEW_TITLE:
            case View::NEW_BODY:   handled = handleComposerTouch(ev); break;
        }
    }
    // Image viewer owns continuous drag — suppress mid-gesture SWIPE classification
    hw.setTouchDragOnly(_view == View::VIEW_IMAGE && !_confirmDelete);
    return handled;
}

bool NotesApp::handleDeleteConfirmTouch(const TouchEvent &ev) {
    if (ev.type != GestureType::TAP) return true;
    // YES button: x=66..196, y=268..318
    if (hitRect(ev.x, ev.y, 66, 268, 130, 50)) {
        if (_deleteTargetIdx >= 0 && _deleteTargetIdx < _noteCount) {
            char idCopy[20];
            strncpy(idCopy, _notes[_deleteTargetIdx].id, sizeof(idCopy) - 1);
            idCopy[sizeof(idCopy) - 1] = '\0';
            bool wasViewing = (_view == View::VIEW_TEXT || _view == View::VIEW_IMAGE);
            if (wasViewing) {
                closeActiveNote();
                _view = View::LIST;
            }
            deleteNoteById(idCopy);
        }
        _confirmDelete   = false;
        _deleteTargetIdx = -1;
        _dirty           = true;
        return true;
    }
    // NO button: x=214..344, y=268..318 (or tap anywhere outside)
    _confirmDelete   = false;
    _deleteTargetIdx = -1;
    _dirty           = true;
    return true;
}

bool NotesApp::handleListTouch(const TouchEvent &ev, HardwareManager &hw) {
    (void)hw;
    int totalPages = (_noteCount > 0) ? ((_noteCount - 1) / kRowsPerPage + 1) : 1;

    if (ev.type == GestureType::SWIPE_UP && totalPages > 1) {
        _listPage = (_listPage + 1) % totalPages;
        _dirty = true;
        return true;
    }
    if (ev.type == GestureType::SWIPE_DOWN && totalPages > 1) {
        _listPage = (_listPage + totalPages - 1) % totalPages;
        _dirty = true;
        return true;
    }
    if (ev.type != GestureType::TAP) return false;

    // Bottom action bar (y=432..486)
    if (hitRect(ev.x, ev.y, 18, 432, 124, 54)) {
        // + NEW note composer
        _draftTitle[0] = '\0';
        _draftTitleLen = 0;
        _draftBody[0]  = '\0';
        _draftBodyLen  = 0;
        _kbPage        = KbPage::RU;
        _view          = View::NEW_TITLE;
        _dirty         = true;
        return true;
    }
    if (hitRect(ev.x, ev.y, 148, 432, 156, 54)) {
        // WI-FI AP toggle / status view
        if (!_portalActive) {
            startPortal();
        }
        if (_portalActive) {
            _view = View::AP_PORTAL;
            _dirty = true;
        }
        return true;
    }
    if (hitRect(ev.x, ev.y, 310, 432, 82, 54)) {
        if (totalPages > 1) {
            _listPage = (_listPage + 1) % totalPages;
            _dirty = true;
        }
        return true;
    }

    // List rows (y=112..418, rowH=56, gap=6)
    int startIdx = _listPage * kRowsPerPage;
    for (int r = 0; r < kRowsPerPage; ++r) {
        int idx = startIdx + r;
        if (idx >= _noteCount) break;
        int ry = 112 + r * 62;
        if (hitRect(ev.x, ev.y, 18, ry, 374, 56)) {
            if (ev.x >= 344) {
                // Quick delete 'X' icon
                _deleteTargetIdx = idx;
                _confirmDelete   = true;
                _dirty           = true;
                return true;
            }
            openNote(idx);
            return true;
        }
    }
    return false;
}

bool NotesApp::handlePortalTouch(const TouchEvent &ev, HardwareManager &hw) {
    (void)hw;
    if (ev.type == GestureType::SWIPE_RIGHT) {
        _view  = View::LIST;
        _dirty = true;
        return true;
    }
    if (ev.type != GestureType::TAP) return false;

    // BROWSE button: x=20..198, y=426..482
    if (hitRect(ev.x, ev.y, 20, 426, 178, 56)) {
        _view  = View::LIST;
        _dirty = true;
        return true;
    }
    // STOP AP button: x=212..390, y=426..482
    if (hitRect(ev.x, ev.y, 212, 426, 178, 56)) {
        stopPortal();
        _view  = View::LIST;
        _dirty = true;
        return true;
    }
    return true;
}

bool NotesApp::handleTextViewerTouch(const TouchEvent &ev) {
    const int visLines = (_textScale == 2) ? 14 : 28;
    const int maxScroll = (_wrapLineCount > visLines) ? (_wrapLineCount - visLines) : 0;

    if (ev.type == GestureType::SWIPE_RIGHT) {
        closeActiveNote();
        _view  = View::LIST;
        _dirty = true;
        return true;
    }
    if (ev.type == GestureType::SWIPE_UP) {
        _textScrollLine += visLines / 2;
        if (_textScrollLine > maxScroll) _textScrollLine = maxScroll;
        _dirty = true;
        return true;
    }
    if (ev.type == GestureType::SWIPE_DOWN) {
        _textScrollLine -= visLines / 2;
        if (_textScrollLine < 0) _textScrollLine = 0;
        _dirty = true;
        return true;
    }
    if (ev.type != GestureType::TAP) return true;

    // Top bar: BACK (14..94), 1X/2X (256..318), DEL (326..396)
    if (hitRect(ev.x, ev.y, 12, 12, 84, 52)) {
        closeActiveNote();
        _view  = View::LIST;
        _dirty = true;
        return true;
    }
    if (hitRect(ev.x, ev.y, 256, 12, 64, 52)) {
        _textScale = (_textScale == 2) ? 1 : 2;
        _textScrollLine = 0;
        rebuildWrappedLines();
        _dirty = true;
        return true;
    }
    if (hitRect(ev.x, ev.y, 326, 12, 72, 52)) {
        _deleteTargetIdx = _activeNoteIdx;
        _confirmDelete   = true;
        _dirty           = true;
        return true;
    }

    // Bottom scroll bar: UP (18..126), DN (284..392)
    if (hitRect(ev.x, ev.y, 18, 440, 110, 50)) {
        _textScrollLine -= (visLines > 4 ? visLines - 2 : 3);
        if (_textScrollLine < 0) _textScrollLine = 0;
        _dirty = true;
        return true;
    }
    if (hitRect(ev.x, ev.y, 282, 440, 110, 50)) {
        _textScrollLine += (visLines > 4 ? visLines - 2 : 3);
        if (_textScrollLine > maxScroll) _textScrollLine = maxScroll;
        _dirty = true;
        return true;
    }
    return true;
}

bool NotesApp::handleImageViewerTouch(const TouchEvent &ev, HardwareManager &hw) {
    // Ensure drag-only is on for this gesture stream (pollTouch reads it next frame)
    hw.setTouchDragOnly(true);

    auto exitViewer = [this, &hw]() {
        hw.setTouchDragOnly(false);
        closeActiveNote();
        _view  = View::LIST;
        _dirty = true;
    };

    auto contentScrollable = [this]() {
        const float dispW = static_cast<float>(_imgW) * _imgZoom;
        const float dispH = static_cast<float>(_imgH) * _imgZoom;
        return (dispW > BoardConfig::SCREEN_WIDTH + 0.5f) ||
               (dispH > BoardConfig::SCREEN_HEIGHT + 0.5f);
    };

    // Real two-finger pinch needs separated contact points (filters CST92xx ghosts)
    auto isRealPinch = [](const TouchEvent &e) {
        if (e.fingers < 2) return false;
        const int pdx = abs(static_cast<int>(e.x2) - static_cast<int>(e.x));
        const int pdy = abs(static_cast<int>(e.y2) - static_cast<int>(e.y));
        return (pdx + pdy) >= 48;
    };

    auto beginOneFingerPan = [this](int16_t x, int16_t y) {
        _imgDragActive = true;
        _imgPanAtDownX = _imgPanX;
        _imgPanAtDownY = _imgPanY;
        _imgDownX = x;
        _imgDownY = y;
        _imgPinching = false;
    };

    auto applyOneFingerPanTo = [this](int16_t x, int16_t y) {
        // Absolute pan from finger-down — survives skipped DRAG samples
        _imgPanX = _imgPanAtDownX - static_cast<float>(x - _imgDownX);
        _imgPanY = _imgPanAtDownY - static_cast<float>(y - _imgDownY);
        clampImagePan();
        const int adx = abs(x - _imgDownX);
        const int ady = abs(y - _imgDownY);
        if (adx + ady > 3) _imgDidPanZoom = true;
        _dirty = true;
    };

    if (ev.type == GestureType::DRAG) {
        if (isRealPinch(ev)) {
            const float dx = static_cast<float>(ev.x2 - ev.x);
            const float dy = static_cast<float>(ev.y2 - ev.y);
            const float dist = std::max(16.0f, sqrtf(dx * dx + dy * dy));
            const float midX = (ev.x + ev.x2) * 0.5f;
            const float midY = (ev.y + ev.y2) * 0.5f;

            _imgDragActive = false;

            if (!_imgPinching) {
                _imgPinching = true;
                _imgPinchPrevDist = dist;
                _imgPinchPrevMidX = midX;
                _imgPinchPrevMidY = midY;
                return true;
            }

            const float factor = dist / _imgPinchPrevDist;
            if (factor > 0.01f && (factor < 0.985f || factor > 1.015f)) {
                applyImageZoomAt(_imgZoom * factor, midX, midY);
                _imgDidPanZoom = true;
                _dirty = true;
            }
            const float mdx = midX - _imgPinchPrevMidX;
            const float mdy = midY - _imgPinchPrevMidY;
            if (fabsf(mdx) > 0.5f || fabsf(mdy) > 0.5f) {
                _imgPanX -= mdx;
                _imgPanY -= mdy;
                clampImagePan();
                _imgDidPanZoom = true;
                _dirty = true;
            }
            _imgPinchPrevDist = dist;
            _imgPinchPrevMidX = midX;
            _imgPinchPrevMidY = midY;
            return true;
        }

        // One-finger pan (also ghost "2-finger" with coincident points)
        if (_imgPinching) {
            // Transition 2→1 finger: start a fresh one-finger pan here
            beginOneFingerPan(ev.x, ev.y);
            applyOneFingerPanTo(ev.x, ev.y);
            return true;
        }
        if (!_imgDragActive) {
            // Anchor to gesture start so early missed samples still pan correctly
            beginOneFingerPan(ev.startX, ev.startY);
            applyOneFingerPanTo(ev.x, ev.y);
            return true;
        }
        applyOneFingerPanTo(ev.x, ev.y);
        return true;
    }

    if (ev.type == GestureType::RELEASE) {
        const int dx = ev.x - ev.startX;
        const int dy = ev.y - ev.startY;
        const bool edgeStart = ev.startX < 40;
        const bool mostlyRight = dx >= 72 && abs(dx) > (abs(dy) * 5) / 4;
        if (edgeStart && mostlyRight && !_imgDidPanZoom) {
            exitViewer();
            return true;
        }
        if (_imgZoom <= 1.05f && !contentScrollable() &&
            dx >= 80 && abs(dx) > (abs(dy) * 5) / 4 && !_imgDidPanZoom) {
            exitViewer();
            return true;
        }
        _imgPinching   = false;
        _imgDragActive = false;
        return true;
    }

    // If swipe still arrives (drag-only lag): convert to pan, never exit on vertical
    if (ev.type == GestureType::SWIPE_UP || ev.type == GestureType::SWIPE_DOWN ||
        ev.type == GestureType::SWIPE_LEFT || ev.type == GestureType::SWIPE_RIGHT) {
        if (ev.type == GestureType::SWIPE_RIGHT &&
            ev.startX < 40 && _imgZoom <= 1.05f && !_imgDidPanZoom) {
            exitViewer();
            return true;
        }
        // Apply as a pan nudge from start→end
        if (!_imgDragActive) {
            beginOneFingerPan(ev.startX, ev.startY);
        }
        applyOneFingerPanTo(ev.x, ev.y);
        _imgDragActive = false;
        return true;
    }
    if (ev.type != GestureType::TAP) return true;

    _imgDragActive = false;
    _imgPinching   = false;

    if (_imgDidPanZoom) {
        _imgDidPanZoom = false;
        return true;
    }

    if (_imgShowHud && ev.y < 60) {
        if (ev.x < 100) {
            exitViewer();
            return true;
        }
        if (ev.x >= 150 && ev.x < 210) {
            applyImageZoomAt(_imgZoom / 1.35f,
                             BoardConfig::SCREEN_WIDTH * 0.5f,
                             BoardConfig::SCREEN_HEIGHT * 0.5f);
            _dirty = true;
            return true;
        }
        if (ev.x >= 210 && ev.x < 270) {
            applyImageZoomAt(_imgZoom * 1.35f,
                             BoardConfig::SCREEN_WIDTH * 0.5f,
                             BoardConfig::SCREEN_HEIGHT * 0.5f);
            _dirty = true;
            return true;
        }
        if (ev.x >= 320) {
            _deleteTargetIdx = _activeNoteIdx;
            _confirmDelete   = true;
            _dirty           = true;
            return true;
        }
    }

    // Double-tap toggles 1x / 2.5x around tap point
    const uint32_t now = millis();
    if (now - _imgLastTapMs < 320 &&
        abs(ev.x - _imgLastTapX) < 40 && abs(ev.y - _imgLastTapY) < 40) {
        _imgLastTapMs = 0;
        if (_imgZoom > 1.2f) {
            applyImageZoomAt(1.0f, ev.x, ev.y);
        } else {
            applyImageZoomAt(2.5f, ev.x, ev.y);
        }
        _dirty = true;
        return true;
    }
    _imgLastTapMs = now;
    _imgLastTapX  = ev.x;
    _imgLastTapY  = ev.y;

    _imgShowHud = !_imgShowHud;
    _dirty = true;
    return true;
}

bool NotesApp::handleComposerTouch(const TouchEvent &ev) {
    if (ev.type == GestureType::SWIPE_RIGHT) {
        if (_view == View::NEW_BODY) {
            _view = View::NEW_TITLE;
        } else {
            _view = View::LIST;
        }
        _dirty = true;
        return true;
    }
    if (ev.type != GestureType::TAP) return true;

    // Top bar: BACK (12..96), NEXT/SAVE (302..398)
    if (hitRect(ev.x, ev.y, 12, 12, 86, 48)) {
        if (_view == View::NEW_BODY) _view = View::NEW_TITLE;
        else                         _view = View::LIST;
        _dirty = true;
        return true;
    }
    if (hitRect(ev.x, ev.y, 300, 12, 98, 48)) {
        if (_view == View::NEW_TITLE) {
            _view = View::NEW_BODY;
        } else {
            const char *t = _draftTitleLen > 0 ? _draftTitle : "NOTE";
            saveTextNote(t, _draftBody);
            _view = View::LIST;
        }
        _dirty = true;
        return true;
    }

    char *dst     = (_view == View::NEW_TITLE) ? _draftTitle : _draftBody;
    size_t &len   = (_view == View::NEW_TITLE) ? _draftTitleLen : _draftBodyLen;
    size_t cap    = (_view == View::NEW_TITLE) ? sizeof(_draftTitle) : sizeof(_draftBody);

    // 3 rows x 11 keys (y=218, 282, 346; keyW=33, gap=3, startX=8, keyH=56)
    const char *(*grid)[11] = kKbRu;
    if (_kbPage == KbPage::LOWER)      grid = kKbLower;
    else if (_kbPage == KbPage::UPPER) grid = kKbUpper;
    else if (_kbPage == KbPage::SYM)   grid = kKbSym;

    for (int r = 0; r < 3; ++r) {
        int ky = 218 + r * 64;
        for (int c = 0; c < 11; ++c) {
            int kx = 8 + c * 36;
            if (hitRect(ev.x, ev.y, kx, ky, 34, 56)) {
                utf8Append(dst, len, cap, grid[r][c]);
                _dirty = true;
                return true;
            }
        }
    }

    // Utility row (y=414..476): MODE (8..106), SPACE (112..246), NL/- (252..318), DEL (324..402)
    if (hitRect(ev.x, ev.y, 8, 414, 98, 62)) {
        _kbPage = static_cast<KbPage>((static_cast<uint8_t>(_kbPage) + 1) % 4);
        _dirty = true;
        return true;
    }
    if (hitRect(ev.x, ev.y, 112, 414, 134, 62)) {
        utf8Append(dst, len, cap, " ");
        _dirty = true;
        return true;
    }
    if (hitRect(ev.x, ev.y, 252, 414, 66, 62)) {
        utf8Append(dst, len, cap, (_view == View::NEW_BODY) ? "\n" : "-");
        _dirty = true;
        return true;
    }
    if (hitRect(ev.x, ev.y, 324, 414, 78, 62)) {
        utf8PopBack(dst, len);
        _dirty = true;
        return true;
    }
    return true;
}

// =============================================================================
// Rendering (Strict Minimalist CGB Style)
// =============================================================================

void NotesApp::render(Canvas &c, const ColorTheme &theme) {
    switch (_view) {
        case View::LIST:       renderList(c, theme); break;
        case View::AP_PORTAL:  renderPortal(c, theme); break;
        case View::VIEW_TEXT:  renderTextViewer(c, theme); break;
        case View::VIEW_IMAGE: renderImageViewer(c, theme); break;
        case View::NEW_TITLE:
        case View::NEW_BODY:   renderComposer(c, theme); break;
    }

    if (_confirmDelete) {
        renderDeleteConfirm(c, theme);
    }
}

void NotesApp::renderList(Canvas &c, const ColorTheme &theme) {
    const uint16_t pri  = Canvas::rgb(theme.primary);
    const uint16_t mid  = Canvas::rgbScaled(theme.primary, 155);
    const uint16_t dim  = Canvas::rgbScaled(theme.primary, 75);
    const uint16_t dark = Canvas::rgbScaled(theme.primary, 24);

    // Status sub-bar
    char leftBuf[36], rightBuf[32];
    if (_loadPhase != LoadPhase::READY) {
        snprintf(leftBuf, sizeof(leftBuf), "LOADING%s", _portalActive ? " | AP ON" : "");
        snprintf(rightBuf, sizeof(rightBuf), "%s", storageBadge());
    } else {
        snprintf(leftBuf, sizeof(leftBuf), "%d NOTES%s", _noteCount, _portalActive ? " | AP ON" : "");
        snprintf(rightBuf, sizeof(rightBuf), "FREE %.1fMB", _freeMB);
    }
    c.drawText(20, 82, leftBuf, 2, mid, 1);
    c.drawTextRight(390, 82, rightBuf, 2, dim, 1);

    if (_loadPhase != LoadPhase::READY && _noteCount == 0) {
        c.drawChamferRect(28, 168, 354, 156, 12, 1, dim);
        c.drawTextCentered(205, 214, "READING STORAGE", 2, pri, 1);
        c.drawTextCentered(205, 250, "UI READY — PLEASE WAIT", 2, dim, 1);
        c.drawTextCentered(205, 282, SdManager::instance().statusLabel(), 1, dim, 1);
    } else if (_noteCount == 0) {
        c.drawChamferRect(28, 168, 354, 156, 12, 1, dim);
        c.drawTextCentered(205, 214, "NO CHEAT SHEETS", 2, pri, 1);
        c.drawTextCentered(205, 250, "TAP + NEW OR WI-FI AP", 2, dim, 1);
        c.drawTextCentered(205, 282, "TO UPLOAD FROM PHONE", 1, dim, 1);
    } else {
        int startIdx = _listPage * kRowsPerPage;
        for (int r = 0; r < kRowsPerPage; ++r) {
            int idx = startIdx + r;
            if (idx >= _noteCount) break;
            const NoteMeta &m = _notes[idx];
            int ry = 112 + r * 62;

            c.fillChamferRect(18, ry, 374, 56, 7, dark);
            c.drawChamferRect(18, ry, 374, 56, 7, 1, dim);

            // [TXT] or [PIC] photo marker
            const char *tag = (m.type == NoteType::IMAGE) ? "PIC" : "TXT";
            c.drawChamferRect(28, ry + 13, 52, 30, 4, 1, pri);
            c.drawTextCentered(54, ry + 21, tag, 2, pri, 1);
            if (m.type == NoteType::IMAGE) {
                // Small filled corner tick so photo notes read at a glance
                c.fillRect(28, ry + 13, 8, 8, pri);
            }

            // Truncate UTF-8 title cleanly to ~19 codepoints for scale=2
            char trunc[64];
            size_t bi = 0;
            int cps = 0;
            const char *p = m.title;
            while (*p && cps < 19) {
                size_t cl = utf8CharLen(static_cast<uint8_t>(*p));
                if (bi + cl >= sizeof(trunc) - 1) break;
                memcpy(trunc + bi, p, cl);
                bi += cl;
                p += cl;
                ++cps;
            }
            trunc[bi] = '\0';
            c.drawText(90, ry + 21, trunc, 2, pri, 1);

            // Subtle delete 'X' zone on right
            c.drawVLine(344, ry + 10, 36, dim);
            c.drawTextCentered(368, ry + 21, "X", 2, mid, 1);
        }
    }

    // Bottom action bar (y=432..486)
    c.fillChamferRect(18, 432, 124, 54, 7, pri);
    c.drawTextCentered(80, 452, "+ NEW", 2, 0x0000, 1);

    if (_portalActive) {
        c.fillChamferRect(148, 432, 156, 54, 7, pri);
        c.drawTextCentered(226, 452, "AP: ON", 2, 0x0000, 1);
    } else {
        c.fillChamferRect(148, 432, 156, 54, 7, dark);
        c.drawChamferRect(148, 432, 156, 54, 7, 1, pri);
        c.drawTextCentered(226, 452, "WI-FI AP", 2, pri, 1);
    }

    int totalPages = (_noteCount > 0) ? ((_noteCount - 1) / kRowsPerPage + 1) : 1;
    char pgBuf[16];
    snprintf(pgBuf, sizeof(pgBuf), "%d/%d", _listPage + 1, totalPages);
    c.fillChamferRect(310, 432, 82, 54, 7, dark);
    c.drawChamferRect(310, 432, 82, 54, 7, 1, dim);
    c.drawTextCentered(351, 452, pgBuf, 2, mid, 1);
}

void NotesApp::renderPortal(Canvas &c, const ColorTheme &theme) {
    const uint16_t pri  = Canvas::rgb(theme.primary);
    const uint16_t mid  = Canvas::rgbScaled(theme.primary, 165);
    const uint16_t dim  = Canvas::rgbScaled(theme.primary, 80);
    const uint16_t dark = Canvas::rgbScaled(theme.primary, 24);

    c.fillChamferRect(20, 92, 370, 314, 12, dark);
    c.drawChamferRect(20, 92, 370, 314, 12, 2, pri);

    c.drawTextCentered(205, 114, "WI-FI PORTAL ACTIVE", 2, pri, 1);
    c.drawHLine(44, 144, 322, dim);

    c.drawText(38, 164, "SSID", 2, dim, 1);
    c.drawTextRight(372, 164, kApSsid, 2, pri, 1);

    c.drawText(38, 198, "SECURITY", 2, dim, 1);
    c.drawTextRight(372, 198, "OPEN", 2, mid, 1);

    c.drawText(38, 232, "URL", 2, dim, 1);
    c.drawTextRight(372, 232, "192.168.4.1/?v=4", 2, pri, 1);

    char cliBuf[16];
    snprintf(cliBuf, sizeof(cliBuf), "%d", WiFi.softAPgetStationNum());
    c.drawText(38, 266, "CLIENTS", 2, dim, 1);
    c.drawTextRight(372, 266, cliBuf, 2, pri, 1);

    char stBuf[32];
    snprintf(stBuf, sizeof(stBuf), "%s %.1fMB", storageBadge(), _freeMB);
    c.drawText(38, 300, "STORAGE", 2, dim, 1);
    c.drawTextRight(372, 300, stBuf, 2, mid, 1);

    c.drawHLine(44, 336, 322, dim);
    c.drawTextCentered(205, 350, "OPEN URL IN CHROME", 2, mid, 1);
    c.drawTextCentered(205, 376, "CAPTIVE SHEET BLOCKS PHOTOS", 1, dim, 1);

    // Bottom buttons
    c.fillChamferRect(20, 426, 178, 56, 8, dark);
    c.drawChamferRect(20, 426, 178, 56, 8, 1, pri);
    c.drawTextCentered(109, 447, "NOTES LIST", 2, pri, 1);

    c.fillChamferRect(212, 426, 178, 56, 8, pri);
    c.drawTextCentered(301, 447, "STOP AP", 2, 0x0000, 1);
}

void NotesApp::renderTextViewer(Canvas &c, const ColorTheme &theme) {
    const uint16_t pri  = Canvas::rgb(theme.primary);
    const uint16_t mid  = Canvas::rgbScaled(theme.primary, 155);
    const uint16_t dim  = Canvas::rgbScaled(theme.primary, 75);
    const uint16_t dark = Canvas::rgbScaled(theme.primary, 24);

    // Top bar
    c.fillChamferRect(12, 14, 82, 46, 6, dark);
    c.drawChamferRect(12, 14, 82, 46, 6, 1, dim);
    c.drawTextCentered(53, 30, "BACK", 2, pri, 1);

    // Short title in center
    char shortT[32];
    size_t bi = 0;
    int cps = 0;
    const char *p = _activeTitle;
    while (*p && cps < 12) {
        size_t cl = utf8CharLen(static_cast<uint8_t>(*p));
        if (bi + cl >= sizeof(shortT) - 1) break;
        memcpy(shortT + bi, p, cl);
        bi += cl;
        p += cl;
        ++cps;
    }
    shortT[bi] = '\0';
    c.drawTextCentered(176, 30, shortT, 2, pri, 1);

    c.fillChamferRect(258, 14, 60, 46, 6, dark);
    c.drawChamferRect(258, 14, 60, 46, 6, 1, pri);
    c.drawTextCentered(288, 30, _textScale == 2 ? "2X" : "1X", 2, pri, 1);

    c.fillChamferRect(326, 14, 72, 46, 6, dark);
    c.drawChamferRect(326, 14, 72, 46, 6, 1, dim);
    c.drawTextCentered(362, 30, "DEL", 2, mid, 1);

    c.drawHLine(16, 68, 378, dim);

    // Wrapped text viewport (y=78..430)
    const int lineH    = (_textScale == 2) ? 24 : 12;
    const int visLines = (_textScale == 2) ? 14 : 28;
    char lineBuf[192];

    if (_wrapLineCount == 0) {
        c.drawTextCentered(205, 220, "(EMPTY NOTE)", 2, dim, 1);
    } else {
        for (int row = 0; row < visLines; ++row) {
            int li = _textScrollLine + row;
            if (li >= _wrapLineCount) break;
            size_t len = _lineLens[li];
            if (len >= sizeof(lineBuf)) len = sizeof(lineBuf) - 1;
            memcpy(lineBuf, _textBuf + _lineStarts[li], len);
            lineBuf[len] = '\0';
            c.drawText(18, 78 + row * lineH, lineBuf, _textScale, pri, 1);
        }
    }

    // Bottom scroll bar
    c.drawHLine(16, 434, 378, dim);
    c.fillChamferRect(18, 442, 110, 46, 6, dark);
    c.drawChamferRect(18, 442, 110, 46, 6, 1, dim);
    c.drawTextCentered(73, 458, "UP", 2, pri, 1);

    char posBuf[24];
    int shownEnd = _textScrollLine + visLines;
    if (shownEnd > _wrapLineCount) shownEnd = _wrapLineCount;
    snprintf(posBuf, sizeof(posBuf), "%d-%d/%d",
             _wrapLineCount > 0 ? (_textScrollLine + 1) : 0,
             shownEnd, _wrapLineCount);
    c.drawTextCentered(205, 458, posBuf, 2, mid, 1);

    c.fillChamferRect(282, 442, 110, 46, 6, dark);
    c.drawChamferRect(282, 442, 110, 46, 6, 1, dim);
    c.drawTextCentered(337, 458, "DN", 2, pri, 1);
}

void NotesApp::renderImageViewer(Canvas &c, const ColorTheme &theme) {
    const uint16_t pri  = Canvas::rgb(theme.primary);
    const uint16_t dim  = Canvas::rgbScaled(theme.primary, 80);
    const uint16_t mid  = Canvas::rgbScaled(theme.primary, 160);

    c.clear(0x0000);

    if (_imgBuf && _imgW > 0 && _imgH > 0) {
        // Always honor panX/panY (old 1x fast-path forced srcY0=0 when image fit → pan felt dead)
        const int scrW = c.width();
        const int scrH = c.height();
        const float z = (_imgZoom < 0.01f) ? 1.0f : _imgZoom;
        const float invZ = 1.0f / z;
        const float dispW = static_cast<float>(_imgW) * z;
        const float dispH = static_cast<float>(_imgH) * z;

        // Letterbox offset when content smaller than screen (centered, pan stays 0 via clamp)
        float originX = _imgPanX;
        float originY = _imgPanY;
        if (dispW < static_cast<float>(scrW)) {
            originX = -0.5f * (static_cast<float>(scrW) - dispW);
        }
        if (dispH < static_cast<float>(scrH)) {
            originY = -0.5f * (static_cast<float>(scrH) - dispH);
        }

        uint16_t row[410];
        for (int y = 0; y < scrH; ++y) {
            const float srcYf = (originY + static_cast<float>(y)) * invZ;
            const int srcY = static_cast<int>(srcYf);
            if (srcY < 0 || srcY >= _imgH) {
                memset(row, 0, sizeof(uint16_t) * static_cast<size_t>(scrW));
                c.blitRgb565Row(0, y, row, scrW);
                continue;
            }
            const uint16_t *srcRow = _imgBuf + static_cast<size_t>(srcY) * _imgW;
            if (z <= 1.001f && originX >= 0.0f &&
                static_cast<int>(originX + 0.5f) == 0 && _imgW <= scrW &&
                fabsf(originX - static_cast<float>(static_cast<int>(originX))) < 0.01f) {
                // Integer 1x blit when fully pixel-aligned
                const int dstX = (scrW > _imgW) ? ((scrW - _imgW) / 2) : 0;
                memset(row, 0, sizeof(uint16_t) * static_cast<size_t>(scrW));
                memcpy(row + dstX, srcRow, static_cast<size_t>(_imgW) * 2u);
                c.blitRgb565Row(0, y, row, scrW);
            } else {
                for (int x = 0; x < scrW; ++x) {
                    const int srcX = static_cast<int>((originX + static_cast<float>(x)) * invZ);
                    row[x] = (srcX >= 0 && srcX < _imgW) ? srcRow[srcX] : 0;
                }
                c.blitRgb565Row(0, y, row, scrW);
            }
        }
    }

    if (_imgShowHud) {
        c.fillRect(0, 0, c.width(), 56, 0x0000);
        c.drawHLine(0, 56, c.width(), dim);

        c.drawChamferRect(12, 10, 82, 38, 5, 1, pri);
        c.drawTextCentered(53, 22, "BACK", 2, pri, 1);

        c.drawChamferRect(150, 10, 54, 38, 5, 1, mid);
        c.drawTextCentered(177, 22, "-", 2, pri, 1);
        c.drawChamferRect(210, 10, 54, 38, 5, 1, mid);
        c.drawTextCentered(237, 22, "+", 2, pri, 1);

        c.drawChamferRect(326, 10, 72, 38, 5, 1, pri);
        c.drawTextCentered(362, 22, "DEL", 2, pri, 1);

        char hud[32];
        snprintf(hud, sizeof(hud), "%.1fX DRAG/PINCH", static_cast<double>(_imgZoom));
        c.fillRect(90, 474, 230, 24, 0x0000);
        c.drawTextCentered(205, 479, hud, 2, pri, 1);
    }
}

void NotesApp::renderComposer(Canvas &c, const ColorTheme &theme) {
    const uint16_t pri  = Canvas::rgb(theme.primary);
    const uint16_t mid  = Canvas::rgbScaled(theme.primary, 155);
    const uint16_t dim  = Canvas::rgbScaled(theme.primary, 75);
    const uint16_t dark = Canvas::rgbScaled(theme.primary, 26);

    const bool isTitle = (_view == View::NEW_TITLE);

    // Top bar
    c.fillChamferRect(12, 12, 84, 46, 6, dark);
    c.drawChamferRect(12, 12, 84, 46, 6, 1, dim);
    c.drawTextCentered(54, 28, "BACK", 2, pri, 1);

    c.drawTextCentered(198, 28, isTitle ? "NEW TITLE" : "NEW TEXT", 2, pri, 1);

    c.fillChamferRect(302, 12, 96, 46, 6, pri);
    c.drawTextCentered(350, 28, isTitle ? "NEXT" : "SAVE", 2, 0x0000, 1);

    // Preview input box (y=70..204)
    c.fillChamferRect(14, 70, 382, 134, 8, dark);
    c.drawChamferRect(14, 70, 382, 134, 8, 1, pri);

    const char *src = isTitle ? _draftTitle : _draftBody;
    size_t srcLen   = isTitle ? _draftTitleLen : _draftBodyLen;

    // Show last ~3 lines of text with trailing '_' cursor
    char lines[4][80] = {};
    int curL = 0;
    int col  = 0;
    size_t bi = 0;
    for (size_t i = 0; i < srcLen;) {
        char ch = src[i];
        if (ch == '\n') {
            lines[curL][bi] = '\0';
            if (curL < 3) { ++curL; }
            else {
                memcpy(lines[0], lines[1], sizeof(lines[0]));
                memcpy(lines[1], lines[2], sizeof(lines[0]));
                memcpy(lines[2], lines[3], sizeof(lines[0]));
                lines[3][0] = '\0';
            }
            col = 0; bi = 0; ++i;
            continue;
        }
        size_t cl = utf8CharLen(static_cast<uint8_t>(ch));
        if (i + cl > srcLen) cl = srcLen - i;
        if (col >= 28 || bi + cl >= sizeof(lines[0]) - 2) {
            lines[curL][bi] = '\0';
            if (curL < 3) { ++curL; }
            else {
                memcpy(lines[0], lines[1], sizeof(lines[0]));
                memcpy(lines[1], lines[2], sizeof(lines[0]));
                memcpy(lines[2], lines[3], sizeof(lines[0]));
                lines[3][0] = '\0';
            }
            col = 0; bi = 0;
        }
        memcpy(lines[curL] + bi, src + i, cl);
        bi += cl;
        i += cl;
        ++col;
    }
    if (bi + 1 < sizeof(lines[0])) {
        lines[curL][bi++] = '_';
    }
    lines[curL][bi] = '\0';

    for (int l = 0; l <= curL && l < 4; ++l) {
        c.drawText(26, 84 + l * 28, lines[l], 2, pri, 1);
    }

    // Keyboard 3 rows x 11 keys
    const char *(*grid)[11] = kKbRu;
    const char *modeLabel   = "АБВ";
    if (_kbPage == KbPage::LOWER)      { grid = kKbLower; modeLabel = "ABC"; }
    else if (_kbPage == KbPage::UPPER) { grid = kKbUpper; modeLabel = "CAP"; }
    else if (_kbPage == KbPage::SYM)   { grid = kKbSym;   modeLabel = "123"; }

    for (int r = 0; r < 3; ++r) {
        int ky = 218 + r * 64;
        for (int colIdx = 0; colIdx < 11; ++colIdx) {
            int kx = 8 + colIdx * 36;
            c.fillChamferRect(kx, ky, 34, 56, 4, dark);
            c.drawChamferRect(kx, ky, 34, 56, 4, 1, dim);
            c.drawTextCentered(kx + 17, ky + 21, grid[r][colIdx], 2, pri, 1);
        }
    }

    // Bottom utility row (y=414..476)
    c.fillChamferRect(8, 414, 98, 62, 6, dark);
    c.drawChamferRect(8, 414, 98, 62, 6, 1, pri);
    c.drawTextCentered(57, 438, modeLabel, 2, pri, 1);

    c.fillChamferRect(112, 414, 134, 62, 6, dark);
    c.drawChamferRect(112, 414, 134, 62, 6, 1, dim);
    c.drawTextCentered(179, 438, "SPACE", 2, mid, 1);

    c.fillChamferRect(252, 414, 66, 62, 6, dark);
    c.drawChamferRect(252, 414, 66, 62, 6, 1, dim);
    c.drawTextCentered(285, 438, isTitle ? "-" : "NL", 2, mid, 1);

    c.fillChamferRect(324, 414, 78, 62, 6, dark);
    c.drawChamferRect(324, 414, 78, 62, 6, 1, pri);
    c.drawTextCentered(363, 438, "DEL", 2, pri, 1);
}

void NotesApp::renderDeleteConfirm(Canvas &c, const ColorTheme &theme) {
    const uint16_t pri = Canvas::rgb(theme.primary);
    const uint16_t dim = Canvas::rgbScaled(theme.primary, 85);

    c.fillChamferRect(44, 174, 322, 168, 12, 0x0000);
    c.drawChamferRect(44, 174, 322, 168, 12, 2, pri);

    c.drawTextCentered(205, 206, "DELETE NOTE?", 2, pri, 1);
    if (_deleteTargetIdx >= 0 && _deleteTargetIdx < _noteCount) {
        char t[28];
        size_t bi = 0;
        int cps = 0;
        const char *p = _notes[_deleteTargetIdx].title;
        while (*p && cps < 16) {
            size_t cl = utf8CharLen(static_cast<uint8_t>(*p));
            if (bi + cl >= sizeof(t) - 1) break;
            memcpy(t + bi, p, cl);
            bi += cl;
            p += cl;
            ++cps;
        }
        t[bi] = '\0';
        c.drawTextCentered(205, 236, t, 2, dim, 1);
    }

    c.fillChamferRect(66, 268, 130, 50, 7, pri);
    c.drawTextCentered(131, 286, "YES", 2, 0x0000, 1);

    c.drawChamferRect(214, 268, 130, 50, 7, 1, pri);
    c.drawTextCentered(279, 286, "NO", 2, pri, 1);
}

// =============================================================================
// Serial Self-Test (`NOTESTEST`)
// =============================================================================

void NotesApp::runSelfTest(HardwareManager &hw) {
    Serial.println("=== NOTES SELF-TEST START ===");
    SdManager &sd = SdManager::instance();
    sd.requestMount(hw);
    uint32_t t0 = millis();
    while (sd.isBusy() && (millis() - t0) < 8000) {
        sd.pump(hw);
        delay(10);
        yield();
    }
    bool mOk = syncFromSdManager();
    if (mOk) refreshList();
    Serial.printf("[TEST] Mount: %s | Backend: %s | Free: %.2f / %.2f MB\n",
                  mOk ? "OK" : "FAIL", storageBadge(), _freeMB, _totalMB);

    char testId[20] = {};
    const char *sampleTitle = "Тест Физика №1";
    const char *sampleBody  = "E = m * c^2\nF = m * a\nСкорость света: 3×10^8 м/с";
    bool sOk = saveTextNote(sampleTitle, sampleBody, testId, sizeof(testId));
    Serial.printf("[TEST] Save UTF-8 Cyrillic note: %s (id=%s, count=%d)\n",
                  sOk ? "OK" : "FAIL", testId, _noteCount);

    // Verify reading back the saved note
    bool rOk = false;
    for (int i = 0; i < _noteCount; ++i) {
        if (strcmp(_notes[i].id, testId) == 0) {
            rOk = (strcmp(_notes[i].title, sampleTitle) == 0);
            break;
        }
    }
    Serial.printf("[TEST] Readback title match: %s\n", rOk ? "OK" : "FAIL");

    // Delete sample note so flash/SD stays clean
    bool dOk = deleteNoteById(testId);
    Serial.printf("[TEST] Delete cleanup: %s (remaining=%d)\n", dOk ? "OK" : "FAIL", _noteCount);

    // Verify SoftAP + DNS + WebServer start/stop cleanly
    bool apStart = startPortal();
    Serial.printf("[TEST] Portal SoftAP start: %s (SSID=%s IP=%s)\n",
                  apStart ? "OK" : "FAIL", kApSsid, WiFi.softAPIP().toString().c_str());
    delay(250);
    _dns.processNextRequest();
    _web.handleClient();
    stopPortal();
    Serial.printf("[TEST] Portal SoftAP stop: OK (active=%d)\n", _portalActive ? 1 : 0);

    sd.releaseForRadio(hw);
    _storageMounted = false;
    _fs = nullptr;
    _storage = StorageKind::NONE;
    Serial.println("=== NOTES SELF-TEST DONE ===");
}
