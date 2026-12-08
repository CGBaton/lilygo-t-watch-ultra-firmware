#include "ChatApp.h"

#include <Arduino.h>
#include <WiFi.h>
#include <esp_now.h>
#include <esp_wifi.h>
#include <esp_heap_caps.h>
#include <LittleFS.h>
#include <Preferences.h>
#include <stdio.h>
#include <string.h>

ChatApp *ChatApp::s_instance = nullptr;

namespace {

static constexpr const char *kChatDir   = "/cgb_chat";
static constexpr const char *kPrefsNs   = "cgb_chat_cfg";

static void macToHex12(const uint8_t mac[6], char out[13]) {
    snprintf(out, 13, "%02X%02X%02X%02X%02X%02X",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
}

static bool hex12ToMac(const char *hex, uint8_t mac[6]) {
    if (!hex || strlen(hex) < 12) return false;
    for (int i = 0; i < 6; ++i) {
        char pair[3] = {hex[i * 2], hex[i * 2 + 1], 0};
        char *endp = nullptr;
        unsigned long v = strtoul(pair, &endp, 16);
        if (!endp || *endp != '\0') return false;
        mac[i] = static_cast<uint8_t>(v);
    }
    return true;
}

static bool isBroadcastMac(const uint8_t mac[6]) {
    for (int i = 0; i < 6; ++i) {
        if (mac[i] != 0xFF) return false;
    }
    return true;
}

// 4-page compact keyboard tables (4 rows x 8 columns = 32 slots; Russian has 32 core letters)
static const char *const kPageRu[4][8] = {
    {"А", "Б", "В", "Г", "Д", "Е", "Ж", "З"},
    {"И", "Й", "К", "Л", "М", "Н", "О", "П"},
    {"Р", "С", "Т", "У", "Ф", "Х", "Ц", "Ч"},
    {"Ш", "Щ", "Ы", "Ь", "Э", "Ю", "Я", "Ё"},
};

static const char *const kPageLow[4][8] = {
    {"q", "w", "e", "r", "t", "y", "u", "i"},
    {"o", "p", "a", "s", "d", "f", "g", "h"},
    {"j", "k", "l", "z", "x", "c", "v", "b"},
    {"n", "m", ".", ",", "!", "?", "-", "_"},
};

static const char *const kPageUp[4][8] = {
    {"Q", "W", "E", "R", "T", "Y", "U", "I"},
    {"O", "P", "A", "S", "D", "F", "G", "H"},
    {"J", "K", "L", "Z", "X", "C", "V", "B"},
    {"N", "M", ".", ",", "!", "?", "-", "_"},
};

static const char *const kPageNum[4][8] = {
    {"1", "2", "3", "4", "5", "6", "7", "8"},
    {"9", "0", "+", "-", "*", "/", "=", "%"},
    {"(", ")", ":", ";", "@", "#", "&", "$"},
    {".", ",", "!", "?", "'", "\"", "_", "/"},
};

} // namespace

ChatApp::ChatApp() {
    s_instance = this;
}

void ChatApp::ensureInitialized() {
    if (_storageLoaded) return;

    // Allocate thread storage in PSRAM (~96 KB)
    if (!_threads) {
        size_t bytes = sizeof(ChatThread) * MAX_THREADS;
        _threads = static_cast<ChatThread *>(heap_caps_calloc(1, bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (!_threads) {
            _threads = static_cast<ChatThread *>(calloc(1, bytes));
        }
    }

    // Thread 0 is always ALL CHAT broadcast room
    if (_threads) {
        _threads[0].used        = true;
        _threads[0].isBroadcast = true;
        memset(_threads[0].mac, 0xFF, 6);
        strncpy(_threads[0].nick, "ALL CHAT", sizeof(_threads[0].nick) - 1);
    }

    // Read base STA MAC without turning on Wi-Fi radio
    esp_read_mac(_localMac, ESP_MAC_WIFI_STA);
    loadNickname();
    loadAllHistoryFromFs();
    _storageLoaded = true;
}

void ChatApp::loadNickname() {
    snprintf(_myNick, sizeof(_myNick), "CGB-%02X%02X", _localMac[4], _localMac[5]);
    Preferences prefs;
    if (prefs.begin(kPrefsNs, true)) {
        String saved = prefs.getString("nick", "");
        if (saved.length() > 0) {
            strncpy(_myNick, saved.c_str(), sizeof(_myNick) - 1);
            _myNick[sizeof(_myNick) - 1] = '\0';
        }
        prefs.end();
    }
}

void ChatApp::saveNickname() {
    Preferences prefs;
    if (prefs.begin(kPrefsNs, false)) {
        prefs.putString("nick", _myNick);
        prefs.end();
    }
}

void ChatApp::loadAllHistoryFromFs() {
    if (!_threads) return;
    if (!LittleFS.exists(kChatDir)) {
        LittleFS.mkdir(kChatDir);
        return;
    }

    File dir = LittleFS.open(kChatDir);
    if (!dir || !dir.isDirectory()) return;

    File f = dir.openNextFile();
    while (f) {
        if (!f.isDirectory()) {
            String fname = f.name();
            int slash = fname.lastIndexOf('/');
            if (slash >= 0) fname = fname.substring(slash + 1);
            if (fname.endsWith(".log")) {
                String stem = fname.substring(0, fname.length() - 4);
                int idx = -1;
                if (stem == "broadcast") {
                    idx = 0;
                } else if (stem.length() == 12) {
                    uint8_t mac[6];
                    if (hex12ToMac(stem.c_str(), mac)) {
                        idx = findOrCreateThread(mac, stem.c_str() + 8);
                    }
                }
                if (idx >= 0) {
                    while (f.available()) {
                        String line = f.readStringUntil('\n');
                        line.trim();
                        if (line.length() < 5) continue;
                        if (line.startsWith("NICK|") && idx > 0) {
                            String n = line.substring(5);
                            if (n.length() > 0) {
                                strncpy(_threads[idx].nick, n.c_str(), sizeof(_threads[idx].nick) - 1);
                            }
                            continue;
                        }
                        // Format: M|HH:MM|SENDER|TEXT  (M='1' mine, '0' peer)
                        int p1 = line.indexOf('|');
                        int p2 = (p1 >= 0) ? line.indexOf('|', p1 + 1) : -1;
                        int p3 = (p2 >= 0) ? line.indexOf('|', p2 + 1) : -1;
                        if (p1 > 0 && p2 > p1 && p3 > p2) {
                            bool mine = (line.charAt(0) == '1');
                            int hr = line.substring(p1 + 1, p1 + 3).toInt();
                            int mn = line.substring(p1 + 4, p1 + 6).toInt();
                            String snd = line.substring(p2 + 1, p3);
                            String txt = line.substring(p3 + 1);
                            appendMessage(idx, mine, 0, snd.c_str(), txt.c_str(),
                                          static_cast<uint8_t>(hr), static_cast<uint8_t>(mn), false);
                        }
                    }
                }
            }
        }
        f.close();
        f = dir.openNextFile();
    }
    dir.close();
}

void ChatApp::saveThreadToFs(int idx) {
    if (!_threads || idx < 0 || idx >= MAX_THREADS || !_threads[idx].used) return;
    if (!LittleFS.exists(kChatDir)) LittleFS.mkdir(kChatDir);

    char path[48];
    if (idx == 0) {
        snprintf(path, sizeof(path), "%s/broadcast.log", kChatDir);
    } else {
        char hex[13];
        macToHex12(_threads[idx].mac, hex);
        snprintf(path, sizeof(path), "%s/%s.log", kChatDir, hex);
    }

    File f = LittleFS.open(path, FILE_WRITE);
    if (!f) return;
    if (idx > 0) {
        f.printf("NICK|%s\n", _threads[idx].nick);
    }
    const ChatThread &th = _threads[idx];
    for (int i = 0; i < th.msgCount; ++i) {
        const ChatMsg &m = th.msgs[i];
        f.printf("%c|%02u:%02u|%s|%s\n",
                 m.mine ? '1' : '0',
                 static_cast<unsigned>(m.hour),
                 static_cast<unsigned>(m.minute),
                 m.sender,
                 m.text);
    }
    f.close();
}

void ChatApp::clearThread(int idx) {
    if (!_threads || idx < 0 || idx >= MAX_THREADS || !_threads[idx].used) return;
    _threads[idx].msgCount = 0;
    _threads[idx].unread   = 0;
    _msgScroll             = 0;
    saveThreadToFs(idx);
}

int ChatApp::findOrCreateThread(const uint8_t *mac, const char *nick) {
    if (!_threads || !mac) return -1;
    if (isBroadcastMac(mac)) return 0;

    for (int i = 1; i < MAX_THREADS; ++i) {
        if (_threads[i].used && memcmp(_threads[i].mac, mac, 6) == 0) {
            if (nick && nick[0]) {
                strncpy(_threads[i].nick, nick, sizeof(_threads[i].nick) - 1);
                _threads[i].nick[sizeof(_threads[i].nick) - 1] = '\0';
            }
            return i;
        }
    }
    for (int i = 1; i < MAX_THREADS; ++i) {
        if (!_threads[i].used) {
            memset(&_threads[i], 0, sizeof(ChatThread));
            _threads[i].used = true;
            memcpy(_threads[i].mac, mac, 6);
            if (nick && nick[0]) {
                strncpy(_threads[i].nick, nick, sizeof(_threads[i].nick) - 1);
            } else {
                snprintf(_threads[i].nick, sizeof(_threads[i].nick), "CGB-%02X%02X", mac[4], mac[5]);
            }
            return i;
        }
    }
    return -1;
}

bool ChatApp::isThreadOnline(int idx, uint32_t now) const {
    if (!_threads || idx < 0 || idx >= MAX_THREADS || !_threads[idx].used) return false;
    if (idx == 0) return true;
    return (_threads[idx].lastSeenMs != 0) && (now - _threads[idx].lastSeenMs <= ONLINE_TIMEOUT_MS);
}

void ChatApp::appendMessage(int threadIdx, bool mine, uint16_t seq, const char *sender,
                            const char *text, uint8_t hour, uint8_t minute, bool persist) {
    if (!_threads || threadIdx < 0 || threadIdx >= MAX_THREADS || !_threads[threadIdx].used) return;
    ChatThread &th = _threads[threadIdx];
    if (th.msgCount >= MAX_MSGS) {
        memmove(&th.msgs[0], &th.msgs[1], sizeof(ChatMsg) * (MAX_MSGS - 1));
        th.msgCount = MAX_MSGS - 1;
    }
    ChatMsg &m = th.msgs[th.msgCount++];
    memset(&m, 0, sizeof(m));
    m.mine   = mine;
    m.acked  = false;
    m.seq    = seq;
    m.hour   = hour;
    m.minute = minute;
    if (sender && sender[0]) {
        strncpy(m.sender, sender, sizeof(m.sender) - 1);
    }
    if (text) {
        strncpy(m.text, text, sizeof(m.text) - 1);
    }
    if (!mine && (_view != View::ROOM || _activeThread != threadIdx)) {
        th.unread++;
    }
    if (_view == View::ROOM && _activeThread == threadIdx) {
        _msgScroll = 0; // Snap to newest message
    }
    if (persist) {
        saveThreadToFs(threadIdx);
    }
}

void ChatApp::onEspNowRecv(const uint8_t *mac, const uint8_t *data, int len) {
    if (!s_instance || !mac || !cgbChatValidatePacket(data, len)) return;
    portENTER_CRITICAL(&s_instance->_rxMux);
    int next = (s_instance->_rxHead + 1) % RX_QUEUE_SIZE;
    if (next != s_instance->_rxTail) {
        memcpy(s_instance->_rxQueue[s_instance->_rxHead].srcMac, mac, 6);
        memcpy(&s_instance->_rxQueue[s_instance->_rxHead].pkt, data, sizeof(CgbChatPacket));
        s_instance->_rxHead = next;
    }
    portEXIT_CRITICAL(&s_instance->_rxMux);
}

void ChatApp::onEspNowSend(const uint8_t *mac, uint8_t status) {
    (void)mac;
    (void)status;
}

bool ChatApp::startRadio() {
    if (_radioActive) return true;

    WiFi.disconnect(true, false);
    WiFi.mode(WIFI_STA);
    esp_wifi_set_ps(WIFI_PS_NONE);
    esp_wifi_set_channel(CGB_CHAT_CHANNEL, WIFI_SECOND_CHAN_NONE);

    if (esp_now_init() != ESP_OK) {
        Serial.println("[CHAT] esp_now_init FAILED");
        WiFi.mode(WIFI_OFF);
        return false;
    }

    esp_now_register_recv_cb(onEspNowRecv);
    esp_now_register_send_cb(reinterpret_cast<esp_now_send_cb_t>(onEspNowSend));

    esp_now_peer_info_t bcast = {};
    memcpy(bcast.peer_addr, CGB_CHAT_BCAST_MAC, 6);
    bcast.channel = CGB_CHAT_CHANNEL;
    bcast.encrypt = false;
    esp_now_add_peer(&bcast);

    _radioActive  = true;
    _enterMs      = millis();
    _lastBeaconMs = 0;
    sendBeaconReq();
    Serial.printf("[CHAT] ESP-NOW ON ch=%u nick=%s\n", CGB_CHAT_CHANNEL, _myNick);
    return true;
}

void ChatApp::stopRadio() {
    if (!_radioActive) return;
    // Broadcast PKT_BYE twice so peers immediately drop us from NEARBY
    sendPacket(CGB_CHAT_BCAST_MAC, PKT_BYE, 0, nullptr);
    delay(25);
    sendPacket(CGB_CHAT_BCAST_MAC, PKT_BYE, 0, nullptr);
    delay(20);

    esp_now_deinit();
    WiFi.disconnect(true, false);
    WiFi.mode(WIFI_OFF);
    _radioActive = false;
    Serial.println("[CHAT] ESP-NOW OFF (BYE sent)");
}

void ChatApp::sendPacket(const uint8_t *dstMac, CgbChatPktType type, uint16_t seq, const char *text) {
    if (!_radioActive || !dstMac) return;

    if (!isBroadcastMac(dstMac) && !esp_now_is_peer_exist(dstMac)) {
        esp_now_peer_info_t peer = {};
        memcpy(peer.peer_addr, dstMac, 6);
        peer.channel = CGB_CHAT_CHANNEL;
        peer.encrypt = false;
        esp_now_add_peer(&peer);
    }

    CgbChatPacket pkt;
    cgbChatInitPacket(pkt, type, seq, _myNick, text);
    esp_now_send(dstMac, reinterpret_cast<const uint8_t *>(&pkt), sizeof(pkt));
}

void ChatApp::sendBeaconReq() {
    sendPacket(CGB_CHAT_BCAST_MAC, PKT_BEACON_REQ, 0, nullptr);
    _lastBeaconMs = millis();
}

void ChatApp::onEnter(HardwareManager &hw) {
    (void)hw;
    ensureInitialized();
    _view        = View::LOBBY;
    _lobbyTab    = LobbyTab::NEARBY;
    _lobbyScroll = 0;
    _msgScroll   = 0;
    // Clear stale online timestamps so NEARBY only reflects currently active CHAT peers
    if (_threads) {
        for (int i = 1; i < MAX_THREADS; ++i) {
            _threads[i].lastSeenMs = 0;
        }
    }
    startRadio();
}

void ChatApp::onExit(HardwareManager &hw) {
    (void)hw;
    stopRadio();
    _view = View::LOBBY;
}

void ChatApp::drainRxQueue(HardwareManager &hw) {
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

        if (memcmp(item.srcMac, _localMac, 6) == 0) continue; // Ignore self loopback

        // Ensure null-termination
        item.pkt.nick[sizeof(item.pkt.nick) - 1] = '\0';
        uint8_t tlen = item.pkt.textLen;
        if (tlen >= sizeof(item.pkt.text)) tlen = sizeof(item.pkt.text) - 1;
        item.pkt.text[tlen] = '\0';

        const uint32_t now = millis();
        int idx = findOrCreateThread(item.srcMac, item.pkt.nick);

        switch (static_cast<CgbChatPktType>(item.pkt.type)) {
            case PKT_BEACON_REQ:
                if (idx > 0) _threads[idx].lastSeenMs = now;
                sendPacket(item.srcMac, PKT_BEACON_RSP, item.pkt.seq, nullptr);
                break;

            case PKT_BEACON_RSP:
                if (idx > 0) _threads[idx].lastSeenMs = now;
                break;

            case PKT_BYE:
                if (idx > 0) _threads[idx].lastSeenMs = 0;
                break;

            case PKT_CHAT_ACK:
                if (idx > 0) {
                    _threads[idx].lastSeenMs = now;
                    for (int i = _threads[idx].msgCount - 1; i >= 0; --i) {
                        if (_threads[idx].msgs[i].mine && _threads[idx].msgs[i].seq == item.pkt.seq) {
                            _threads[idx].msgs[i].acked = true;
                            break;
                        }
                    }
                }
                break;

            case PKT_CHAT_MSG: {
                if (idx > 0) _threads[idx].lastSeenMs = now;
                WatchDateTime dt = hw.getDateTime();
                // Convention: seq bit 15 (0x8000) or room broadcast -> ALL CHAT; else 1-on-1 peer room
                int targetRoom = (item.pkt.seq & 0x8000u) ? 0 : (idx > 0 ? idx : 0);
                appendMessage(targetRoom, false, item.pkt.seq,
                              item.pkt.nick[0] ? item.pkt.nick : "PEER",
                              item.pkt.text, dt.hour, dt.minute, true);
                if (targetRoom > 0) {
                    sendPacket(item.srcMac, PKT_CHAT_ACK, item.pkt.seq, nullptr);
                }
                break;
            }
        }
    }
}

void ChatApp::update(HardwareManager &hw) {
    if (!_radioActive) return;
    drainRxQueue(hw);

    const uint32_t now = millis();
    const uint32_t interval = (now - _enterMs < 3200) ? 800 : 2500;
    if (now - _lastBeaconMs >= interval) {
        sendBeaconReq();
    }
}

void ChatApp::appendUtf8Char(const char *s) {
    if (!s || !*s) return;
    int maxLen = (_view == View::KEYBOARD_NICK) ? 14 : 160;
    int add = static_cast<int>(strlen(s));
    if (_inputLen + add >= maxLen) return;
    memcpy(_inputBuf + _inputLen, s, add);
    _inputLen += add;
    _inputBuf[_inputLen] = '\0';
}

void ChatApp::backspaceUtf8() {
    if (_inputLen <= 0) return;
    int i = _inputLen - 1;
    while (i > 0 && (static_cast<uint8_t>(_inputBuf[i]) & 0xC0) == 0x80) {
        --i;
    }
    _inputLen = i;
    _inputBuf[_inputLen] = '\0';
}

bool ChatApp::handleTouch(const TouchEvent &ev, HardwareManager &hw) {
    if (_view == View::LOBBY) return handleLobbyTouch(ev);
    if (_view == View::ROOM)  return handleRoomTouch(ev);
    return handleKeyboardTouch(ev, hw);
}

bool ChatApp::handleLobbyTouch(const TouchEvent &ev) {
    if (ev.type == GestureType::SWIPE_RIGHT) {
        return false; // Exit CHAT back to launcher
    }
    if (ev.type == GestureType::SWIPE_UP) {
        _lobbyScroll++;
        return true;
    }
    if (ev.type == GestureType::SWIPE_DOWN) {
        if (_lobbyScroll > 0) _lobbyScroll--;
        return true;
    }
    if (ev.type != GestureType::TAP) return true;

    // Header: back (<) left, NICK button right (y=12..44)
    if (ev.y < 46) {
        if (ev.x < 70) return false; // Exit app
        if (ev.x >= 152) {
            // Open nickname editor
            strncpy(_inputBuf, _myNick, sizeof(_inputBuf) - 1);
            _inputBuf[sizeof(_inputBuf) - 1] = '\0';
            _inputLen = static_cast<int>(strlen(_inputBuf));
            _kbPage   = 2; // ABC
            _view     = View::KEYBOARD_NICK;
            return true;
        }
        return true;
    }

    // Tabs: NEARBY | SAVED (y=48..76)
    if (ev.y >= 48 && ev.y <= 78) {
        _lobbyTab    = (ev.x < 120) ? LobbyTab::NEARBY : LobbyTab::SAVED;
        _lobbyScroll = 0;
        return true;
    }

    int listTopY = 84;
    // Optional 1-tap RESUME banner (y=82..112)
    if (_lastRoomIdx >= 0 && _threads && _threads[_lastRoomIdx].used) {
        if (ev.y >= 82 && ev.y <= 112) {
            _activeThread = _lastRoomIdx;
            _threads[_activeThread].unread = 0;
            _msgScroll = 0;
            _view = View::ROOM;
            return true;
        }
        listTopY = 118;
    }

    // Build visible thread list matching renderLobby()
    const uint32_t now = millis();
    int visible[MAX_THREADS];
    int visCount = 0;
    visible[visCount++] = 0; // ALL CHAT always first
    for (int i = 1; i < MAX_THREADS; ++i) {
        if (!_threads || !_threads[i].used) continue;
        bool online = isThreadOnline(i, now);
        if (_lobbyTab == LobbyTab::NEARBY) {
            if (online) visible[visCount++] = i;
        } else {
            if (_threads[i].msgCount > 0 || online) visible[visCount++] = i;
        }
    }

    const int rowH = 44;
    if (ev.y >= listTopY) {
        int slot = (ev.y - listTopY) / rowH + _lobbyScroll;
        if (slot >= 0 && slot < visCount) {
            _activeThread = visible[slot];
            _lastRoomIdx  = _activeThread;
            _threads[_activeThread].unread = 0;
            _msgScroll = 0;
            _view = View::ROOM;
        }
    }
    return true;
}

bool ChatApp::handleRoomTouch(const TouchEvent &ev) {
    if (ev.type == GestureType::SWIPE_RIGHT) {
        _view = View::LOBBY;
        return true;
    }
    if (ev.type == GestureType::SWIPE_DOWN) {
        // Scroll back to older messages
        if (_threads && _msgScroll < _threads[_activeThread].msgCount - 1) _msgScroll++;
        return true;
    }
    if (ev.type == GestureType::SWIPE_UP) {
        if (_msgScroll > 0) _msgScroll--;
        return true;
    }
    if (ev.type != GestureType::TAP) return true;

    // Header: < left (x<64), CLR right (x>=174)
    if (ev.y < 46) {
        if (ev.x < 64) {
            _view = View::LOBBY;
            return true;
        }
        if (ev.x >= 174) {
            clearThread(_activeThread);
            return true;
        }
        return true;
    }

    // Bottom compose bar (y >= 224)
    if (ev.y >= 224) {
        _inputBuf[0] = '\0';
        _inputLen    = 0;
        _view        = View::KEYBOARD_MSG;
        return true;
    }

    // Upper/lower tap on message list to scroll
    if (ev.y < 130) {
        if (_threads && _msgScroll < _threads[_activeThread].msgCount - 1) _msgScroll++;
    } else {
        if (_msgScroll > 0) _msgScroll--;
    }
    return true;
}

bool ChatApp::handleKeyboardTouch(const TouchEvent &ev, HardwareManager &hw) {
    if (ev.type == GestureType::SWIPE_RIGHT) {
        _view = (_view == View::KEYBOARD_NICK) ? View::LOBBY : View::ROOM;
        return true;
    }
    if (ev.type != GestureType::TAP) return true;

    // Top bar (y < 48): < cancel on left (x<50), OK/SEND on right (x>=174)
    if (ev.y < 48) {
        if (ev.x < 50) {
            _view = (_view == View::KEYBOARD_NICK) ? View::LOBBY : View::ROOM;
            return true;
        }
        if (ev.x >= 174) {
            if (_view == View::KEYBOARD_NICK) {
                if (_inputLen > 0) {
                    strncpy(_myNick, _inputBuf, sizeof(_myNick) - 1);
                    _myNick[sizeof(_myNick) - 1] = '\0';
                    saveNickname();
                }
                _view = View::LOBBY;
            } else {
                if (_inputLen > 0 && _threads) {
                    uint16_t seq = _nextSeq++;
                    if (seq == 0) seq = _nextSeq++;
                    if (_activeThread == 0) seq |= 0x8000u;
                    else seq &= 0x7FFFu;

                    const uint8_t *dst = (_activeThread == 0) ? CGB_CHAT_BCAST_MAC : _threads[_activeThread].mac;
                    sendPacket(dst, PKT_CHAT_MSG, seq, _inputBuf);
                    WatchDateTime dt = hw.getDateTime();
                    appendMessage(_activeThread, true, seq, _myNick, _inputBuf, dt.hour, dt.minute, true);
                    _lastRoomIdx = _activeThread;
                }
                _view = View::ROOM;
            }
            return true;
        }
        return true;
    }

    // 4x8 character grid: y=54..218 (4 rows of 41px), x=4..236 (8 cols of 29px)
    if (ev.y >= 54 && ev.y < 218) {
        int row = (ev.y - 54) / 41;
        int col = (ev.x - 4) / 29;
        if (row >= 0 && row < 4 && col >= 0 && col < 8) {
            const char *ch = nullptr;
            if (_kbPage == 0)      ch = kPageRu[row][col];
            else if (_kbPage == 1) ch = kPageLow[row][col];
            else if (_kbPage == 2) ch = kPageUp[row][col];
            else                   ch = kPageNum[row][col];
            appendUtf8Char(ch);
        }
        return true;
    }

    // Bottom action bar: y=222..264 -> [PAGE] [SPACE] [DEL]
    if (ev.y >= 220) {
        if (ev.x < 78) {
            _kbPage = (_kbPage + 1) % 4;
        } else if (ev.x < 166) {
            appendUtf8Char(" ");
        } else {
            backspaceUtf8();
        }
        return true;
    }
    return true;
}

void ChatApp::render(Canvas &canvas, const ColorTheme &theme, HardwareManager &hw) {
    (void)hw;
    if (_view == View::LOBBY) renderLobby(canvas, theme);
    else if (_view == View::ROOM) renderRoom(canvas, theme);
    else renderKeyboard(canvas, theme);
}

void ChatApp::renderLobby(Canvas &canvas, const ColorTheme &theme) {
    const uint16_t colHi  = Canvas::rgb(theme.primary);
    const uint16_t colMid = Canvas::rgbScaled(theme.primary, 165);
    const uint16_t colDim = Canvas::rgbScaled(theme.primary, 78);
    const uint16_t colBg  = Canvas::rgbScaled(theme.primary, 26);

    // Header (corner-safe inset)
    canvas.drawChevron(30, 26, 6, 6, -2, 2, colHi);
    canvas.drawTextCentered(104, 19, "CHAT", 2, colHi, 1);

    // NICK chip on top-right
    canvas.fillChamferRect(156, 15, 62, 24, 5, colBg);
    canvas.drawChamferRect(156, 15, 62, 24, 5, 1, colMid);
    canvas.drawTextCentered(187, 23, "NICK", 1, colHi, 1);

    // Tabs: NEARBY | SAVED
    for (int t = 0; t < 2; ++t) {
        int tx = (t == 0) ? 12 : 124;
        bool active = (t == 0 && _lobbyTab == LobbyTab::NEARBY) ||
                      (t == 1 && _lobbyTab == LobbyTab::SAVED);
        canvas.fillChamferRect(tx, 48, 104, 26, 5, active ? colHi : colBg);
        canvas.drawChamferRect(tx, 48, 104, 26, 5, 1, active ? colHi : colDim);
        canvas.drawTextCentered(tx + 52, 57, (t == 0) ? "NEARBY" : "SAVED",
                                1, active ? 0x0000 : colMid, 1);
    }

    int listTopY = 82;
    if (_lastRoomIdx >= 0 && _threads && _threads[_lastRoomIdx].used) {
        canvas.fillChamferRect(12, 82, 216, 28, 6, colBg);
        canvas.drawChamferRect(12, 82, 216, 28, 6, 1, colHi);
        char resumeLbl[32];
        snprintf(resumeLbl, sizeof(resumeLbl), "RESUME: %.11s", _threads[_lastRoomIdx].nick);
        canvas.drawTextCentered(120, 92, resumeLbl, 1, colHi, 1);
        listTopY = 116;
    }

    // Build visible thread list
    const uint32_t now = millis();
    int visible[MAX_THREADS];
    int visCount = 0;
    visible[visCount++] = 0; // ALL CHAT
    for (int i = 1; i < MAX_THREADS; ++i) {
        if (!_threads || !_threads[i].used) continue;
        bool online = isThreadOnline(i, now);
        if (_lobbyTab == LobbyTab::NEARBY) {
            if (online) visible[visCount++] = i;
        } else {
            if (_threads[i].msgCount > 0 || online) visible[visCount++] = i;
        }
    }
    if (_lobbyScroll >= visCount) _lobbyScroll = (visCount > 0) ? visCount - 1 : 0;

    const int rowH = 44;
    int y = listTopY;
    for (int i = _lobbyScroll; i < visCount && y + 38 <= 264; ++i) {
        int idx = visible[i];
        const ChatThread &th = _threads[idx];
        bool online = isThreadOnline(idx, now);

        canvas.fillChamferRect(12, y, 216, 38, 6, colBg);
        canvas.drawChamferRect(12, y, 216, 38, 6, 1, online ? colMid : colDim);

        // Status indicator dot
        if (online) canvas.fillCircle(26, y + 19, 4, colHi);
        else        canvas.drawCircle(26, y + 19, 4, colDim);

        // Room title
        canvas.drawText(38, y + 7, th.nick, 2, colHi, 1);

        // Subtitle: message count or status
        char sub[24];
        if (th.unread > 0) snprintf(sub, sizeof(sub), "%d NEW", th.unread);
        else if (th.msgCount > 0) snprintf(sub, sizeof(sub), "%d MSG", th.msgCount);
        else snprintf(sub, sizeof(sub), "%s", idx == 0 ? "CH1 BCAST" : (online ? "ONLINE" : "SAVED"));
        canvas.drawText(38, y + 26, sub, 1, colMid, 1);

        canvas.drawChevron(214, y + 19, 4, 4, 2, 1, colMid);
        y += rowH;
    }

    // Bottom status bar showing own nick
    char foot[32];
    snprintf(foot, sizeof(foot), "ME: %s", _myNick);
    canvas.drawTextCentered(120, 266, foot, 1, colDim, 1);
}

void ChatApp::renderRoom(Canvas &canvas, const ColorTheme &theme) {
    const uint16_t colHi  = Canvas::rgb(theme.primary);
    const uint16_t colMid = Canvas::rgbScaled(theme.primary, 165);
    const uint16_t colDim = Canvas::rgbScaled(theme.primary, 75);
    const uint16_t colBg  = Canvas::rgbScaled(theme.primary, 26);

    const ChatThread &th = _threads[_activeThread];
    bool online = isThreadOnline(_activeThread, millis());

    // Header
    canvas.drawChevron(28, 26, 6, 6, -2, 2, colHi);
    if (online) canvas.fillCircle(46, 26, 3, colHi);
    else        canvas.drawCircle(46, 26, 3, colDim);
    canvas.drawText(56, 22, th.nick, 1, colHi, 1);

    // CLR button top-right
    canvas.fillChamferRect(178, 15, 42, 22, 4, colBg);
    canvas.drawChamferRect(178, 15, 42, 22, 4, 1, colDim);
    canvas.drawTextCentered(199, 23, "CLR", 1, colMid, 1);
    canvas.drawHLine(16, 44, 208, colDim);

    // Render messages bottom-up from y=218 up to y=48
    int cursorY = 216;
    int lastIdx = th.msgCount - 1 - _msgScroll;
    if (lastIdx < 0 && th.msgCount == 0) {
        canvas.drawTextCentered(120, 118, "NO MESSAGES", 2, colDim, 1);
        canvas.drawTextCentered(120, 142, "TAP BELOW TO WRITE", 1, colDim, 1);
    }

    for (int i = lastIdx; i >= 0 && cursorY > 50; --i) {
        const ChatMsg &m = th.msgs[i];
        // Wrap message text into lines of up to 17 UTF-8 glyphs for scale=1 (or 28 glyphs at scale=1)
        // Use scale=1 (6px/char -> 30 chars/line) for crisp multi-line bubbles, or scale=2 if short!
        // Let's use scale=1 with clean bold padding — wait: 240px width -> 26 chars/line at scale=1 (with generous box)
        // Actually, scale=2 is 12px/char -> 16 chars/line, much more legible on 1.69"! Let's wrap at 16 UTF-8 chars for scale=2.
        const int maxChars = 16;
        char lines[6][40];
        int lineCount = 0;
        const char *p = m.text;
        while (*p && lineCount < 6) {
            int chars = 0, bytes = 0;
            while (p[bytes] && chars < maxChars) {
                uint8_t c = static_cast<uint8_t>(p[bytes]);
                int adv = (c < 0x80) ? 1 : ((c & 0xE0) == 0xC0 ? 2 : ((c & 0xF0) == 0xE0 ? 3 : 4));
                if (bytes + adv >= 39) break;
                bytes += adv;
                chars++;
            }
            memcpy(lines[lineCount], p, bytes);
            lines[lineCount][bytes] = '\0';
            lineCount++;
            p += bytes;
        }
        if (lineCount == 0) {
            lines[0][0] = '\0';
            lineCount = 1;
        }

        int boxH = 14 + lineCount * 16 + 6;
        int boxY = cursorY - boxH;
        if (boxY < 48) break;

        int boxW = 204;
        int boxX = m.mine ? (230 - boxW) : 10;
        canvas.fillChamferRect(boxX, boxY, boxW, boxH, 5, m.mine ? colBg : 0x0000);
        canvas.drawChamferRect(boxX, boxY, boxW, boxH, 5, 1, m.mine ? colHi : colMid);

        char meta[28];
        snprintf(meta, sizeof(meta), "%.10s %02u:%02u%s",
                 m.mine ? "ME" : m.sender,
                 static_cast<unsigned>(m.hour),
                 static_cast<unsigned>(m.minute),
                 (m.mine && m.acked) ? " OK" : "");
        canvas.drawText(boxX + 6, boxY + 4, meta, 1, colDim, 1);

        for (int ln = 0; ln < lineCount; ++ln) {
            canvas.drawText(boxX + 6, boxY + 15 + ln * 16, lines[ln], 2, colHi, 1);
        }
        cursorY = boxY - 6;
    }

    // Bottom compose button
    canvas.fillChamferRect(18, 226, 204, 38, 7, colHi);
    canvas.drawTextCentered(120, 238, "WRITE MSG", 2, 0x0000, 1);
}

void ChatApp::renderKeyboard(Canvas &canvas, const ColorTheme &theme) {
    const uint16_t colHi  = Canvas::rgb(theme.primary);
    const uint16_t colMid = Canvas::rgbScaled(theme.primary, 165);
    const uint16_t colDim = Canvas::rgbScaled(theme.primary, 76);
    const uint16_t colBg  = Canvas::rgbScaled(theme.primary, 26);

    // Top bar: [<] [INPUT PREVIEW] [OK/SEND]
    canvas.drawChevron(26, 28, 6, 6, -2, 2, colHi);

    canvas.fillChamferRect(44, 14, 128, 30, 5, colBg);
    canvas.drawChamferRect(44, 14, 128, 30, 5, 1, colMid);

    // Show tail of input buffer so latest characters are always visible
    const char *vis = _inputBuf;
    while (canvas.measureText(vis, 1, 1) > 114 && *vis) {
        uint8_t c = static_cast<uint8_t>(*vis);
        vis += (c < 0x80) ? 1 : ((c & 0xE0) == 0xC0 ? 2 : 3);
    }
    char dispTxt[64];
    snprintf(dispTxt, sizeof(dispTxt), "%s_", vis);
    canvas.drawText(50, 25, dispTxt, 1, colHi, 1);

    canvas.fillChamferRect(176, 14, 48, 30, 5, colHi);
    canvas.drawTextCentered(200, 25, (_view == View::KEYBOARD_NICK) ? "SAVE" : "SEND", 1, 0x0000, 1);

    // 4x8 character grid
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 8; ++c) {
            int kx = 4 + c * 29;
            int ky = 54 + r * 41;
            canvas.fillChamferRect(kx, ky, 27, 37, 4, colBg);
            canvas.drawChamferRect(kx, ky, 27, 37, 4, 1, colDim);
            const char *lbl = (_kbPage == 0) ? kPageRu[r][c]
                            : (_kbPage == 1) ? kPageLow[r][c]
                            : (_kbPage == 2) ? kPageUp[r][c]
                                             : kPageNum[r][c];
            canvas.drawTextCentered(kx + 13, ky + 11, lbl, 2, colHi, 1);
        }
    }

