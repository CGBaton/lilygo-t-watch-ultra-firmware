#include "CalcApp.h"

#include <Arduino.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {

static const char *const kStdKeys[5][4] = {
    {"C",  "DEL", "%",  "/"},
    {"7",  "8",   "9",  "*"},
    {"4",  "5",   "6",  "-"},
    {"1",  "2",   "3",  "+"},
    {"+/-","0",   ".",  "="},
};

static const char *const kSciKeys[5][4] = {
    {"C",   "a/b", "F-D", "/"},
    {"SQRT","X^2", "1/X", "*"},
    {"SIN", "COS", "PI",  "-"},
    {"7",   "8",   "9",   "+"},
    {"4",   "5",   "6",   "="},
};

static long long gcdll(long long a, long long b) {
    if (a < 0) a = -a;
    if (b < 0) b = -b;
    while (b != 0) {
        long long t = a % b;
        a = b;
        b = t;
    }
    return a ? a : 1;
}

} // namespace

CalcApp::CalcApp() {
    clearAll();
}

void CalcApp::onEnter() {
    // Keep calculator state across quick switches
}

void CalcApp::clearAll() {
    strcpy(_entry, "0");
    _expr[0]      = '\0';
    _acc          = 0.0;
    _lastVal      = 0.0;
    _pendingOp    = 0;
    _freshEntry   = true;
    _error        = false;
    _showFraction = false;
}

double CalcApp::parseEntry() const {
    const char *slash = strchr(_entry, '/');
    if (slash) {
        double num = atof(_entry);
        double den = atof(slash + 1);
        if (fabs(den) < 1e-12) return NAN;
        return num / den;
    }
    return atof(_entry);
}

void CalcApp::formatValue(double v, char *out, size_t outSize) const {
    if (isnan(v) || isinf(v)) {
        snprintf(out, outSize, "ERR");
        return;
    }
    if (fabs(v) < 1e-12) v = 0.0;
    if (fabs(v) >= 1e9 || (fabs(v) > 0.0 && fabs(v) < 1e-6)) {
        snprintf(out, outSize, "%.4e", v);
        return;
    }
    snprintf(out, outSize, "%.6f", v);
    char *dot = strchr(out, '.');
    if (dot) {
        char *end = out + strlen(out) - 1;
        while (end > dot && *end == '0') *end-- = '\0';
        if (end == dot) *end = '\0';
    }
}

void CalcApp::formatFraction(double v, char *out, size_t outSize) const {
    if (isnan(v) || isinf(v) || fabs(v) > 1e6) {
        formatValue(v, out, outSize);
        return;
    }
    bool neg = (v < 0.0);
    double av = fabs(v);
    long long bestN = static_cast<long long>(llround(av));
    long long bestD = 1;
    double bestErr = fabs(av - bestN);

    for (long long d = 2; d <= 200; ++d) {
        long long n = static_cast<long long>(llround(av * d));
        double err = fabs(av - static_cast<double>(n) / static_cast<double>(d));
        if (err < bestErr - 1e-9) {
            bestErr = err;
            bestN   = n;
            bestD   = d;
            if (err < 1e-7) break;
        }
    }
    long long g = gcdll(bestN, bestD);
    bestN /= g;
    bestD /= g;
    if (bestD == 1) {
        snprintf(out, outSize, "%s%lld", neg && bestN > 0 ? "-" : "", bestN);
    } else {
        snprintf(out, outSize, "%s%lld/%lld", neg ? "-" : "", bestN, bestD);
    }
}

void CalcApp::pushDigit(char d) {
    if (_error) clearAll();
    _showFraction = false;
    if (_freshEntry) {
        _entry[0] = d;
        _entry[1] = '\0';
        _freshEntry = false;
    } else if (strlen(_entry) < 14) {
        if (strcmp(_entry, "0") == 0) {
            _entry[0] = d;
            _entry[1] = '\0';
        } else {
            size_t len = strlen(_entry);
            _entry[len] = d;
            _entry[len + 1] = '\0';
        }
    }
}

