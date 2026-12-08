#pragma once

#include "../../hw/HardwareManager.h"
#include "../ThemeManager.h"
#include "../../gfx/Canvas.h"

#include <DNSServer.h>
#include <WebServer.h>

class NotesApp {
public:
    NotesApp();

    void onEnter();
    void onExit();
    void update();
    bool handleTouch(const TouchEvent &ev);
    void render(Canvas &canvas, const ColorTheme &theme);

    bool isApActive() const { return _apActive; }
    void runSerialSelfTest();

private:
    static constexpr int MAX_NOTES = 24;
    static constexpr int MAX_TITLE = 28;
    static constexpr int MAX_TEXT_BYTES = 4096;

    struct NoteEntry {
        char     filename[32] = {0};
        char     title[MAX_TITLE] = {0};
        bool     isImage = false;
        uint32_t sizeBytes = 0;
    };

    enum class View : uint8_t {
        LIST = 0,
        VIEW_TEXT,
        VIEW_IMAGE,
        COMPOSE,
        AP_PORTAL,
    };

    void ensureDir();
    void refreshList();
    bool loadTextNote(int idx);
    bool loadImageNote(int idx);
    void freeLoadedImage();
    void deleteNote(int idx);
    void saveComposedNote();

    bool startApPortal();
    void stopApPortal();
    void setupPortalRoutes();

    void appendUtf8Char(const char *s);
    void backspaceUtf8();

    void renderList(Canvas &canvas, const ColorTheme &theme);
    void renderTextView(Canvas &canvas, const ColorTheme &theme);
    void renderImageView(Canvas &canvas, const ColorTheme &theme);
    void renderCompose(Canvas &canvas, const ColorTheme &theme);
    void renderApPortal(Canvas &canvas, const ColorTheme &theme);

    View      _view          = View::LIST;
    NoteEntry _notes[MAX_NOTES];
    int       _noteCount     = 0;
    int       _listScroll    = 0;
    int       _activeIdx     = -1;

    // Text viewer state
    char     *_textBuf       = nullptr;
    int       _textScrollLn  = 0;

    // Image viewer state (PSRAM)
    uint16_t *_imgBuf        = nullptr;
    uint16_t  _imgW          = 0;
    uint16_t  _imgH          = 0;
    int       _imgScrollY    = 0;

    // On-device quick composer state
    uint8_t   _kbPage        = 0;
    char      _composeBuf[240] = {0};
    int       _composeLen    = 0;

    // Captive portal SoftAP
    bool      _apActive      = false;
    DNSServer _dns;
    WebServer _http{80};
    int       _uploadCount   = 0;
};
