#include "CalcApp.h"

#include <Arduino.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

namespace {

static constexpr double kPi = 3.14159265358979323846;
static constexpr double kE  = 2.71828182845904523536;
static constexpr int64_t kRatLimit = 1000000000LL; // 10^9 safe int64 product limit

static bool rectHit(int x, int y, int rx, int ry, int rw, int rh) {
    return x >= rx && x < rx + rw && y >= ry && y < ry + rh;
}

static bool isDigitChar(char c) { return c >= '0' && c <= '9'; }

static int glyphH(int scale) { return 7 * scale; }

// Stacked fraction: numerator, bar, denominator. Returns drawn width.
static int stackedFracWidth(const Canvas &c, const char *num, const char *den, int scale) {
    int nw = c.measureText(num && num[0] ? num : " ", scale, 1);
    int dw = c.measureText(den && den[0] ? den : " ", scale, 1);
    int w = nw > dw ? nw : dw;
    return w + 6;
}

static int drawStackedFrac(Canvas &c, int x, int midY, const char *num, const char *den,
                           int scale, uint16_t color) {
    const char *n = (num && num[0]) ? num : " ";
    const char *d = (den && den[0]) ? den : " ";
    int w = stackedFracWidth(c, n, d, scale);
    int gh = glyphH(scale);
    int barY = midY;
    c.drawTextCentered(x + w / 2, barY - 3 - gh, n, scale, color, 1);
    c.fillRect(x + 1, barY, w - 2, scale >= 2 ? 2 : 1, color);
    c.drawTextCentered(x + w / 2, barY + 4, d, scale, color, 1);
    return w;
}

struct DispTok {
    bool frac = false;
    char a[18] = {};
    char b[18] = {};
};

static bool endsWithDivSign(const char *t) {
    size_t n = strlen(t);
    return n >= 2 &&
           static_cast<unsigned char>(t[n - 2]) == 0xC3 &&
           static_cast<unsigned char>(t[n - 1]) == 0xB7;
}

static bool startsTerm(const DispTok *toks, int n) {
    if (n <= 0) return true;
    if (toks[n - 1].frac) return false;
    const char *t = toks[n - 1].a;
    if (!t[0]) return true;
    if (endsWithDivSign(t)) return true;
    char last = t[strlen(t) - 1];
    return last == '+' || last == '-' || last == '*' || last == '/' ||
           last == '^' || last == '(' || last == 'R' || last == 'T';
}

static int tokenizeExpr(const char *s, DispTok *out, int maxTok) {
    int n = 0;
    int i = 0;
    while (s[i] && n < maxTok) {
        bool neg = false;
        int p = i;
        if (s[p] == '-' && isDigitChar(s[p + 1]) && startsTerm(out, n)) {
            neg = true;
            p++;
        }
        if (isDigitChar(s[p])) {
            int num0 = neg ? i : p;
            while (isDigitChar(s[p])) p++;
            if (s[p] == '/' && (isDigitChar(s[p + 1]) || s[p + 1] == '\0')) {
                DispTok &tk = out[n++];
                tk.frac = true;
                int nl = p - num0;
                if (nl > 17) nl = 17;
                memcpy(tk.a, s + num0, nl);
                tk.a[nl] = '\0';
                p++; // slash
                int den0 = p;
                while (isDigitChar(s[p])) p++;
                int dl = p - den0;
                if (dl > 17) dl = 17;
                memcpy(tk.b, s + den0, dl);
                tk.b[dl] = '\0';
                i = p;
                continue;
            }
        }
        // Plain run until the next stackable fraction.
        DispTok &tk = out[n++];
        tk.frac = false;
        int start = i;
        i++;
        while (s[i]) {
            int q = i;
            bool nsign = false;
            if (s[q] == '-' && isDigitChar(s[q + 1])) {
                // A minus after an operator starts a new negative fraction.
                char prev = s[q - 1];
                bool prevOp = prev == '+' || prev == '-' || prev == '*' || prev == '/' ||
                              prev == '^' || prev == '(';
                if (q >= 2 &&
                    static_cast<unsigned char>(s[q - 2]) == 0xC3 &&
                    static_cast<unsigned char>(prev) == 0xB7) {
                    prevOp = true;
                }
                if (prevOp) {
                    nsign = true;
                    q++;
                }
            }
            if (isDigitChar(s[q])) {
                int r = q;
                while (isDigitChar(s[r])) r++;
                if (s[r] == '/' && (isDigitChar(s[r + 1]) || s[r + 1] == '\0')) break;
            }
            (void)nsign;
            i++;
        }
        int len = i - start;
        if (len > 17) {
            start = i - 17;
            len = 17;
        }
        memcpy(tk.a, s + start, len);
        tk.a[len] = '\0';
    }
    return n;
}

static int exprTokensWidth(const Canvas &c, const DispTok *toks, int n, int scale) {
    int w = 0;
    for (int i = 0; i < n; ++i) {
        if (toks[i].frac) w += stackedFracWidth(c, toks[i].a, toks[i].b, scale) + 2;
        else w += c.measureText(toks[i].a, scale, 1) + 2;
    }
    return w;
}

static void drawExprTokens(Canvas &c, int rightX, int midY, const DispTok *toks, int n,
                           int scale, uint16_t color) {
    int w = exprTokensWidth(c, toks, n, scale);
    int x = rightX - w;
    int gh = glyphH(scale);
    for (int i = 0; i < n; ++i) {
        if (toks[i].frac) {
            x += drawStackedFrac(c, x, midY, toks[i].a, toks[i].b, scale, color) + 2;
        } else {
            c.drawText(x, midY - gh / 2, toks[i].a, scale, color, 1);
            x += c.measureText(toks[i].a, scale, 1) + 2;
        }
    }
}

static int collectDivisors(uint64_t n, uint32_t *out, int maxCount) {
    if (n == 0 || n > 0xFFFFFFFFULL) return 0;
    uint32_t small[128];
    uint32_t large[128];
    int sc = 0, lc = 0;
    uint32_t lim = static_cast<uint32_t>(sqrt(static_cast<double>(n)));
    for (uint32_t i = 1; i <= lim; ++i) {
        if (n % i == 0) {
            if (sc < 128) small[sc++] = i;
            uint32_t other = static_cast<uint32_t>(n / i);
            if (other != i && lc < 128) {
                large[lc++] = other;
            }
        }
    }
    int total = 0;
    for (int i = 0; i < sc && total < maxCount; ++i) out[total++] = small[i];
    for (int i = lc - 1; i >= 0 && total < maxCount; --i) out[total++] = large[i];
    return total;
}

static void formatPrimeFactors(uint64_t n, char *buf, size_t bufSize) {
    if (n <= 1) {
        snprintf(buf, bufSize, "%llu", static_cast<unsigned long long>(n));
        return;
    }
    buf[0] = '\0';
    size_t pos = 0;
    bool first = true;
    uint64_t x = n;

    auto appendFactor = [&](uint64_t p, int exp) {
        if (pos >= bufSize - 2) return;
        int written = 0;
        if (exp > 1) {
            written = snprintf(buf + pos, bufSize - pos, "%s%llu^%d",
                               first ? "" : "*", static_cast<unsigned long long>(p), exp);
        } else {
            written = snprintf(buf + pos, bufSize - pos, "%s%llu",
                               first ? "" : "*", static_cast<unsigned long long>(p));
        }
        if (written > 0) pos += static_cast<size_t>(written);
        first = false;
    };

    for (uint64_t p = 2; p * p <= x; p += (p == 2 ? 1 : 2)) {
        if (x % p == 0) {
            int exp = 0;
            while (x % p == 0) {
                x /= p;
                exp++;
            }
            appendFactor(p, exp);
            if (pos >= bufSize - 4) break;
        }
    }
    if (x > 1) {
        appendFactor(x, 1);
    }
}

static void formatDoubleClean(double v, char *buf, size_t len) {
    if (isnan(v) || isinf(v)) {
        snprintf(buf, len, "ERR");
        return;
    }
    if (fabs(v) < 1e-12) {
        snprintf(buf, len, "0");
        return;
    }
    if (fabs(v) >= 1e10 || (fabs(v) > 0.0 && fabs(v) < 1e-6)) {
        snprintf(buf, len, "%.6g", v);
        return;
    }
    snprintf(buf, len, "%.9f", v);
    char *dot = strchr(buf, '.');
    if (dot) {
        char *end = buf + strlen(buf) - 1;
        while (end > dot && *end == '0') {
            *end-- = '\0';
        }
        if (end == dot) {
            *end = '\0';
        }
    }
}

} // namespace

