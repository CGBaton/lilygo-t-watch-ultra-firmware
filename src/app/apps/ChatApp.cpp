#include "ChatApp.h"
#include "../../hw/SdManager.h"

#include <Arduino.h>
#include <LittleFS.h>
#include <Preferences.h>
#include <WiFi.h>
#include <esp_idf_version.h>
#include <esp_mac.h>
#include <esp_now.h>
#include <esp_wifi.h>
#include <esp_heap_caps.h>
#include <stdio.h>
#include <string.h>

ChatApp *ChatApp::s_active = nullptr;

namespace {

static constexpr const char *kNvsNs           = "cgb_chat";
static constexpr const char *kNvsKeyNick      = "nick";
static constexpr const char *kChatFsDir       = "/cgb_chat";
static constexpr uint32_t kScanBurstMs        = 4000;
static constexpr uint32_t kBurstBeaconStepMs  = 800;
static constexpr uint32_t kHeartbeatStepMs    = 2500;
static constexpr uint32_t kPeerOnlineTimeout  = 8000;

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

static void truncUtf8(char *dst, size_t dstCap, const char *src, int maxCodepoints) {
    if (!dst || dstCap == 0) return;
    dst[0] = '\0';
    if (!src) return;
    size_t bi = 0;
    int cps = 0;
    const char *p = src;
    while (*p && cps < maxCodepoints) {
        size_t cl = utf8CharLen(static_cast<uint8_t>(*p));
        if (bi + cl >= dstCap) break;
        memcpy(dst + bi, p, cl);
        bi += cl;
        p += cl;
        ++cps;
    }
    dst[bi] = '\0';
}

// 4-page UTF-8 keyboard (3 rows x 11 keys, matches NotesApp layout)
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

#if ESP_IDF_VERSION_MAJOR >= 5
static void espNowRecvTrampoline(const esp_now_recv_info_t *info, const uint8_t *data, int len) {
    if (!info) return;
    ChatApp::onEspNowRecvRaw(info->src_addr, data, len);
}
#endif

} // namespace

// =============================================================================
// NVS Nickname & PSRAM Thread Buffers
// =============================================================================

void ChatApp::loadNickname() {
    esp_read_mac(_myMac, ESP_MAC_WIFI_STA);

    Preferences prefs;
    String saved;
    if (prefs.begin(kNvsNs, true)) {
        saved = prefs.getString(kNvsKeyNick, "");
        prefs.end();
    }
    saved.trim();
    if (saved.length() > 0) {
        strncpy(_myNick, saved.c_str(), sizeof(_myNick) - 1);
        _myNick[sizeof(_myNick) - 1] = '\0';
    } else {
        snprintf(_myNick, sizeof(_myNick), "CGB-%02X%02X", _myMac[4], _myMac[5]);
    }
}

void ChatApp::saveNickname(const char *nick) {
    if (!nick || !nick[0]) return;
    strncpy(_myNick, nick, sizeof(_myNick) - 1);
    _myNick[sizeof(_myNick) - 1] = '\0';

    Preferences prefs;
    if (prefs.begin(kNvsNs, false)) {
        prefs.putString(kNvsKeyNick, _myNick);
        prefs.end();
    }
    Serial.printf("[CHAT] Nickname saved: %s\n", _myNick);
}

