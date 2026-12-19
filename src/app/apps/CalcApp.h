#pragma once

#include "../../gfx/Canvas.h"
#include "../../hw/HardwareManager.h"
#include "../ThemeManager.h"

class CalcApp {
public:
    enum class Mode : uint8_t { STD = 0, SCI = 1, NUM = 2 };
    enum class NumSubTab : uint8_t { COMMON = 0, DIV_A = 1, DIV_B = 2, PRIME = 3 };

    CalcApp();

    // Returns true if user pressed ESC / wants to exit back to APPS_GRID
    bool handleTouch(const TouchEvent &ev, HardwareManager &hw);
    void render(Canvas &c, const ColorTheme &theme);

private:
    struct Val {
        bool isRat = false;
        int64_t num = 0;
        int64_t den = 1;
        double d = 0.0;
        bool ok = true;
    };

    void appendToken(const char *tok);
    void doBackspace();
    void doClear();
    void doToggleSign();
    void evaluateCurrent();
    void formatResult();
    void beginFractionEntry();

    // Recursive-descent expression evaluator with exact rational + double support
    Val evalExpression(const char *expr);
    static int64_t gcd64(int64_t a, int64_t b);
    static uint64_t gcdU64(uint64_t a, uint64_t b);
    static bool doubleToFraction(double x, int64_t &outNum, int64_t &outDen, int64_t maxDen = 10000);

    // NUM mode helpers
    void recomputeNum();
    void handleStdSciTouch(int x, int y, HardwareManager &hw);
    void handleNumTouch(int x, int y, HardwareManager &hw);
    void renderStdSci(Canvas &c, const ColorTheme &theme);
    void renderNum(Canvas &c, const ColorTheme &theme);

    Mode _mode = Mode::STD;
    bool _degMode = true;
    bool _preferFraction = false;
    bool _justEvaluated = false;

    char _expr[96] = "0";
    char _resultStr[64] = "0";
    char _resultDec[24] = "0";
    int64_t _resNum = 0;
    int64_t _resDen = 1;
    bool _resFrac = false;
    Val _lastVal;
    Val _ansVal;

    // NUM mode state
    char _numAStr[12] = "24";
    char _numBStr[12] = "36";
    bool _editB = false;
    NumSubTab _numTab = NumSubTab::COMMON;
    int _divPage = 0;
    int _divTotalPages = 1;

    uint64_t _valA = 24;
    uint64_t _valB = 36;
    uint64_t _gcdAB = 12;
    uint64_t _lcmAB = 72;
    bool _lcmOverflow = false;

    static constexpr int MAX_DIVS = 256;
    uint32_t _commonDivs[MAX_DIVS];
    int _commonDivCount = 0;
    uint32_t _divsA[MAX_DIVS];
    int _divsACount = 0;
    uint32_t _divsB[MAX_DIVS];
    int _divsBCount = 0;

    char _primeA[48] = {0};
    char _primeB[48] = {0};
    char _primeLcm[48] = {0};
};
