#include "NotesApp.h"
#include "../../hw/BoardConfig.h"
#include "../../hw/SdManager.h"

#include <Arduino.h>
#include <LittleFS.h>
#include <SD.h>
#include <SPI.h>
#include <WiFi.h>
#include <esp_heap_caps.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <algorithm>

namespace {

static constexpr const char *kNotesDir = "/cgb_notes";
static constexpr const char *kApSsid   = "CGB-WATCH";
static constexpr int kRowsPerPage      = 5;
static constexpr size_t kMaxTextRead   = 16384;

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

// Minimalist CGB-styled Captive Portal HTML stored in flash (PROGMEM)
static const char kPortalHtml[] PROGMEM = R"rawliteral(<!DOCTYPE html>
<html lang="ru">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1,maximum-scale=1">
<title>CGB NOTES</title>
<style>
*{box-sizing:border-box;margin:0;padding:0}
body{background:#000;color:#fff;font-family:ui-monospace,SFMono-Regular,Menlo,Consolas,monospace;padding:18px 14px 40px;max-width:520px;margin:0 auto;letter-spacing:.03em}
.hdr{display:flex;flex-direction:column;align-items:center;padding:8px 0 18px;border-bottom:1px solid #333;margin-bottom:18px}
.logo{width:210px;height:auto;display:block;margin-bottom:10px}
.sub{font-size:11px;color:#999;letter-spacing:.18em;text-transform:uppercase}
.stat{display:flex;justify-content:space-between;align-items:center;border:1px solid #444;padding:10px 12px;margin-bottom:16px;font-size:12px;clip-path:polygon(8px 0,100% 0,100% calc(100% - 8px),calc(100% - 8px) 100%,0 100%,0 8px)}
.card{border:1px solid #fff;padding:14px;margin-bottom:16px;background:#000;clip-path:polygon(10px 0,100% 0,100% calc(100% - 10px),calc(100% - 10px) 100%,0 100%,0 10px)}
h2{font-size:13px;letter-spacing:.14em;margin-bottom:12px;text-transform:uppercase;border-bottom:1px solid #2a2a2a;padding-bottom:7px}
label{display:block;font-size:11px;color:#aaa;margin:8px 0 4px;text-transform:uppercase;letter-spacing:.1em}
input[type=text],textarea,input[type=file]{width:100%;background:#000;color:#fff;border:1px solid #666;padding:10px;font-family:inherit;font-size:14px;outline:none}
input[type=text]:focus,textarea:focus{border-color:#fff}
textarea{min-height:110px;resize:vertical}
.btn{display:inline-block;width:100%;margin-top:12px;background:#fff;color:#000;border:1px solid #fff;padding:12px;font-family:inherit;font-size:13px;font-weight:700;letter-spacing:.14em;text-transform:uppercase;cursor:pointer;clip-path:polygon(8px 0,100% 0,100% calc(100% - 8px),calc(100% - 8px) 100%,0 100%,0 8px)}
.btn:active{background:#ccc}
.btn:disabled{opacity:.45;cursor:default}
.btn-del{width:auto;margin:0;padding:6px 10px;font-size:11px;background:#000;color:#fff;border:1px solid #fff;clip-path:none}
.btn-del:active{background:#fff;color:#000}
.msg{margin-top:8px;font-size:12px;color:#ccc;min-height:16px}
.row{display:flex;align-items:center;justify-content:space-between;gap:10px;border:1px solid #333;padding:10px;margin-bottom:8px}
.meta{min-width:0;flex:1}
.tag{display:inline-block;border:1px solid #fff;padding:1px 5px;font-size:10px;margin-right:6px;vertical-align:middle}
.ttl{font-size:13px;word-break:break-word;vertical-align:middle}
.sz{font-size:11px;color:#888;margin-top:3px}
.prev{width:100%;max-height:220px;object-fit:contain;border:1px solid #333;margin-top:8px;display:none;background:#000}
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

<div class="stat">
  <span id="stStore">STORAGE: ...</span>
  <span id="stFree">-- MB FREE</span>
</div>

<div class="card">
  <h2>+ ADD TEXT CHEAT SHEET</h2>
  <label for="tTitle">TITLE (RU / EN)</label>
  <input id="tTitle" type="text" maxlength="56" placeholder="Формулы физика / Notes">
  <label for="tBody">TEXT</label>
  <textarea id="tBody" placeholder="Введите текст шпаргалки..."></textarea>
  <button class="btn" id="btnText" onclick="saveText()">SAVE TEXT</button>
  <div class="msg" id="mText"></div>
</div>

<div class="card">
  <h2>+ ADD IMAGE CHEAT SHEET</h2>
  <label for="iTitle">TITLE (RU / EN)</label>
  <input id="iTitle" type="text" maxlength="56" placeholder="Таблица / Фото">
  <label for="iFile">IMAGE (AUTO 410PX WIDE RGB565)</label>
  <input id="iFile" type="file" accept="image/*" onchange="previewImg()">
  <img id="iPrev" class="prev" alt="">
  <button class="btn" id="btnImg" onclick="uploadImg()">UPLOAD IMAGE</button>
  <div class="msg" id="mImg"></div>
</div>

<div class="card">
  <h2>SAVED NOTES (<span id="nCnt">0</span>)</h2>
  <div id="list">LOADING...</div>
</div>

<script>
const $=id=>document.getElementById(id);
function esc(s){return (s||'').replace(/[&<>"]/g,c=>({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;'}[c]));}

async function loadList(){
  try{
    const r=await fetch('/api/list');
    const d=await r.json();
    $('stStore').textContent='STORAGE: '+(d.storage==='SD'?'SD CARD':'INTERNAL FLASH');
    $('stFree').textContent=d.freeMB.toFixed(1)+' / '+d.totalMB.toFixed(1)+' MB FREE';
    $('nCnt').textContent=d.notes.length;
    if(!d.notes.length){$('list').innerHTML='<div style="color:#777;font-size:12px">EMPTY</div>';return;}
    $('list').innerHTML=d.notes.map(n=>
      '<div class="row"><div class="meta"><span class="tag">'+esc(n.type)+'</span><span class="ttl">'+esc(n.title)+'</span>'+
      '<div class="sz">'+(n.size/1024).toFixed(1)+' KB'+(n.type==='IMG'?' • '+n.w+'x'+n.h:'')+'</div></div>'+
      '<button class="btn btn-del" onclick="delNote(\''+esc(n.id)+'\')">DELETE</button></div>'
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

function previewImg(){
  const f=$('iFile').files[0];
  if(!f){$('iPrev').style.display='none';return;}
  if(!$('iTitle').value.trim()){$('iTitle').value=f.name.replace(/\.[^.]+$/,'').slice(0,48);}
  const u=URL.createObjectURL(f);
  $('iPrev').src=u;$('iPrev').style.display='block';
}

async function uploadImg(){
  const f=$('iFile').files[0];
  if(!f){$('mImg').textContent='SELECT AN IMAGE FIRST';return;}
  const title=($('iTitle').value.trim()||f.name.replace(/\.[^.]+$/,'')||'IMAGE').slice(0,56);
  $('btnImg').disabled=true;$('mImg').textContent='CONVERTING TO RGB565...';
  try{
    const img=await new Promise((res,rej)=>{
      const im=new Image();
      im.onload=()=>res(im);
      im.onerror=()=>rej(new Error('BAD IMAGE'));
      im.src=URL.createObjectURL(f);
    });
    const w=410;
    const h=Math.min(1200,Math.max(16,Math.round(img.height*(w/img.width))));
    const cv=document.createElement('canvas');
    cv.width=w;cv.height=h;
    const ctx=cv.getContext('2d');
    ctx.fillStyle='#000';ctx.fillRect(0,0,w,h);
    ctx.imageSmoothingEnabled=true;
    ctx.imageSmoothingQuality='high';
    ctx.drawImage(img,0,0,w,h);
    const rgba=ctx.getImageData(0,0,w,h).data;
    const bin=new Uint8Array(w*h*2);
    for(let i=0,o=0;i<rgba.length;i+=4){
      const c=((rgba[i]&0xF8)<<8)|((rgba[i+1]&0xFC)<<3)|(rgba[i+2]>>3);
      bin[o++]=(c>>8)&0xFF;
      bin[o++]=c&0xFF;
    }
    $('mImg').textContent='UPLOADING '+w+'x'+h+' ('+Math.round(bin.length/1024)+' KB)...';
    const form=new FormData();
    form.append('file',new Blob([bin],{type:'application/octet-stream'}),'img.rgb565');
    const url='/api/add_image?title='+encodeURIComponent(title)+'&w='+w+'&h='+h;
    const r=await fetch(url,{method:'POST',body:form});
    if(!r.ok)throw new Error(await r.text());
    $('iTitle').value='';$('iFile').value='';$('iPrev').style.display='none';
    $('mImg').textContent='IMAGE SAVED ('+w+'x'+h+')';
    await loadList();
  }catch(e){$('mImg').textContent='ERR: '+e.message;}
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
    _imgScrollY    = 0;
    _activeNoteIdx = -1;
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

        _imgW       = hdr.width;
        _imgH       = hdr.height;
        _imgScrollY = 0;
        _imgShowHud = true;
        _view       = View::VIEW_IMAGE;
        _dirty      = true;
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
    _web.sendHeader("Location", "http://192.168.4.1/", true);
    _web.send(302, "text/plain", "");
}

void NotesApp::handleHttpRoot() {
    _web.send_P(200, "text/html; charset=utf-8", kPortalHtml);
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

        int w = _web.arg("w").toInt();
        int h = _web.arg("h").toInt();
        String title = _web.arg("title");
        title.trim();
        if (title.length() == 0) title = "IMAGE";

        if (!_fs || w <= 0 || w > 410 || h <= 0 || h > 1200) {
            return;
        }

        generateNoteId(_uploadId, sizeof(_uploadId));
        char path[64];
        snprintf(path, sizeof(path), "%s/%s.cgbimg", kNotesDir, _uploadId);

        _uploadFile = _fs->open(path, FILE_WRITE);
        if (!_uploadFile) return;

        CgbImgHeader hdr = {};
        memcpy(hdr.magic, "CGBI", 4);
        hdr.width    = static_cast<uint16_t>(w);
        hdr.height   = static_cast<uint16_t>(h);
        hdr.reserved = 0;
        strncpy(hdr.title, title.c_str(), sizeof(hdr.title) - 1);

        if (_uploadFile.write(reinterpret_cast<const uint8_t *>(&hdr), sizeof(hdr)) == sizeof(hdr)) {
            _uploadExpected = static_cast<uint32_t>(w) * static_cast<uint32_t>(h) * 2u;
            _uploadOk       = true;
        } else {
            _uploadFile.close();
            _fs->remove(path);
        }
    } else if (up.status == UPLOAD_FILE_WRITE) {
        if (_uploadOk && _uploadFile) {
            size_t toWrite = up.currentSize;
            if (_uploadWritten + toWrite > _uploadExpected) {
                toWrite = (_uploadExpected > _uploadWritten) ? (_uploadExpected - _uploadWritten) : 0;
            }
            if (toWrite > 0) {
                size_t wrote = _uploadFile.write(up.buf, toWrite);
                _uploadWritten += wrote;
                if (wrote != toWrite) {
                    _uploadOk = false;
                }
            }
        }
    } else if (up.status == UPLOAD_FILE_END || up.status == UPLOAD_FILE_ABORTED) {
        if (_uploadFile) {
            _uploadFile.close();
        }
        if (up.status == UPLOAD_FILE_ABORTED || !_uploadOk || _uploadWritten < _uploadExpected) {
            if (_fs && isSafeId(_uploadId)) {
                char path[64];
                snprintf(path, sizeof(path), "%s/%s.cgbimg", kNotesDir, _uploadId);
                _fs->remove(path);
            }
            _uploadOk = false;
        }
    }
}

void NotesApp::handleHttpAddImageDone() {
    if (_uploadOk) {
        SdManager::instance().markNotesChanged();
        refreshList();
        _web.send(200, "application/json", "{\"ok\":true}");
    } else {
        _web.send(500, "text/plain", "IMAGE UPLOAD FAILED");
    }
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
    (void)hw;
    stopPortal();
    closeActiveNote();
    _confirmDelete = false;
    // Keep SD mounted for fast re-entry + SD widgets. Radio apps / idle sleep
    // call SdManager::releaseForRadio() to free the shared SPI bus.
    _loadPhase = LoadPhase::READY;
}

void NotesApp::update(HardwareManager &hw) {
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
    if (_confirmDelete) {
        return handleDeleteConfirmTouch(ev);
    }

    switch (_view) {
        case View::LIST:       return handleListTouch(ev, hw);
        case View::AP_PORTAL:  return handlePortalTouch(ev, hw);
        case View::VIEW_TEXT:  return handleTextViewerTouch(ev);
        case View::VIEW_IMAGE: return handleImageViewerTouch(ev);
        case View::NEW_TITLE:
        case View::NEW_BODY:   return handleComposerTouch(ev);
    }
    return false;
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

bool NotesApp::handleImageViewerTouch(const TouchEvent &ev) {
    const int maxScroll = (_imgH > 502) ? (_imgH - 502) : 0;

    if (ev.type == GestureType::SWIPE_RIGHT) {
        closeActiveNote();
        _view  = View::LIST;
        _dirty = true;
        return true;
    }
    if (ev.type == GestureType::SWIPE_UP) {
        _imgScrollY += 180;
        if (_imgScrollY > maxScroll) _imgScrollY = maxScroll;
        _dirty = true;
        return true;
    }
    if (ev.type == GestureType::SWIPE_DOWN) {
        _imgScrollY -= 180;
        if (_imgScrollY < 0) _imgScrollY = 0;
        _dirty = true;
        return true;
    }
    if (ev.type != GestureType::TAP) return true;

    if (_imgShowHud && ev.y < 60) {
        if (ev.x < 100) {
            closeActiveNote();
            _view  = View::LIST;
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

    // Tap anywhere else toggles clean unobstructed full-bleed viewing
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

            // [TXT] or [IMG] badge
            const char *tag = (m.type == NoteType::IMAGE) ? "IMG" : "TXT";
            c.drawChamferRect(28, ry + 13, 52, 30, 4, 1, pri);
            c.drawTextCentered(54, ry + 21, tag, 2, pri, 1);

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
    c.drawTextRight(372, 232, "192.168.4.1", 2, pri, 1);

    char cliBuf[16];
    snprintf(cliBuf, sizeof(cliBuf), "%d", WiFi.softAPgetStationNum());
    c.drawText(38, 266, "CLIENTS", 2, dim, 1);
    c.drawTextRight(372, 266, cliBuf, 2, pri, 1);

    char stBuf[32];
    snprintf(stBuf, sizeof(stBuf), "%s %.1fMB", storageBadge(), _freeMB);
    c.drawText(38, 300, "STORAGE", 2, dim, 1);
    c.drawTextRight(372, 300, stBuf, 2, mid, 1);

    c.drawHLine(44, 336, 322, dim);
    c.drawTextCentered(205, 356, "CONNECT PHONE TO CGB-WATCH", 2, mid, 1);
    c.drawTextCentered(205, 382, "PORTAL OPENS AUTOMATICALLY", 1, dim, 1);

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

    if (_imgBuf && _imgW > 0 && _imgH > 0) {
        int dstX = (c.width() > _imgW) ? ((c.width() - _imgW) / 2) : 0;
        int dstY0 = (_imgH < c.height()) ? ((c.height() - _imgH) / 2) : 0;
        int rowsToDraw = (_imgH < c.height()) ? _imgH : c.height();

        for (int y = 0; y < rowsToDraw; ++y) {
            int srcY = _imgScrollY + y;
            if (srcY < 0 || srcY >= _imgH) continue;
            c.blitRgb565Row(dstX, dstY0 + y, _imgBuf + static_cast<size_t>(srcY) * _imgW, _imgW);
        }
    }

    if (_imgShowHud) {
        c.fillRect(0, 0, c.width(), 56, 0x0000);
        c.drawHLine(0, 56, c.width(), dim);

        c.drawChamferRect(12, 10, 82, 38, 5, 1, pri);
        c.drawTextCentered(53, 22, "BACK", 2, pri, 1);

        char shortT[32];
        size_t bi = 0;
        int cps = 0;
        const char *p = _activeTitle;
        while (*p && cps < 15) {
            size_t cl = utf8CharLen(static_cast<uint8_t>(*p));
            if (bi + cl >= sizeof(shortT) - 1) break;
            memcpy(shortT + bi, p, cl);
            bi += cl;
            p += cl;
            ++cps;
        }
        shortT[bi] = '\0';
        c.drawTextCentered(205, 22, shortT, 2, pri, 1);

        c.drawChamferRect(326, 10, 72, 38, 5, 1, pri);
        c.drawTextCentered(362, 22, "DEL", 2, pri, 1);

        if (_imgH > c.height()) {
            int maxS = _imgH - c.height();
            int pct  = (maxS > 0) ? (_imgScrollY * 100 / maxS) : 0;
            char scBuf[24];
            snprintf(scBuf, sizeof(scBuf), "SWIPE %d%%", pct);
            c.fillRect(130, 474, 150, 24, 0x0000);
            c.drawTextCentered(205, 479, scBuf, 2, pri, 1);
        }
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
