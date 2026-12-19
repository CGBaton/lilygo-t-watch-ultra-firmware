#pragma once

#include "../../gfx/Canvas.h"
#include "../../hw/HardwareManager.h"
#include "../../hw/SdManager.h"
#include "../ThemeManager.h"
#include <FS.h>
#include <DNSServer.h>
#include <WebServer.h>
#include <stdint.h>

class NotesApp {
public:
    static constexpr int MAX_NOTES = 48;

    enum class StorageKind : uint8_t {
        NONE = 0,
        SD,
        FLASH
    };

    enum class NoteType : uint8_t {
        TEXT = 0,
        IMAGE
    };

    enum class UploadKind : uint8_t {
        NONE = 0,
        JPEG,
        PNG,
        RGB565
    };

    struct NoteMeta {
        char id[20];
        char title[64];
        NoteType type;
        uint32_t sizeBytes;
        uint16_t imgW;
        uint16_t imgH;
    };

    void onEnter(HardwareManager &hw);
    void onExit(HardwareManager &hw);
    void update(HardwareManager &hw);
    bool handleTouch(const TouchEvent &ev, HardwareManager &hw);
    void render(Canvas &canvas, const ColorTheme &theme);

    bool isDirty() const { return _dirty; }
    void clearDirty()    { _dirty = false; }

    // True when viewer or keyboard owns the full 410x502 screen (WatchUI hides its header)
    bool isFullScreenView() const {
        return _view == View::VIEW_TEXT ||
               _view == View::VIEW_IMAGE ||
               _view == View::NEW_TITLE ||
               _view == View::NEW_BODY;
    }

    const char *storageBadge() const {
        if (_storage == StorageKind::SD) return "SD";
        if (_storage == StorageKind::FLASH) return "FLASH";
        return "NOFS";
    }

    bool isPortalRunning() const { return _portalActive; }
    bool startSoftAp() { return startPortal(); }
    void stopSoftAp() { stopPortal(); }
    void setSoftApAllowed(bool allowed) { _softApAllowed = allowed; }
    bool isListLoading() const { return _loadPhase != LoadPhase::READY; }
    int noteCount() const { return _noteCount; }
    float freeMB() const { return _freeMB; }
    float totalMB() const { return _totalMB; }
    StorageKind storageKind() const { return _storage; }

    // Serial diagnostic self-test (verifies mount, create/read/delete, AP start/stop)
    void runSelfTest(HardwareManager &hw);

private:
    enum class View : uint8_t {
        LIST = 0,
        AP_PORTAL,
        VIEW_TEXT,
        VIEW_IMAGE,
        NEW_TITLE,
        NEW_BODY
    };

    enum class LoadPhase : uint8_t {
        SHOW_UI = 0,   // paint empty/cached UI first
        REQUEST_MOUNT, // ask SdManager
        WAIT_MOUNT,    // pump SdManager
        SCAN_LIST,     // build note metadata
        READY
    };

    enum class KbPage : uint8_t {
        RU = 0,
        LOWER,
        UPPER,
        SYM
    };

    struct __attribute__((packed)) CgbImgHeader {
        char magic[4];      // "CGBI"
        uint16_t width;
        uint16_t height;
        uint32_t reserved;
        char title[64];
    };

    // Storage helpers
    bool syncFromSdManager();
    void refreshList();
    bool saveTextNote(const char *title, const char *body, char *outId = nullptr, size_t outIdLen = 0);
    bool deleteNoteById(const char *id);
    bool openNote(int index);
    void closeActiveNote();
    void updateStorageStats();
    void generateNoteId(char *out, size_t outLen);
    static bool isSafeId(const char *id);

    // Captive portal SoftAP + WebServer
    bool startPortal();
    void stopPortal();
    void registerWebRoutes();
    void handleHttpRoot();
    void handleHttpList();
    void handleHttpAddText();
    void handleHttpAddImageUpload();
    void handleHttpAddImageDone();
    void handleHttpDelete();
    void handleHttpCaptiveRedirect();
    bool finalizeImageUpload(const char *title);
    bool decodeJpegFileToNote(const char *srcPath, const char *title, char *outId, size_t outIdLen);
    bool decodePngFileToNote(const char *srcPath, const char *title, char *outId, size_t outIdLen);
    bool writeRgb565Note(const char *title, const uint16_t *pixels, uint16_t w, uint16_t h,
                         char *outId, size_t outIdLen);
    void setUploadError(const char *msg);
    void sendUploadJson(bool ok, const char *errorOrNull);
    UploadKind sniffUploadMagic(const uint8_t *data, size_t len) const;
    void resetImageViewTransform();
    void clampImagePan();
    void applyImageZoomAt(float newZoom, float focusX, float focusY);

