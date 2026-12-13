#pragma once

#include "HardwareManager.h"
#include <FS.h>
#include <stdint.h>

// Shared microSD lifecycle for Notes + SD widgets + radio apps.
// Mount is expensive on FAT cards — cache state and release the SPI bus
// before ESP-NOW / SoftAP STA bring-up to avoid SPI↔Wi‑Fi crashes.
class SdManager {
public:
    enum class Backend : uint8_t {
        NONE = 0,
        SD,
        FLASH
    };

    enum class Phase : uint8_t {
        IDLE = 0,
        MOUNTING,
        SCANNING,
        READY,
        ERROR
    };

    static SdManager &instance();

    // Non-blocking request; call pump() from the UI loop until idle/ready.
    void requestMount(HardwareManager &hw);
    void requestRelease(HardwareManager &hw);
    bool pump(HardwareManager &hw); // true if UI should redraw

    // Blocking helpers for radio hand-off (bounded, feeds yield).
    void releaseForRadio(HardwareManager &hw);

    bool isBusy() const { return _phase == Phase::MOUNTING || _phase == Phase::SCANNING || _releasePending; }
    bool isMounted() const { return _mounted && _fs != nullptr; }
    bool isSdMounted() const { return _mounted && _backend == Backend::SD; }
    Backend backend() const { return _backend; }
    Phase phase() const { return _phase; }

    fs::FS *fs() { return _fs; }
    const char *backendBadge() const;
    const char *statusLabel() const;

    bool cardPresent(HardwareManager &hw) const;

    float freeMB() const { return _freeMB; }
    float usedMB() const { return _usedMB; }
    float totalMB() const { return _totalMB; }
    int noteFileCount() const { return _noteFileCount; }
    int otherFileCount() const { return _otherFileCount; }

    void invalidateNoteCache() { _notesScanValid = false; }
    void markNotesChanged() { _notesScanValid = false; }
    void setCachedNoteCount(int notes) {
        _noteFileCount  = notes;
        _notesScanValid = true;
    }

    // Cheap capacity refresh when already mounted.
    void refreshCapacity();

private:
    SdManager() = default;

    bool beginMountStep(HardwareManager &hw);
    bool finishScanStep();
    void clearMountState(HardwareManager &hw, bool powerOff);
    void updateCapacityFromFs();
    static const char *kNotesDir;

    Backend _backend       = Backend::NONE;
    Phase   _phase         = Phase::IDLE;
    fs::FS *_fs            = nullptr;
    bool    _mounted       = false;
    bool    _releasePending = false;
    bool    _mountRequested = false;
    bool    _notesScanValid = false;

    float _freeMB  = 0.0f;
    float _usedMB  = 0.0f;
    float _totalMB = 0.0f;
    int   _noteFileCount  = 0;
    int   _otherFileCount = 0;

    uint32_t _lastPresentPollMs = 0;
    bool     _lastPresent       = false;
};