CalcApp::CalcApp() {
    _lastVal.isRat = true;
    _lastVal.num = 0;
    _lastVal.den = 1;
    _lastVal.d = 0.0;
    _ansVal = _lastVal;
    recomputeNum();
}

int64_t CalcApp::gcd64(int64_t a, int64_t b) {
    if (a < 0) a = -a;
    if (b < 0) b = -b;
    while (b != 0) {
        int64_t t = a % b;
        a = b;
        b = t;
    }
    return a == 0 ? 1 : a;
}

uint64_t CalcApp::gcdU64(uint64_t a, uint64_t b) {
    while (b != 0) {
        uint64_t t = a % b;
        a = b;
        b = t;
    }
    return a;
}

bool CalcApp::doubleToFraction(double x, int64_t &outNum, int64_t &outDen, int64_t maxDen) {
    if (isnan(x) || isinf(x) || fabs(x) > 1e9) return false;
    int sign = (x < 0.0) ? -1 : 1;
    double ax = fabs(x);

    int64_t h1 = 1, h2 = 0;
    int64_t k1 = 0, k2 = 1;
    double b = ax;
    for (int iter = 0; iter < 24; ++iter) {
        int64_t a = static_cast<int64_t>(floor(b));
        int64_t h = a * h1 + h2;
        int64_t k = a * k1 + k2;
        if (k > maxDen || h > kRatLimit) break;
        h2 = h1; h1 = h;
        k2 = k1; k1 = k;
        double err = fabs(ax - static_cast<double>(h1) / static_cast<double>(k1));
        if (err < 1e-9) {
            outNum = sign * h1;
            outDen = k1;
            return true;
        }
        double frac = b - static_cast<double>(a);
        if (frac < 1e-12) break;
        b = 1.0 / frac;
    }
    if (k1 > 0 && fabs(ax - static_cast<double>(h1) / static_cast<double>(k1)) < 1e-6) {
        outNum = sign * h1;
        outDen = k1;
        return true;
    }
    return false;
}