    // Text wrapping & UTF-8 helpers
    void rebuildWrappedLines();
    static void utf8PopBack(char *buf, size_t &len);
    static void utf8Append(char *buf, size_t &len, size_t cap, const char *utf8Str);

    // Rendering helpers
    void renderList(Canvas &c, const ColorTheme &theme);
    void renderPortal(Canvas &c, const ColorTheme &theme);
    void renderTextViewer(Canvas &c, const ColorTheme &theme);
    void renderImageViewer(Canvas &c, const ColorTheme &theme);
    void renderComposer(Canvas &c, const ColorTheme &theme);
    void renderDeleteConfirm(Canvas &c, const ColorTheme &theme);

    // Touch handlers
    bool handleListTouch(const TouchEvent &ev, HardwareManager &hw);
    bool handlePortalTouch(const TouchEvent &ev, HardwareManager &hw);
    bool handleTextViewerTouch(const TouchEvent &ev);
    bool handleImageViewerTouch(const TouchEvent &ev, HardwareManager &hw);
    bool handleComposerTouch(const TouchEvent &ev);
    bool handleDeleteConfirmTouch(const TouchEvent &ev);

    // Storage state
    StorageKind _storage     = StorageKind::NONE;
    fs::FS *_fs              = nullptr;
    bool _storageMounted     = false;
    bool _listCached         = false;
    float _freeMB            = 0.0f;
    float _totalMB           = 0.0f;
    uint32_t _idSeq          = 0;
    LoadPhase _loadPhase     = LoadPhase::READY;
    uint8_t _uiFrames        = 0;

    // Notes list
    NoteMeta _notes[MAX_NOTES] = {};
    int _noteCount             = 0;
    int _listPage              = 0;

    // UI state
    View _view               = View::LIST;
    bool _dirty              = true;
    bool _confirmDelete      = false;
    int _deleteTargetIdx     = -1;

    // Active opened note (text or image)
    int _activeNoteIdx       = -1;
    char _activeTitle[64]    = {};
    char *_textBuf           = nullptr;
    size_t _textBufLen       = 0;
    int _textScale           = 2;    // 1 or 2
    int _textScrollLine      = 0;

    static constexpr int MAX_WRAP_LINES = 512;
    uint16_t _lineStarts[MAX_WRAP_LINES] = {};
    uint16_t _lineLens[MAX_WRAP_LINES]   = {};
    int _wrapLineCount       = 0;

    uint16_t *_imgBuf        = nullptr; // PSRAM RGB565 wire-order pixels
    uint16_t _imgW           = 0;
    uint16_t _imgH           = 0;
    float _imgZoom           = 1.0f;   // 1..4 display scale
    float _imgPanX           = 0.0f;   // top-left of viewport in zoomed px
    float _imgPanY           = 0.0f;
    bool _imgDragActive      = false;  // one-finger pan in progress
    float _imgPanAtDownX     = 0.0f;   // pan snapshot at finger-down
    float _imgPanAtDownY     = 0.0f;
    int16_t _imgDownX        = 0;      // finger position at pan start
    int16_t _imgDownY        = 0;      // finger position at pan start
    bool _imgPinching        = false;
    float _imgPinchPrevDist  = 0.0f;
    float _imgPinchPrevMidX  = 0.0f;
    float _imgPinchPrevMidY  = 0.0f;
    bool _imgDidPanZoom      = false;
    uint32_t _imgLastTapMs   = 0;
    int16_t _imgLastTapX     = 0;
    int16_t _imgLastTapY     = 0;
    bool _imgShowHud         = true;

    // On-watch composer
    char _draftTitle[64]     = {};
    size_t _draftTitleLen    = 0;
    char _draftBody[512]     = {};
    size_t _draftBodyLen     = 0;
    KbPage _kbPage           = KbPage::RU;

    // Wi-Fi AP + Captive Portal
    bool _portalActive       = false;
    bool _softApAllowed      = true; // PROCESSES SOFTAP toggle
    DNSServer _dns;
    WebServer _web{80};
    int _lastClientCount     = -1;
    uint32_t _lastStatusMs   = 0;

    // Streaming image upload state (JPEG/PNG → temp → .cgbimg)
    File _uploadFile;
    char _uploadId[20]       = {};
    bool _uploadOk           = false;
    uint32_t _uploadExpected = 0;
    uint32_t _uploadWritten  = 0;
    UploadKind _uploadKind   = UploadKind::NONE;
    uint16_t _uploadRgbW     = 0;
    uint16_t _uploadRgbH     = 0;
    char _uploadTitle[64]    = {};
    char _uploadError[96]    = {};
};