void CalcApp::pushDot() {
    if (_error) clearAll();
    if (_freshEntry) {
        strcpy(_entry, "0.");
        _freshEntry = false;
        return;
    }
    if (!strchr(_entry, '.') && !strchr(_entry, '/') && strlen(_entry) < 13) {
        strcat(_entry, ".");
    }
}

void CalcApp::pushFracSep() {
    if (_error) clearAll();
    if (!strchr(_entry, '/') && !strchr(_entry, '.') && strlen(_entry) < 12) {
        strcat(_entry, "/");
        _freshEntry = false;
    }
}

void CalcApp::applyOp(char op) {
    if (_error) clearAll();
    double cur = parseEntry();
    if (isnan(cur)) { _error = true; strcpy(_entry, "ERR"); return; }

    if (_pendingOp && !_freshEntry) {
        evaluate();
        if (_error) return;
    } else {
        _acc = cur;
    }
    _pendingOp  = op;
    _freshEntry = true;

    char accStr[20];
    formatValue(_acc, accStr, sizeof(accStr));
    snprintf(_expr, sizeof(_expr), "%s %c", accStr, op);
}

void CalcApp::evaluate() {
    if (_error) return;
    double rhs = parseEntry();
    if (isnan(rhs)) { _error = true; strcpy(_entry, "ERR"); return; }

    double res = rhs;
    if (_pendingOp) {
        switch (_pendingOp) {
            case '+': res = _acc + rhs; break;
            case '-': res = _acc - rhs; break;
            case '*': res = _acc * rhs; break;
            case '/':
                if (fabs(rhs) < 1e-12) { _error = true; strcpy(_entry, "DIV/0"); return; }
                res = _acc / rhs;
                break;
        }
    }
    _acc       = res;
    _lastVal   = res;
    _pendingOp = 0;
    _expr[0]   = '\0';
    _freshEntry = true;
    if (_showFraction) formatFraction(res, _entry, sizeof(_entry));
    else formatValue(res, _entry, sizeof(_entry));
}

void CalcApp::applyUnary(const char *fn) {
    if (_error) clearAll();
    double v = parseEntry();
    if (isnan(v)) { _error = true; strcpy(_entry, "ERR"); return; }

    if (strcmp(fn, "+/-") == 0) {
        v = -v;
    } else if (strcmp(fn, "%") == 0) {
        v = (_pendingOp == '+' || _pendingOp == '-') ? (_acc * v * 0.01) : (v * 0.01);
    } else if (strcmp(fn, "SQRT") == 0) {
        if (v < 0) { _error = true; strcpy(_entry, "ERR"); return; }
        v = sqrt(v);
    } else if (strcmp(fn, "X^2") == 0) {
        v = v * v;
    } else if (strcmp(fn, "1/X") == 0) {
        if (fabs(v) < 1e-12) { _error = true; strcpy(_entry, "DIV/0"); return; }
        v = 1.0 / v;
    } else if (strcmp(fn, "SIN") == 0) {
        v = sin(v * 3.14159265358979 / 180.0);
    } else if (strcmp(fn, "COS") == 0) {
        v = cos(v * 3.14159265358979 / 180.0);
    } else if (strcmp(fn, "PI") == 0) {
        v = 3.14159265358979;
    } else if (strcmp(fn, "F-D") == 0) {
        _showFraction = !_showFraction;
        if (_showFraction) formatFraction(v, _entry, sizeof(_entry));
        else formatValue(v, _entry, sizeof(_entry));
        _freshEntry = true;
        return;
    }

    _lastVal = v;
    if (_showFraction) formatFraction(v, _entry, sizeof(_entry));
    else formatValue(v, _entry, sizeof(_entry));
    _freshEntry = true;
}