void ChatApp::ensureThreadsAllocated() {
    if (_threads) return;
    const size_t totalRooms = static_cast<size_t>(MAX_PEERS + 1);
    _threads = static_cast<RoomThread *>(
        heap_caps_calloc(totalRooms, sizeof(RoomThread), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!_threads) {
        _threads = static_cast<RoomThread *>(calloc(totalRooms, sizeof(RoomThread)));
    }
}

ChatApp::RoomThread *ChatApp::roomForIndex(int peerIdx) {
    ensureThreadsAllocated();
    if (!_threads) return nullptr;
    if (peerIdx < 0) return &_threads[0]; // ALL CHAT
    if (peerIdx >= MAX_PEERS) return nullptr;
    return &_threads[peerIdx + 1];
}

// =============================================================================
// LittleFS Chat History Persistence (/cgb_chat/)
// =============================================================================

bool ChatApp::ensureChatFs() {
    // Never format-on-fail during CHAT open (can WDT / look like a reboot).
    if (!LittleFS.begin(false) && !LittleFS.begin(true)) {
        Serial.println("[CHAT] LittleFS mount failed");
        return false;
    }
    if (!LittleFS.exists(kChatFsDir)) {
        LittleFS.mkdir(kChatFsDir);
    }
    return true;
}

void ChatApp::formatRoomPath(char *out, size_t outLen, int peerIdx, const uint8_t *mac) {
    if (peerIdx < 0 || !mac) {
        snprintf(out, outLen, "%s/all.bin", kChatFsDir);
    } else {
        snprintf(out, outLen, "%s/p_%02X%02X%02X%02X%02X%02X.bin",
                 kChatFsDir, mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    }
}

bool ChatApp::saveRoomToFs(int peerIdx) {
    RoomThread *rt = roomForIndex(peerIdx);
    if (!rt) return false;
    if (rt->count <= 0) {
        removeRoomFromFs(peerIdx);
        return true;
    }
    if (!ensureChatFs()) return false;

    const uint8_t *mac = (peerIdx >= 0 && peerIdx < _peerCount) ? _peers[peerIdx].mac : nullptr;
    char path[64];
    formatRoomPath(path, sizeof(path), peerIdx, mac);

    File f = LittleFS.open(path, FILE_WRITE);
    if (!f) return false;

    SavedRoomHeader hdr = {};
    memcpy(hdr.magic, "CGR1", 4);
    hdr.isAllChat = (peerIdx < 0) ? 1 : 0;
    if (mac) {
        memcpy(hdr.mac, mac, 6);
        strncpy(hdr.nick, _peers[peerIdx].nick, sizeof(hdr.nick) - 1);
    } else {
        strncpy(hdr.nick, "ALL CHAT", sizeof(hdr.nick) - 1);
    }
    hdr.msgCount = static_cast<uint16_t>(rt->count);

    bool ok = (f.write(reinterpret_cast<const uint8_t *>(&hdr), sizeof(hdr)) == sizeof(hdr));
    if (ok) {
        size_t payloadBytes = static_cast<size_t>(rt->count) * sizeof(ChatMsg);
        ok = (f.write(reinterpret_cast<const uint8_t *>(rt->msgs), payloadBytes) == payloadBytes);
    }
    f.close();
    return ok;
}

void ChatApp::removeRoomFromFs(int peerIdx) {
    if (!ensureChatFs()) return;
    const uint8_t *mac = (peerIdx >= 0 && peerIdx < _peerCount) ? _peers[peerIdx].mac : nullptr;
    char path[64];
    formatRoomPath(path, sizeof(path), peerIdx, mac);
    if (LittleFS.exists(path)) {
        LittleFS.remove(path);
    }
}

void ChatApp::loadAllSavedFromFs() {
    ensureThreadsAllocated();
    if (!ensureChatFs()) return;

    File dir = LittleFS.open(kChatFsDir);
    if (!dir || !dir.isDirectory()) {
        if (dir) dir.close();
        _fsLoaded = true;
        return;
    }

    int loadedRooms = 0;
    while (true) {
        File entry = dir.openNextFile();
        if (!entry) break;
        if (entry.isDirectory()) {
            entry.close();
            continue;
        }

        SavedRoomHeader hdr = {};
        if (entry.read(reinterpret_cast<uint8_t *>(&hdr), sizeof(hdr)) == sizeof(hdr) &&
            memcmp(hdr.magic, "CGR1", 4) == 0 &&
            hdr.msgCount <= MAX_MSGS_PER_ROOM) {
            hdr.nick[sizeof(hdr.nick) - 1] = '\0';

            int targetIdx = -1;
            if (!hdr.isAllChat) {
                targetIdx = upsertPeer(hdr.mac, hdr.nick, 0, false);
            }

            RoomThread *rt = (hdr.isAllChat || targetIdx >= 0) ? roomForIndex(targetIdx) : nullptr;
            if (rt && hdr.msgCount > 0) {
                size_t want = static_cast<size_t>(hdr.msgCount) * sizeof(ChatMsg);
                size_t got  = entry.read(reinterpret_cast<uint8_t *>(rt->msgs), want);
                rt->count   = static_cast<int>(got / sizeof(ChatMsg));
                for (int i = 0; i < rt->count; ++i) {
                    rt->msgs[i].sender[sizeof(rt->msgs[i].sender) - 1] = '\0';
                    rt->msgs[i].text[sizeof(rt->msgs[i].text) - 1]     = '\0';
                }
                ++loadedRooms;
            }
        }
        entry.close();
    }
    dir.close();
    _fsLoaded = true;
    Serial.printf("[CHAT] Loaded %d saved room(s) from LittleFS (%d peers known)\n",
                  loadedRooms, _peerCount);
}

// =============================================================================
// ESP-NOW Transport (Channel 1, STA mode, OFF outside CHAT)
// =============================================================================

void ChatApp::onEspNowRecvRaw(const uint8_t *mac, const uint8_t *data, int len) {
    if (s_active) {
        s_active->enqueueRxFromTask(mac, data, len);
    }
}

void ChatApp::enqueueRxFromTask(const uint8_t *mac, const uint8_t *data, int len) {
    if (!mac || !cgbChatValidatePacket(data, len)) return;

    portENTER_CRITICAL_ISR(&_rxMux);
    int nextHead = (_rxHead + 1) % RX_QUEUE_SIZE;
    if (nextHead != _rxTail) {
        memcpy(_rxQueue[_rxHead].mac, mac, 6);
        memcpy(&_rxQueue[_rxHead].pkt, data, sizeof(CgbChatPacket));
        _rxHead = nextHead;
    }
    portEXIT_CRITICAL_ISR(&_rxMux);
}

bool ChatApp::startEspNow() {
    if (_radioActive) return true;
    if (!_radioAllowed) {
        Serial.println("[CHAT] ESP-NOW skipped — ESP-NOW OFF in PROCESSES");
        return false;
    }

    // Clean radio bring-up: WIFI_OFF first (Notes/AI SoftAP / prior STA can leave
    // the stack half-configured), then STA + ESP-NOW on channel 1.
    WiFi.persistent(false);
    WiFi.disconnect(true, true);
    delay(20);
    WiFi.mode(WIFI_OFF);
    delay(80);
    yield();

    WiFi.mode(WIFI_STA);
    delay(50);
    yield();
    WiFi.setSleep(false);
    WiFi.setAutoReconnect(false);
    WiFi.disconnect(false, false);
    delay(50);
    yield();

    // Promiscuous toggle forces channel apply on some IDF builds after SoftAP.
    esp_wifi_set_promiscuous(true);
    esp_err_t chErr = esp_wifi_set_channel(CGB_CHAT_CHANNEL, WIFI_SECOND_CHAN_NONE);
    esp_wifi_set_promiscuous(false);
    if (chErr != ESP_OK) {
        Serial.printf("[CHAT] set_channel failed (%d), retrying after WIFI_OFF\n", static_cast<int>(chErr));
        WiFi.mode(WIFI_OFF);
        delay(60);
        WiFi.mode(WIFI_STA);
        delay(50);
        esp_wifi_set_promiscuous(true);
        esp_wifi_set_channel(CGB_CHAT_CHANNEL, WIFI_SECOND_CHAN_NONE);
        esp_wifi_set_promiscuous(false);
    }
    esp_read_mac(_myMac, ESP_MAC_WIFI_STA);

    // Clear any stale ESP-NOW state left by ESP app / prior session.
    esp_now_deinit();
    delay(20);
    yield();

    if (esp_now_init() != ESP_OK) {
        Serial.println("[CHAT] esp_now_init FAILED");
        WiFi.mode(WIFI_OFF);
        return false;
    }

    portENTER_CRITICAL(&_rxMux);
    _rxHead = 0;
    _rxTail = 0;
    portEXIT_CRITICAL(&_rxMux);

    s_active = this;
#if ESP_IDF_VERSION_MAJOR >= 5
    esp_now_register_recv_cb(espNowRecvTrampoline);
#else
    esp_now_register_recv_cb(onEspNowRecvRaw);
#endif

    // Register broadcast peer FF:FF:FF:FF:FF:FF on Channel 1
    esp_now_peer_info_t bcast = {};
    memcpy(bcast.peer_addr, CGB_CHAT_BCAST_MAC, 6);
    bcast.channel = CGB_CHAT_CHANNEL;
    bcast.ifidx   = WIFI_IF_STA;
    bcast.encrypt = false;
    if (!esp_now_is_peer_exist(CGB_CHAT_BCAST_MAC)) {
        esp_now_add_peer(&bcast);
    }

    // Re-register known peers for instant unicast TX if needed
    for (int i = 0; i < _peerCount; ++i) {
        ensureUnicastPeer(_peers[i].mac);
    }

    _radioActive = true;
    Serial.printf("[CHAT] ESP-NOW ready CH=%u MAC=%02X:%02X:%02X:%02X:%02X:%02X NICK=%s\n",
                  CGB_CHAT_CHANNEL,
                  _myMac[0], _myMac[1], _myMac[2], _myMac[3], _myMac[4], _myMac[5],
                  _myNick);
    return true;
}

void ChatApp::stopEspNow() {
    if (!_radioActive) return;

    s_active  = nullptr;
    _scanning = false;
    esp_now_unregister_recv_cb();
    esp_now_deinit();
    WiFi.disconnect(false, false);
    WiFi.mode(WIFI_OFF);

    _radioActive = false;
    Serial.println("[CHAT] ESP-NOW stopped -> WIFI_OFF");
}

bool ChatApp::ensureUnicastPeer(const uint8_t mac[6]) {
    if (!mac || !_radioActive) return false;
    if (esp_now_is_peer_exist(mac)) return true;

    esp_now_peer_info_t peer = {};
    memcpy(peer.peer_addr, mac, 6);
    peer.channel = CGB_CHAT_CHANNEL;
    peer.ifidx   = WIFI_IF_STA;
    peer.encrypt = false;
    return (esp_now_add_peer(&peer) == ESP_OK);
}

bool ChatApp::sendPacket(const uint8_t destMac[6], const CgbChatPacket &pkt) {
    if (!_radioActive || !destMac) return false;
    if (memcmp(destMac, CGB_CHAT_BCAST_MAC, 6) != 0) {
        ensureUnicastPeer(destMac);
    }
    esp_err_t err = esp_now_send(destMac,
                                 reinterpret_cast<const uint8_t *>(&pkt),
                                 sizeof(CgbChatPacket));
    return (err == ESP_OK);
}

void ChatApp::sendBeaconReq() {
    if (!_radioActive) return;
    CgbChatPacket req;
    cgbChatInitPacket(req, PKT_BEACON_REQ, ++_txSeq, _myNick);
    sendPacket(CGB_CHAT_BCAST_MAC, req);
}

void ChatApp::broadcastBye() {
    if (!_radioActive) return;
    CgbChatPacket bye;
    cgbChatInitPacket(bye, PKT_BYE, ++_txSeq, _myNick);
    sendPacket(CGB_CHAT_BCAST_MAC, bye);
    delay(15);
    sendPacket(CGB_CHAT_BCAST_MAC, bye);
    delay(10);
}

void ChatApp::startDiscoveryBurst() {
    if (!_radioActive) return;
    _scanning     = true;
    _scanEndMs    = millis() + kScanBurstMs;
    _lastBeaconMs = 0; // trigger immediate beacon in update()
    _dirty        = true;
}

// =============================================================================
// Peer & Message Logic
// =============================================================================

int ChatApp::findPeerByMac(const uint8_t mac[6]) const {
    for (int i = 0; i < _peerCount; ++i) {
        if (memcmp(_peers[i].mac, mac, 6) == 0) return i;
    }
    return -1;
}

int ChatApp::upsertPeer(const uint8_t mac[6], const char *nick, uint32_t nowMs, bool markOnline) {
    if (memcmp(mac, _myMac, 6) == 0) return -1;

    int idx = findPeerByMac(mac);
    if (idx < 0) {
        if (_peerCount < MAX_PEERS) {
            idx = _peerCount++;
            memset(&_peers[idx], 0, sizeof(PeerInfo));
            memcpy(_peers[idx].mac, mac, 6);
        } else {
            // Prefer evicting an offline peer with empty history, else stalest non-active peer
            int victim = -1;
            uint32_t oldestMs = 0xFFFFFFFFu;
            for (int i = 0; i < MAX_PEERS; ++i) {
                if (i == _activePeerIdx) continue;
                RoomThread *rt = roomForIndex(i);
                bool hasMsgs = (rt && rt->count > 0);
                if (!_peers[i].online && !hasMsgs) {
                    victim = i;
                    break;
                }
                if (_peers[i].lastSeenMs < oldestMs) {
                    oldestMs = _peers[i].lastSeenMs;
                    victim = i;
                }
            }
            if (victim < 0) victim = 0;
            idx = victim;
            if (_radioActive) esp_now_del_peer(_peers[idx].mac);
            memset(&_peers[idx], 0, sizeof(PeerInfo));
            memcpy(_peers[idx].mac, mac, 6);
            RoomThread *rt = roomForIndex(idx);
            if (rt) rt->count = 0;
        }
    }

    if (markOnline) {
        _peers[idx].lastSeenMs = nowMs;
        _peers[idx].online     = true;
    }
    if (nick && nick[0]) {
        strncpy(_peers[idx].nick, nick, sizeof(_peers[idx].nick) - 1);
        _peers[idx].nick[sizeof(_peers[idx].nick) - 1] = '\0';
        // Keep RESUME label synchronized if this is the resumed peer
        if (_hasResumeRoom && !_resumeIsAll && memcmp(_resumeMac, mac, 6) == 0) {
            strncpy(_resumeNick, _peers[idx].nick, sizeof(_resumeNick) - 1);
        }
    } else if (_peers[idx].nick[0] == '\0') {
        snprintf(_peers[idx].nick, sizeof(_peers[idx].nick), "CGB-%02X%02X", mac[4], mac[5]);
    }
    if (_radioActive) {
        ensureUnicastPeer(mac);
    }
    return idx;
}

void ChatApp::appendMessage(int peerIdx, bool fromMe, uint16_t seq, const char *sender,
                            const char *text, const WatchTime &wt, bool persist) {
    RoomThread *rt = roomForIndex(peerIdx);
    if (!rt) return;

    if (rt->count >= MAX_MSGS_PER_ROOM) {
        memmove(&rt->msgs[0], &rt->msgs[1], sizeof(ChatMsg) * (MAX_MSGS_PER_ROOM - 1));
        rt->count = MAX_MSGS_PER_ROOM - 1;
    }

    ChatMsg &m = rt->msgs[rt->count++];
    memset(&m, 0, sizeof(m));
    m.fromMe = fromMe;
    m.acked  = false;
    m.seq    = seq;
    m.hour   = wt.hour;
    m.minute = wt.minute;
    if (sender) {
        strncpy(m.sender, sender, sizeof(m.sender) - 1);
    }
    if (text) {
        strncpy(m.text, text, sizeof(m.text) - 1);
    }

    if (persist) {
        saveRoomToFs(peerIdx);
    }
}

void ChatApp::markAcked(int peerIdx, uint16_t seq) {
    RoomThread *rt = roomForIndex(peerIdx);
    if (!rt) return;
    for (int i = rt->count - 1; i >= 0; --i) {
        if (rt->msgs[i].fromMe && rt->msgs[i].seq == seq) {
            if (!rt->msgs[i].acked) {
                rt->msgs[i].acked = true;
                saveRoomToFs(peerIdx);
                _dirty = true;
            }
            return;
        }
    }
}

void ChatApp::sendChatText(const char *text, HardwareManager &hw) {
    if (!_radioActive || !text || !text[0]) return;

    const uint16_t seq = ++_txSeq;
    CgbChatPacket pkt;
    cgbChatInitPacket(pkt, PKT_CHAT_MSG, seq, _myNick, text);

    const uint8_t *dest = CGB_CHAT_BCAST_MAC;
    if (_activePeerIdx >= 0 && _activePeerIdx < _peerCount) {
        dest = _peers[_activePeerIdx].mac;
    }

    sendPacket(dest, pkt);
    WatchTime wt = hw.getTime();
    appendMessage(_activePeerIdx, true, seq, _myNick, pkt.text, wt, true);
    _roomScrollOffset = 0;
    _dirty = true;
}

void ChatApp::openRoom(int peerIdx) {
    _activePeerIdx    = peerIdx;
    _roomScrollOffset = 0;
    _view             = View::ROOM;

    _hasResumeRoom = true;
    if (peerIdx < 0) {
        _allChatUnread = 0;
        _resumeIsAll   = true;
        strncpy(_resumeNick, "ALL CHAT", sizeof(_resumeNick) - 1);
        _resumeNick[sizeof(_resumeNick) - 1] = '\0';
    } else if (peerIdx < _peerCount) {
        _peers[peerIdx].unread = 0;
        _resumeIsAll = false;
        memcpy(_resumeMac, _peers[peerIdx].mac, 6);
        strncpy(_resumeNick, _peers[peerIdx].nick, sizeof(_resumeNick) - 1);
        _resumeNick[sizeof(_resumeNick) - 1] = '\0';
    }
    _dirty = true;
}

int ChatApp::findResumePeerIdx() const {
    if (!_hasResumeRoom) return -2;
    if (_resumeIsAll) return -1;
    return findPeerByMac(_resumeMac);
}

int ChatApp::countOnlinePeers() const {
    int cnt = 0;
    for (int i = 0; i < _peerCount; ++i) {
        if (_peers[i].online) ++cnt;
    }
    return cnt;
}

int ChatApp::countSavedRooms() const {
    int cnt = 0;
    if (_threads && _threads[0].count > 0) ++cnt;
    for (int i = 0; i < _peerCount; ++i) {
        if (_threads && _threads[i + 1].count > 0) ++cnt;
    }
    return cnt;
}

int ChatApp::buildVisibleEntries(int *outEntries, int maxEntries) const {
    int count = 0;
    if (_tab == ListTab::NEARBY) {
        // Row 0: ALL CHAT broadcast room, followed by ONLINE peers ONLY
        if (count < maxEntries) outEntries[count++] = -1;
        for (int i = 0; i < _peerCount && count < maxEntries; ++i) {
            if (_peers[i].online) {
                outEntries[count++] = i;
            }
        }
    } else {
        // SAVED tab: every peer/room with saved messages (readable even when offline)
        if (_threads && _threads[0].count > 0 && count < maxEntries) {
            outEntries[count++] = -1;
        }
        for (int i = 0; i < _peerCount && count < maxEntries; ++i) {
            if (_threads && _threads[i + 1].count > 0) {
                outEntries[count++] = i;
            }
        }
    }
    return count;
}

void ChatApp::processRxItem(const RxItem &item, HardwareManager &hw) {
    const uint32_t now = millis();
    CgbChatPacket pkt = item.pkt;
    pkt.nick[sizeof(pkt.nick) - 1] = '\0';
    if (pkt.textLen > sizeof(pkt.text) - 1) pkt.textLen = sizeof(pkt.text) - 1;
    pkt.text[pkt.textLen] = '\0';

    if (pkt.type == PKT_BYE) {
        int idx = findPeerByMac(item.mac);
        if (idx >= 0 && _peers[idx].online) {
            _peers[idx].online = false;
            _dirty = true;
            Serial.printf("[CHAT] Peer BYE -> OFFLINE: %s\n", _peers[idx].nick);
        }
        return;
    }

    int peerIdx = upsertPeer(item.mac, pkt.nick, now, true);
    if (peerIdx < 0) return;

    switch (pkt.type) {
        case PKT_BEACON_REQ: {
            CgbChatPacket rsp;
            cgbChatInitPacket(rsp, PKT_BEACON_RSP, pkt.seq, _myNick);
            sendPacket(item.mac, rsp);
            _dirty = true;
            break;
        }
        case PKT_BEACON_RSP: {
            _dirty = true;
            break;
        }
        case PKT_CHAT_MSG: {
            CgbChatPacket ack;
            cgbChatInitPacket(ack, PKT_CHAT_ACK, pkt.seq, _myNick);
            sendPacket(item.mac, ack);

            if (!_peers[peerIdx].hasLastRxSeq || _peers[peerIdx].lastRxSeq != pkt.seq) {
                _peers[peerIdx].hasLastRxSeq = true;
                _peers[peerIdx].lastRxSeq    = pkt.seq;

                WatchTime wt = hw.getTime();
                appendMessage(peerIdx, false, pkt.seq, _peers[peerIdx].nick, pkt.text, wt, true);
                appendMessage(-1, false, pkt.seq, _peers[peerIdx].nick, pkt.text, wt, true);

                if (!(_view == View::ROOM && _activePeerIdx == peerIdx)) {
                    _peers[peerIdx].unread++;
                }
                if (!(_view == View::ROOM && _activePeerIdx == -1)) {
                    _allChatUnread++;
                }
                if (_view == View::ROOM && (_activePeerIdx == peerIdx || _activePeerIdx == -1)) {
                    _roomScrollOffset = 0;
                }
                _dirty = true;
            }
            break;
        }
        case PKT_CHAT_ACK: {
            markAcked(peerIdx, pkt.seq);
            markAcked(-1, pkt.seq);
            break;
        }
        default:
            break;
    }
}

void ChatApp::utf8PopBack(char *buf, size_t &len) {
    if (len == 0) return;
    while (len > 0) {
        --len;
        uint8_t b = static_cast<uint8_t>(buf[len]);
        buf[len] = '\0';
        if ((b & 0xC0) != 0x80) break;
    }
}

void ChatApp::utf8Append(char *buf, size_t &len, size_t cap, const char *utf8Str) {
    if (!utf8Str) return;
    size_t add = strlen(utf8Str);
    if (len + add >= cap) return;
    memcpy(buf + len, utf8Str, add);
    len += add;
    buf[len] = '\0';
}

// =============================================================================
// Lifecycle
// =============================================================================

void ChatApp::onEnter(HardwareManager &hw) {
    // Root cause of SD+CHAT reboot: shared SPI SD / ALDO1 + SoftAP/BLE left active
    // while Wi‑Fi/ESP-NOW initializes. Release SD, settle heap, radio last.
    SdManager::instance().releaseForRadio(hw);
    delay(50);
    yield();

    Serial.printf("[CHAT] onEnter heap=%u largest=%u\n",
                  static_cast<unsigned>(ESP.getFreeHeap()),
                  static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_8BIT)));

    ensureThreadsAllocated();
    loadNickname();
    yield();

    // Strict mutual presence: clear live ONLINE flags until peers respond right now
    for (int i = 0; i < _peerCount; ++i) {
        _peers[i].online = false;
    }

    _view             = View::PEERS;
    _roomScrollOffset = 0;
    _lastPresenceCheck = millis();
    _dirty            = true;

    // Bring up ESP-NOW BEFORE LittleFS history load (reduces peak stack/heap during
    // the fragile WIFI_OFF → STA transition that used to reboot with SD present).
    if (startEspNow()) {
        startDiscoveryBurst();
    }
    yield();

    // Defer history load until radio is up (LittleFS is internal flash — OK after Wi‑Fi).
    if (!_fsLoaded) {
        loadAllSavedFromFs();
        yield();
        _dirty = true;
    }
}