// Recursive descent parser with exact rational arithmetic and seamless double promotion
CalcApp::Val CalcApp::evalExpression(const char *expr) {
    struct Parser {
        const char *s;
        int pos;
        bool degMode;
        Val ansVal;

        static Val makeRat(int64_t n, int64_t d) {
            Val v;
            if (d == 0) {
                v.ok = false;
                return v;
            }
            if (d < 0) { n = -n; d = -d; }
            int64_t g = CalcApp::gcd64(n, d);
            n /= g;
            d /= g;
            v.isRat = true;
            v.num = n;
            v.den = d;
            v.d = static_cast<double>(n) / static_cast<double>(d);
            v.ok = true;
            return v;
        }

        static Val makeDbl(double x) {
            Val v;
            v.isRat = false;
            v.d = x;
            v.ok = (!isnan(x) && !isinf(x));
            return v;
        }

        static Val add(const Val &a, const Val &b) {
            if (!a.ok || !b.ok) return makeDbl(NAN);
            if (a.isRat && b.isRat) {
                int64_t g = CalcApp::gcd64(a.den, b.den);
                int64_t da = a.den / g;
                int64_t db = b.den / g;
                if (llabs(a.num) < kRatLimit / (db + 1) &&
                    llabs(b.num) < kRatLimit / (da + 1) &&
                    da < kRatLimit / (b.den + 1)) {
                    int64_t num = a.num * db + b.num * da;
                    int64_t den = da * b.den;
                    if (llabs(num) <= kRatLimit && den <= kRatLimit) {
                        return makeRat(num, den);
                    }
                }
            }
            return makeDbl(a.d + b.d);
        }

        static Val sub(const Val &a, const Val &b) {
            Val nb = b;
            nb.num = -nb.num;
            nb.d = -nb.d;
            return add(a, nb);
        }

        static Val mul(const Val &a, const Val &b) {
            if (!a.ok || !b.ok) return makeDbl(NAN);
            if (a.isRat && b.isRat) {
                int64_t g1 = CalcApp::gcd64(a.num, b.den);
                int64_t g2 = CalcApp::gcd64(b.num, a.den);
                int64_t n1 = a.num / g1, d2 = b.den / g1;
                int64_t n2 = b.num / g2, d1 = a.den / g2;
                if (llabs(n1) <= kRatLimit / (llabs(n2) + 1) &&
                    d1 <= kRatLimit / (d2 + 1)) {
                    int64_t num = n1 * n2;
                    int64_t den = d1 * d2;
                    if (llabs(num) <= kRatLimit && den <= kRatLimit) {
                        return makeRat(num, den);
                    }
                }
            }
            return makeDbl(a.d * b.d);
        }

        static Val div(const Val &a, const Val &b) {
            if (!a.ok || !b.ok || fabs(b.d) < 1e-18) return makeDbl(NAN);
            if (a.isRat && b.isRat && b.num != 0) {
                Val inv = makeRat(b.den, b.num);
                return mul(a, inv);
            }
            return makeDbl(a.d / b.d);
        }

        void skipWs() {
            while (s[pos] == ' ') pos++;
        }

        bool matchWord(const char *w) {
            skipWs();
            size_t len = strlen(w);
            if (strncmp(s + pos, w, len) == 0) {
                pos += static_cast<int>(len);
                return true;
            }
            return false;
        }

        Val parseExpr() {
            Val v = parseTerm();
            while (v.ok) {
                skipWs();
                if (s[pos] == '+') {
                    pos++;
                    v = add(v, parseTerm());
                } else if (s[pos] == '-') {
                    pos++;
                    v = sub(v, parseTerm());
                } else {
                    break;
                }
            }
            return v;
        }

        bool startsImplicitFactor() {
            skipWs();
            char c = s[pos];
            return c == '(' || isalpha(static_cast<unsigned char>(c));
        }

        Val parseTerm() {
            Val v = parsePower();
            while (v.ok) {
                skipWs();
                if (s[pos] == '*') {
                    pos++;
                    v = mul(v, parsePower());
                } else if (s[pos] == '/' ||
                           (static_cast<unsigned char>(s[pos]) == 0xC3 &&
                            static_cast<unsigned char>(s[pos + 1]) == 0xB7)) {
                    pos += (s[pos] == '/') ? 1 : 2;
                    v = div(v, parsePower());
                } else if (matchWord("RT")) {
                    // yRTx -> y-th root of x = x^(1/y)
                    Val rhs = parsePower();
                    if (!rhs.ok || fabs(v.d) < 1e-12) return makeDbl(NAN);
                    if (rhs.d < 0.0) {
                        int64_t yi = llround(v.d);
                        if (fabs(v.d - yi) < 1e-9 && (yi % 2 != 0)) {
                            v = makeDbl(-pow(-rhs.d, 1.0 / v.d));
                        } else {
                            return makeDbl(NAN);
                        }
                    } else {
                        v = makeDbl(pow(rhs.d, 1.0 / v.d));
                    }
                } else if (startsImplicitFactor()) {
                    v = mul(v, parsePower());
                } else {
                    break;
                }
            }
            return v;
        }

        Val parsePower() {
            Val base = parseUnary();
            skipWs();
            if (base.ok && s[pos] == '^') {
                pos++;
                Val exp = parsePower(); // right-associative
                if (!exp.ok) return makeDbl(NAN);
                if (base.isRat && exp.isRat && exp.den == 1 && llabs(exp.num) <= 12) {
                    int64_t e = exp.num;
                    Val res = makeRat(1, 1);
                    Val b = (e < 0) ? div(makeRat(1, 1), base) : base;
                    int64_t ae = llabs(e);
                    for (int64_t i = 0; i < ae && res.ok; ++i) {
                        res = mul(res, b);
                    }
                    return res;
                }
                return makeDbl(pow(base.d, exp.d));
            }
            return base;
        }

        Val parseUnary() {
            skipWs();
            if (s[pos] == '+') {
                pos++;
                return parseUnary();
            }
            if (s[pos] == '-') {
                pos++;
                Val v = parseUnary();
                v.num = -v.num;
                v.d = -v.d;
                return v;
            }
            return parsePostfix();
        }

        Val parsePostfix() {
            Val v = parsePrimary();
            while (v.ok) {
                skipWs();
                if (s[pos] == '!') {
                    pos++;
                    if (v.d < 0.0 || v.d > 170.0) return makeDbl(NAN);
                    double rounded = round(v.d);
                    if (fabs(v.d - rounded) < 1e-9 && rounded <= 20.0) {
                        int64_t f = 1;
                        int n = static_cast<int>(rounded);
                        for (int i = 2; i <= n; ++i) f *= i;
                        if (f <= kRatLimit) v = makeRat(f, 1);
                        else v = makeDbl(static_cast<double>(f));
                    } else {
                        v = makeDbl(tgamma(v.d + 1.0));
                    }
                } else if (s[pos] == '%') {
                    pos++;
                    v = div(v, makeRat(100, 1));
                } else {
                    break;
                }
            }
            return v;
        }

        Val parseArg() {
            skipWs();
            if (s[pos] == '(') {
                pos++;
                Val v = parseExpr();
                skipWs();
                if (s[pos] == ')') pos++;
                return v;
            }
            return parseUnary();
        }

        Val parsePrimary() {
            skipWs();
            if (s[pos] == '(') {
                pos++;
                Val v = parseExpr();
                skipWs();
                if (s[pos] == ')') pos++;
                return v;
            }
            if (matchWord("SIN")) {
                Val a = parseArg();
                if (!a.ok) return a;
                double rad = degMode ? (a.d * kPi / 180.0) : a.d;
                return makeDbl(sin(rad));
            }
            if (matchWord("COS")) {
                Val a = parseArg();
                if (!a.ok) return a;
                double rad = degMode ? (a.d * kPi / 180.0) : a.d;
                return makeDbl(cos(rad));
            }
            if (matchWord("TAN")) {
                Val a = parseArg();
                if (!a.ok) return a;
                double rad = degMode ? (a.d * kPi / 180.0) : a.d;
                if (fabs(cos(rad)) < 1e-12) return makeDbl(NAN);
                return makeDbl(tan(rad));
            }
            if (matchWord("SQRT")) {
                Val a = parseArg();
                if (!a.ok || a.d < 0.0) return makeDbl(NAN);
                return makeDbl(sqrt(a.d));
            }
            if (matchWord("CBRT")) {
                Val a = parseArg();
                if (!a.ok) return a;
                return makeDbl(cbrt(a.d));
            }
            if (matchWord("LOG")) {
                Val a = parseArg();
                if (!a.ok || a.d <= 0.0) return makeDbl(NAN);
                return makeDbl(log10(a.d));
            }
            if (matchWord("LN")) {
                Val a = parseArg();
                if (!a.ok || a.d <= 0.0) return makeDbl(NAN);
                return makeDbl(log(a.d));
            }
            if (matchWord("ANS")) {
                return ansVal;
            }
            if (matchWord("PI")) {
                return makeDbl(kPi);
            }
            if (s[pos] == 'E' && !isalpha(static_cast<unsigned char>(s[pos + 1]))) {
                pos++;
                return makeDbl(kE);
            }

            // Number literal: '.' or ',' decimals → exact rational when <=6 frac digits
            if (isdigit(static_cast<unsigned char>(s[pos])) || s[pos] == '.' || s[pos] == ',') {
                int start = pos;
                bool hasDot = false;
                int fracDigits = 0;
                int64_t intVal = 0;
                bool fitsRat = true;

                while (isdigit(static_cast<unsigned char>(s[pos])) || s[pos] == '.' || s[pos] == ',') {
                    if (s[pos] == '.' || s[pos] == ',') {
                        if (hasDot) break;
                        hasDot = true;
                    } else {
                        int d = s[pos] - '0';
                        if (intVal > kRatLimit / 10) fitsRat = false;
                        else intVal = intVal * 10 + d;
                        if (hasDot) fracDigits++;
                    }
                    pos++;
                }
                if (pos == start) return makeDbl(NAN);
                if (fitsRat && fracDigits <= 6) {
                    int64_t den = 1;
                    for (int i = 0; i < fracDigits; ++i) den *= 10;
                    return makeRat(intVal, den);
                }
                char tmp[32];
                int n = pos - start;
                if (n > 31) n = 31;
                memcpy(tmp, s + start, n);
                tmp[n] = '\0';
                for (int i = 0; tmp[i]; ++i) {
                    if (tmp[i] == ',') tmp[i] = '.';
                }
                return makeDbl(strtod(tmp, nullptr));
            }

            return makeDbl(NAN);
        }
    };

    Parser p{expr, 0, _degMode, _ansVal};
    Val res = p.parseExpr();
    p.skipWs();
    if (p.s[p.pos] != '\0') {
        res.ok = false;
    }
    return res;
}