bool CalcApp::handleTouch(const TouchEvent &ev) {
    if (ev.type == GestureType::SWIPE_RIGHT) return false;
    if (ev.type != GestureType::TAP) return true;

    // Header (y < 42): [<] back left, [STD/SCI] mode toggle right
    if (ev.y < 42) {
        if (ev.x < 68) return false;
        if (ev.x >= 140) {
            _mode = (_mode == Mode::STD) ? Mode::FRAC_SCI : Mode::STD;
        }
        return true;
    }

    // Keypad: 5 rows x 4 cols across y=96..266, x=8..232
    if (ev.y >= 96 && ev.y <= 268) {
        int row = (ev.y - 96) / 34;
        int col = (ev.x - 8) / 56;
        if (row >= 0 && row < 5 && col >= 0 && col < 4) {
            const char *k = (_mode == Mode::STD) ? kStdKeys[row][col] : kSciKeys[row][col];
            if (strcmp(k, "C") == 0) {
                clearAll();
            } else if (strcmp(k, "DEL") == 0) {
                if (_error || _freshEntry) { strcpy(_entry, "0"); _freshEntry = true; _error = false; }
                else {
                    size_t len = strlen(_entry);
                    if (len > 1) _entry[len - 1] = '\0';
                    else { strcpy(_entry, "0"); _freshEntry = true; }
                }
            } else if (strcmp(k, "a/b") == 0) {
                pushFracSep();
            } else if (strcmp(k, "=") == 0) {
                evaluate();
            } else if (strlen(k) == 1 && k[0] >= '0' && k[0] <= '9') {
                pushDigit(k[0]);
            } else if (strcmp(k, ".") == 0) {
                pushDot();
            } else if (strlen(k) == 1 && (k[0] == '+' || k[0] == '-' || k[0] == '*' || k[0] == '/')) {
                applyOp(k[0]);
            } else {
                applyUnary(k);
            }
        }
    }
    return true;
}

void CalcApp::render(Canvas &canvas, const ColorTheme &theme) {
    const uint16_t colHi  = Canvas::rgb(theme.primary);
    const uint16_t colMid = Canvas::rgbScaled(theme.primary, 165);
    const uint16_t colDim = Canvas::rgbScaled(theme.primary, 76);
    const uint16_t colBg  = Canvas::rgbScaled(theme.primary, 26);

    // Header
    canvas.drawChevron(28, 24, 5, 5, -2, 2, colHi);
    canvas.drawText(44, 17, "CALC", 2, colHi, 1);

    canvas.fillChamferRect(146, 14, 72, 22, 5, colBg);
    canvas.drawChamferRect(146, 14, 72, 22, 5, 1, colMid);
    canvas.drawTextCentered(182, 21, (_mode == Mode::STD) ? "STD" : "FRAC/SCI", 1, colHi, 1);

    // Display box (y=44..90)
    canvas.fillChamferRect(10, 44, 220, 46, 6, colBg);
    canvas.drawChamferRect(10, 44, 220, 46, 6, 1, colMid);
    if (_expr[0]) {
        canvas.drawTextRight(222, 50, _expr, 1, colDim, 1);
    } else if (_showFraction) {
        canvas.drawText(18, 50, "FRAC", 1, colDim, 1);
    }

    int scale = (canvas.measureText(_entry, 3, 1) <= 204) ? 3 : 2;
    int ty = (scale == 3) ? 62 : 67;
    canvas.drawTextRight(222, ty, _entry, scale, colHi, 1);

    // 5x4 Keypad
    for (int r = 0; r < 5; ++r) {
        for (int c = 0; c < 4; ++c) {
            const char *k = (_mode == Mode::STD) ? kStdKeys[r][c] : kSciKeys[r][c];
            int kx = 8 + c * 56;
            int ky = 96 + r * 34;
            bool isEq = (strcmp(k, "=") == 0);
            bool isOp = (c == 3 && !isEq) || (r == 0);

            canvas.fillChamferRect(kx, ky, 52, 30, 5, isEq ? colHi : colBg);
            canvas.drawChamferRect(kx, ky, 52, 30, 5, 1, isEq ? colHi : (isOp ? colMid : colDim));

            int ks = (strlen(k) <= 2) ? 2 : 1;
            int kyTxt = (ks == 2) ? (ky + 8) : (ky + 12);
            canvas.drawTextCentered(kx + 26, kyTxt, k, ks, isEq ? 0x0000 : colHi, 1);
        }
    }
}
