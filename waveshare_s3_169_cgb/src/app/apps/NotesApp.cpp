#include "NotesApp.h"

#include <Arduino.h>
#include <LittleFS.h>
#include <WiFi.h>
#include <esp_heap_caps.h>
#include <stdio.h>
#include <string.h>

namespace {

static constexpr const char *kNotesDir = "/cgb_notes";
static constexpr const char *kApSsid   = "CGB-MINI";

static const char *const kKbRu[4][8] = {
    {"А", "Б", "В", "Г", "Д", "Е", "Ж", "З"},
    {"И", "Й", "К", "Л", "М", "Н", "О", "П"},
    {"Р", "С", "Т", "У", "Ф", "Х", "Ц", "Ч"},
    {"Ш", "Щ", "Ы", "Ь", "Э", "Ю", "Я", "Ё"},
};
static const char *const kKbLow[4][8] = {
    {"q", "w", "e", "r", "t", "y", "u", "i"},
    {"o", "p", "a", "s", "d", "f", "g", "h"},
    {"j", "k", "l", "z", "x", "c", "v", "b"},
    {"n", "m", ".", ",", "!", "?", "-", "\n"},
};
static const char *const kKbUp[4][8] = {
    {"Q", "W", "E", "R", "T", "Y", "U", "I"},
    {"O", "P", "A", "S", "D", "F", "G", "H"},
    {"J", "K", "L", "Z", "X", "C", "V", "B"},
    {"N", "M", ".", ",", "!", "?", "-", "\n"},
};
static const char *const kKbNum[4][8] = {
    {"1", "2", "3", "4", "5", "6", "7", "8"},
    {"9", "0", "+", "-", "*", "/", "=", "%"},
    {"(", ")", ":", ";", "@", "#", "&", "$"},
    {".", ",", "!", "?", "'", "\"", "_", "\n"},
};

static void sanitizeStem(const String &raw, char *out, size_t outSize) {
    size_t j = 0;
    for (size_t i = 0; i < raw.length() && j + 1 < outSize; ++i) {
        char c = raw[i];
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '_' || c == '-') {
            out[j++] = c;
        } else if (c == ' ') {
            out[j++] = '_';
        }
    }
    if (j == 0) {
        snprintf(out, outSize, "note_%lu", static_cast<unsigned long>(millis() % 100000));
    } else {
        out[j] = '\0';
    }
}