void CalcApp::formatResult() {
    _resFrac = false;
    _resNum = 0;
    _resDen = 1;
    if (!_lastVal.ok) {
        snprintf(_resultStr, sizeof(_resultStr), "ERR");
        _resultDec[0] = '\0';
        return;
    }

    int64_t fn = 0, fd = 1;
    bool haveFrac = false;
    if (_lastVal.isRat) {
        fn = _lastVal.num;
        fd = _lastVal.den;
        haveFrac = (fd != 0);
    } else if (doubleToFraction(_lastVal.d, fn, fd, 10000)) {
        haveFrac = true;
    }

    formatDoubleClean(_lastVal.d, _resultDec, sizeof(_resultDec));

    // Fraction entry only: reduced stacked fraction AND the decimal value.
    if (_preferFraction && haveFrac && fd != 1) {
        _resNum = fn;
        _resDen = fd;
        _resFrac = true;
        snprintf(_resultStr, sizeof(_resultStr), "%lld/%lld = %s",
                 static_cast<long long>(fn), static_cast<long long>(fd), _resultDec);
        return;
    }

    // Normal ÷ and other arithmetic: decimal, or a plain integer.
    if (_lastVal.isRat && _lastVal.den == 1) {
        snprintf(_resultStr, sizeof(_resultStr), "%lld",
                 static_cast<long long>(_lastVal.num));
        return;
    }
    if (haveFrac && fd == 1) {
        snprintf(_resultStr, sizeof(_resultStr), "%lld", static_cast<long long>(fn));
        return;
    }

    snprintf(_resultStr, sizeof(_resultStr), "%s", _resultDec);
}

void CalcApp::beginFractionEntry() {
    _preferFraction = true;
    size_t len = strlen(_expr);
    // FRAC after ÷ turns that division into a stacked fraction bar.
    if (len >= 2 &&
        static_cast<unsigned char>(_expr[len - 2]) == 0xC3 &&
        static_cast<unsigned char>(_expr[len - 1]) == 0xB7) {
        _expr[len - 2] = '/';
        _expr[len - 1] = '\0';
        _justEvaluated = false;
        return;
    }
    bool endsDigit = len > 0 && _expr[len - 1] >= '0' && _expr[len - 1] <= '9';
    if (_justEvaluated || endsDigit || strcmp(_expr, "0") == 0) {
        appendToken("/");
    }
}

void CalcApp::appendToken(const char *tok) {
    bool isOp = (strcmp(tok, "+") == 0 || strcmp(tok, "-") == 0 ||
                 strcmp(tok, "*") == 0 || strcmp(tok, "/") == 0 ||
                 strcmp(tok, "\xC3\xB7") == 0 ||
                 strcmp(tok, "^") == 0 || strcmp(tok, "^2") == 0 ||
                 strcmp(tok, "!") == 0 || strcmp(tok, "%") == 0 ||
                 strcmp(tok, "RT") == 0);

    if (_justEvaluated) {
        _justEvaluated = false;
        if (isOp) {
            snprintf(_expr, sizeof(_expr), "ANS");
        } else {
            _expr[0] = '\0';
        }
    } else if (strcmp(_expr, "0") == 0 && !isOp && strcmp(tok, ".") != 0) {
        _expr[0] = '\0';
    }

    size_t curLen = strlen(_expr);
    size_t tokLen = strlen(tok);
    if (curLen + tokLen < sizeof(_expr) - 1) {
        strcat(_expr, tok);
    }
}

void CalcApp::doBackspace() {
    _justEvaluated = false;
    size_t len = strlen(_expr);
    if (len <= 1) {
        strcpy(_expr, "0");
        return;
    }
    // Remove multi-char function tokens cleanly
    static const char *kMulti[] = {"SQRT(", "CBRT(", "SIN(", "COS(", "TAN(", "LOG(", "LN(", "ANS", "PI", "RT"};
    for (const char *m : kMulti) {
        size_t ml = strlen(m);
        if (len >= ml && strcmp(_expr + len - ml, m) == 0) {
            _expr[len - ml] = '\0';
            if (_expr[0] == '\0') strcpy(_expr, "0");
            return;
        }
    }
    // ÷ is a two-byte UTF-8 glyph; delete the whole sign.
    if (len >= 2 &&
        static_cast<unsigned char>(_expr[len - 2]) == 0xC3 &&
        static_cast<unsigned char>(_expr[len - 1]) == 0xB7) {
        _expr[len - 2] = '\0';
    } else {
        _expr[len - 1] = '\0';
    }
    if (_expr[0] == '\0') strcpy(_expr, "0");
}

void CalcApp::doClear() {
    strcpy(_expr, "0");
    strcpy(_resultStr, "0");
    strcpy(_resultDec, "0");
    _resFrac = false;
    _preferFraction = false;
    _justEvaluated = false;
    _lastVal = Val{};
}

void CalcApp::doToggleSign() {
    if (strcmp(_expr, "0") == 0) return;
    if (_expr[0] == '-') {
        memmove(_expr, _expr + 1, strlen(_expr));
    } else if (strlen(_expr) + 1 < sizeof(_expr)) {
        memmove(_expr + 1, _expr, strlen(_expr) + 1);
        _expr[0] = '-';
    }
}

