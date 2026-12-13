#include "SdManager.h"
#include "BoardConfig.h"

#include <Arduino.h>
#include <LittleFS.h>
#include <SD.h>
#include <SPI.h>
#include <string.h>

const char *SdManager::kNotesDir = "/cgb_notes";

SdManager &SdManager::instance() {
    static SdManager s;
    return s;
}

const char *SdManager::backendBadge() const {
    if (_backend == Backend::SD) return "SD";
    if (_backend == Backend::FLASH) return "FLASH";
    return "NOFS";
}

const char *SdManager::statusLabel() const {
    if (_releasePending) return "RELEASING";
    switch (_phase) {
        case Phase::MOUNTING: return "MOUNTING";
        case Phase::SCANNING: return "SCANNING";
        case Phase::READY:    return _mounted ? "READY" : "IDLE";
        case Phase::ERROR:    return "ERROR";
        case Phase::IDLE:
        default:
            if (_mounted) return "READY";
            return "IDLE";
    }
}

bool SdManager::cardPresent(HardwareManager &hw) const {
    // Cache DET reads briefly — XL9555 I2C every frame is wasteful.
    SdManager *self = const_cast<SdManager *>(this);
    uint32_t now = millis();
    if (now - self->_lastPresentPollMs >= 400 || self->_lastPresentPollMs == 0) {
        self->_lastPresentPollMs = now;
        self->_lastPresent = hw.isSdCardInserted();
    }
    return self->_lastPresent;
}

void SdManager::requestMount(HardwareManager &hw) {
    (void)hw;
    if (_releasePending) {
        // Mount wins after release completes in pump().
        _mountRequested = true;
        return;
    }
    if (_mounted && _fs) {
        if (!_notesScanValid) {
            _phase = Phase::SCANNING;
        } else {
            _phase = Phase::READY;
        }
        _mountRequested = false;
        return;
    }
    _mountRequested = true;
    if (_phase != Phase::MOUNTING && _phase != Phase::SCANNING) {
        _phase = Phase::MOUNTING;
    }
}

void SdManager::requestRelease(HardwareManager &hw) {
    (void)hw;
    _mountRequested = false;
    if (!_mounted && _phase == Phase::IDLE) {
        _releasePending = false;
        return;
    }
    _releasePending = true;
}

void SdManager::releaseForRadio(HardwareManager &hw) {
    _mountRequested = false;
    _releasePending = false;
    if (_phase == Phase::MOUNTING || _phase == Phase::SCANNING) {
        _phase = Phase::IDLE;
    }
    clearMountState(hw, true);
    // Keep shared SPI CS lines deselected for Wi‑Fi / ESP-NOW bring-up.
    hw.ensureSharedSpi();
    pinMode(BoardConfig::PIN_SD_CS, OUTPUT);
    digitalWrite(BoardConfig::PIN_SD_CS, HIGH);
    pinMode(BoardConfig::PIN_LORA_CS, OUTPUT);
    digitalWrite(BoardConfig::PIN_LORA_CS, HIGH);
    pinMode(BoardConfig::PIN_NFC_CS, OUTPUT);
    digitalWrite(BoardConfig::PIN_NFC_CS, HIGH);
    delay(15);
    yield();
}

void SdManager::clearMountState(HardwareManager &hw, bool powerOff) {
    if (_backend == Backend::SD || hw.isSdPowered()) {
        SD.end();
        if (powerOff) {
            hw.setSdPower(false);
        }
    }
    // LittleFS stays available for Chat history; only drop our handle if we owned FLASH.
    _fs             = nullptr;
    _mounted        = false;
    _backend        = Backend::NONE;
    _phase          = Phase::IDLE;
    _notesScanValid = false;
    _freeMB = _usedMB = _totalMB = 0.0f;
    // Keep last note counts visible as stale cache for widgets until remount.
}