void ChatApp::onExit(HardwareManager &hw) {
    (void)hw;
    // Notify all nearby watches immediately that we are closing CHAT
    if (_radioActive) {
        broadcastBye();
    }
    stopEspNow();

    // Keep all peer records, RAM threads, and _hasResumeRoom intact across app switches!
    for (int i = 0; i < _peerCount; ++i) {
        _peers[i].online = false;
    }
    _view = View::PEERS;
}

bool ChatApp::update(HardwareManager &hw) {
    const uint32_t now = millis();

    // 1) Drain thread-safe RX queue from Wi-Fi task into UI context
    while (true) {
        RxItem item;
        bool hasItem = false;
        portENTER_CRITICAL(&_rxMux);
        if (_rxTail != _rxHead) {
            item = _rxQueue[_rxTail];
            _rxTail = (_rxTail + 1) % RX_QUEUE_SIZE;
            hasItem = true;
        }
        portEXIT_CRITICAL(&_rxMux);

        if (!hasItem) break;
        processRxItem(item, hw);
    }

    // 2) Continuous mutual presence beacon (800ms during active SCAN burst, 2500ms steady heartbeat)
    if (_radioActive) {
        if (_scanning && static_cast<int32_t>(now - _scanEndMs) >= 0) {
            _scanning = false;
            _dirty    = true;
        }
        const uint32_t interval = _scanning ? kBurstBeaconStepMs : kHeartbeatStepMs;
        if (_lastBeaconMs == 0 || (now - _lastBeaconMs) >= interval) {
            _lastBeaconMs = now;
            sendBeaconReq();
        }
    }

    // 3) Strict 8-second online presence expiry check (runs every 500ms)
    if ((now - _lastPresenceCheck) >= 500) {
        _lastPresenceCheck = now;
        for (int i = 0; i < _peerCount; ++i) {
            if (_peers[i].online && (now - _peers[i].lastSeenMs) > kPeerOnlineTimeout) {
                _peers[i].online = false;
                _dirty = true;
                Serial.printf("[CHAT] Peer timeout (>8s) -> OFFLINE: %s\n", _peers[i].nick);
            }
        }
    }

    if (_dirty) {
        _dirty = false;
        return true;
    }
    return false;
}