static const char kPortalHtml[] PROGMEM = R"HTML(<!doctype html>
<html lang="ru"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>CGB MINI NOTES</title>
<style>
*{box-sizing:border-box}body{margin:0;background:#000;color:#fff;font:14px/1.4 monospace;padding:16px;max-width:520px;margin:auto}
.logo{display:flex;align-items:center;gap:12px;border-bottom:1px solid #333;padding-bottom:12px;margin-bottom:16px}
.card{border:1px solid #444;padding:12px;margin-bottom:14px;background:#0a0a0a}
h2{margin:0 0 8px;font-size:13px;letter-spacing:1px;color:#ccc}
input,textarea,button{width:100%;background:#111;color:#fff;border:1px solid #555;padding:8px;font:14px monospace;margin:4px 0}
button{background:#fff;color:#000;font-weight:bold;cursor:pointer;border:none}
button.del{width:auto;background:#222;color:#fff;border:1px solid #555;padding:4px 8px;font-size:12px}
.row{display:flex;justify-content:space-between;align-items:center;border-top:1px solid #222;padding:6px 0}
#st{color:#aaa;font-size:12px;min-height:18px}
</style></head><body>
<div class="logo">
<svg viewBox="0 0 386 100" height="28" fill="#fff">
<polygon points="0,27.5 26,0 137.7,0 121.3,20.5 28,20.5 15,36.5 15,65.5 29,80.5 124.6,80.5 118,100 23,100 0,75.5"/>
<polygon points="121.3,27.5 145.9,0 257.4,0 241,20.5 150.8,20.5 137.7,36 137.7,66.5 150.8,80.5 237.7,80.5 244.3,72 244.3,60.5 177,60.5 185.2,41.5 247.5,41.5 262.3,57 262.3,77 242.6,100 144.3,100 121.3,75.5"/>
<path fill-rule="evenodd" d="M249.2,20.5 265.6,0 360.7,0 380.3,22.5 380.3,37.5 375.4,44 375.4,50.5 385.2,59 385.2,77 367.2,100 265.6,100 264.8,55.5 275.4,41.5 357.4,41.5 363.9,34.5 363.9,26.5 357.4,20.5ZM282,60.5 364,60.5 368.8,70.5 364,80.5 282,80.5Z"/>
</svg>
<span>MINI 1.69" NOTES</span></div>
<div id="st">READY</div>
<div class="card"><h2>TEXT CHEAT SHEET (RU / EN)</h2>
<input id="tt" placeholder="Title (e.g. physics)" maxlength="20">
<textarea id="tb" rows="5" placeholder="Текст шпаргалки..."></textarea>
<button onclick="sendTxt()">UPLOAD TEXT</button></div>
<div class="card"><h2>IMAGE (AUTO 240PX RGB565)</h2>
<input id="it" placeholder="Image name (e.g. formula)" maxlength="20">
<input id="if" type="file" accept="image/*">
<button onclick="sendImg()">CONVERT &amp; UPLOAD</button></div>
<div class="card"><h2>SAVED ON DEVICE</h2><div id="ls">Loading...</div></div>
<script>
const st=m=>document.getElementById('st').textContent=m;
async function load(){
 const r=await fetch('/api/notes');const j=await r.json();
 const d=document.getElementById('ls');
 d.innerHTML=j.length?j.map(n=>`<div class="row"><span>${n.name} (${n.size}B)</span><button class="del" onclick="del('${n.name}')">DEL</button></div>`).join(''):'Empty';
}
async function sendTxt(){
 const t=document.getElementById('tt').value.trim()||'note';
 const b=document.getElementById('tb').value;
 if(!b){st('Empty text');return;}
 st('Uploading...');
 const r=await fetch('/api/text?name='+encodeURIComponent(t),{method:'POST',body:b});
 st(await r.text());document.getElementById('tb').value='';load();
}
async function sendImg(){
 const f=document.getElementById('if').files[0];if(!f){st('Pick image');return;}
 const t=document.getElementById('it').value.trim()||'img';
 st('Converting 240px RGB565...');
 const bmp=await createImageBitmap(f);
 const w=240,h=Math.min(560,Math.max(16,Math.round(bmp.height*(240/bmp.width))));
 const c=document.createElement('canvas');c.width=w;c.height=h;
 const x=c.getContext('2d');x.fillStyle='#000';x.fillRect(0,0,w,h);x.drawImage(bmp,0,0,w,h);
 const px=x.getImageData(0,0,w,h).data;
 const out=new Uint8Array(8+w*h*2);
 out[0]=67;out[1]=71;out[2]=66;out[3]=73;
 out[4]=w&255;out[5]=w>>8;out[6]=h&255;out[7]=h>>8;
 let o=8;
 for(let i=0;i<px.length;i+=4){
  const v=((px[i]&248)<<8)|((px[i+1]&252)<<3)|(px[i+2]>>3);
  out[o++]=v>>8;out[o++]=v&255;
 }
 const r=await fetch('/api/image?name='+encodeURIComponent(t),{method:'POST',body:out});
 st(await r.text());load();
}
async function del(n){
 await fetch('/api/delete?name='+encodeURIComponent(n),{method:'POST'});
 st('Deleted '+n);load();
}
load();
</script></body></html>)HTML";

} // namespace

NotesApp::NotesApp() {}

void NotesApp::ensureDir() {
    if (!LittleFS.exists(kNotesDir)) {
        LittleFS.mkdir(kNotesDir);
    }
}

void NotesApp::freeLoadedImage() {
    if (_imgBuf) {
        heap_caps_free(_imgBuf);
        _imgBuf = nullptr;
    }
    _imgW = 0;
    _imgH = 0;
}

void NotesApp::refreshList() {
    ensureDir();
    _noteCount = 0;
    File dir = LittleFS.open(kNotesDir);
    if (!dir || !dir.isDirectory()) return;

    File f = dir.openNextFile();
    while (f && _noteCount < MAX_NOTES) {
        if (!f.isDirectory()) {
            String name = f.name();
            int slash = name.lastIndexOf('/');
            if (slash >= 0) name = name.substring(slash + 1);
            bool isTxt = name.endsWith(".txt");
            bool isImg = name.endsWith(".img");
            if (isTxt || isImg) {
                NoteEntry &e = _notes[_noteCount++];
                memset(&e, 0, sizeof(e));
                strncpy(e.filename, name.c_str(), sizeof(e.filename) - 1);
                String stem = name.substring(0, name.length() - 4);
                strncpy(e.title, stem.c_str(), sizeof(e.title) - 1);
                e.isImage   = isImg;
                e.sizeBytes = static_cast<uint32_t>(f.size());
            }
        }
        f.close();
        f = dir.openNextFile();
    }
    dir.close();
    if (_listScroll >= _noteCount) _listScroll = (_noteCount > 0) ? _noteCount - 1 : 0;
}

bool NotesApp::loadTextNote(int idx) {
    if (idx < 0 || idx >= _noteCount) return false;
    if (!_textBuf) {
        _textBuf = static_cast<char *>(heap_caps_malloc(MAX_TEXT_BYTES + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (!_textBuf) _textBuf = static_cast<char *>(malloc(MAX_TEXT_BYTES + 1));
    }
    if (!_textBuf) return false;

    char path[64];
    snprintf(path, sizeof(path), "%s/%s", kNotesDir, _notes[idx].filename);
    File f = LittleFS.open(path, FILE_READ);
    if (!f) return false;
    size_t n = f.readBytes(_textBuf, MAX_TEXT_BYTES);
    _textBuf[n] = '\0';
    f.close();
    _textScrollLn = 0;
    _activeIdx    = idx;
    return true;
}

bool NotesApp::loadImageNote(int idx) {
    if (idx < 0 || idx >= _noteCount) return false;
    freeLoadedImage();

    char path[64];
    snprintf(path, sizeof(path), "%s/%s", kNotesDir, _notes[idx].filename);
    File f = LittleFS.open(path, FILE_READ);
    if (!f) return false;

    uint8_t hdr[8];
    if (f.read(hdr, 8) != 8 || memcmp(hdr, "CGBI", 4) != 0) {
        f.close();
        return false;
    }
    uint16_t w = static_cast<uint16_t>(hdr[4] | (hdr[5] << 8));
    uint16_t h = static_cast<uint16_t>(hdr[6] | (hdr[7] << 8));
    if (w == 0 || h == 0 || w > 240 || h > 800) {
        f.close();
        return false;
    }

    size_t pxBytes = static_cast<size_t>(w) * h * 2;
    _imgBuf = static_cast<uint16_t *>(heap_caps_malloc(pxBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!_imgBuf) {
        f.close();
        return false;
    }
    size_t got = f.read(reinterpret_cast<uint8_t *>(_imgBuf), pxBytes);
    f.close();
    if (got != pxBytes) {
        freeLoadedImage();
        return false;
    }
    _imgW       = w;
    _imgH       = h;
    _imgScrollY = 0;
    _activeIdx  = idx;
    return true;
}

void NotesApp::deleteNote(int idx) {
    if (idx < 0 || idx >= _noteCount) return;
    char path[64];
    snprintf(path, sizeof(path), "%s/%s", kNotesDir, _notes[idx].filename);
    LittleFS.remove(path);
    freeLoadedImage();
    _activeIdx = -1;
    refreshList();
}

void NotesApp::saveComposedNote() {
    if (_composeLen <= 0) return;
    ensureDir();
    char path[64];
    snprintf(path, sizeof(path), "%s/note_%04lu.txt",
             kNotesDir, static_cast<unsigned long>((millis() / 100) % 10000));
    File f = LittleFS.open(path, FILE_WRITE);
    if (f) {
        f.write(reinterpret_cast<const uint8_t *>(_composeBuf), _composeLen);
        f.close();
    }
    refreshList();
}

void NotesApp::setupPortalRoutes() {
    _http.on("/", HTTP_GET, [this]() {
        _http.send_P(200, "text/html; charset=utf-8", kPortalHtml);
    });

    _http.on("/api/notes", HTTP_GET, [this]() {
        refreshList();
        String json = "[";
        for (int i = 0; i < _noteCount; ++i) {
            if (i > 0) json += ",";
            json += "{\"name\":\"";
            json += _notes[i].filename;
            json += "\",\"size\":";
            json += String(_notes[i].sizeBytes);
            json += "}";
        }
        json += "]";
        _http.send(200, "application/json", json);
    });

    _http.on("/api/text", HTTP_POST, [this]() {
        String rawName = _http.arg("name");
        String body    = _http.arg("plain");
        char stem[22];
        sanitizeStem(rawName, stem, sizeof(stem));
        char path[64];
        snprintf(path, sizeof(path), "%s/%s.txt", kNotesDir, stem);
        ensureDir();
        File f = LittleFS.open(path, FILE_WRITE);
        if (!f) { _http.send(500, "text/plain", "FS WRITE ERR"); return; }
        f.print(body);
        f.close();
        _uploadCount++;
        refreshList();
        _http.send(200, "text/plain", String("SAVED ") + stem + ".txt");
    });

    _http.on("/api/image", HTTP_POST, [this]() {
        String rawName = _http.arg("name");
        String body    = _http.arg("plain");
        if (body.length() < 16 || memcmp(body.c_str(), "CGBI", 4) != 0) {
            _http.send(400, "text/plain", "BAD IMAGE HDR");
            return;
        }
        char stem[22];
        sanitizeStem(rawName, stem, sizeof(stem));
        char path[64];
        snprintf(path, sizeof(path), "%s/%s.img", kNotesDir, stem);
        ensureDir();
        File f = LittleFS.open(path, FILE_WRITE);
        if (!f) { _http.send(500, "text/plain", "FS WRITE ERR"); return; }
        f.write(reinterpret_cast<const uint8_t *>(body.c_str()), body.length());
        f.close();
        _uploadCount++;
        refreshList();
        _http.send(200, "text/plain", String("SAVED ") + stem + ".img");
    });

    _http.on("/api/delete", HTTP_POST, [this]() {
        String fname = _http.arg("name");
        if (fname.indexOf('/') >= 0 || fname.indexOf("..") >= 0) {
            _http.send(400, "text/plain", "BAD NAME");
            return;
        }
        char path[64];
        snprintf(path, sizeof(path), "%s/%s", kNotesDir, fname.c_str());
        LittleFS.remove(path);
        refreshList();
        _http.send(200, "text/plain", "OK");
    });

    // Captive portal catch-all redirect
    _http.onNotFound([this]() {
        _http.sendHeader("Location", "http://192.168.4.1/", true);
        _http.send(302, "text/plain", "");
    });
}

bool NotesApp::startApPortal() {
    if (_apActive) return true;
    WiFi.disconnect(true, false);
    WiFi.mode(WIFI_AP);
    IPAddress ip(192, 168, 4, 1);
    IPAddress gw(192, 168, 4, 1);
    IPAddress mask(255, 255, 255, 0);
    WiFi.softAPConfig(ip, gw, mask);
    if (!WiFi.softAP(kApSsid)) {
        WiFi.mode(WIFI_OFF);
        return false;
    }
    _dns.start(53, "*", ip);
    setupPortalRoutes();
    _http.begin();
    _apActive    = true;
    _uploadCount = 0;
    Serial.printf("[NOTES] Captive AP ON: SSID=%s IP=192.168.4.1\n", kApSsid);
    return true;
}

void NotesApp::stopApPortal() {
    if (!_apActive) return;
    _http.stop();
    _dns.stop();
    WiFi.softAPdisconnect(true);
    WiFi.mode(WIFI_OFF);
    _apActive = false;
    Serial.println("[NOTES] Captive AP OFF");
}

void NotesApp::onEnter() {
    _view = View::LIST;
    refreshList();
}

void NotesApp::onExit() {
    stopApPortal();
    freeLoadedImage();
    _view = View::LIST;
}

void NotesApp::update() {
    if (_apActive) {
        _dns.processNextRequest();
        _http.handleClient();
    }
}

void NotesApp::appendUtf8Char(const char *s) {
    if (!s || !*s) return;
    int add = static_cast<int>(strlen(s));
    if (_composeLen + add >= static_cast<int>(sizeof(_composeBuf)) - 1) return;
    memcpy(_composeBuf + _composeLen, s, add);
    _composeLen += add;
    _composeBuf[_composeLen] = '\0';
}

void NotesApp::backspaceUtf8() {
    if (_composeLen <= 0) return;
    int i = _composeLen - 1;
    while (i > 0 && (static_cast<uint8_t>(_composeBuf[i]) & 0xC0) == 0x80) --i;
    _composeLen = i;
    _composeBuf[_composeLen] = '\0';
}

bool NotesApp::handleTouch(const TouchEvent &ev) {
    if (_view == View::AP_PORTAL) {
        if (ev.type == GestureType::SWIPE_RIGHT || (ev.type == GestureType::TAP && ev.y >= 218)) {
            stopApPortal();
            _view = View::LIST;
            refreshList();
        }
        return true;
    }

    if (_view == View::VIEW_TEXT) {
        if (ev.type == GestureType::SWIPE_RIGHT) { _view = View::LIST; return true; }
        if (ev.type == GestureType::SWIPE_UP)    { _textScrollLn += 3; return true; }
        if (ev.type == GestureType::SWIPE_DOWN)  { _textScrollLn = (_textScrollLn > 3) ? _textScrollLn - 3 : 0; return true; }
        if (ev.type == GestureType::TAP) {
            if (ev.y < 46 && ev.x < 68) { _view = View::LIST; return true; }
            if (ev.y < 46 && ev.x >= 170) { deleteNote(_activeIdx); _view = View::LIST; return true; }
            if (ev.y > 160) _textScrollLn += 2;
            else if (_textScrollLn > 0) _textScrollLn = (_textScrollLn > 2) ? _textScrollLn - 2 : 0;
        }
        return true;
    }

    if (_view == View::VIEW_IMAGE) {
        if (ev.type == GestureType::SWIPE_RIGHT) { freeLoadedImage(); _view = View::LIST; return true; }
        if (ev.type == GestureType::SWIPE_UP)    { _imgScrollY += 60; return true; }
        if (ev.type == GestureType::SWIPE_DOWN)  { _imgScrollY = (_imgScrollY > 60) ? _imgScrollY - 60 : 0; return true; }
        if (ev.type == GestureType::TAP) {
            if (ev.y < 46 && ev.x < 68) { freeLoadedImage(); _view = View::LIST; return true; }
            if (ev.y < 46 && ev.x >= 170) { deleteNote(_activeIdx); _view = View::LIST; return true; }
        }
        return true;
    }

    if (_view == View::COMPOSE) {
        if (ev.type == GestureType::SWIPE_RIGHT) { _view = View::LIST; return true; }
        if (ev.type != GestureType::TAP) return true;
        if (ev.y < 48) {
            if (ev.x < 50) { _view = View::LIST; return true; }
            if (ev.x >= 174) { saveComposedNote(); _view = View::LIST; return true; }
            return true;
        }
        if (ev.y >= 54 && ev.y < 218) {
            int r = (ev.y - 54) / 41;
            int c = (ev.x - 4) / 29;
            if (r >= 0 && r < 4 && c >= 0 && c < 8) {
                const char *ch = (_kbPage == 0) ? kKbRu[r][c]
                               : (_kbPage == 1) ? kKbLow[r][c]
                               : (_kbPage == 2) ? kKbUp[r][c]
                                                : kKbNum[r][c];
                appendUtf8Char(ch);
            }
            return true;
        }
        if (ev.y >= 220) {
            if (ev.x < 78) _kbPage = (_kbPage + 1) % 4;
            else if (ev.x < 166) appendUtf8Char(" ");
            else backspaceUtf8();
        }
        return true;
    }

    // LIST view
    if (ev.type == GestureType::SWIPE_RIGHT) return false;
    if (ev.type == GestureType::SWIPE_UP)   { if (_listScroll + 1 < _noteCount) _listScroll++; return true; }
    if (ev.type == GestureType::SWIPE_DOWN) { if (_listScroll > 0) _listScroll--; return true; }
    if (ev.type != GestureType::TAP) return true;

    if (ev.y < 44 && ev.x < 68) return false;

    // Action bar: [+ NEW] [WI-FI AP] (y=46..78)
    if (ev.y >= 46 && ev.y <= 80) {
        if (ev.x < 120) {
            _composeBuf[0] = '\0';
            _composeLen    = 0;
            _view          = View::COMPOSE;
        } else {
            if (startApPortal()) _view = View::AP_PORTAL;
        }
        return true;
    }

    // Notes list rows (y >= 86, rowH = 42)
    if (ev.y >= 86) {
        int idx = (ev.y - 86) / 42 + _listScroll;
        if (idx >= 0 && idx < _noteCount) {
            if (_notes[idx].isImage) {
                if (loadImageNote(idx)) _view = View::VIEW_IMAGE;
            } else {
                if (loadTextNote(idx)) _view = View::VIEW_TEXT;
            }
        }
    }
    return true;
}

void NotesApp::render(Canvas &canvas, const ColorTheme &theme) {
    switch (_view) {
        case View::LIST:       renderList(canvas, theme); break;
        case View::VIEW_TEXT:  renderTextView(canvas, theme); break;
        case View::VIEW_IMAGE: renderImageView(canvas, theme); break;
        case View::COMPOSE:    renderCompose(canvas, theme); break;
        case View::AP_PORTAL:  renderApPortal(canvas, theme); break;
    }
}

void NotesApp::renderList(Canvas &canvas, const ColorTheme &theme) {
    const uint16_t colHi  = Canvas::rgb(theme.primary);
    const uint16_t colMid = Canvas::rgbScaled(theme.primary, 165);
    const uint16_t colDim = Canvas::rgbScaled(theme.primary, 76);
    const uint16_t colBg  = Canvas::rgbScaled(theme.primary, 26);

    canvas.drawChevron(28, 24, 5, 5, -2, 2, colHi);
    canvas.drawTextCentered(120, 17, "NOTES", 2, colHi, 1);

    // Action bar: [+ NEW] and [WI-FI AP]
    canvas.fillChamferRect(12, 46, 104, 30, 5, colBg);
    canvas.drawChamferRect(12, 46, 104, 30, 5, 1, colMid);
    canvas.drawTextCentered(64, 57, "+ NEW", 1, colHi, 1);

    canvas.fillChamferRect(124, 46, 104, 30, 5, colHi);
    canvas.drawTextCentered(176, 57, "WI-FI AP", 1, 0x0000, 1);

    if (_noteCount == 0) {
        canvas.drawTextCentered(120, 136, "NO NOTES YET", 2, colDim, 1);
        canvas.drawTextCentered(120, 162, "USE +NEW OR WI-FI AP", 1, colDim, 1);
        return;
    }

    int y = 86;
    for (int i = _listScroll; i < _noteCount && y + 36 <= 264; ++i) {
        const NoteEntry &e = _notes[i];
        canvas.fillChamferRect(12, y, 216, 36, 5, colBg);
        canvas.drawChamferRect(12, y, 216, 36, 5, 1, colDim);

        canvas.drawText(20, y + 6, e.isImage ? "[IMG]" : "[TXT]", 1, colMid, 1);
        canvas.drawText(56, y + 6, e.title, 1, colHi, 1);

        char meta[24];
        snprintf(meta, sizeof(meta), "%lu B", static_cast<unsigned long>(e.sizeBytes));
        canvas.drawText(56, y + 21, meta, 1, colDim, 1);
        canvas.drawChevron(214, y + 18, 4, 4, 2, 1, colMid);
        y += 42;
    }
}

void NotesApp::renderTextView(Canvas &canvas, const ColorTheme &theme) {
    const uint16_t colHi  = Canvas::rgb(theme.primary);
    const uint16_t colMid = Canvas::rgbScaled(theme.primary, 165);
    const uint16_t colDim = Canvas::rgbScaled(theme.primary, 76);
    const uint16_t colBg  = Canvas::rgbScaled(theme.primary, 26);

    canvas.drawChevron(28, 24, 5, 5, -2, 2, colHi);
    if (_activeIdx >= 0 && _activeIdx < _noteCount) {
        canvas.drawText(44, 20, _notes[_activeIdx].title, 1, colHi, 1);
    }
    canvas.fillChamferRect(178, 14, 42, 22, 4, colBg);
    canvas.drawChamferRect(178, 14, 42, 22, 4, 1, colDim);
    canvas.drawTextCentered(199, 21, "DEL", 1, colMid, 1);
    canvas.drawHLine(16, 42, 208, colDim);

    if (!_textBuf) return;

    // Word-wrap UTF-8 lines at 18 chars (scale=2, 12px/char = 216px)
    const int maxChars = 18;
    int lineIdx = 0;
    int drawY   = 50;
    const char *p = _textBuf;

    while (*p && drawY + 16 <= 264) {
        char line[48];
        int chars = 0, bytes = 0;
        while (p[bytes] && p[bytes] != '\n' && p[bytes] != '\r' && chars < maxChars) {
            uint8_t c = static_cast<uint8_t>(p[bytes]);
            int adv = (c < 0x80) ? 1 : ((c & 0xE0) == 0xC0 ? 2 : ((c & 0xF0) == 0xE0 ? 3 : 4));
            if (bytes + adv >= static_cast<int>(sizeof(line)) - 1) break;
            bytes += adv;
            chars++;
        }
        memcpy(line, p, bytes);
        line[bytes] = '\0';
        p += bytes;
        if (*p == '\r') p++;
        if (*p == '\n') p++;

        if (lineIdx >= _textScrollLn) {
            canvas.drawText(12, drawY, line, 2, colHi, 1);
            drawY += 18;
        }
        lineIdx++;
    }
}

void NotesApp::renderImageView(Canvas &canvas, const ColorTheme &theme) {
    const uint16_t colHi  = Canvas::rgb(theme.primary);
    const uint16_t colMid = Canvas::rgbScaled(theme.primary, 165);
    const uint16_t colDim = Canvas::rgbScaled(theme.primary, 76);
    const uint16_t colBg  = Canvas::rgbScaled(theme.primary, 26);

    canvas.drawChevron(28, 24, 5, 5, -2, 2, colHi);
    if (_activeIdx >= 0 && _activeIdx < _noteCount) {
        canvas.drawText(44, 20, _notes[_activeIdx].title, 1, colHi, 1);
    }
    canvas.fillChamferRect(178, 14, 42, 22, 4, colBg);
    canvas.drawChamferRect(178, 14, 42, 22, 4, 1, colDim);
    canvas.drawTextCentered(199, 21, "DEL", 1, colMid, 1);

    if (!_imgBuf || _imgW == 0 || _imgH == 0) return;

    const int viewTop = 44;
    const int viewH   = 222;
    int maxScroll = (_imgH > viewH) ? (_imgH - viewH) : 0;
    if (_imgScrollY > maxScroll) _imgScrollY = maxScroll;
    if (_imgScrollY < 0) _imgScrollY = 0;

    int xOff = (240 - _imgW) / 2;
    for (int row = 0; row < viewH; ++row) {
        int srcY = row + _imgScrollY;
        if (srcY >= _imgH) break;
        canvas.blitRgb565Row(xOff, viewTop + row, _imgBuf + srcY * _imgW, _imgW);
    }
}

void NotesApp::renderCompose(Canvas &canvas, const ColorTheme &theme) {
    const uint16_t colHi  = Canvas::rgb(theme.primary);
    const uint16_t colMid = Canvas::rgbScaled(theme.primary, 165);
    const uint16_t colDim = Canvas::rgbScaled(theme.primary, 76);
    const uint16_t colBg  = Canvas::rgbScaled(theme.primary, 26);

    canvas.drawChevron(26, 28, 6, 6, -2, 2, colHi);
    canvas.fillChamferRect(44, 14, 128, 30, 5, colBg);
    canvas.drawChamferRect(44, 14, 128, 30, 5, 1, colMid);

    const char *vis = _composeBuf;
    while (canvas.measureText(vis, 1, 1) > 114 && *vis) {
        uint8_t c = static_cast<uint8_t>(*vis);
        vis += (c < 0x80) ? 1 : ((c & 0xE0) == 0xC0 ? 2 : 3);
    }
    char dispTxt[64];
    snprintf(dispTxt, sizeof(dispTxt), "%s_", vis);
    canvas.drawText(50, 25, dispTxt, 1, colHi, 1);

    canvas.fillChamferRect(176, 14, 48, 30, 5, colHi);
    canvas.drawTextCentered(200, 25, "SAVE", 1, 0x0000, 1);

    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 8; ++c) {
            int kx = 4 + c * 29;
            int ky = 54 + r * 41;
            canvas.fillChamferRect(kx, ky, 27, 37, 4, colBg);
            canvas.drawChamferRect(kx, ky, 27, 37, 4, 1, colDim);
            const char *lbl = (_kbPage == 0) ? kKbRu[r][c]
                            : (_kbPage == 1) ? kKbLow[r][c]
                            : (_kbPage == 2) ? kKbUp[r][c]
                                             : kKbNum[r][c];
            const char *show = (lbl[0] == '\n') ? "NL" : lbl;
            int sc = (lbl[0] == '\n') ? 1 : 2;
            canvas.drawTextCentered(kx + 13, (sc == 2) ? (ky + 11) : (ky + 15), show, sc, colHi, 1);
        }
    }

    static const char *kPages[4] = {"АБВ", "abc", "ABC", "123"};
    canvas.fillChamferRect(12, 222, 66, 38, 6, colBg);
    canvas.drawChamferRect(12, 222, 66, 38, 6, 1, colMid);
    canvas.drawTextCentered(45, 234, kPages[_kbPage], 2, colHi, 1);

    canvas.fillChamferRect(84, 222, 80, 38, 6, colBg);
    canvas.drawChamferRect(84, 222, 80, 38, 6, 1, colMid);
    canvas.drawTextCentered(124, 237, "SPACE", 1, colHi, 1);

    canvas.fillChamferRect(170, 222, 58, 38, 6, colBg);
    canvas.drawChamferRect(170, 222, 58, 38, 6, 1, colHi);
    canvas.drawTextCentered(199, 237, "DEL", 1, colHi, 1);
}

void NotesApp::renderApPortal(Canvas &canvas, const ColorTheme &theme) {
    const uint16_t colHi  = Canvas::rgb(theme.primary);
    const uint16_t colMid = Canvas::rgbScaled(theme.primary, 165);
    const uint16_t colDim = Canvas::rgbScaled(theme.primary, 76);
    const uint16_t colBg  = Canvas::rgbScaled(theme.primary, 26);

    canvas.drawTextCentered(120, 22, "NOTES AP PORTAL", 2, colHi, 1);
    canvas.drawHLine(24, 44, 192, colDim);

    canvas.fillChamferRect(16, 56, 208, 146, 8, colBg);
    canvas.drawChamferRect(16, 56, 208, 146, 8, 1, colMid);

    canvas.drawTextCentered(120, 70, "CONNECT WI-FI:", 1, colDim, 1);
    canvas.drawTextCentered(120, 86, kApSsid, 2, colHi, 1);

    canvas.drawTextCentered(120, 114, "OPEN BROWSER:", 1, colDim, 1);
    canvas.drawTextCentered(120, 130, "192.168.4.1", 2, colHi, 1);

    char stat[32];
    snprintf(stat, sizeof(stat), "CLIENTS:%d  UP:%d",
             WiFi.softAPgetStationNum(), _uploadCount);
    canvas.drawTextCentered(120, 166, stat, 1, colMid, 1);

    canvas.fillChamferRect(24, 218, 192, 42, 7, colHi);
    canvas.drawTextCentered(120, 232, "STOP WI-FI AP", 2, 0x0000, 1);
}

void NotesApp::runSerialSelfTest() {
    ensureDir();
    Serial.println("NOTESTEST BEGIN");
    const char *p = "/cgb_notes/_test.txt";
    bool fsOk = false;
    {
        File wf = LittleFS.open(p, FILE_WRITE);
        if (wf) {
            wf.print("Привет CGB Notes!");
            wf.close();
        }
        File rf = LittleFS.open(p, FILE_READ);
        if (rf) {
            String s = rf.readString();
            fsOk = (s == "Привет CGB Notes!");
            rf.close();
        }
        LittleFS.remove(p);
    }
    Serial.printf("  LITTLEFS_NOTES: %s (total=%uB used=%uB)\n",
                  fsOk ? "OK" : "FAIL",
                  static_cast<unsigned>(LittleFS.totalBytes()),
                  static_cast<unsigned>(LittleFS.usedBytes()));

    bool wasAp = _apActive;
    bool apOk = wasAp ? true : startApPortal();
    if (apOk) delay(60);
    Serial.printf("  AP_PORTAL (%s 192.168.4.1): %s\n", kApSsid, apOk ? "OK" : "FAIL");
    if (!wasAp && apOk) stopApPortal();

    Serial.printf("NOTESTEST %s\n", (fsOk && apOk) ? "PASS" : "FAIL");
}