    // Bottom control row: [PAGE] [SPACE] [DEL]
    static const char *kPageNames[4] = {"АБВ", "abc", "ABC", "123"};
    canvas.fillChamferRect(12, 222, 66, 38, 6, colBg);
    canvas.drawChamferRect(12, 222, 66, 38, 6, 1, colMid);
    canvas.drawTextCentered(45, 234, kPageNames[_kbPage], 2, colHi, 1);

    canvas.fillChamferRect(84, 222, 80, 38, 6, colBg);
    canvas.drawChamferRect(84, 222, 80, 38, 6, 1, colMid);
    canvas.drawTextCentered(124, 237, "SPACE", 1, colHi, 1);

    canvas.fillChamferRect(170, 222, 58, 38, 6, colBg);
    canvas.drawChamferRect(170, 222, 58, 38, 6, 1, colHi);
    canvas.drawTextCentered(199, 237, "DEL", 1, colHi, 1);
}

void ChatApp::runSerialSelfTest(HardwareManager &hw) {
    ensureInitialized();
    const bool wasActive = _radioActive;
    Serial.printf("CHATTEST BEGIN proto_bytes=%u ch=%u nick=%s\n",
                  static_cast<unsigned>(sizeof(CgbChatPacket)),
                  static_cast<unsigned>(CGB_CHAT_CHANNEL),
                  _myNick);

    // 1. Validate packet wire format
    CgbChatPacket pkt;
    cgbChatInitPacket(pkt, PKT_CHAT_MSG, 42, _myNick, "Привет CGB!");
    bool pktOk = cgbChatValidatePacket(reinterpret_cast<const uint8_t *>(&pkt), sizeof(pkt)) &&
                 sizeof(pkt) == 204 && pkt.type == PKT_CHAT_MSG && pkt.seq == 42;
    Serial.printf("  WIRE_PROTO: %s (len=%u textLen=%u)\n",
                  pktOk ? "OK" : "FAIL",
                  static_cast<unsigned>(sizeof(pkt)),
                  static_cast<unsigned>(pkt.textLen));

    // 2. Test ESP-NOW radio start + beacon TX + clean BYE shutdown
    bool radioOk = wasActive ? true : startRadio();
    if (radioOk) {
        sendBeaconReq();
        delay(80);
        drainRxQueue(hw);
    }
    Serial.printf("  ESPNOW_TX: %s\n", radioOk ? "OK" : "FAIL");

    // 3. Test LittleFS /cgb_chat/ write/read round-trip
    if (!LittleFS.exists(kChatDir)) LittleFS.mkdir(kChatDir);
    const char *testPath = "/cgb_chat/_selftest.tmp";
    bool fsOk = false;
    {
        File wf = LittleFS.open(testPath, FILE_WRITE);
        if (wf) {
            wf.println("CGB_CHAT_OK");
            wf.close();
        }
        File rf = LittleFS.open(testPath, FILE_READ);
        if (rf) {
            String s = rf.readStringUntil('\n');
            s.trim();
            fsOk = (s == "CGB_CHAT_OK");
            rf.close();
        }
        LittleFS.remove(testPath);
    }
    Serial.printf("  LITTLEFS_CHAT: %s\n", fsOk ? "OK" : "FAIL");

    if (!wasActive && radioOk) {
        stopRadio();
    }
    Serial.printf("CHATTEST %s\n", (pktOk && radioOk && fsOk) ? "PASS" : "FAIL");
}