void CalcApp::evaluateCurrent() {
    // Auto-close unclosed parentheses for ergonomic calculator UX
    char evalBuf[112];
    strncpy(evalBuf, _expr, sizeof(evalBuf) - 12);
    evalBuf[sizeof(evalBuf) - 12] = '\0';
    int openP = 0;
    for (size_t i = 0; evalBuf[i]; ++i) {
        if (evalBuf[i] == '(') openP++;
        else if (evalBuf[i] == ')') openP--;
    }
    while (openP > 0 && strlen(evalBuf) < sizeof(evalBuf) - 1) {
        strcat(evalBuf, ")");
        openP--;
    }

    // Evaluate fully. Stacked fraction + decimal only after FRAC / A/B entry.
    // Normal ÷ stays a decimal result.
    _lastVal = evalExpression(evalBuf);
    if (_lastVal.ok) {
        _ansVal = _lastVal;
    }
    formatResult();
    _justEvaluated = true;
}

void CalcApp::recomputeNum() {
    _valA = strtoull(_numAStr, nullptr, 10);
    _valB = strtoull(_numBStr, nullptr, 10);
    _divPage = 0;

    if (_valA == 0 || _valB == 0) {
        _gcdAB = (_valA == 0 && _valB == 0) ? 0 : (_valA + _valB);
        _lcmAB = 0;
        _lcmOverflow = false;
        _commonDivCount = 0;
        _divsACount = (_valA > 0) ? collectDivisors(_valA, _divsA, MAX_DIVS) : 0;
        _divsBCount = (_valB > 0) ? collectDivisors(_valB, _divsB, MAX_DIVS) : 0;
        formatPrimeFactors(_valA, _primeA, sizeof(_primeA));
        formatPrimeFactors(_valB, _primeB, sizeof(_primeB));
        snprintf(_primeLcm, sizeof(_primeLcm), "--");
        return;
    }

    _gcdAB = gcdU64(_valA, _valB);
    uint64_t aDivG = _valA / _gcdAB;
    if (aDivG > 0 && _valB > (UINT64_MAX / aDivG)) {
        _lcmOverflow = true;
        _lcmAB = 0;
    } else {
        _lcmOverflow = false;
        _lcmAB = aDivG * _valB;
    }

    _commonDivCount = collectDivisors(_gcdAB, _commonDivs, MAX_DIVS);
    _divsACount     = collectDivisors(_valA, _divsA, MAX_DIVS);
    _divsBCount     = collectDivisors(_valB, _divsB, MAX_DIVS);

    formatPrimeFactors(_valA, _primeA, sizeof(_primeA));
    formatPrimeFactors(_valB, _primeB, sizeof(_primeB));
    if (!_lcmOverflow && _lcmAB <= 1000000000000ULL) {
        formatPrimeFactors(_lcmAB, _primeLcm, sizeof(_primeLcm));
    } else {
        snprintf(_primeLcm, sizeof(_primeLcm), "LARGE");
    }
}

bool CalcApp::handleTouch(const TouchEvent &ev, HardwareManager &hw) {
    if (ev.type == GestureType::SWIPE_RIGHT) {
        return true;
    }
    if (ev.type != GestureType::TAP) return false;

    const int x = ev.x;
    const int y = ev.y;

    // Top ESC button
    if (rectHit(x, y, 10, 14, 86, 48)) {
        return true;
    }

    // 3 Top Mode Tabs: STD | SCI | NUM (x=104..394, y=18..58)
    for (int i = 0; i < 3; ++i) {
        int tx = 104 + i * 98;
        if (rectHit(x, y, tx, 16, 92, 44)) {
            Mode next = static_cast<Mode>(i);
            if (_mode != next) {
                _mode = next;
            }
            return false;
        }
    }

    if (_mode == Mode::NUM) {
        handleNumTouch(x, y, hw);
    } else {
        handleStdSciTouch(x, y, hw);
    }
    return false;
}

void CalcApp::handleStdSciTouch(int x, int y, HardwareManager &hw) {
    (void)hw;
    // Display tap does not turn a decimal ÷ result into a fraction.
    if (rectHit(x, y, 16, 66, 378, 102)) {
        return;
    }

    // 6x4 Keypad grid: x = 16 + col*96 (w=89), y = 172 + row*54 (h=48)
    int col = -1, row = -1;
    for (int c = 0; c < 4; ++c) {
        if (x >= 16 + c * 96 && x < 16 + c * 96 + 89) { col = c; break; }
    }
    for (int r = 0; r < 6; ++r) {
        if (y >= 172 + r * 54 && y < 172 + r * 54 + 48) { row = r; break; }
    }
    if (col < 0 || row < 0) return;

    const int idx = row * 4 + col;

    if (_mode == Mode::STD) {
        switch (idx) {
            case 0:  doClear(); break;
            case 1:  doBackspace(); break;
            case 2:  appendToken("("); break;
            case 3:  appendToken(")"); break;

            case 4:  beginFractionEntry(); break; // A/B stacked fraction entry
            case 5:  beginFractionEntry(); break; // FRAC stacked division
            case 6:  doToggleSign(); break;
            case 7:  _preferFraction = false; _resFrac = false; appendToken("\xC3\xB7"); break;

            case 8:  appendToken("7"); break;
            case 9:  appendToken("8"); break;
            case 10: appendToken("9"); break;
            case 11: appendToken("*"); break;

            case 12: appendToken("4"); break;
            case 13: appendToken("5"); break;
            case 14: appendToken("6"); break;
            case 15: appendToken("-"); break;

            case 16: appendToken("1"); break;
            case 17: appendToken("2"); break;
            case 18: appendToken("3"); break;
            case 19: appendToken("+"); break;

            case 20: appendToken("0"); break;
            case 21: appendToken("."); break;
            case 22: appendToken("ANS"); break;
            case 23: evaluateCurrent(); break;
        }
    } else {
        // SCI Mode (preserves exact same expression!)
        switch (idx) {
            case 0:  _degMode = !_degMode; break;
            case 1:  appendToken("("); break;
            case 2:  appendToken(")"); break;
            case 3:  doBackspace(); break;

            case 4:  appendToken("SIN("); break;
            case 5:  appendToken("COS("); break;
            case 6:  appendToken("TAN("); break;
            case 7:  doClear(); break;

            case 8:  appendToken("^"); break;
            case 9:  appendToken("^2"); break;
            case 10: appendToken("SQRT("); break;
            case 11: appendToken("RT"); break;

            case 12: appendToken("LOG("); break;
            case 13: appendToken("LN("); break;
            case 14: appendToken("1/("); break;
            case 15: appendToken("!"); break;

            case 16: appendToken("PI"); break;
            case 17: appendToken("E"); break;
            case 18: appendToken("%"); break;
            case 19: appendToken("CBRT("); break;

            case 20: appendToken("ANS"); break;
            case 21: beginFractionEntry(); break;
            case 22: doToggleSign(); break;
            case 23: evaluateCurrent(); break;
        }
    }
}