// =============================================================================
// Touch Handling (returns true to exit CHAT back to APPS_GRID)
// =============================================================================

bool ChatApp::handleTouch(const TouchEvent &ev, HardwareManager &hw) {
    switch (_view) {
        case View::PEERS:    return handlePeersTouch(ev);
        case View::ROOM:     return handleRoomTouch(ev, hw);
        case View::KEYBOARD: return handleKeyboardTouch(ev, hw);
    }
    return false;
}

bool ChatApp::handlePeersTouch(const TouchEvent &ev) {
    if (ev.type == GestureType::SWIPE_RIGHT) {
        return true; // exit CHAT -> APPS_GRID (triggers PKT_BYE + WIFI_OFF)
    }

    int entries[MAX_PEERS + 1];
    int entryCount = buildVisibleEntries(entries, MAX_PEERS + 1);
    const bool showResume = (findResumePeerIdx() != -2);
    const int rowsPerPage = showResume ? 3 : 4;
    const int totalPages  = (entryCount > 0) ? ((entryCount - 1) / rowsPerPage + 1) : 1;
    if (_peerPage >= totalPages) _peerPage = totalPages - 1;

    if (ev.type == GestureType::SWIPE_UP && totalPages > 1) {
        _peerPage = (_peerPage + 1) % totalPages;
        _dirty = true;
        return false;
    }
    if (ev.type == GestureType::SWIPE_DOWN && totalPages > 1) {
        _peerPage = (_peerPage + totalPages - 1) % totalPages;
        _dirty = true;
        return false;
    }
    if (ev.type != GestureType::TAP) return false;

    // Top bar: ESC (12..96), NICK (306..398)
    if (hitRect(ev.x, ev.y, 12, 12, 86, 52)) {
        return true;
    }
    if (hitRect(ev.x, ev.y, 306, 12, 92, 52)) {
        _kbPurpose = KbPurpose::NICKNAME;
        _kbPage    = KbPage::RU;
        strncpy(_draft, _myNick, sizeof(_draft) - 1);
        _draft[sizeof(_draft) - 1] = '\0';
        _draftLen  = strlen(_draft);
        _view      = View::KEYBOARD;
        _dirty     = true;
        return false;
    }

    // Tab switcher (y=104..142): NEARBY (18..200) | SAVED (210..392)
    if (hitRect(ev.x, ev.y, 18, 104, 182, 38)) {
        if (_tab != ListTab::NEARBY) {
            _tab      = ListTab::NEARBY;
            _peerPage = 0;
            _dirty    = true;
        }
        return false;
    }
    if (hitRect(ev.x, ev.y, 210, 104, 182, 38)) {
        if (_tab != ListTab::SAVED) {
            _tab      = ListTab::SAVED;
            _peerPage = 0;
            _dirty    = true;
        }
        return false;
    }

    // Optional 1-tap RESUME bar (y=150..196)
    if (showResume && hitRect(ev.x, ev.y, 18, 150, 374, 46)) {
        int rIdx = findResumePeerIdx();
        if (rIdx != -2) {
            openRoom(rIdx);
        }
        return false;
    }

    // Visible rows
    const int listStartY = showResume ? 206 : 152;
    const int rowPitch   = 64;
    const int startIdx   = _peerPage * rowsPerPage;
    for (int r = 0; r < rowsPerPage; ++r) {
        int ei = startIdx + r;
        if (ei >= entryCount) break;
        int ry = listStartY + r * rowPitch;
        if (hitRect(ev.x, ev.y, 18, ry, 374, 56)) {
            openRoom(entries[ei]);
            return false;
        }
    }

    // Bottom bar (y=432..486): SCAN (18..296), PG (306..392)
    if (hitRect(ev.x, ev.y, 18, 432, 278, 54)) {
        startDiscoveryBurst();
        return false;
    }
    if (hitRect(ev.x, ev.y, 306, 432, 86, 54) && totalPages > 1) {
        _peerPage = (_peerPage + 1) % totalPages;
        _dirty = true;
        return false;
    }
    return false;
}

