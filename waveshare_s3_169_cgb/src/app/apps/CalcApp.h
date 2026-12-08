#pragma once

#include "../../hw/HardwareManager.h"
#include "../ThemeManager.h"
#include "../../gfx/Canvas.h"

class CalcApp {
public:
    CalcApp();

    void onEnter();
    bool handleTouch(const TouchEvent &ev);
    void render(Canvas &canvas, const ColorTheme &theme);

private:
    enum class Mode : uint8_t {
        STD = 0,
        FRAC_SCI,
    };

    void clearAll();
    void pushDigit(char d);
    void pushDot();
    void pushFracSep();
    void applyOp(char op);
    void evaluate();
    void applyUnary(const char *fn);
    void formatValue(double v, char *out, size_t outSize) const;
    void formatFraction(double v, char *out, size_t outSize) const;
    double parseEntry() const;

    Mode   _mode         = Mode::STD;
    bool   _showFraction = false;
    bool   _freshEntry   = true;
    bool   _error        = false;
    char   _entry[28]    = "0";
    char   _expr[32]     = "";
    double _acc          = 0.0;
    double _lastVal      = 0.0;
    char   _pendingOp    = 0;
};