void CalcApp::handleNumTouch(int x, int y, HardwareManager &hw) {
    (void)hw;
    // Top A / B input boxes (y = 66..120)
    if (rectHit(x, y, 16, 66, 184, 54)) {
        _editB = false;
        return;
    }
    if (rectHit(x, y, 210, 66, 184, 54)) {
        _editB = true;
        return;
    }

    // 4 sub-tabs inside result card (y = 192..218)
    for (int i = 0; i < 4; ++i) {
        int sx = 22 + i * 92;
        if (rectHit(x, y, sx, 190, 88, 32)) {
            _numTab = static_cast<NumSubTab>(i);
            _divPage = 0;
            return;
        }
    }

    // Tap divisor text area to advance page
    if (rectHit(x, y, 16, 224, 378, 60)) {
        if (_divTotalPages > 1) {
            _divPage = (_divPage + 1) % _divTotalPages;
        }
        return;
    }

    // Bottom 4x4 numeric keypad (y = 288..488, rowPitch=51, rowH=46, colPitch=96, colW=89)
    int col = -1, row = -1;
    for (int c = 0; c < 4; ++c) {
        if (x >= 16 + c * 96 && x < 16 + c * 96 + 89) { col = c; break; }
    }
    for (int r = 0; r < 4; ++r) {
        if (y >= 288 + r * 51 && y < 288 + r * 51 + 46) { row = r; break; }
    }
    // Check double-wide '0' key on row 3 cols 0..1
    if (row == 3 && x >= 16 && x < 16 + 185) {
        col = 0;
    }
    if (col < 0 || row < 0) return;

    char *target = _editB ? _numBStr : _numAStr;
    auto pushDigit = [&](char d) {
        if (strcmp(target, "0") == 0) {
            target[0] = d;
            target[1] = '\0';
        } else if (strlen(target) < 9) {
            size_t l = strlen(target);
            target[l] = d;
            target[l + 1] = '\0';
        }
        recomputeNum();
    };

    const int idx = row * 4 + col;
    switch (idx) {
        case 0:  pushDigit('7'); break;
        case 1:  pushDigit('8'); break;
        case 2:  pushDigit('9'); break;
        case 3: { // DEL
            size_t l = strlen(target);
            if (l <= 1) strcpy(target, "0");
            else target[l - 1] = '\0';
            recomputeNum();
            break;
        }
        case 4:  pushDigit('4'); break;
        case 5:  pushDigit('5'); break;
        case 6:  pushDigit('6'); break;
        case 7:  strcpy(target, "0"); recomputeNum(); break; // CLR active box
        case 8:  pushDigit('1'); break;
        case 9:  pushDigit('2'); break;
        case 10: pushDigit('3'); break;
        case 11: _editB = !_editB; break; // A<>B focus switch
        case 12: pushDigit('0'); break;   // double-wide 0
        case 14: { // SWAP values A <-> B
            char tmp[12];
            strcpy(tmp, _numAStr);
            strcpy(_numAStr, _numBStr);
            strcpy(_numBStr, tmp);
            recomputeNum();
            break;
        }
        case 15: { // PG> next divisor page
            if (_divTotalPages > 1) {
                _divPage = (_divPage + 1) % _divTotalPages;
            }
            break;
        }
    }
}

void CalcApp::render(Canvas &c, const ColorTheme &theme) {
    const uint16_t cPrimary = Canvas::rgb(theme.primary);
    const uint16_t cBorder  = Canvas::rgbScaled(theme.primary, 130);
    const uint16_t cSurface = Canvas::rgbScaled(theme.primary, 22);
    const uint16_t cMid     = Canvas::rgbScaled(theme.primary, 165);

    // Compact top ESC button + 3 Mode Tabs (STD | SCI | NUM)
    c.fillChamferRect(16, 20, 76, 38, 8, cSurface);
    c.drawChamferRect(16, 20, 76, 38, 8, 2, cBorder);
    c.drawChevron(32, 39, 6, 8, -2, 2, cPrimary);
    c.drawText(44, 32, "ESC", 2, cPrimary, 1);

    static const char *kTabs[3] = {"STD", "SCI", "NUM"};
    for (int i = 0; i < 3; ++i) {
        int tx = 104 + i * 98;
        bool sel = (static_cast<int>(_mode) == i);
        c.fillChamferRect(tx, 20, 92, 38, 8, sel ? cPrimary : cSurface);
        c.drawChamferRect(tx, 20, 92, 38, 8, 2, sel ? cPrimary : cBorder);
        c.drawTextCentered(tx + 46, 32, kTabs[i], 2, sel ? 0x0000 : cMid, 1);
    }

    if (_mode == Mode::NUM) {
        renderNum(c, theme);
    } else {
        renderStdSci(c, theme);
    }
}