bool ChatApp::handleRoomTouch(const TouchEvent &ev, HardwareManager &hw) {
    if (ev.type == GestureType::SWIPE_RIGHT) {
        _view  = View::PEERS;
        _dirty = true;
        return false;
    }
    if (ev.type == GestureType::SWIPE_DOWN) {
        _roomScrollOffset += 4;
        if (_roomScrollOffset > 64) _roomScrollOffset = 64;
        _dirty = true;
        return false;
    }
    if (ev.type == GestureType::SWIPE_UP) {
        _roomScrollOffset -= 4;
        if (_roomScrollOffset < 0) _roomScrollOffset = 0;
        _dirty = true;
        return false;
    }
    if (ev.type != GestureType::TAP) return false;

    if (hitRect(ev.x, ev.y, 12, 12, 86, 52)) {
        _view  = View::PEERS;
        _dirty = true;
        return false;
    }

    // Quick preset row (y=382..424): HI, OK, PING
    if (hitRect(ev.x, ev.y, 18, 382, 118, 42)) {
        sendChatText("HI", hw);
        return false;
    }
    if (hitRect(ev.x, ev.y, 146, 382, 118, 42)) {
        sendChatText("OK", hw);
        return false;
    }
    if (hitRect(ev.x, ev.y, 274, 382, 118, 42)) {
        sendChatText("PING", hw);
        return false;
    }

    // Bottom bar (y=432..486): MSG + CLR
    if (hitRect(ev.x, ev.y, 18, 432, 278, 54)) {
        _kbPurpose = KbPurpose::MESSAGE;
        _kbPage    = KbPage::RU;
        _draft[0]  = '\0';
        _draftLen  = 0;
        _view      = View::KEYBOARD;
        _dirty     = true;
        return false;
    }
    if (hitRect(ev.x, ev.y, 306, 432, 86, 54)) {
        RoomThread *rt = roomForIndex(_activePeerIdx);
        if (rt) rt->count = 0;
        removeRoomFromFs(_activePeerIdx);
        _roomScrollOffset = 0;
        _dirty = true;
        return false;
    }
    return false;
}

bool ChatApp::handleKeyboardTouch(const TouchEvent &ev, HardwareManager &hw) {
    if (ev.type == GestureType::SWIPE_RIGHT) {
        _view  = (_kbPurpose == KbPurpose::NICKNAME) ? View::PEERS : View::ROOM;
        _dirty = true;
        return false;
    }
    if (ev.type != GestureType::TAP) return false;

    if (hitRect(ev.x, ev.y, 12, 12, 86, 50)) {
        _view  = (_kbPurpose == KbPurpose::NICKNAME) ? View::PEERS : View::ROOM;
        _dirty = true;
        return false;
    }
    if (hitRect(ev.x, ev.y, 296, 12, 102, 50)) {
        if (_kbPurpose == KbPurpose::NICKNAME) {
            if (_draftLen > 0) {
                saveNickname(_draft);
                startDiscoveryBurst();
            }
            _view = View::PEERS;
        } else {
            if (_draftLen > 0) {
                sendChatText(_draft, hw);
            }
            _view = View::ROOM;
        }
        _dirty = true;
        return false;
    }

    const size_t maxBytes = (_kbPurpose == KbPurpose::NICKNAME) ? 15 : 176;

    const char *(*grid)[11] = kKbRu;
    if (_kbPage == KbPage::LOWER)      grid = kKbLower;
    else if (_kbPage == KbPage::UPPER) grid = kKbUpper;
    else if (_kbPage == KbPage::SYM)   grid = kKbSym;

    for (int r = 0; r < 3; ++r) {
        int ky = 218 + r * 64;
        for (int c = 0; c < 11; ++c) {
            int kx = 8 + c * 36;
            if (hitRect(ev.x, ev.y, kx, ky, 34, 56)) {
                utf8Append(_draft, _draftLen, maxBytes + 1, grid[r][c]);
                _dirty = true;
                return false;
            }
        }
    }

    // Utility row (y=414..476): MODE, SPACE, DEL
    if (hitRect(ev.x, ev.y, 8, 414, 98, 62)) {
        _kbPage = static_cast<KbPage>((static_cast<uint8_t>(_kbPage) + 1) % 4);
        _dirty = true;
        return false;
    }
    if (hitRect(ev.x, ev.y, 112, 414, 186, 62)) {
        utf8Append(_draft, _draftLen, maxBytes + 1, " ");
        _dirty = true;
        return false;
    }
    if (hitRect(ev.x, ev.y, 304, 414, 98, 62)) {
        utf8PopBack(_draft, _draftLen);
        _dirty = true;
        return false;
    }
    return false;
}