void SdManager::updateCapacityFromFs() {
    _freeMB = _usedMB = _totalMB = 0.0f;
    if (_backend == Backend::SD) {
        uint64_t total = SD.totalBytes();
        uint64_t used  = SD.usedBytes();
        _totalMB = total / (1024.0f * 1024.0f);
        _usedMB  = used / (1024.0f * 1024.0f);
        _freeMB  = (total > used ? (total - used) : 0) / (1024.0f * 1024.0f);
    } else if (_backend == Backend::FLASH) {
        size_t total = LittleFS.totalBytes();
        size_t used  = LittleFS.usedBytes();
        _totalMB = total / (1024.0f * 1024.0f);
        _usedMB  = used / (1024.0f * 1024.0f);
        _freeMB  = (total > used ? (total - used) : 0) / (1024.0f * 1024.0f);
    }
}

void SdManager::refreshCapacity() {
    if (_mounted) updateCapacityFromFs();
}

bool SdManager::beginMountStep(HardwareManager &hw) {
    clearMountState(hw, false);

    // Prefer microSD only when the DET switch says a card is present.
    // Skipping SD.begin() on empty slot avoids multi-second SPI timeouts.
    const bool det = hw.isSdCardInserted();
    _lastPresent = det;
    _lastPresentPollMs = millis();

    if (det) {
        hw.setSdPower(true);
        delay(20);
        yield();

        // 4 MHz is more reliable on long shared-SPI traces than 10 MHz.
        bool sdOk = false;
        if (SD.begin(BoardConfig::PIN_SD_CS, SPI, 4000000)) {
            yield();
            if (SD.cardType() != CARD_NONE) {
                if (!SD.exists(kNotesDir)) {
                    SD.mkdir(kNotesDir);
                }
                File probe = SD.open("/cgb_notes/.probe", FILE_WRITE);
                if (probe) {
                    probe.print("ok");
                    probe.close();
                    SD.remove("/cgb_notes/.probe");
                    sdOk = true;
                }
            }
        }

        if (sdOk) {
            _backend = Backend::SD;
            _fs      = &SD;
            _mounted = true;
            updateCapacityFromFs();
            Serial.printf("[SD] Mounted SD (%.1f / %.1f MB free)\n", _freeMB, _totalMB);
            return true;
        }

        Serial.println("[SD] Card present but mount/probe failed → FLASH fallback");
        SD.end();
        hw.setSdPower(false);
    }

    if (LittleFS.begin(false) || LittleFS.begin(true)) {
        if (!LittleFS.exists(kNotesDir)) {
            LittleFS.mkdir(kNotesDir);
        }
        _backend = Backend::FLASH;
        _fs      = &LittleFS;
        _mounted = true;
        updateCapacityFromFs();
        Serial.printf("[SD] Storage FLASH LittleFS (%.1f / %.1f MB free)\n", _freeMB, _totalMB);
        return true;
    }

    Serial.println("[SD] ERROR: neither SD nor LittleFS available");
    _phase = Phase::ERROR;
    return false;
}

bool SdManager::finishScanStep() {
    _noteFileCount  = 0;
    _otherFileCount = 0;
    if (!_fs) {
        _notesScanValid = false;
        return false;
    }

    File dir = _fs->open(kNotesDir);
    if (!dir || !dir.isDirectory()) {
        if (dir) dir.close();
        _notesScanValid = true;
        return true;
    }

    // Name-only scan (no title reads) — cheap enough for one pump tick.
    while (true) {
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
        if (isTxt || isImg) {
            ++_noteFileCount;
        } else {
            ++_otherFileCount;
        }
        entry.close();
        // Feed WDT on huge directories
        if (((_noteFileCount + _otherFileCount) & 7) == 0) {
            yield();
        }
    }
    dir.close();
    _notesScanValid = true;
    return true;
}

bool SdManager::pump(HardwareManager &hw) {
    bool dirty = false;

    if (_releasePending) {
        clearMountState(hw, true);
        _releasePending = false;
        dirty = true;
        if (_mountRequested) {
            _phase = Phase::MOUNTING;
        }
    }

    if (_phase == Phase::MOUNTING) {
        _mountRequested = false;
        if (beginMountStep(hw)) {
            _phase = Phase::SCANNING;
        } else if (_phase != Phase::ERROR) {
            _phase = Phase::ERROR;
        }
        dirty = true;
        return dirty;
    }

    if (_phase == Phase::SCANNING) {
        finishScanStep();
        _phase = _mounted ? Phase::READY : Phase::ERROR;
        dirty = true;
        return dirty;
    }

    return dirty;
}