void CalcApp::renderStdSci(Canvas &c, const ColorTheme &theme) {
    const uint16_t cPrimary = Canvas::rgb(theme.primary);
    const uint16_t cMid     = Canvas::rgbScaled(theme.primary, 175);
    const uint16_t cDim     = Canvas::rgbScaled(theme.primary, 105);
    const uint16_t cBorder  = Canvas::rgbScaled(theme.primary, 115);
    const uint16_t cSurface = Canvas::rgbScaled(theme.primary, 20);
    const uint16_t cOpSurf  = Canvas::rgbScaled(theme.primary, 36);

    // Display panel, tall enough for stacked fractions.
    c.fillChamferRect(16, 66, 378, 102, 12, cSurface);
    c.drawChamferRect(16, 66, 378, 102, 12, 2, cBorder);

    c.drawText(28, 70, _degMode ? "DEG" : "RAD", 1, cDim, 1);
    if (_preferFraction) {
        c.drawText(58, 70, "FRAC", 1, cPrimary, 1);
    }

    // Stacked input only for A/B or FRAC entry. Normal ÷ stays one inline line.
    if (_preferFraction) {
        DispTok toks[24];
        int nt = tokenizeExpr(_expr, toks, 24);
        int exprScale = 2;
        if (exprTokensWidth(c, toks, nt, exprScale) > 300) exprScale = 1;
        int drop = 0;
        while (drop < nt - 1 && exprTokensWidth(c, toks + drop, nt - drop, exprScale) > 340) drop++;
        drawExprTokens(c, 382, 96, toks + drop, nt - drop, exprScale, cMid);
    } else {
        int exprScale = 2;
        if (c.measureText(_expr, exprScale, 1) > 340) exprScale = 1;
        const char *view = _expr;
        while (view[0] && c.measureText(view, exprScale, 1) > 340) {
            view += (static_cast<unsigned char>(view[0]) >= 0xC0) ? 2 : 1;
        }
        c.drawTextRight(382, 96 - glyphH(exprScale) / 2, view, exprScale, cMid, 1);
    }

    // Result: stacked fraction AND decimal only in fraction entry.
    if (!_lastVal.ok || !_resFrac) {
        const char *plain = (!_lastVal.ok) ? "ERR" : _resultStr;
        size_t rlen = strlen(plain);
        int rScale = (rlen > 16) ? 2 : 3;
        c.drawTextRight(382, 138, plain, rScale, cPrimary, 1);
    } else {
        char numBuf[20];
        char denBuf[20];
        snprintf(numBuf, sizeof(numBuf), "%lld", static_cast<long long>(_resNum));
        snprintf(denBuf, sizeof(denBuf), "%lld", static_cast<long long>(_resDen));
        int scale = (strlen(numBuf) > 4 || strlen(denBuf) > 4) ? 2 : 3;
        char decBuf[28];
        snprintf(decBuf, sizeof(decBuf), "= %s", _resultDec);
        int decW = c.measureText(decBuf, 2, 1);
        int fracW = stackedFracWidth(c, numBuf, denBuf, scale);
        int total = fracW + 8 + decW;
        int x = 382 - total;
        if (x < 70) x = 70;
        drawStackedFrac(c, x, 140, numBuf, denBuf, scale, cPrimary);
        c.drawText(x + fracW + 8, 134, decBuf, 2, cPrimary, 1);
    }

    static const char *kStdKeys[24] = {
        "C",   "DEL", "(",   ")",
        "A/B", "FRAC", "+/-", "\xC3\xB7",
        "7",   "8",   "9",   "X",
        "4",   "5",   "6",   "-",
        "1",   "2",   "3",   "+",
        "0",   ".",   "ANS", "="
    };
    const char *sciKeys[24] = {
        _degMode ? "DEG" : "RAD", "(",   ")",   "DEL",
        "SIN", "COS", "TAN", "C",
        "X^Y", "X^2", "SQRT","YRT",
        "LOG", "LN",  "1/X", "N!",
        "PI",  "E",   "%",   "CBRT",
        "ANS", "FRAC", "+/-", "="
    };

    const char **keys = (_mode == Mode::STD) ? kStdKeys : sciKeys;

    for (int r = 0; r < 6; ++r) {
        for (int col = 0; col < 4; ++col) {
            int idx = r * 4 + col;
            int kx = 16 + col * 96;
            int ky = 172 + r * 54;
            bool isEq = (idx == 23);
            bool isAccentKey = (_mode == Mode::STD && (col == 3 || r <= 1)) ||
                               (_mode == Mode::SCI && (idx == 0 || idx == 3 || idx == 7));
            uint16_t bg = isEq ? cPrimary : (isAccentKey ? cOpSurf : cSurface);
            uint16_t brd = isEq ? cPrimary : cBorder;
            uint16_t fg = isEq ? 0x0000 : cPrimary;

            c.fillChamferRect(kx, ky, 89, 48, 9, bg);
            c.drawChamferRect(kx, ky, 89, 48, 9, isEq ? 2 : 1, brd);

            const char *lbl = keys[idx];
            bool divKey = (static_cast<unsigned char>(lbl[0]) == 0xC3 &&
                           static_cast<unsigned char>(lbl[1]) == 0xB7 && lbl[2] == '\0');
            int sc = (strlen(lbl) >= 4) ? 2 : (((strlen(lbl) == 1 || divKey) && _mode == Mode::STD && r >= 1) ? 3 : 2);
            int ty = ky + (48 - 7 * sc) / 2;
            c.drawTextCentered(kx + 44, ty, lbl, sc, fg, 1);
        }
    }
}