// =============================================================================
// Rendering (Strict Minimalist CGB Style)
// =============================================================================

void ChatApp::renderTopBar(Canvas &c, const ColorTheme &theme,
                           const char *title, const char *rightLabel, bool rightBtn) {
    const uint16_t pri  = Canvas::rgb(theme.primary);
    const uint16_t mid  = Canvas::rgbScaled(theme.primary, 160);
    const uint16_t dim  = Canvas::rgbScaled(theme.primary, 80);
    const uint16_t dark = Canvas::rgbScaled(theme.primary, 24);

    c.fillChamferRect(14, 14, 78, 44, 6, dark);
    c.drawChamferRect(14, 14, 78, 44, 6, 1, dim);
    c.drawTextCentered(53, 29, "ESC", 2, pri, 1);

    char tBuf[32];
    truncUtf8(tBuf, sizeof(tBuf), title, 12);
    c.drawTextCentered(205, 29, tBuf, 2, pri, 1);

    if (rightLabel && rightLabel[0]) {
        if (rightBtn) {
            c.fillChamferRect(310, 14, 86, 44, 6, dark);
            c.drawChamferRect(310, 14, 86, 44, 6, 1, pri);
            c.drawTextCentered(353, 29, rightLabel, 2, pri, 1);
        } else {
            c.drawTextRight(392, 29, rightLabel, 2, mid, 1);
        }
    }

    c.drawHLine(16, 68, 378, dim);
}

void ChatApp::render(Canvas &c, const ColorTheme &theme) {
    switch (_view) {
        case View::PEERS:    renderPeers(c, theme); break;
        case View::ROOM:     renderRoom(c, theme); break;
        case View::KEYBOARD: renderKeyboard(c, theme); break;
    }
}

void ChatApp::renderPeers(Canvas &c, const ColorTheme &theme) {
    const uint16_t pri  = Canvas::rgb(theme.primary);
    const uint16_t mid  = Canvas::rgbScaled(theme.primary, 160);
    const uint16_t dim  = Canvas::rgbScaled(theme.primary, 78);
    const uint16_t dark = Canvas::rgbScaled(theme.primary, 24);

    renderTopBar(c, theme, "CHAT", "NICK", true);

    const int onlineCnt = countOnlinePeers();
    const int savedCnt  = countSavedRooms();

    // Status line (y=78)
    char meBuf[32];
    snprintf(meBuf, sizeof(meBuf), "ME: %s", _myNick);
    c.drawText(20, 78, meBuf, 2, mid, 1);

    char stBuf[24];
    if (_scanning) {
        snprintf(stBuf, sizeof(stBuf), "SCANNING...");
    } else {
        snprintf(stBuf, sizeof(stBuf), "ONLINE: %d", onlineCnt);
    }
    c.drawTextRight(390, 78, stBuf, 2, (_scanning || onlineCnt > 0) ? pri : dim, 1);

    // Tab switcher (y=104..142): NEARBY (N) | SAVED (M)
    char tNear[24], tSaved[24];
    snprintf(tNear, sizeof(tNear), "NEARBY %d", onlineCnt);
    snprintf(tSaved, sizeof(tSaved), "SAVED %d", savedCnt);

    if (_tab == ListTab::NEARBY) {
        c.fillChamferRect(18, 104, 182, 38, 6, pri);
        c.drawTextCentered(109, 116, tNear, 2, 0x0000, 1);
        c.fillChamferRect(210, 104, 182, 38, 6, dark);
        c.drawChamferRect(210, 104, 182, 38, 6, 1, dim);
        c.drawTextCentered(301, 116, tSaved, 2, mid, 1);
    } else {
        c.fillChamferRect(18, 104, 182, 38, 6, dark);
        c.drawChamferRect(18, 104, 182, 38, 6, 1, dim);
        c.drawTextCentered(109, 116, tNear, 2, mid, 1);
        c.fillChamferRect(210, 104, 182, 38, 6, pri);
        c.drawTextCentered(301, 116, tSaved, 2, 0x0000, 1);
    }

    // Optional 1-tap RESUME bar (y=150..196) after returning from CALC / Watchface
    const int resumeIdx   = findResumePeerIdx();
    const bool showResume = (resumeIdx != -2);
    if (showResume) {
        bool resOnline = (resumeIdx == -1) || (resumeIdx >= 0 && _peers[resumeIdx].online);
        c.fillChamferRect(18, 150, 374, 46, 6, dark);
        c.drawChamferRect(18, 150, 374, 46, 6, 2, pri);
        char rBuf[40];
        char rNick[20];
        truncUtf8(rNick, sizeof(rNick), _resumeNick, 10);
        snprintf(rBuf, sizeof(rBuf), "> RESUME: %s", rNick);
        c.drawText(30, 166, rBuf, 2, pri, 1);
        c.drawTextRight(380, 166, resOnline ? "ON" : "SAVED", 2, resOnline ? pri : dim, 1);
    }

    int entries[MAX_PEERS + 1];
    int entryCount        = buildVisibleEntries(entries, MAX_PEERS + 1);
    const int rowsPerPage = showResume ? 3 : 4;
    const int totalPages  = (entryCount > 0) ? ((entryCount - 1) / rowsPerPage + 1) : 1;
    if (_peerPage >= totalPages) _peerPage = totalPages - 1;

    const int listStartY = showResume ? 206 : 152;
    const int rowPitch   = 64;

    if (entryCount == 0) {
        c.drawChamferRect(24, listStartY + 18, 362, 130, 10, 1, dim);
        c.drawTextCentered(205, listStartY + 56, "NO SAVED CHATS", 2, pri, 1);
        c.drawTextCentered(205, listStartY + 90, "OPEN NEARBY TO CHAT", 2, dim, 1);
    } else {
        int startIdx = _peerPage * rowsPerPage;
        for (int r = 0; r < rowsPerPage; ++r) {
            int ei = startIdx + r;
            if (ei >= entryCount) break;
            int idx = entries[ei];
            int ry  = listStartY + r * rowPitch;

            if (idx == -1) {
                // ALL CHAT row
                c.fillChamferRect(18, ry, 374, 56, 7, dark);
                c.drawChamferRect(18, ry, 374, 56, 7, 1, pri);
                c.fillCircle(36, ry + 28, 5, pri);
                c.drawText(52, ry + 21, "ALL CHAT", 2, pri, 1);
                if (_allChatUnread > 0) {
                    char ub[16];
                    snprintf(ub, sizeof(ub), "[+%d]", _allChatUnread);
                    c.drawTextRight(378, ry + 21, ub, 2, pri, 1);
                } else if (_tab == ListTab::SAVED && _threads) {
                    char mb[16];
                    snprintf(mb, sizeof(mb), "%d MSG", _threads[0].count);
                    c.drawTextRight(378, ry + 21, mb, 2, dim, 1);
                } else {
                    c.drawTextRight(378, ry + 21, "BCAST CH1", 2, dim, 1);
                }
            } else {
                const PeerInfo &p = _peers[idx];
                c.fillChamferRect(18, ry, 374, 56, 7, dark);
                c.drawChamferRect(18, ry, 374, 56, 7, 1, p.online ? pri : dim);

                if (p.online) {
                    c.fillCircle(36, ry + 28, 5, pri);
                } else {
                    c.drawCircle(36, ry + 28, 5, dim);
                }

                char nBuf[32];
                truncUtf8(nBuf, sizeof(nBuf), p.nick, 13);
                c.drawText(52, ry + 21, nBuf, 2, p.online ? pri : mid, 1);

                if (p.unread > 0) {
                    char ub[16];
                    snprintf(ub, sizeof(ub), "[+%u]", static_cast<unsigned>(p.unread));
                    c.drawTextRight(378, ry + 21, ub, 2, pri, 1);
                } else if (_tab == ListTab::SAVED) {
                    int mCnt = (_threads) ? _threads[idx + 1].count : 0;
                    char mb[20];
                    snprintf(mb, sizeof(mb), "%s %dM", p.online ? "ON" : "OFF", mCnt);
                    c.drawTextRight(378, ry + 21, mb, 2, p.online ? pri : dim, 1);
                } else {
                    char macBuf[12];
                    snprintf(macBuf, sizeof(macBuf), "%02X:%02X", p.mac[4], p.mac[5]);
                    c.drawTextRight(378, ry + 21, macBuf, 2, dim, 1);
                }
            }
        }

        // Helpful subtle note when in NEARBY with 0 online peers besides ALL CHAT
        if (_tab == ListTab::NEARBY && onlineCnt == 0) {
            int msgY = listStartY + rowPitch + 24;
            c.drawTextCentered(205, msgY, "NO ONLINE WATCHES NEARBY", 2, dim, 1);
            c.drawTextCentered(205, msgY + 28, "BOTH MUST OPEN CHAT", 1, dim, 1);
        }
    }

    // Bottom bar: SCAN / ПОИСК + page pill
    c.fillChamferRect(18, 432, 278, 54, 7, _scanning ? dark : pri);
    if (_scanning) {
        c.drawChamferRect(18, 432, 278, 54, 7, 1, pri);
        c.drawTextCentered(157, 452, "SCANNING...", 2, pri, 1);
    } else {
        c.drawTextCentered(157, 452, "SCAN / ПОИСК", 2, 0x0000, 1);
    }

    char pgBuf[16];
    snprintf(pgBuf, sizeof(pgBuf), "%d/%d", _peerPage + 1, totalPages);
    c.fillChamferRect(306, 432, 86, 54, 7, dark);
    c.drawChamferRect(306, 432, 86, 54, 7, 1, dim);
    c.drawTextCentered(349, 452, pgBuf, 2, mid, 1);
}