void CalcApp::renderNum(Canvas &c, const ColorTheme &theme) {
    const uint16_t cPrimary = Canvas::rgb(theme.primary);
    const uint16_t cMid     = Canvas::rgbScaled(theme.primary, 175);
    const uint16_t cDim     = Canvas::rgbScaled(theme.primary, 110);
    const uint16_t cBorder  = Canvas::rgbScaled(theme.primary, 115);
    const uint16_t cSurface = Canvas::rgbScaled(theme.primary, 20);
    const uint16_t cActive  = Canvas::rgbScaled(theme.primary, 38);

    // Input Box A (x=16, y=66, w=184, h=54)
    c.fillChamferRect(16, 66, 184, 54, 10, !_editB ? cActive : cSurface);
    c.drawChamferRect(16, 66, 184, 54, 10, !_editB ? 3 : 1, !_editB ? cPrimary : cBorder);
    c.drawText(28, 74, "A", 2, !_editB ? cPrimary : cDim, 1);
    int scA = (strlen(_numAStr) > 7) ? 2 : 3;
    c.drawTextRight(188, scA == 3 ? 84 : 90, _numAStr, scA, cPrimary, 1);

    // Input Box B (x=210, y=66, w=184, h=54)
    c.fillChamferRect(210, 66, 184, 54, 10, _editB ? cActive : cSurface);
    c.drawChamferRect(210, 66, 184, 54, 10, _editB ? 3 : 1, _editB ? cPrimary : cBorder);
    c.drawText(222, 74, "B", 2, _editB ? cPrimary : cDim, 1);
    int scB = (strlen(_numBStr) > 7) ? 2 : 3;
    c.drawTextRight(382, scB == 3 ? 84 : 90, _numBStr, scB, cPrimary, 1);

    // Results summary card (x=16, y=126, w=378, h=158)
    c.fillChamferRect(16, 126, 378, 158, 12, cSurface);
    c.drawChamferRect(16, 126, 378, 158, 12, 2, cBorder);

    char lcmLine[40], fracLine[40], multLine[44], gcdLine[20];
    if (_valA == 0 || _valB == 0) {
        snprintf(lcmLine, sizeof(lcmLine), "LCM: --");
        snprintf(fracLine, sizeof(fracLine), "A/B: --");
        snprintf(multLine, sizeof(multLine), "ENTER A > 0 AND B > 0");
        snprintf(gcdLine, sizeof(gcdLine), "GCD: %llu", static_cast<unsigned long long>(_gcdAB));
    } else {
        uint64_t rn = _valA / _gcdAB;
        uint64_t rd = _valB / _gcdAB;
        char decBuf[20];
        formatDoubleClean(static_cast<double>(_valA) / static_cast<double>(_valB),
                          decBuf, sizeof(decBuf));
        if (rd == 1) {
            snprintf(fracLine, sizeof(fracLine), "%llu = %s",
                     static_cast<unsigned long long>(rn), decBuf);
        } else {
            fracLine[0] = '\0';
        }
        if (_lcmOverflow) {
            snprintf(lcmLine, sizeof(lcmLine), "LCM: OVERFLOW");
        } else {
            snprintf(lcmLine, sizeof(lcmLine), "LCM:%llu", static_cast<unsigned long long>(_lcmAB));
        }
        snprintf(multLine, sizeof(multLine), "A*%llu  B*%llu",
                 static_cast<unsigned long long>(rd),
                 static_cast<unsigned long long>(rn));
        snprintf(gcdLine, sizeof(gcdLine), "GCD:%llu", static_cast<unsigned long long>(_gcdAB));
    }

    c.drawText(26, 132, lcmLine, 2, cPrimary, 1);
    if (_valA != 0 && _valB != 0 && (_valB / _gcdAB) != 1) {
        char numBuf[16];
        char denBuf[16];
        char decBuf[20];
        uint64_t rn = _valA / _gcdAB;
        uint64_t rd = _valB / _gcdAB;
        snprintf(numBuf, sizeof(numBuf), "%llu", static_cast<unsigned long long>(rn));
        snprintf(denBuf, sizeof(denBuf), "%llu", static_cast<unsigned long long>(rd));
        formatDoubleClean(static_cast<double>(_valA) / static_cast<double>(_valB),
                          decBuf, sizeof(decBuf));
        char eqBuf[24];
        snprintf(eqBuf, sizeof(eqBuf), "= %s", decBuf);
        int scale = (strlen(numBuf) > 3 || strlen(denBuf) > 3) ? 1 : 2;
        int fracW = stackedFracWidth(c, numBuf, denBuf, scale);
        int eqW = c.measureText(eqBuf, 1, 1);
        int x = 384 - (fracW + 6 + eqW);
        drawStackedFrac(c, x, 148, numBuf, denBuf, scale, cMid);
        c.drawText(x + fracW + 6, 142, eqBuf, 1, cMid, 1);
    } else {
        c.drawTextRight(384, 132, fracLine[0] ? fracLine : "A/B: --", 2, cMid, 1);
    }
    c.drawText(26, 168, multLine, 2, cMid, 1);
    c.drawTextRight(384, 168, gcdLine, 2, cPrimary, 1);
    c.drawHLine(24, 186, 362, Canvas::rgbScaled(theme.primary, 55));

    // 4 sub-tabs: COMMON | DIV A | DIV B | PRIME
    static const char *kSub[4] = {"COMMON", "DIV A", "DIV B", "PRIME"};
    for (int i = 0; i < 4; ++i) {
        int sx = 22 + i * 92;
        bool sel = (static_cast<int>(_numTab) == i);
        c.fillChamferRect(sx, 192, 88, 26, 6, sel ? cPrimary : Canvas::rgbScaled(theme.primary, 14));
        c.drawTextCentered(sx + 44, 201, kSub[i], 1, sel ? 0x0000 : cMid, 1);
    }

    // Sub-tab body (y = 218..274)
    if (_numTab == NumSubTab::PRIME) {
        _divTotalPages = 1;
        char p1[56], p2[56], p3[56];
        snprintf(p1, sizeof(p1), "A:   %s", _primeA);
        snprintf(p2, sizeof(p2), "B:   %s", _primeB);
        snprintf(p3, sizeof(p3), "LCM: %s", _primeLcm);
        c.drawText(26, 226, p1, 2, cPrimary, 1);
        c.drawText(26, 246, p2, 2, cMid, 1);
        c.drawText(26, 266, p3, 2, cDim, 1);
    } else {
        const uint32_t *arr = _commonDivs;
        int count = _commonDivCount;
        const char *hdr = "SHARED";
        if (_numTab == NumSubTab::DIV_A) { arr = _divsA; count = _divsACount; hdr = "DIV A"; }
        else if (_numTab == NumSubTab::DIV_B) { arr = _divsB; count = _divsBCount; hdr = "DIV B"; }

        // Paginate cleanly: 12 divisors per page (2 crisp rows of ~6 items or wrapped lines)
        const int perPage = 12;
        _divTotalPages = (count + perPage - 1) / perPage;
        if (_divTotalPages < 1) _divTotalPages = 1;
        if (_divPage >= _divTotalPages) _divPage = 0;

        char hdrBuf[32];
        snprintf(hdrBuf, sizeof(hdrBuf), "%s (%d):", hdr, count);
        c.drawText(26, 224, hdrBuf, 1, cDim, 1);
        if (_divTotalPages > 1) {
            char pgBuf[16];
            snprintf(pgBuf, sizeof(pgBuf), "PG %d/%d", _divPage + 1, _divTotalPages);
            c.drawTextRight(384, 224, pgBuf, 1, cMid, 1);
        }

        if (count == 0) {
            c.drawText(26, 244, "NONE", 2, cDim, 1);
        } else {
            int start = _divPage * perPage;
            int end = start + perPage;
            if (end > count) end = count;

            // Wrap into 2 clean lines of max ~29 chars at scale 2
            char line1[36] = {0};
            char line2[36] = {0};
            char *curLine = line1;
            for (int i = start; i < end; ++i) {
                char item[16];
                snprintf(item, sizeof(item), "%s%lu",
                         (curLine[0] == '\0') ? "" : ", ",
                         static_cast<unsigned long>(arr[i]));
                if (strlen(curLine) + strlen(item) > 29) {
                    if (curLine == line1) {
                        curLine = line2;
                        snprintf(item, sizeof(item), "%lu", static_cast<unsigned long>(arr[i]));
                    } else {
                        break;
                    }
                }
                strcat(curLine, item);
            }
            c.drawText(26, 240, line1, 2, cPrimary, 1);
            if (line2[0]) {
                c.drawText(26, 262, line2, 2, cPrimary, 1);
            }
        }
    }

    // Bottom 4x4 numeric keypad (y=288..488)
    static const char *kNumKeys[16] = {
        "7", "8", "9", "DEL",
        "4", "5", "6", "CLR",
        "1", "2", "3", "A-B",
        "0", "",  "SWP", "PG>"
    };
    for (int r = 0; r < 4; ++r) {
        for (int col = 0; col < 4; ++col) {
            int idx = r * 4 + col;
            if (idx == 13) continue; // covered by double-wide '0'
            int kx = 16 + col * 96;
            int ky = 288 + r * 51;
            int kw = (idx == 12) ? 185 : 89;
            bool isAction = (col == 3 || idx == 14);
            bool isFocus = (idx == 11);
            uint16_t bg = isFocus ? cPrimary : (isAction ? cActive : cSurface);
            uint16_t fg = isFocus ? 0x0000 : cPrimary;
            c.fillChamferRect(kx, ky, kw, 46, 9, bg);
            c.drawChamferRect(kx, ky, kw, 46, 9, 1, isFocus ? cPrimary : cBorder);

            int sc = (strlen(kNumKeys[idx]) == 1) ? 3 : 2;
            int ty = ky + (46 - 7 * sc) / 2;
            c.drawTextCentered(kx + kw / 2, ty, kNumKeys[idx], sc, fg, 1);
        }
    }
}