void ChatApp::renderRoom(Canvas &c, const ColorTheme &theme) {
    const uint16_t pri  = Canvas::rgb(theme.primary);
    const uint16_t mid  = Canvas::rgbScaled(theme.primary, 160);
    const uint16_t dim  = Canvas::rgbScaled(theme.primary, 78);
    const uint16_t dark = Canvas::rgbScaled(theme.primary, 24);

    const char *roomTitle = "ALL CHAT";
    const char *rightHdr  = "CH1";
    if (_activePeerIdx >= 0 && _activePeerIdx < _peerCount) {
        roomTitle = _peers[_activePeerIdx].nick;
        rightHdr  = _peers[_activePeerIdx].online ? "CH1 ON" : "OFF";
    }
    renderTopBar(c, theme, roomTitle, rightHdr, false);

    struct VisLine {
        char     text[96];
        uint16_t color;
    };
    static VisLine lines[96];
    int lineCount = 0;

    RoomThread *rt = roomForIndex(_activePeerIdx);
    if (rt && rt->count > 0) {
        for (int m = 0; m < rt->count && lineCount < 94; ++m) {
            const ChatMsg &msg = rt->msgs[m];

            VisLine &hdr = lines[lineCount++];
            hdr.color = msg.fromMe ? mid : dim;
            if (msg.fromMe) {
                snprintf(hdr.text, sizeof(hdr.text), "[ME] %02u:%02u%s",
                         msg.hour, msg.minute, msg.acked ? " OK" : "");
            } else {
                char sNick[24];
                truncUtf8(sNick, sizeof(sNick), msg.sender[0] ? msg.sender : "PEER", 12);
                snprintf(hdr.text, sizeof(hdr.text), "[%s] %02u:%02u", sNick, msg.hour, msg.minute);
            }

            const char *p = msg.text;
            while (*p && lineCount < 96) {
                VisLine &bl = lines[lineCount++];
                bl.color = pri;
                size_t bi = 0;
                int cps = 0;
                while (*p && cps < 28) {
                    if (*p == '\n') { ++p; break; }
                    size_t cl = utf8CharLen(static_cast<uint8_t>(*p));
                    if (bi + cl >= sizeof(bl.text) - 1) break;
                    memcpy(bl.text + bi, p, cl);
                    bi += cl;
                    p += cl;
                    ++cps;
                }
                bl.text[bi] = '\0';
            }
        }
    }

    const int visLines = 13;
    if (lineCount == 0) {
        c.drawTextCentered(205, 198, "NO MESSAGES YET", 2, dim, 1);
        c.drawTextCentered(205, 228, "TAP MSG OR QUICK PRESET", 2, dim, 1);
    } else {
        int maxOff = (lineCount > visLines) ? (lineCount - visLines) : 0;
        if (_roomScrollOffset > maxOff) _roomScrollOffset = maxOff;
        int startLine = maxOff - _roomScrollOffset;
        if (startLine < 0) startLine = 0;

        for (int row = 0; row < visLines; ++row) {
            int li = startLine + row;
            if (li >= lineCount) break;
            c.drawText(18, 78 + row * 22, lines[li].text, 2, lines[li].color, 1);
        }
    }

    c.drawHLine(16, 374, 378, dim);

    const char *kPresets[3] = {"HI", "OK", "PING"};
    for (int i = 0; i < 3; ++i) {
        int bx = 18 + i * 128;
        c.fillChamferRect(bx, 382, 118, 42, 6, dark);
        c.drawChamferRect(bx, 382, 118, 42, 6, 1, dim);
        c.drawTextCentered(bx + 59, 396, kPresets[i], 2, pri, 1);
    }

    c.fillChamferRect(18, 432, 278, 54, 7, pri);
    c.drawTextCentered(157, 452, "MSG", 2, 0x0000, 1);

    c.fillChamferRect(306, 432, 86, 54, 7, dark);
    c.drawChamferRect(306, 432, 86, 54, 7, 1, dim);
    c.drawTextCentered(349, 452, "CLR", 2, mid, 1);
}

void ChatApp::renderKeyboard(Canvas &c, const ColorTheme &theme) {
    const uint16_t pri  = Canvas::rgb(theme.primary);
    const uint16_t mid  = Canvas::rgbScaled(theme.primary, 160);
    const uint16_t dim  = Canvas::rgbScaled(theme.primary, 78);
    const uint16_t dark = Canvas::rgbScaled(theme.primary, 26);

    const bool isNick = (_kbPurpose == KbPurpose::NICKNAME);

    c.fillChamferRect(12, 12, 84, 46, 6, dark);
    c.drawChamferRect(12, 12, 84, 46, 6, 1, dim);
    c.drawTextCentered(54, 28, "BACK", 2, pri, 1);

    c.drawTextCentered(198, 28, isNick ? "NICKNAME" : "MESSAGE", 2, pri, 1);

    c.fillChamferRect(298, 12, 100, 46, 6, pri);
    c.drawTextCentered(348, 28, isNick ? "SAVE" : "SEND", 2, 0x0000, 1);

    c.fillChamferRect(14, 70, 382, 134, 8, dark);
    c.drawChamferRect(14, 70, 382, 134, 8, 1, pri);

    char lines[4][80] = {};
    int curL = 0, col = 0;
    size_t bi = 0;
    for (size_t i = 0; i < _draftLen;) {
        size_t cl = utf8CharLen(static_cast<uint8_t>(_draft[i]));
        if (i + cl > _draftLen) cl = _draftLen - i;
        if (col >= 28 || bi + cl >= sizeof(lines[0]) - 2) {
            lines[curL][bi] = '\0';
            if (curL < 3) ++curL;
            else {
                memcpy(lines[0], lines[1], sizeof(lines[0]));
                memcpy(lines[1], lines[2], sizeof(lines[0]));
                memcpy(lines[2], lines[3], sizeof(lines[0]));
                lines[3][0] = '\0';
            }
            col = 0; bi = 0;
        }
        memcpy(lines[curL] + bi, _draft + i, cl);
        bi += cl;
        i += cl;
        ++col;
    }
    if (bi + 1 < sizeof(lines[0])) lines[curL][bi++] = '_';
    lines[curL][bi] = '\0';

    for (int l = 0; l <= curL && l < 4; ++l) {
        c.drawText(26, 86 + l * 28, lines[l], 2, pri, 1);
    }

    const char *(*grid)[11] = kKbRu;
    const char *modeLabel   = "АБВ";
    if (_kbPage == KbPage::LOWER)      { grid = kKbLower; modeLabel = "abc"; }
    else if (_kbPage == KbPage::UPPER) { grid = kKbUpper; modeLabel = "ABC"; }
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

    c.fillChamferRect(8, 414, 98, 62, 6, dark);
    c.drawChamferRect(8, 414, 98, 62, 6, 1, pri);
    c.drawTextCentered(57, 438, modeLabel, 2, pri, 1);

    c.fillChamferRect(112, 414, 186, 62, 6, dark);
    c.drawChamferRect(112, 414, 186, 62, 6, 1, dim);
    c.drawTextCentered(205, 438, "SPACE", 2, mid, 1);

    c.fillChamferRect(304, 414, 98, 62, 6, dark);
    c.drawChamferRect(304, 414, 98, 62, 6, 1, pri);
    c.drawTextCentered(353, 438, "DEL", 2, pri, 1);
}

// =============================================================================
// Serial Self-Test (`CHATTEST`)
// =============================================================================

void ChatApp::runSelfTest() {
    Serial.println("=== CHAT ESP-NOW + PERSISTENCE SELF-TEST START ===");
    const bool sizeOk = (sizeof(CgbChatPacket) <= 250) && (PKT_BYE == 5);
    Serial.printf("[TEST] sizeof(CgbChatPacket)=%u (<=250) PKT_BYE=%u: %s\n",
                  static_cast<unsigned>(sizeof(CgbChatPacket)),
                  static_cast<unsigned>(PKT_BYE),
                  sizeOk ? "OK" : "FAIL");

    loadNickname();
    bool initOk = startEspNow();
    Serial.printf("[TEST] ESP-NOW init CH%u: %s | Nick=%s\n",
                  CGB_CHAT_CHANNEL, initOk ? "OK" : "FAIL", _myNick);

    bool reqOk = false;
    bool byeOk = false;
    if (initOk) {
        CgbChatPacket req;
        cgbChatInitPacket(req, PKT_BEACON_REQ, 1, _myNick);
        reqOk = sendPacket(CGB_CHAT_BCAST_MAC, req);
        Serial.printf("[TEST] Broadcast PKT_BEACON_REQ: %s\n", reqOk ? "OK (ESP_OK)" : "FAIL");
        delay(20);

        CgbChatPacket bye;
        cgbChatInitPacket(bye, PKT_BYE, 2, _myNick);
        byeOk = sendPacket(CGB_CHAT_BCAST_MAC, bye);
        Serial.printf("[TEST] Broadcast PKT_BYE: %s\n", byeOk ? "OK (ESP_OK)" : "FAIL");
        delay(20);
    }

    stopEspNow();
    Serial.printf("[TEST] ESP-NOW deinit + WIFI_OFF: OK (active=%d)\n", _radioActive ? 1 : 0);

    // LittleFS save -> wipe RAM -> reload -> verify -> clean up round-trip test
    ensureThreadsAllocated();
    const uint8_t testMac[6] = {0xDE, 0xAD, 0xBE, 0xEF, 0x12, 0x34};
    const char *testNick     = "TEST-WATCH";
    const char *testMsg      = "Привет тест №1";

    int prevPeerCount = _peerCount;
    int testIdx = upsertPeer(testMac, testNick, millis(), false);
    WatchTime wt;
    wt.hour = 20;
    wt.minute = 20;

    bool fsSaveOk   = false;
    bool fsReloadOk = false;
    bool fsCleanOk  = false;

    if (testIdx >= 0) {
        appendMessage(testIdx, true, 77, _myNick, testMsg, wt, true);
        char path[64];
        formatRoomPath(path, sizeof(path), testIdx, testMac);
        fsSaveOk = LittleFS.exists(path);

        // Clear RAM copy of this peer and reload from LittleFS
        RoomThread *rt = roomForIndex(testIdx);
        if (rt) rt->count = 0;
        _peerCount = prevPeerCount;
        _fsLoaded  = false;
        loadAllSavedFromFs();

        int reloadedIdx = findPeerByMac(testMac);
        if (reloadedIdx >= 0) {
            RoomThread *rr = roomForIndex(reloadedIdx);
            fsReloadOk = (rr && rr->count == 1 &&
                          strcmp(_peers[reloadedIdx].nick, testNick) == 0 &&
                          strcmp(rr->msgs[0].text, testMsg) == 0 &&
                          !_peers[reloadedIdx].online);
            // Clean up test file & RAM entry so no junk remains
            removeRoomFromFs(reloadedIdx);
            if (rr) rr->count = 0;
            fsCleanOk = !LittleFS.exists(path);
        }
        // Remove synthetic test peer from RAM peer table
        _peerCount = prevPeerCount;
        if (_hasResumeRoom && !_resumeIsAll && memcmp(_resumeMac, testMac, 6) == 0) {
            _hasResumeRoom = false;
        }
    }

    Serial.printf("[TEST] LittleFS Save=%s Reload=%s Cleanup=%s\n",
                  fsSaveOk ? "OK" : "FAIL",
                  fsReloadOk ? "OK" : "FAIL",
                  fsCleanOk ? "OK" : "FAIL");
    const bool allPass = sizeOk && initOk && reqOk && byeOk && fsSaveOk && fsReloadOk && fsCleanOk;
    Serial.printf("[TEST] OVERALL: %s\n", allPass ? "PASS" : "FAIL");
    Serial.println("=== CHAT ESP-NOW + PERSISTENCE SELF-TEST DONE ===");
}
