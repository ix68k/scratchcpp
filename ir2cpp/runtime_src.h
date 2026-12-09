// runtime_src.h -- the C++ runtime that ir2cpp embeds in every generated program.
//
// It is kept as a raw string so `ir2cpp project out.cpp` produces ONE
// self-contained source file.  The generated program needs C++20 (coroutines).
//
// Everything here is deliberately Scratch-shaped, not "reasonable": comparisons
// are case-insensitive when either side is not numeric, whitespace-only text is
// not zero in comparisons, modulo takes the divisor's sign, a list index can be
// "last"/"random"/"all", etc.  See scratch-vm's Cast/list code for the rules.
#pragma once

inline const char* kRuntimeSource = R"__SC__(
// ===========================================================================
// scratchcpp runtime (headless by default; optional SDL2/OpenGL renderer)
// ===========================================================================
#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <coroutine>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <exception>
#include <iostream>
#include <limits>
#include <memory>
#include <random>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>
#if defined(__linux__) || defined(__APPLE__)
#include <pthread.h>
#endif

#ifdef SCRATCHCPP_GRAPHICS
#include <SDL.h>
#define GL_GLEXT_PROTOTYPES 1
#include <GL/gl.h>
#include <GL/glext.h>
#include <zlib.h>
#endif

namespace sc {

inline constexpr double PI = 3.141592653589793238462643383279502884;

// ===========================================================================
// Value: a Scratch value (number, text or boolean), with Scratch's conversions.
// ===========================================================================

inline bool isSpaceByte(unsigned char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f';
}

inline std::string trimJS(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && isSpaceByte((unsigned char)s[a])) a++;
    while (b > a && isSpaceByte((unsigned char)s[b - 1])) b--;
    return s.substr(a, b - a);
}

// JS Number(string), close enough for Scratch: empty/space -> 0, hex/binary/octal,
// case-sensitive Infinity, everything else through strtod with a full-string check.
inline double parseNumber(const std::string& raw) {
    // Common case in parsing/formatting loops: a short decimal integer.  Skip
    // trimJS + strtod, which dominate when this is called once per token.
    if (!raw.empty() && raw.size() <= 16) {
        bool neg = false;
        size_t i = 0;
        if (raw[0] == '-') { neg = true; i = 1; }
        if (i < raw.size()) {
            double v = 0;
            bool ok = true;
            for (; i < raw.size(); i++) {
                char c = raw[i];
                if (c < '0' || c > '9') { ok = false; break; }
                v = v * 10.0 + (double)(c - '0');
            }
            if (ok) return neg ? -v : v;
        }
    }
    std::string t = trimJS(raw);
    if (t.empty()) return 0.0;
    if (t == "Infinity" || t == "+Infinity") return std::numeric_limits<double>::infinity();
    if (t == "-Infinity") return -std::numeric_limits<double>::infinity();

    auto parseBase = [&](int base, size_t off) -> double {
        if (t.size() <= off) return std::nan("");
        unsigned long long v = 0;
        for (size_t i = off; i < t.size(); i++) {
            char c = t[i];
            int d;
            if (c >= '0' && c <= '9') d = c - '0';
            else if (c >= 'a' && c <= 'f') d = c - 'a' + 10;
            else if (c >= 'A' && c <= 'F') d = c - 'A' + 10;
            else return std::nan("");
            if (d >= base) return std::nan("");
            v = v * (unsigned)base + (unsigned)d;
        }
        return (double)v;
    };
    if (t.size() > 2 && t[0] == '0') {
        if (t[1] == 'x' || t[1] == 'X') return parseBase(16, 2);
        if (t[1] == 'b' || t[1] == 'B') return parseBase(2, 2);
        if (t[1] == 'o' || t[1] == 'O') return parseBase(8, 2);
    }

    // strtod accepts "inf"/"infinity"/"nan"; JS only accepts Infinity/NaN spellings
    // for the infinity case.  (NaN is NaN either way.)
    bool hasAlpha = false;
    for (char c : t)
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')) hasAlpha = true;
    if (hasAlpha && t != "NaN") {
        std::string l;
        l.reserve(t.size());
        for (char c : t) l += (c >= 'A' && c <= 'Z') ? char(c + 32) : c;
        if (l.find("inf") != std::string::npos) return std::nan("");
    }

    char* end = nullptr;
    double d = std::strtod(t.c_str(), &end);
    if (end != t.c_str() + t.size()) return std::nan("");
    return d;
}

// JS Number.prototype.toString for doubles (shortest round-trip, JS's fixed /
// exponential cut-offs at 1e21 and 1e-7, exponent without leading zero).
inline std::string numberToString(double d) {
    if (std::isnan(d)) return "NaN";
    if (std::isinf(d)) return d < 0 ? "-Infinity" : "Infinity";
    if (d == 0.0) return "0";
    if (d == std::floor(d) && std::fabs(d) <= 9007199254740991.0) {
        // Fast path for the integers used in list indexes, coordinates, and
        // string building.  The general path below must still handle JS's
        // 1e21 / 1e-7 formatting cut-offs.
        char ibuf[32];
        long long iv = (long long)d;
        auto ires = std::to_chars(ibuf, ibuf + sizeof(ibuf), iv);
        return std::string(ibuf, ires.ptr);
    }

    bool neg = d < 0;
    double a = neg ? -d : d;

    char buf[64];
    auto res = std::to_chars(buf, buf + sizeof(buf), a, std::chars_format::general);
    std::string t(buf, res.ptr);

    size_t epos = t.find_first_of("eE");
    std::string mant = epos == std::string::npos ? t : t.substr(0, epos);
    int exp = 0;
    if (epos != std::string::npos) exp = std::atoi(t.c_str() + epos + 1);

    size_t dot = mant.find('.');
    std::string digits;
    int frac = 0;
    if (dot == std::string::npos) {
        digits = mant;
    } else {
        frac = (int)(mant.size() - dot - 1);
        digits = mant.substr(0, dot) + mant.substr(dot + 1);
    }

    size_t nz = digits.find_first_not_of('0');
    if (nz == std::string::npos) return "0";
    digits.erase(0, nz);

    int e = exp - frac;              // value = digits * 10^e
    while (digits.size() > 1 && digits.back() == '0') {
        digits.pop_back();
        e++;
    }

    int n = (int)digits.size();
    int exp10 = e + n - 1;           // scientific exponent

    std::string out;
    if (exp10 >= 21 || exp10 <= -7) {
        out = digits.substr(0, 1);
        if (n > 1) out += "." + digits.substr(1);
        out += 'e';
        out += exp10 >= 0 ? '+' : '-';
        out += std::to_string(std::abs(exp10));
    } else if (e >= 0) {
        out = digits + std::string((size_t)e, '0');
    } else {
        int pos = n + e;
        if (pos > 0) out = digits.substr(0, (size_t)pos) + "." + digits.substr((size_t)pos);
        else out = "0." + std::string((size_t)(-pos), '0') + digits;
    }
    return neg ? "-" + out : out;
}

inline std::string lowerAscii(std::string s) {
    for (char& c : s)
        if (c >= 'A' && c <= 'Z') c = char(c + 32);
    return s;
}

struct TextData {
    std::string value;
    mutable double cachedNumber = 0;
    mutable bool numberCached = false;
    mutable bool asciiCached = false;
    mutable bool ascii = true;      // no UTF-8 multi-byte sequences
    int refs = 0;
    explicit TextData(std::string v) : value(std::move(v)) {}
};

// Short-lived text values are created and destroyed in tight loops (every
// `join` allocates one).  Recycling the TextData nodes removes malloc/free from
// those loops; the retained string capacity also avoids reallocation.
inline std::vector<TextData*>& textDataPool() {
    static std::vector<TextData*> pool;
    return pool;
}

inline TextData* allocTextData(std::string v) {
    auto& pool = textDataPool();
    if (!pool.empty()) {
        TextData* t = pool.back();
        pool.pop_back();
        t->value = std::move(v);
        t->cachedNumber = 0;
        t->numberCached = false;
        t->asciiCached = false;
        t->ascii = true;
        t->refs = 0;
        return t;
    }
    return new TextData(std::move(v));
}

inline void recycleTextData(TextData* t) {
    auto& pool = textDataPool();
    if (pool.size() < 65536) {
        t->refs = 0;
        pool.push_back(t);
    } else {
        delete t;
    }
}

// Script execution is single-threaded, so a non-atomic intrusive refcount is
// enough.  std::shared_ptr's atomic refcounts dominated list-heavy projects
// (the terrain generator stores a word in 8192 list slots per region, and the
// string workloads copy text values in every inner loop).
struct TextPtr {
    TextData* p = nullptr;
    TextPtr() = default;
    TextPtr(std::nullptr_t) {}
    explicit TextPtr(TextData* q) : p(q) { if (p) ++p->refs; }
    TextPtr(const TextPtr& o) : p(o.p) { if (p) ++p->refs; }
    TextPtr(TextPtr&& o) noexcept : p(o.p) { o.p = nullptr; }
    TextPtr& operator=(const TextPtr& o) {
        if (o.p) ++o.p->refs;
        if (p && --p->refs == 0) recycleTextData(p);
        p = o.p;
        return *this;
    }
    TextPtr& operator=(TextPtr&& o) noexcept {
        if (this != &o) {
            if (p && --p->refs == 0) recycleTextData(p);
            p = o.p;
            o.p = nullptr;
        }
        return *this;
    }
    ~TextPtr() { if (p && --p->refs == 0) recycleTextData(p); }
    TextData* operator->() const { return p; }
    TextData& operator*() const { return *p; }
    explicit operator bool() const { return p != nullptr; }
    TextData* get() const { return p; }
};

inline TextData* cachedSingleCharText(unsigned char c) {
    static const std::array<TextData*, 128> cache = [] {
        std::array<TextData*, 128> a;
        for (int i = 0; i < 128; i++) {
            a[(size_t)i] = new TextData(std::string(1, (char)i));
            a[(size_t)i]->refs = 1;   // cache keeps one reference forever
        }
        return a;
    }();
    return cache[(size_t)c];
}

inline TextData* cachedEmptyText() {
    static TextData* empty = [] {
        TextData* t = new TextData(std::string());
        t->refs = 1;
        return t;
    }();
    return empty;
}

inline bool textIsAscii(const TextData& t) {
    if (!t.asciiCached) {
        t.ascii = true;
        for (unsigned char c : t.value)
            if (c >= 0x80) { t.ascii = false; break; }
        t.asciiCached = true;
    }
    return t.ascii;
}

struct Value {
    enum Kind : unsigned char { KNum = 0, KText = 1, KBool = 2 };
    Kind k = KNum;
    double n = 0;
    TextPtr s;

    Value() = default;
    static Value num(double d) { Value v; v.k = KNum; v.n = d; return v; }
    static Value text(std::string t) {
        Value v; v.k = KText;
        if (t.empty()) { v.s = TextPtr(cachedEmptyText()); return v; }
        if (t.size() == 1) {
            unsigned char c = (unsigned char)t[0];
            if (c < 128) { v.s = TextPtr(cachedSingleCharText(c)); return v; }
        }
        v.s = TextPtr(allocTextData(std::move(t)));
        return v;
    }
    static Value boolean(bool b) { Value v; v.k = KBool; v.n = b ? 1 : 0; return v; }
    static Value charText(unsigned char c) {
        Value v; v.k = KText; v.s = TextPtr(cachedSingleCharText(c)); return v;
    }

    bool isText() const { return k == KText; }
    const std::string* textPtr() const { return (k == KText && s) ? &s->value : nullptr; }

    // Raw JS Number(value), NaN preserved (used by Cast.compare and isInt).
    double jsNumber() const {
        if (k == KNum) return n;
        if (k == KBool) return n;
        if (!s) return 0.0;
        if (!s->numberCached) {
            s->cachedNumber = parseNumber(s->value);
            s->numberCached = true;
        }
        return s->cachedNumber;
    }

    // Scratch's Cast.toNumber: like JS Number, except NaN becomes 0.
    double asNumber() const {
        double d = jsNumber();
        return std::isnan(d) ? 0.0 : d;
    }

    std::string asString() const {
        if (k == KText) return s ? s->value : std::string();
        if (k == KBool) return n != 0 ? "true" : "false";
        return numberToString(n);
    }

    bool asBool() const {
        if (k == KBool) return n != 0;
        if (k == KNum) return n != 0 && !std::isnan(n);   // Boolean(NaN) is false
        const std::string& text = s ? s->value : emptyText();
        return !(text.empty() || text == "0" || lowerAscii(text) == "false");
    }

    bool whitespaceText() const { return k == KText && trimJS(s ? s->value : emptyText()).empty(); }
private:
    static const std::string& emptyText() {
        static const std::string empty;
        return empty;
    }
};

// A Scratch list.  Lists made entirely of numbers are stored as raw doubles:
// Linux on Scratch's 67-million-item RAM image would otherwise need over 2 GB
// (a Value per item) and thrash the cache during CoreMark.  The first text or
// boolean item converts the list to the general Value representation.
struct List {
    std::vector<Value> vals;
    std::vector<double> nums;
    bool numeric = true;
    // Lazily built case-insensitive lookup for `item # of list` on text lists.
    // Search-heavy projects (the Scratch Benchmark's list workload) otherwise
    // rescan thousands of items for every lookup.
    mutable std::unordered_map<std::string, int> textLookup;
    mutable bool textLookupValid = false;
    mutable bool textLookupUsable = false;

    void invalidateLookup() { textLookupValid = false; }

    void ensureTextLookup() const {
        if (textLookupValid) return;
        textLookupValid = true;
        textLookup.clear();
        textLookupUsable = !numeric;
        if (!textLookupUsable) return;
        for (size_t i = 0; i < vals.size(); i++) {
            const Value& v = vals[i];
            if (v.k != Value::KText || !v.s) { textLookupUsable = false; return; }
            const std::string& text = v.s->value;
            // Numeric text compares numerically, which a string map would
            // change; non-ASCII needs UTF-16 comparison.  Fall back to a scan.
            if (!textIsAscii(*v.s) || !std::isnan(parseNumber(text))) {
                textLookupUsable = false;
                return;
            }
            textLookup.emplace(lowerAscii(text), (int)i);
        }
    }

    size_t size() const { return numeric ? nums.size() : vals.size(); }
    void reserve(size_t n) { if (numeric) nums.reserve(n); else vals.reserve(n); }
    bool empty() const { return size() == 0; }

    void materialise() {
        if (!numeric) return;
        vals.reserve(nums.size());
        for (double d : nums) vals.push_back(Value::num(d));
        std::vector<double>().swap(nums);
        numeric = false;
        invalidateLookup();
    }

    Value item(size_t i) const { return numeric ? Value::num(nums[i]) : vals[i]; }

    void append(const Value& v) {
        if (numeric && v.k == Value::KNum) nums.push_back(v.n);
        else { materialise(); vals.push_back(v); }
        invalidateLookup();
    }
    void appendRun(const Value& v, size_t run) {
        if (numeric && v.k == Value::KNum) nums.insert(nums.end(), run, v.n);
        else { materialise(); vals.insert(vals.end(), run, v); }
        invalidateLookup();
    }
    void set(size_t i, const Value& v) {
        if (numeric && v.k == Value::KNum) nums[i] = v.n;
        else { materialise(); vals[i] = v; }
        invalidateLookup();
    }
    void insertAt(size_t i, const Value& v) {
        if (numeric && v.k == Value::KNum) nums.insert(nums.begin() + (long)i, v.n);
        else { materialise(); vals.insert(vals.begin() + (long)i, v); }
        invalidateLookup();
    }
    void eraseAt(size_t i) {
        if (numeric) nums.erase(nums.begin() + (long)i);
        else vals.erase(vals.begin() + (long)i);
        invalidateLookup();
    }
    void clear() { vals.clear(); nums.clear(); numeric = true; invalidateLookup(); }
};

// Scratch's Cast.compare: numeric when both sides can be numbers, otherwise a
// case-insensitive string comparison.  A whitespace-only string compares as text
// (so "" = 0 is false), which is why this is not just asNumber() on both sides.
inline int compareValues(const Value& a, const Value& b) {
    if (a.k != Value::KText && b.k != Value::KText &&
        !std::isnan(a.n) && !std::isnan(b.n)) {
        if (a.n < b.n) return -1;
        if (a.n > b.n) return 1;
        return 0;
    }
    double n1 = a.jsNumber();
    double n2 = b.jsNumber();
    if (n1 == 0.0 && a.whitespaceText()) n1 = std::nan("");
    else if (n2 == 0.0 && b.whitespaceText()) n2 = std::nan("");
    if (std::isnan(n1) || std::isnan(n2)) {
        const std::string* p1 = a.textPtr();
        const std::string* p2 = b.textPtr();
        if (p1 && p2 && textIsAscii(*a.s) && textIsAscii(*b.s)) {
            auto fold = [](char c) { return (c >= 'A' && c <= 'Z') ? char(c + 32) : c; };
            size_t n = std::min(p1->size(), p2->size());
            for (size_t i = 0; i < n; i++) {
                unsigned char c1 = (unsigned char)fold((*p1)[i]);
                unsigned char c2 = (unsigned char)fold((*p2)[i]);
                if (c1 < c2) return -1;
                if (c1 > c2) return 1;
            }
            if (p1->size() < p2->size()) return -1;
            if (p1->size() > p2->size()) return 1;
            return 0;
        }
        std::string s1 = lowerAscii(a.asString());
        std::string s2 = lowerAscii(b.asString());
        if (s1 < s2) return -1;
        if (s1 > s2) return 1;
        return 0;
    }
    if (n1 < n2) return -1;
    if (n1 > n2) return 1;
    return 0;
}

// ===========================================================================
// UTF-8 helpers (Scratch strings are UTF-16; we count UTF-16 units where visible)
// ===========================================================================

inline size_t utf16Length(const std::string& s) {
    size_t count = 0;
    for (size_t i = 0; i < s.size();) {
        unsigned char c = (unsigned char)s[i];
        unsigned cp = 0;
        size_t len = 1;
        if (c < 0x80) { cp = c; }
        else if ((c >> 5) == 0x6 && i + 1 < s.size()) { cp = ((c & 0x1F) << 6) | (s[i + 1] & 0x3F); len = 2; }
        else if ((c >> 4) == 0xE && i + 2 < s.size()) { cp = ((c & 0x0F) << 12) | ((s[i + 1] & 0x3F) << 6) | (s[i + 2] & 0x3F); len = 3; }
        else if ((c >> 3) == 0x1E && i + 3 < s.size()) { cp = ((c & 0x07) << 18) | ((s[i + 1] & 0x3F) << 12) | ((s[i + 2] & 0x3F) << 6) | (s[i + 3] & 0x3F); len = 4; }
        else { cp = c; }
        count += cp >= 0x10000 ? 2 : 1;
        i += len;
    }
    return count;
}

inline void appendUtf8(std::string& out, unsigned cp) {
    if (cp < 0x80) { out += char(cp); }
    else if (cp < 0x800) { out += char(0xC0 | (cp >> 6)); out += char(0x80 | (cp & 0x3F)); }
    else if (cp < 0x10000) { out += char(0xE0 | (cp >> 12)); out += char(0x80 | ((cp >> 6) & 0x3F)); out += char(0x80 | (cp & 0x3F)); }
    else { out += char(0xF0 | (cp >> 18)); out += char(0x80 | ((cp >> 12) & 0x3F)); out += char(0x80 | ((cp >> 6) & 0x3F)); out += char(0x80 | (cp & 0x3F)); }
}

// The character at UTF-16 index `idx` (a surrogate pair takes two units; asking
// for its second half returns "", which is the closest safe approximation).
inline std::string utf16CharAt(const std::string& s, long long idx) {
    if (idx < 0) return "";
    long long at = 0;
    for (size_t i = 0; i < s.size();) {
        unsigned char c = (unsigned char)s[i];
        unsigned cp = 0;
        size_t len = 1;
        if (c < 0x80) { cp = c; }
        else if ((c >> 5) == 0x6 && i + 1 < s.size()) { cp = ((c & 0x1F) << 6) | (s[i + 1] & 0x3F); len = 2; }
        else if ((c >> 4) == 0xE && i + 2 < s.size()) { cp = ((c & 0x0F) << 12) | ((s[i + 1] & 0x3F) << 6) | (s[i + 2] & 0x3F); len = 3; }
        else if ((c >> 3) == 0x1E && i + 3 < s.size()) { cp = ((c & 0x07) << 18) | ((s[i + 1] & 0x3F) << 12) | ((s[i + 2] & 0x3F) << 6) | (s[i + 3] & 0x3F); len = 4; }
        else { cp = c; }

        long long units = cp >= 0x10000 ? 2 : 1;
        if (idx < at + units) {
            if (units == 2 && idx != at) return "";
            std::string out;
            appendUtf8(out, cp);
            return out;
        }
        at += units;
        i += len;
    }
    return "";
}

// ===========================================================================
// Operators
// ===========================================================================

inline bool plainNumber(const Value& v) {
    return v.k == Value::KNum && !std::isnan(v.n);
}
inline Value v_add(const Value& a, const Value& b) {
    if (plainNumber(a) && plainNumber(b)) return Value::num(a.n + b.n);
    return Value::num(a.asNumber() + b.asNumber());
}
inline Value v_sub(const Value& a, const Value& b) {
    if (plainNumber(a) && plainNumber(b)) return Value::num(a.n - b.n);
    return Value::num(a.asNumber() - b.asNumber());
}
inline Value v_mul(const Value& a, const Value& b) {
    if (plainNumber(a) && plainNumber(b)) return Value::num(a.n * b.n);
    return Value::num(a.asNumber() * b.asNumber());
}
inline Value v_div(const Value& a, const Value& b) {
    if (plainNumber(a) && plainNumber(b)) return Value::num(a.n / b.n);
    return Value::num(a.asNumber() / b.asNumber());
}

inline Value v_mod(const Value& a, const Value& b) {
    double n, m;
    if (plainNumber(a) && plainNumber(b)) { n = a.n; m = b.n; }
    else { n = a.asNumber(); m = b.asNumber(); }
    double r = std::fmod(n, m);
    if (n >= 0.0 && m > 0.0) return Value::num(r);
    if (r / m < 0) r += m;
    return Value::num(r);
}

inline Value v_lt(const Value& a, const Value& b) { return Value::boolean(compareValues(a, b) < 0); }
inline Value v_gt(const Value& a, const Value& b) { return Value::boolean(compareValues(a, b) > 0); }
inline Value v_eq(const Value& a, const Value& b) { return Value::boolean(compareValues(a, b) == 0); }
inline Value v_and(const Value& a, const Value& b) { return Value::boolean(a.asBool() && b.asBool()); }
inline Value v_or(const Value& a, const Value& b) { return Value::boolean(a.asBool() || b.asBool()); }
inline Value v_not(const Value& a) { return Value::boolean(!a.asBool()); }

inline Value v_join(const Value& a, const Value& b) {
    const std::string* pa = a.textPtr();
    const std::string* pb = b.textPtr();
    if (pa && pb) {
        std::string out;
        out.reserve(pa->size() + pb->size());
        out.append(*pa);
        out.append(*pb);
        return Value::text(std::move(out));
    }
    std::string out = pa ? *pa : a.asString();
    std::string add = pb ? *pb : b.asString();
    out.reserve(out.size() + add.size());
    out += add;
    return Value::text(std::move(out));
}

inline void appendText(Value& dst, const Value& add) {
    if (dst.k == Value::KText && dst.s && dst.s->refs == 1) {
        const std::string* pa = add.textPtr();
        if (pa) dst.s->value.append(*pa);
        else dst.s->value.append(add.asString());
        dst.s->numberCached = false;
        dst.s->asciiCached = false;
        return;
    }
    dst = v_join(dst, add);
}

inline Value v_letterOf(const Value& letter, const Value& strV) {
    double index = letter.asNumber() - 1.0;          // Scratch's blocks are 1-based
    long long idx;
    if (index < 0 || std::isinf(index)) return Value::text("");
    if (index >= 9.0e18) return Value::text("");
    idx = (long long)index;                          // JS ToInteger truncates
    if (strV.k == Value::KText && strV.s) {
        // The overwhelming majority of Scratch strings are ASCII.  Indexing
        // them directly is essential: Huffman/save-code loops call letter of
        // hundreds of thousands of times on one string, and the old
        // copy+UTF-8-scan path made that quadratic.
        if (textIsAscii(*strV.s)) {
            const std::string& s = strV.s->value;
            if (idx < 0 || (unsigned long long)idx >= s.size()) return Value::text("");
            unsigned char c = (unsigned char)s[(size_t)idx];
            if (c < 128) return Value::charText(c);
            return Value::text(std::string(1, (char)c));
        }
        const std::string& s = strV.s->value;
        if (idx < 0 || (unsigned long long)idx >= utf16Length(s)) return Value::text("");
        return Value::text(utf16CharAt(s, idx));
    }
    std::string s = strV.asString();
    if (idx < 0 || (unsigned long long)idx >= utf16Length(s)) return Value::text("");
    return Value::text(utf16CharAt(s, idx));
}

inline Value v_length(const Value& a) {
    if (a.k == Value::KText && a.s)
        return Value::num((double)(textIsAscii(*a.s) ? a.s->value.size() : utf16Length(a.s->value)));
    return Value::num((double)utf16Length(a.asString()));
}
inline bool asciiContainsIgnoreCase(const std::string& hay, const std::string& needle) {
    if (needle.empty()) return true;
    if (needle.size() > hay.size()) return false;
    auto fold = [](char c) { return (c >= 'A' && c <= 'Z') ? char(c + 32) : c; };
    size_t last = hay.size() - needle.size();
    for (size_t i = 0; i <= last; i++) {
        size_t j = 0;
        while (j < needle.size() && fold(hay[i + j]) == fold(needle[j])) j++;
        if (j == needle.size()) return true;
    }
    return false;
}

inline Value v_contains(const Value& a, const Value& b) {
    if (a.k == Value::KText && b.k == Value::KText && a.s && b.s &&
        textIsAscii(*a.s) && textIsAscii(*b.s)) {
        const std::string& hay = a.s->value;
        const std::string& needle = b.s->value;
        if (hay.size() == 1 && needle.size() == 1) {
            char h = hay[0], n = needle[0];
            if (h >= 'A' && h <= 'Z') h = char(h + 32);
            if (n >= 'A' && n <= 'Z') n = char(n + 32);
            return Value::boolean(h == n);
        }
        return Value::boolean(asciiContainsIgnoreCase(hay, needle));
    }
    return Value::boolean(lowerAscii(a.asString()).find(lowerAscii(b.asString())) != std::string::npos);
}

inline Value v_round(const Value& a) {
    double n = a.asNumber();
    if (!std::isfinite(n)) return Value::num(n);
    return Value::num(std::floor(n + 0.5));           // JS Math.round
}

enum class MathOp { Abs, Floor, Ceil, Sqrt, Sin, Cos, Tan, Asin, Acos, Atan, Ln, Log, Exp, Pow10 };

inline double round10(double x) { return std::round(x * 1.0e10) / 1.0e10; }

inline double mathNumber(MathOp op, double n) {
    switch (op) {
        case MathOp::Abs:   return std::fabs(n);
        case MathOp::Floor: return std::floor(n);
        case MathOp::Ceil:  return std::ceil(n);
        case MathOp::Sqrt:  return std::sqrt(n);
        case MathOp::Sin:   return round10(std::sin(n * PI / 180.0));
        case MathOp::Cos:   return round10(std::cos(n * PI / 180.0));
        case MathOp::Tan: {
            double angle = std::fmod(n, 360.0);          // JS % keeps the sign
            if (angle == 90.0 || angle == -270.0) return std::numeric_limits<double>::infinity();
            if (angle == -90.0 || angle == 270.0) return -std::numeric_limits<double>::infinity();
            return round10(std::tan(angle * PI / 180.0));
        }
        case MathOp::Asin:  return std::asin(n) * 180.0 / PI;
        case MathOp::Acos:  return std::acos(n) * 180.0 / PI;
        case MathOp::Atan:  return std::atan(n) * 180.0 / PI;
        case MathOp::Ln:    return std::log(n);
        case MathOp::Log:   return std::log(n) / std::log(10.0);
        case MathOp::Exp:   return std::exp(n);
        case MathOp::Pow10: return std::pow(10.0, n);
    }
    return 0.0;
}

inline Value v_math(MathOp op, const Value& a) { return Value::num(mathNumber(op, a.asNumber())); }

// Exact equivalent of v_mod on two already-converted Scratch numbers.  The
// common non-negative case avoids the extra division Scratch uses for the sign
// correction.
inline double fastMod(double n, double m) {
    double r = std::fmod(n, m);
    if (n >= 0.0 && m > 0.0) return r;   // r is non-negative here
    if (r / m < 0.0) r += m;
    return r;
}

inline double fastRound(double n) {
    if (!std::isfinite(n)) return n;
    return std::floor(n + 0.5);
}

inline double fastLoopCount(double n) {
    if (!std::isfinite(n)) return n;
    return std::floor(n + 0.5);
}

inline void hsvToRgb(double hue, double saturation, double value,
                     double& r, double& g, double& b) {
    hue = std::fmod(hue, 360.0);
    if (hue < 0) hue += 360.0;
    saturation = std::max(0.0, std::min(1.0, saturation));
    value = std::max(0.0, std::min(1.0, value));
    double chroma = value * saturation;
    double h = hue / 60.0;
    double x = chroma * (1.0 - std::fabs(std::fmod(h, 2.0) - 1.0));
    double rr = 0, gg = 0, bb = 0;
    if (h < 1) { rr = chroma; gg = x; }
    else if (h < 2) { rr = x; gg = chroma; }
    else if (h < 3) { gg = chroma; bb = x; }
    else if (h < 4) { gg = x; bb = chroma; }
    else if (h < 5) { rr = x; bb = chroma; }
    else { rr = chroma; bb = x; }
    double m = value - chroma;
    r = rr + m; g = gg + m; b = bb + m;
}

inline bool isIntValue(const Value& v) {
    if (v.k == Value::KNum) {
        if (std::isnan(v.n)) return true;                // scratch-vm considers NaN an int
        if (!std::isfinite(v.n) || v.n < -9.0e18 || v.n > 9.0e18) return false;
        return v.n == (double)(long long)v.n;
    }
    if (v.k == Value::KBool) return true;
    return !v.s || v.s->value.find('.') == std::string::npos; // Cast.isInt(string)
}

inline double loopCount(const Value& v) {
    double n = v.asNumber();
    if (!std::isfinite(n)) return n;
    return std::floor(n + 0.5);
}

inline double jsClamp(double v, double lo, double hi) {
    if (std::isnan(v)) return v;              // JS Math.min/max let NaN through
    return v < lo ? lo : (v > hi ? hi : v);
}

inline double wrapDirection(double d) {
    if (!std::isfinite(d)) return d;
    // MathUtil.wrapClamp(d, -179, 180): the interval is (-179, 181).
    d = std::fmod(d, 360.0);
    if (d >= 181.0) d -= 360.0;
    else if (d < -179.0) d += 360.0;
    return d;
}

inline double limitPrecision(double coordinate) {
    double rounded = std::floor(coordinate + 0.5);
    double delta = coordinate - rounded;
    return std::fabs(delta) < 1e-9 ? rounded : coordinate;
}

// ===========================================================================
// Project shape (filled in by the generated code)
// ===========================================================================

struct Runtime;
struct Target;
struct Task;

enum class HatKind : unsigned char { Flag, Click, Clone, Key, Backdrop, Broadcast, Greater, Touching };

struct ScriptDef {
    HatKind kind;
    const char* arg;                          // key / backdrop / broadcast name (or null)
    bool (*poll)(Runtime&, Target*);          // whenGreater / whenTouching
    Task (*fn)(Runtime&, Target*);            // body
};

struct VarInit {
    std::string name;
    std::string original;                     // shown name
    Value init;
};

struct ListInit {
    std::string name;
    std::string original;
    size_t itemCount = 0;
    std::string encodedItems;
};

inline std::vector<unsigned char> decodeBase64Bytes(const std::string& encoded) {
    static const std::array<signed char, 256> table = [] {
        std::array<signed char, 256> t{};
        t.fill(-1);
        const char* alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        for (int i = 0; i < 64; i++) t[(unsigned char)alphabet[i]] = (signed char)i;
        return t;
    }();
    std::vector<unsigned char> out;
    out.reserve(encoded.size() * 3 / 4);
    unsigned int accumulator = 0;
    int bits = 0;
    for (unsigned char c : encoded) {
        if (c == '=') break;
        int value = table[c];
        if (value < 0) continue;
        accumulator = (accumulator << 6) | (unsigned int)value;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back((unsigned char)((accumulator >> bits) & 0xff));
        }
    }
    return out;
}

inline List decodeListInit(const std::string& encoded, size_t expectedCount) {
    List out;
    out.reserve(expectedCount);
    std::vector<unsigned char> bytes = decodeBase64Bytes(encoded);
    size_t pos = 0;
    auto readCount = [&]() -> size_t {
        size_t n = 0;
        bool any = false;
        while (pos < bytes.size() && bytes[pos] >= '0' && bytes[pos] <= '9') {
            any = true;
            unsigned digit = bytes[pos++] - '0';
            if (n > (std::numeric_limits<size_t>::max() - digit) / 10)
                throw std::runtime_error("corrupt compressed list: run length overflow");
            n = n * 10 + digit;
        }
        if (!any || pos >= bytes.size() || bytes[pos++] != ':')
            throw std::runtime_error("corrupt compressed list: expected count separator");
        return n;
    };
    while (pos < bytes.size()) {
        unsigned char tag = bytes[pos++];
        size_t run = 1;
        if (tag == 'R') {
            run = readCount();
            if (!run || pos >= bytes.size()) throw std::runtime_error("corrupt compressed list: empty run");
            tag = bytes[pos++];
        }
        Value value;
        if (tag == 'N') {
            size_t start = pos;
            while (pos < bytes.size() && bytes[pos] != ';') pos++;
            if (pos >= bytes.size()) throw std::runtime_error("corrupt compressed list: unterminated number");
            std::string text((const char*)bytes.data() + start, pos - start);
            pos++;
            char* end = nullptr;
            double n = std::strtod(text.c_str(), &end);
            if (text.empty() || end != text.c_str() + text.size())
                throw std::runtime_error("corrupt compressed list: invalid number");
            value = Value::num(n);
        } else if (tag == 'S') {
            size_t length = readCount();
            if (length > bytes.size() - pos || pos + length >= bytes.size())
                throw std::runtime_error("corrupt compressed list: string length out of range");
            value = Value::text(std::string((const char*)bytes.data() + pos, length));
            pos += length;
            if (bytes[pos++] != ';') throw std::runtime_error("corrupt compressed list: unterminated string");
        } else {
            throw std::runtime_error("corrupt compressed list: unknown item type");
        }
        if (run > expectedCount - std::min(expectedCount, out.size()))
            throw std::runtime_error("corrupt compressed list: more items than declared");
        out.appendRun(value, run);
    }
    if (out.size() != expectedCount)
        throw std::runtime_error("corrupt compressed list: item count mismatch");
    return out;
}

struct SoundInit {
    std::string name;
    double rate = 22050;
    double samples = 0;
};

struct CostumeData {
    std::string name;
    int width = 0, height = 0;
    double cx = 0, cy = 0;
    bool hasCenter = false;
    double resolution = 1;
    std::string rgbaBase64;
};

struct SpriteDef {
    std::string name;
    bool isStage = false;
    std::vector<VarInit> vars;
    std::vector<ListInit> lists;
    std::vector<CostumeData> costumes;
    std::vector<SoundInit> sounds;
    std::vector<ScriptDef> scripts;

    int costume = 0;
    int layer = 0;
    double volume = 100;
    double x = 0, y = 0, dir = 90, size = 100;
    bool visible = true;
    bool draggable = false;
    int rottype = 3;
    // Cached first-index-by-name lookup.  Text engines call setCostume once per
    // glyph and some sprites have thousands of costumes.
    mutable std::unordered_map<std::string, int> costumeNames;
};

struct MonitorState {
    const SpriteDef* owner = nullptr;  // nullptr when global
    bool global = false;
    int index = 0;                     // variable/list index
    bool isList = false;
    std::string original;              // Scratch-visible variable/list name
    std::string mode = "default";
    double x = 5, y = 5;
    double width = 0, height = 0;
    bool visible = false;
    double sliderMin = 0, sliderMax = 100;
    bool isDiscrete = true;
};

struct Target {
    const SpriteDef* def = nullptr;
    std::vector<Value> vars;                       // local variables (empty on the stage)
    std::vector<List> lists;                       // local lists (empty on the stage)
    int costume = 0;
    double volume = 100;
    double x = 0, y = 0, dir = 90, size = 100;
    bool visible = true, draggable = false;
    int rottype = 3;
    bool isClone = false;
    bool deleted = false;

    std::vector<double> effects = std::vector<double>(7, 0.0);
    std::vector<double> soundEffects = std::vector<double>(2, 0.0);
    bool penDown = false;
    double penR = 0.6, penG = 0.4, penB = 1.0, penA = 1.0;
    double penHue = 70.0, penSaturation = 60.0, penBrightness = 100.0, penTransparency = 0.0;
    double penSize = 1.0;
    std::string bubble;
    bool bubbleSet = false, bubbleThink = false;
    long long bubbleUsage = 0;

    std::vector<unsigned char> edgeState;          // one flag per script, for edge hats
    double soundEnd = 0;
    long long soundEpoch = 0;
};

// ===========================================================================
// Coroutine task (symmetric transfer)
// ===========================================================================

struct Task {
    struct promise_type {
        std::coroutine_handle<> continuation{};
        std::exception_ptr error{};

        Task get_return_object() {
            return Task(std::coroutine_handle<promise_type>::from_promise(*this));
        }
        std::suspend_always initial_suspend() noexcept { return {}; }

        struct Final {
            bool await_ready() noexcept { return false; }
            std::coroutine_handle<> await_suspend(std::coroutine_handle<promise_type> h) noexcept {
                auto c = h.promise().continuation;
                return c ? c : std::noop_coroutine();
            }
            void await_resume() noexcept {}
        };
        Final final_suspend() noexcept { return {}; }
        void return_void() noexcept {}
        void unhandled_exception() noexcept { error = std::current_exception(); }
    };

    std::coroutine_handle<promise_type> h{};

    explicit Task(std::coroutine_handle<promise_type> hh) : h(hh) {}
    Task(Task&& o) noexcept : h(o.h) { o.h = {}; }
    Task& operator=(Task&& o) noexcept {
        if (this != &o) {
            destroy();
            h = o.h;
            o.h = {};
        }
        return *this;
    }
    Task(const Task&) = delete;
    Task& operator=(const Task&) = delete;
    ~Task() { destroy(); }

    void destroy() {
        if (h) {
            h.destroy();
            h = {};
        }
    }
    bool done() const { return !h || h.done(); }
    std::exception_ptr error() const { return h ? h.promise().error : std::exception_ptr{}; }
    std::coroutine_handle<> handle() const { return h; }

    bool await_ready() const noexcept { return !h || h.done(); }
    std::coroutine_handle<> await_suspend(std::coroutine_handle<> cont) {
        h.promise().continuation = cont;
        return h;
    }
    void await_resume() {
        if (h && h.promise().error) std::rethrow_exception(h.promise().error);
    }
};

struct ScriptDef;

struct Thread {
    Task task;
    Target* target = nullptr;
    const ScriptDef* script = nullptr;
    std::uint64_t id = 0;
    bool started = false, done = false, stopped = false;
    bool warp = false;
    bool waitNextFrame = false;
    double warpSliceStart = 0;
    std::vector<int> procStack;
    std::coroutine_handle<> resumeHandle{};

    Thread(Task&& t, Target* tg, const ScriptDef* sd)
        : task(std::move(t)), target(tg), script(sd), resumeHandle(task.handle()) {}
    bool active() const { return !done && !stopped; }
};

// Classic 5x7 bitmap font (Adafruit GFX glcdfont), ASCII 32..126.
// Each entry is five column bytes; bit 0 is the top row.
inline const unsigned char kFont5x7[95][5] = {
    {0, 0, 0, 0, 0},
    {0, 0, 95, 0, 0},
    {0, 7, 0, 7, 0},
    {20, 127, 20, 127, 20},
    {36, 42, 127, 42, 18},
    {35, 19, 8, 100, 98},
    {54, 73, 86, 32, 80},
    {0, 8, 7, 3, 0},
    {0, 28, 34, 65, 0},
    {0, 65, 34, 28, 0},
    {42, 28, 127, 28, 42},
    {8, 8, 62, 8, 8},
    {0, 128, 112, 48, 0},
    {8, 8, 8, 8, 8},
    {0, 0, 96, 96, 0},
    {32, 16, 8, 4, 2},
    {62, 81, 73, 69, 62},
    {0, 66, 127, 64, 0},
    {114, 73, 73, 73, 70},
    {33, 65, 73, 77, 51},
    {24, 20, 18, 127, 16},
    {39, 69, 69, 69, 57},
    {60, 74, 73, 73, 49},
    {65, 33, 17, 9, 7},
    {54, 73, 73, 73, 54},
    {70, 73, 73, 41, 30},
    {0, 0, 20, 0, 0},
    {0, 64, 52, 0, 0},
    {0, 8, 20, 34, 65},
    {20, 20, 20, 20, 20},
    {0, 65, 34, 20, 8},
    {2, 1, 89, 9, 6},
    {62, 65, 93, 89, 78},
    {124, 18, 17, 18, 124},
    {127, 73, 73, 73, 54},
    {62, 65, 65, 65, 34},
    {127, 65, 65, 65, 62},
    {127, 73, 73, 73, 65},
    {127, 9, 9, 9, 1},
    {62, 65, 65, 81, 115},
    {127, 8, 8, 8, 127},
    {0, 65, 127, 65, 0},
    {32, 64, 65, 63, 1},
    {127, 8, 20, 34, 65},
    {127, 64, 64, 64, 64},
    {127, 2, 28, 2, 127},
    {127, 4, 8, 16, 127},
    {62, 65, 65, 65, 62},
    {127, 9, 9, 9, 6},
    {62, 65, 81, 33, 94},
    {127, 9, 25, 41, 70},
    {38, 73, 73, 73, 50},
    {3, 1, 127, 1, 3},
    {63, 64, 64, 64, 63},
    {31, 32, 64, 32, 31},
    {63, 64, 56, 64, 63},
    {99, 20, 8, 20, 99},
    {3, 4, 120, 4, 3},
    {97, 89, 73, 77, 67},
    {0, 127, 65, 65, 65},
    {2, 4, 8, 16, 32},
    {0, 65, 65, 65, 127},
    {4, 2, 1, 2, 4},
    {64, 64, 64, 64, 64},
    {0, 3, 7, 8, 0},
    {32, 84, 84, 120, 64},
    {127, 40, 68, 68, 56},
    {56, 68, 68, 68, 40},
    {56, 68, 68, 40, 127},
    {56, 84, 84, 84, 24},
    {0, 8, 126, 9, 2},
    {24, 164, 164, 156, 120},
    {127, 8, 4, 4, 120},
    {0, 68, 125, 64, 0},
    {32, 64, 64, 61, 0},
    {127, 16, 40, 68, 0},
    {0, 65, 127, 64, 0},
    {124, 4, 120, 4, 120},
    {124, 8, 4, 4, 120},
    {56, 68, 68, 68, 56},
    {252, 24, 36, 36, 24},
    {24, 36, 36, 24, 252},
    {124, 8, 4, 4, 8},
    {72, 84, 84, 84, 36},
    {4, 4, 63, 68, 36},
    {60, 64, 64, 32, 124},
    {28, 32, 64, 32, 28},
    {60, 64, 48, 64, 60},
    {68, 40, 16, 40, 68},
    {76, 144, 144, 144, 124},
    {68, 100, 84, 76, 68},
    {0, 8, 54, 65, 0},
    {0, 0, 119, 0, 0},
    {0, 65, 54, 8, 0},
    {2, 1, 2, 4, 2},
};

#ifdef SCRATCHCPP_GRAPHICS
struct GraphicsEvent {
    enum Kind { Quit, KeyDown, KeyUp, TextInput, MouseMove, MouseDown, MouseUp } kind;
    std::string key;
    double x = 0, y = 0;
    int button = 0;
    bool hasPosition = true;   // false for buttons while the pointer is locked
    bool ctrl = false;         // Ctrl was held for this key event
};

// First renderer: OpenGL compatibility-profile quads for costumes, plus a
// persistent 480x360 framebuffer for GPU pen strokes and stamps.
// GLSL implementation of scratch-render's costume effects.  Kept separate
// from the fixed-function fallback so the triangle-stamp fast path is exact.
inline const char* kEffectVS = R"__GLSL__(
#version 120
varying vec2 v_tex;
varying vec4 v_color;
void main() {
    v_tex = gl_MultiTexCoord0.xy;
    v_color = gl_Color;
    gl_Position = ftransform();
}
)__GLSL__";

inline const char* kEffectFS = R"__GLSL__(
#version 120
uniform sampler2D u_tex;
uniform float u_whirl, u_fisheye, u_color, u_brightness, u_ghost;
uniform float u_hasWhirl, u_hasFish, u_hasColor, u_hasBright;
varying vec2 v_tex;

const float epsilon = 1e-3;
const vec2 kCenter = vec2(0.5, 0.5);

// The exact colour conversion used by scratch-render's sprite shader.
vec3 convertRGB2HSV(vec3 rgb) {
    const vec4 hueOffsets = vec4(0.0, -1.0 / 3.0, 2.0 / 3.0, -1.0);
    vec4 temp1 = rgb.b > rgb.g ? vec4(rgb.bg, hueOffsets.wz) : vec4(rgb.gb, hueOffsets.xy);
    vec4 temp2 = rgb.r > temp1.x ? vec4(rgb.r, temp1.yzx) : vec4(temp1.xyw, rgb.r);
    float m = min(temp2.y, temp2.w);
    float C = temp2.x - m;
    float V = temp2.x;
    return vec3(
        abs(temp2.z + (temp2.w - temp2.y) / (6.0 * C + epsilon)),
        C / (temp2.x + epsilon),
        V);
}

vec3 convertHue2RGB(float hue) {
    float r = abs(hue * 6.0 - 3.0) - 1.0;
    float g = 2.0 - abs(hue * 6.0 - 2.0);
    float b = 2.0 - abs(hue * 6.0 - 4.0);
    return clamp(vec3(r, g, b), 0.0, 1.0);
}

vec3 convertHSV2RGB(vec3 hsv) {
    vec3 rgb = convertHue2RGB(hsv.x);
    float c = hsv.z * hsv.y;
    return rgb * c + hsv.z - c;
}

void main() {
    vec2 texcoord0 = v_tex;

    if (u_hasWhirl > 0.5) {
        const float kRadius = 0.5;
        vec2 offset = texcoord0 - kCenter;
        float offsetMagnitude = length(offset);
        float whirlFactor = max(1.0 - (offsetMagnitude / kRadius), 0.0);
        float whirlActual = u_whirl * whirlFactor * whirlFactor;
        float sinWhirl = sin(whirlActual);
        float cosWhirl = cos(whirlActual);
        mat2 rotationMatrix = mat2(
            cosWhirl, -sinWhirl,
            sinWhirl, cosWhirl
        );
        texcoord0 = rotationMatrix * offset + kCenter;
    }

    if (u_hasFish > 0.5) {
        vec2 v = (texcoord0 - kCenter) / kCenter;
        float vecLength = length(v);
        float r = pow(min(vecLength, 1.0), u_fisheye) * max(1.0, vecLength);
        vec2 unit = v / vecLength;
        texcoord0 = kCenter + r * unit * kCenter;
    }

    gl_FragColor = texture2D(u_tex, texcoord0);
    // Minecraft's stamp sheets have a nearly-transparent (alpha 1/255)
    // one-pixel border/separator.  Leaving it in produces a black square and
    // diagonal seam when stamps are scaled/filtered.  Discard effectively
    // transparent texels, as the pen image path already does.
    if (gl_FragColor.a < 0.01) discard;

    if (u_hasColor > 0.5 || u_hasBright > 0.5) {
        // Divide premultiplied alpha values for proper colour processing.
        gl_FragColor.rgb = clamp(gl_FragColor.rgb / (gl_FragColor.a + epsilon), 0.0, 1.0);

        if (u_hasColor > 0.5) {
            vec3 hsv = convertRGB2HSV(gl_FragColor.xyz);
            const float minLightness = 0.11 / 2.0;
            const float minSaturation = 0.09;
            if (hsv.z < minLightness) hsv = vec3(0.0, 1.0, minLightness);
            else if (hsv.y < minSaturation) hsv = vec3(0.0, minSaturation, hsv.z);

            hsv.x = mod(hsv.x + u_color, 1.0);
            if (hsv.x < 0.0) hsv.x += 1.0;

            gl_FragColor.rgb = convertHSV2RGB(hsv);
        }

        if (u_hasBright > 0.5) {
            gl_FragColor.rgb = clamp(gl_FragColor.rgb + vec3(u_brightness), vec3(0.0), vec3(1.0));
        }

        gl_FragColor.rgb *= gl_FragColor.a + epsilon;
    }

    gl_FragColor *= u_ghost;
}
)__GLSL__";

// Batched round-capped pen strokes.  One quad per segment; the fragment
// shader computes the distance to the segment, so wide lines need no CPU
// rectangle/cap tessellation.
inline const char* kPenVS = R"__GLSL__(
#version 120
attribute vec2 a_pos;
attribute vec2 a_p0;
attribute vec2 a_p1;
attribute vec4 a_color;
attribute float a_radius;
varying vec2 v_pos;
varying vec2 v_p0;
varying vec2 v_p1;
varying vec4 v_color;
varying float v_radius;
void main() {
    v_pos = a_pos;
    v_p0 = a_p0;
    v_p1 = a_p1;
    v_color = a_color;
    v_radius = a_radius;
    gl_Position = gl_ModelViewProjectionMatrix * vec4(a_pos, 0.0, 1.0);
}
)__GLSL__";

inline const char* kPenFS = R"__GLSL__(
#version 120
varying vec2 v_pos;
varying vec2 v_p0;
varying vec2 v_p1;
varying vec4 v_color;
varying float v_radius;
void main() {
    vec2 pa = v_pos - v_p0;
    vec2 ba = v_p1 - v_p0;
    float bb = dot(ba, ba);
    float h = bb > 1e-12 ? clamp(dot(pa, ba) / bb, 0.0, 1.0) : 0.0;
    float d = length(pa - ba * h);
    float aa = 0.7;
    float edge = 1.0 - smoothstep(v_radius - aa, v_radius + aa, d);
    if (edge <= 0.0) discard;
    gl_FragColor = vec4(v_color.rgb, v_color.a * edge);
}
)__GLSL__";

class Graphics {
public:
    Graphics() = default;
    Graphics(const Graphics&) = delete;
    Graphics& operator=(const Graphics&) = delete;

    ~Graphics() { shutdown(); }

    void init(const std::string& title, int stageWidth = 480, int stageHeight = 360) {
        stageW_ = std::max(1, stageWidth);
        stageH_ = std::max(1, stageHeight);
        // Default window: 2x the logical stage, like Scratch's 960x720 for 480x360.
        int width = stageW_ * 2, height = stageH_ * 2;
        if (width > 1920) { height = (int)std::llround(height * 1920.0 / width); width = 1920; }
        if (width < 640) { height = (int)std::llround(height * 640.0 / width); width = 640; }
        if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS) != 0)
            throw std::runtime_error(std::string("SDL_Init: ") + SDL_GetError());
        sdlStarted_ = true;
        SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
        SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 0);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 2);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 1);
        window_ = SDL_CreateWindow(title.c_str(), SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                                   width, height, SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE);
        if (!window_) {
            SDL_Quit();
            throw std::runtime_error(std::string("SDL_CreateWindow: ") + SDL_GetError());
        }
        context_ = SDL_GL_CreateContext(window_);
        if (!context_) {
            SDL_DestroyWindow(window_);
            window_ = nullptr;
            SDL_Quit();
            throw std::runtime_error(std::string("SDL_GL_CreateContext: ") + SDL_GetError());
        }
        // The main loop already paces frames (`frameInterval`), so leave the
        // swap unthrottled.  Blocking on vblank here can pin the whole VM to
        // the compositor's refresh (some virtual/remote X servers report 1 Hz),
        // which starves non-warp loops and makes benchmarks look ~50x slower.
        SDL_GL_SetSwapInterval(0);
        SDL_StartTextInput();
        glDisable(GL_DEPTH_TEST);
        glEnable(GL_TEXTURE_2D);
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        glEnable(GL_LINE_SMOOTH);
        glHint(GL_LINE_SMOOTH_HINT, GL_NICEST);
        createPenSurface();
        createFontAtlas();
        createEffectShader();
        createPenShader();
    }

    void shutdown() {
        if (context_) {
            for (auto& [costume, texture] : textures_)
                if (texture) glDeleteTextures(1, &texture);
            for (auto& [costume, texture] : tintTextures_)
                if (texture) glDeleteTextures(1, &texture);
            textures_.clear();
            tintTextures_.clear();
            if (penTexture_) glDeleteTextures(1, &penTexture_);
            if (penFramebuffer_) glDeleteFramebuffers(1, &penFramebuffer_);
            if (fontTexture_) glDeleteTextures(1, &fontTexture_);
            if (penProgram_) glDeleteProgram(penProgram_);
            penProgram_ = 0;
            if (effectProgram_) glDeleteProgram(effectProgram_);
            effectProgram_ = 0;
            penTexture_ = 0;
            penFramebuffer_ = 0;
            fontTexture_ = 0;
            SDL_GL_DeleteContext(context_);
            context_ = nullptr;
        }
        if (window_) {
            SDL_DestroyWindow(window_);
            window_ = nullptr;
        }
        if (sdlStarted_) {
            SDL_Quit();
            sdlStarted_ = false;
        }
    }

    std::vector<GraphicsEvent> pollEvents() {
        std::vector<GraphicsEvent> out;
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            GraphicsEvent ev{};
            if (e.type == SDL_QUIT) {
                ev.kind = GraphicsEvent::Quit;
                out.push_back(ev);
            } else if (e.type == SDL_KEYDOWN || e.type == SDL_KEYUP) {
                if (e.key.repeat) continue;
                ev.kind = e.type == SDL_KEYDOWN ? GraphicsEvent::KeyDown : GraphicsEvent::KeyUp;
                ev.key = keyName(e.key.keysym);
                ev.ctrl = (e.key.keysym.mod & KMOD_CTRL) != 0;
                out.push_back(std::move(ev));
            } else if (e.type == SDL_TEXTINPUT) {
                ev.kind = GraphicsEvent::TextInput;
                ev.key = e.text.text;
                out.push_back(std::move(ev));
            } else if (e.type == SDL_MOUSEMOTION) {
                ev.kind = GraphicsEvent::MouseMove;
                if (pointerLock_) {
                    // Like TurboWarp's pointerlock: mouse reporters are the
                    // movement since the previous frame, in stage units.
                    int ww = 1, wh = 1;
                    SDL_GetWindowSize(window_, &ww, &wh);
                    ev.x = e.motion.xrel * (double)stageW_ / std::max(1, ww);
                    ev.y = -e.motion.yrel * (double)stageH_ / std::max(1, wh);
                } else {
                    stagePoint(e.motion.x, e.motion.y, ev.x, ev.y);
                }
                out.push_back(ev);
            } else if (e.type == SDL_MOUSEBUTTONDOWN || e.type == SDL_MOUSEBUTTONUP) {
                ev.kind = e.type == SDL_MOUSEBUTTONDOWN ? GraphicsEvent::MouseDown : GraphicsEvent::MouseUp;
                ev.button = e.button.button;
                if (pointerLock_) {
                    ev.hasPosition = false;
                } else {
                    stagePoint(e.button.x, e.button.y, ev.x, ev.y);
                }
                out.push_back(ev);
            }
        }
        return out;
    }

    bool available() const { return context_ != nullptr; }
    bool effectsAvailable() const { return effectProgram_ != 0; }
    void setStampOverlap(double v) { stampOverlap_ = std::max(0.0, v); }

    void setPointerLock(bool on) {
        pointerLock_ = on;
        if (!window_) return;
        SDL_SetRelativeMouseMode(on ? SDL_TRUE : SDL_FALSE);
        SDL_ShowCursor(on ? SDL_DISABLE : SDL_ENABLE);
    }

    void render(const std::vector<std::unique_ptr<Target>>& targets, const Target* stage) {
        if (!context_) return;
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        penFboActive_ = false;
        int ww = 0, wh = 0;
        SDL_GetWindowSize(window_, &ww, &wh);
        glViewport(viewX_, viewY_, viewW_, viewH_);
        calculateViewport(ww, wh);
        glViewport(viewX_, viewY_, viewW_, viewH_);
        glClearColor(0.11f, 0.12f, 0.15f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        setStageProjection();

        if (stage) drawBackdrop(stage);
        drawPenSurface();
        for (const auto& up : targets) {
            const Target* t = up.get();
            if (t->deleted || t->def->isStage || !t->visible) continue;
            drawTarget(*t);
        }
    }

    void present() {
        if (context_ && window_) SDL_GL_SwapWindow(window_);
    }

    void ensurePenFbo() {
        if (penFboActive_ || !penFramebuffer_) return;
        glBindFramebuffer(GL_FRAMEBUFFER, penFramebuffer_);
        glViewport(0, 0, stageW_, stageH_);
        setStageProjection();
        penFboActive_ = true;
    }

    void leavePenFbo() {
        if (!penFboActive_) return;
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glViewport(viewX_, viewY_, viewW_, viewH_);
        penFboActive_ = false;
    }

    void clearPen() {
        penVerts_.clear();
        penSegVerts_.clear();
        thinPos_.clear();
        thinRuns_.clear();
        thinDots_.clear();
        penMode_ = 0;
        penHaveLast_ = false;
        if (!context_ || !penFramebuffer_) return;
        ensurePenFbo();
        glClearColor(0, 0, 0, 0);
        glClear(GL_COLOR_BUFFER_BIT);
    }

    struct PenVertex {
        double x, y;
        float r, g, b, a;
    };

    struct PenSegVertex {
        float px, py;       // quad corner
        float p0x, p0y;     // segment start
        float p1x, p1y;     // segment end
        float r, g, b, a;
        float radius;
    };

    static void appendPenSeg(std::vector<PenSegVertex>& out,
                             double x0, double y0, double x1, double y1,
                             double radius, float r, float g, float b, float a) {
        double dx = x1 - x0, dy = y1 - y0;
        double len = std::sqrt(dx * dx + dy * dy);
        double ux = 1.0, uy = 0.0;
        if (len > 1e-9) { ux = dx / len; uy = dy / len; }
        double nx = -uy * radius, ny = ux * radius;
        double ax = x0 - ux * radius, ay = y0 - uy * radius;
        double bx = x1 + ux * radius, by = y1 + uy * radius;
        auto v = [&](double x, double y) {
            out.push_back({(float)x, (float)y, (float)x0, (float)y0, (float)x1, (float)y1,
                           r, g, b, a, (float)radius});
        };
        v(ax + nx, ay + ny); v(bx + nx, by + ny); v(bx - nx, by - ny);
        v(ax + nx, ay + ny); v(bx - nx, by - ny); v(ax - nx, ay - ny);
    }

    static void appendPenTri(std::vector<PenVertex>& out,
                             double ax, double ay, double bx, double by,
                             double cx, double cy, float r, float g, float b, float a) {
        out.push_back({ax, ay, r, g, b, a});
        out.push_back({bx, by, r, g, b, a});
        out.push_back({cx, cy, r, g, b, a});
    }

    static void appendPenDisc(std::vector<PenVertex>& out, double x, double y,
                              double radius, float r, float g, float b, float a) {
        // Round caps are overlapped by the adjoining stroke at joints, so ten
        // segments is enough for the triangle-filler workload.
        constexpr int segments = 10;
        for (int i = 0; i < segments; i++) {
            double a0 = 2.0 * PI * i / segments;
            double a1 = 2.0 * PI * (i + 1) / segments;
            appendPenTri(out, x, y,
                         x + std::cos(a0) * radius, y + std::sin(a0) * radius,
                         x + std::cos(a1) * radius, y + std::sin(a1) * radius,
                         r, g, b, a);
        }
    }

    // Thin strokes are 1-2 texels wide.  Emitting two triangles per stroke made
    // the triangle filler spend its whole frame inside glBegin/glColor/glVertex
    // (millions of immediate-mode calls).  GL_LINES with a client vertex array
    // sends two vertices per stroke and one draw call per colour run instead.
    struct ThinDot {
        float x, y;
        float r, g, b, a;
        float size;
    };
    struct ThinRun {
        float r, g, b, a;
        GLsizei first;                  // first vertex in thinPos_
        GLsizei count;
    };

    static bool sameColor(const ThinRun& run, float r, float g, float b, float a) {
        return run.r == r && run.g == g && run.b == b && run.a == a;
    }

    void appendThinLine(double x0, double y0, double x1, double y1,
                        float r, float g, float b, float a) {
        if (thinRuns_.empty() || !sameColor(thinRuns_.back(), r, g, b, a)) {
            thinRuns_.push_back({r, g, b, a, (GLsizei)(thinPos_.size() / 2), 0});
        }
        thinPos_.push_back((float)x0);
        thinPos_.push_back((float)y0);
        thinPos_.push_back((float)x1);
        thinPos_.push_back((float)y1);
        thinRuns_.back().count += 2;
    }

    void appendThinDot(double x, double y, float r, float g, float b, float a, double size) {
        thinDots_.push_back({(float)x, (float)y, r, g, b, a, (float)std::max(1.0, size)});
    }

    // Pen strokes are queued and flushed together.  Binding the pen
    // framebuffer once per line is the dominant cost in pen-heavy projects
    // (the Scratch Benchmark's triangle filler issues hundreds of thousands
    // of tiny strokes); batching makes it a handful of large draw calls.
    void drawPendingPen() {
        if (penMode_ == 1) {
            if (thinPos_.empty() && thinDots_.empty()) { penMode_ = 0; return; }
            glDisable(GL_TEXTURE_2D);
            glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
            if (!thinPos_.empty()) {
                glLineWidth(1.0f);
                // Thin (1 texel) outlines are usually pixel art.  Smoothing
                // gives them a semi-transparent edge that turns into a light
                // halo when the pen surface is scaled up over a light backdrop
                // (visible on Minecraft's black block outlines).  Keep them
                // crisp; wide strokes still use the antialiased round-cap
                // shader.
                glDisable(GL_LINE_SMOOTH);
                glEnableClientState(GL_VERTEX_ARRAY);
                glVertexPointer(2, GL_FLOAT, 2 * sizeof(float), thinPos_.data());
                for (const ThinRun& run : thinRuns_) {
                    if (run.count <= 0) continue;
                    glColor4f(run.r, run.g, run.b, run.a);
                    glDrawArrays(GL_LINES, run.first, run.count);
                }
                glDisableClientState(GL_VERTEX_ARRAY);
                glEnable(GL_LINE_SMOOTH);
            }
            if (!thinDots_.empty()) {
                glEnableClientState(GL_VERTEX_ARRAY);
                glEnableClientState(GL_COLOR_ARRAY);
                glVertexPointer(2, GL_FLOAT, sizeof(ThinDot), &thinDots_[0].x);
                glColorPointer(4, GL_FLOAT, sizeof(ThinDot), &thinDots_[0].r);
                size_t i = 0, n = thinDots_.size();
                while (i < n) {
                    size_t j = i + 1;
                    while (j < n && thinDots_[j].size == thinDots_[i].size &&
                           thinDots_[j].r == thinDots_[i].r && thinDots_[j].g == thinDots_[i].g &&
                           thinDots_[j].b == thinDots_[i].b && thinDots_[j].a == thinDots_[i].a)
                        j++;
                    glPointSize(std::min(64.0f, thinDots_[i].size));
                    glDrawArrays(GL_POINTS, (GLint)i, (GLsizei)(j - i));
                    i = j;
                }
                glDisableClientState(GL_COLOR_ARRAY);
                glDisableClientState(GL_VERTEX_ARRAY);
            }
            glEnable(GL_TEXTURE_2D);
            thinPos_.clear();
            thinRuns_.clear();
            thinDots_.clear();
        } else if (penMode_ == 2) {
            if (penSegVerts_.empty()) { penMode_ = 0; return; }
            if (penPos_ >= 0 && penP0_ >= 0 && penP1_ >= 0 && penColor_ >= 0 && penRadius_ >= 0) {
                glUseProgram(penProgram_);
                glEnableVertexAttribArray((GLuint)penPos_);
                glEnableVertexAttribArray((GLuint)penP0_);
                glEnableVertexAttribArray((GLuint)penP1_);
                glEnableVertexAttribArray((GLuint)penColor_);
                glEnableVertexAttribArray((GLuint)penRadius_);
                glVertexAttribPointer((GLuint)penPos_, 2, GL_FLOAT, GL_FALSE, sizeof(PenSegVertex),
                                      &penSegVerts_[0].px);
                glVertexAttribPointer((GLuint)penP0_, 2, GL_FLOAT, GL_FALSE, sizeof(PenSegVertex),
                                      &penSegVerts_[0].p0x);
                glVertexAttribPointer((GLuint)penP1_, 2, GL_FLOAT, GL_FALSE, sizeof(PenSegVertex),
                                      &penSegVerts_[0].p1x);
                glVertexAttribPointer((GLuint)penColor_, 4, GL_FLOAT, GL_FALSE, sizeof(PenSegVertex),
                                      &penSegVerts_[0].r);
                glVertexAttribPointer((GLuint)penRadius_, 1, GL_FLOAT, GL_FALSE, sizeof(PenSegVertex),
                                      &penSegVerts_[0].radius);
                glEnable(GL_BLEND);
                glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
                glDrawArrays(GL_TRIANGLES, 0, (GLsizei)penSegVerts_.size());
                glDisableVertexAttribArray((GLuint)penPos_);
                glDisableVertexAttribArray((GLuint)penP0_);
                glDisableVertexAttribArray((GLuint)penP1_);
                glDisableVertexAttribArray((GLuint)penColor_);
                glDisableVertexAttribArray((GLuint)penRadius_);
                glUseProgram(0);
            }
            penSegVerts_.clear();
        }
        penMode_ = 0;
    }

    void setPenMode(int m) {
        if (penMode_ == m) return;
        if (penMode_ != 0) {
            ensurePenFbo();
            drawPendingPen();
        }
        penMode_ = m;
    }

    void flushPen() {
        if (penMode_ == 0) return;
        if ((penMode_ == 1 && thinPos_.empty() && thinDots_.empty()) ||
            (penMode_ == 2 && penSegVerts_.empty())) {
            penMode_ = 0;
            return;
        }
        if (!context_ || !penFramebuffer_) {
            penVerts_.clear();
            penSegVerts_.clear();
            thinPos_.clear();
            thinRuns_.clear();
            thinDots_.clear();
            penMode_ = 0;
            return;
        }
        ensurePenFbo();
        drawPendingPen();
    }

    void penLine(double x0, double y0, double x1, double y1, double size,
                 double r, double g, double b, double a) {
        if (!context_ || !penFramebuffer_ || size <= 0 || a <= 0.001) return;
        float fr = (float)r, fg = (float)g, fb = (float)b, fa = (float)a;
        // The pen framebuffer has one texel per stage unit, but OpenGL pixel
        // centres sit at half-integer coordinates.  Without this half-unit
        // shift a 1-unit stroke straddles two texels and a 1-unit dot falls
        // between all four -- the Linux terminal font is built entirely from
        // such 1-unit runs.
        x0 += 0.5; x1 += 0.5; y0 += 0.5; y1 += 0.5;
        double radius = std::max(0.5, size / 2.0);
        double dx = x1 - x0, dy = y1 - y0;
        double len = std::sqrt(dx * dx + dy * dy);
        double hw = stageW_ / 2.0, hh = stageH_ / 2.0;
        double minx = std::min(x0, x1) - radius - 1.0;
        double maxx = std::max(x0, x1) + radius + 1.0;
        double miny = std::min(y0, y1) - radius - 1.0;
        double maxy = std::max(y0, y1) + radius + 1.0;
        if (maxx < -hw || minx > hw || maxy < -hh || miny > hh) {
            penHaveLast_ = false;
            return;
        }
        [[maybe_unused]] bool continuous = penHaveLast_ &&
            std::abs(x0 - penLastX_) <= 1e-9 && std::abs(y0 - penLastY_) <= 1e-9 &&
            size == penLastSize_ && fr == penLastR_ && fg == penLastG_ &&
            fb == penLastB_ && fa == penLastA_;
        if (size > 1.5 && penProgram_ != 0) {
            setPenMode(2);
            appendPenSeg(penSegVerts_, x0, y0, x1, y1, radius, fr, fg, fb, fa);
            penHaveLast_ = false;
            if (penSegVerts_.size() >= 600000) flushPen();
            return;
        }
        setPenMode(1);
        if (len > 1e-9) {
            appendThinLine(x0 - 0.5, y0 - 0.5, x1 - 0.5, y1 - 0.5, fr, fg, fb, fa);
        } else {
            appendThinDot(x0 - 0.5, y0 - 0.5, fr, fg, fb, fa, size);
        }
        penHaveLast_ = true;
        penLastX_ = x1; penLastY_ = y1; penLastSize_ = size;
        penLastR_ = fr; penLastG_ = fg; penLastB_ = fb; penLastA_ = fa;
        if (thinPos_.size() >= 1200000 || thinDots_.size() >= 200000) flushPen();
    }

    void penStamp(const Target& t) {
        if (!context_ || !penFramebuffer_ || t.def->costumes.empty()) return;
        flushPen();
        ensurePenFbo();
        drawTarget(t);
    }

private:
    SDL_Window* window_ = nullptr;
    SDL_GLContext context_ = nullptr;
    bool sdlStarted_ = false;
    GLuint penTexture_ = 0;
    bool penFboActive_ = false;
    std::vector<PenVertex> penVerts_;
    std::vector<PenSegVertex> penSegVerts_;
    std::vector<float> thinPos_;            // x,y pairs for GL_LINES
    std::vector<ThinRun> thinRuns_;
    std::vector<ThinDot> thinDots_;
    int penMode_ = 0;                 // 0 none, 1 thin triangles, 2 wide shader
    bool penHaveLast_ = false;
    double penLastX_ = 0, penLastY_ = 0, penLastSize_ = 0;
    float penLastR_ = 0, penLastG_ = 0, penLastB_ = 0, penLastA_ = 0;
    GLuint penFramebuffer_ = 0;
    std::unordered_map<const CostumeData*, GLuint> textures_;
    std::unordered_map<const CostumeData*, GLuint> tintTextures_;
    // Flat-colour costumes (notably Minecraft's red Text.Draw glyphs) can be
    // recoloured exactly in the fixed pipeline by tinting the texture.
    std::unordered_map<const CostumeData*, std::array<float, 4>> solidColour_;
    GLuint fontTexture_ = 0;
    GLuint penProgram_ = 0;
    GLint penPos_ = -1, penP0_ = -1, penP1_ = -1, penColor_ = -1, penRadius_ = -1;
    GLuint effectProgram_ = 0;
    GLint effectTex_ = -1, effectWhirl_ = -1, effectFish_ = -1;
    GLint effectColor_ = -1, effectBright_ = -1, effectGhost_ = -1;
    GLint effectHasWhirl_ = -1, effectHasFish_ = -1;
    GLint effectHasColor_ = -1, effectHasBright_ = -1;
    int stageW_ = 480, stageH_ = 360;
    bool pointerLock_ = false;
    double stampOverlap_ = 0.0;
    int viewX_ = 0, viewY_ = 0, viewW_ = 960, viewH_ = 720;

    static std::string keyName(const SDL_Keysym& k) {
        bool shift = (k.mod & KMOD_SHIFT) != 0;
        if (shift) {
            switch (k.sym) {
                case SDLK_1: return "!";
                case SDLK_2: return "@";
                case SDLK_3: return "#";
                case SDLK_4: return "$";
                case SDLK_5: return "%";
                case SDLK_6: return "^";
                case SDLK_7: return "&";
                case SDLK_8: return "*";
                case SDLK_9: return "(";
                case SDLK_0: return ")";
                case SDLK_MINUS: return "_";
                case SDLK_EQUALS: return "+";
                case SDLK_LEFTBRACKET: return "{";
                case SDLK_RIGHTBRACKET: return "}";
                case SDLK_BACKSLASH: return "|";
                case SDLK_SEMICOLON: return ":";
                case SDLK_QUOTE: return "\"";
                case SDLK_COMMA: return "<";
                case SDLK_PERIOD: return ">";
                case SDLK_SLASH: return "?";
                case SDLK_BACKQUOTE: return "~";
            }
        }
        switch (k.sym) {
            case SDLK_SPACE: return "space";
            case SDLK_UP: return "up arrow";
            case SDLK_DOWN: return "down arrow";
            case SDLK_LEFT: return "left arrow";
            case SDLK_RIGHT: return "right arrow";
            case SDLK_RETURN: return "enter";
            case SDLK_KP_ENTER: return "enter";
            case SDLK_ESCAPE: return "escape";
            // Scratch/TurboWarp expose these names to "key pressed?" and the
            // "when key pressed" hat.  SDL's generated names ("Left Shift")
            // do not match.
            case SDLK_LSHIFT: case SDLK_RSHIFT: return "shift";
            case SDLK_LCTRL: case SDLK_RCTRL: return "control";
            case SDLK_LALT: case SDLK_RALT: return "alt";
            case SDLK_LGUI: case SDLK_RGUI: return "meta";
            case SDLK_BACKSPACE: return "backspace";
            case SDLK_TAB: return "tab";
            case SDLK_INSERT: return "insert";
            case SDLK_HOME: return "home";
            case SDLK_DELETE: return "delete";
            case SDLK_END: return "end";
            case SDLK_PAGEUP: return "page up";
            case SDLK_PAGEDOWN: return "page down";
            case SDLK_CAPSLOCK: return "caps lock";
            case SDLK_COMMA: return ",";
            case SDLK_PERIOD: return ".";
            case SDLK_SLASH: return "/";
            case SDLK_SEMICOLON: return ";";
            case SDLK_QUOTE: return "'";
            case SDLK_LEFTBRACKET: return "[";
            case SDLK_RIGHTBRACKET: return "]";
            case SDLK_BACKSLASH: return "\\";
            case SDLK_MINUS: return "-";
            case SDLK_EQUALS: return "=";
            case SDLK_BACKQUOTE: return "`";
            default: {
                const char* name = SDL_GetKeyName(k.sym);
                std::string s = name ? name : "";
                for (char& c : s) if (c >= 'A' && c <= 'Z') c = char(c + 32);
                return s;
            }
        }
    }

    void calculateViewport(int ww, int wh) {
        if (ww <= 0 || wh <= 0) return;
        double scale = std::min(ww / (double)stageW_, wh / (double)stageH_);
        viewW_ = std::max(1, (int)std::floor(stageW_ * scale));
        viewH_ = std::max(1, (int)std::floor(stageH_ * scale));
        viewX_ = (ww - viewW_) / 2;
        viewY_ = (wh - viewH_) / 2;
    }

    void stagePoint(int px, int py, double& x, double& y) const {
        if (viewW_ <= 0 || viewH_ <= 0) { x = y = 0; return; }
        x = ((px - viewX_) * (double)stageW_ / viewW_) - stageW_ / 2.0;
        int wh = 0;
        if (window_) SDL_GetWindowSize(window_, nullptr, &wh);
        int top = wh - viewY_ - viewH_;
        y = stageH_ / 2.0 - ((py - top) * (double)stageH_ / viewH_);
    }

    void setStageProjection() const {
        glMatrixMode(GL_PROJECTION);
        glLoadIdentity();
        glOrtho(-stageW_ / 2.0, stageW_ / 2.0, -stageH_ / 2.0, stageH_ / 2.0, -1, 1);
        glMatrixMode(GL_MODELVIEW);
        glLoadIdentity();
    }

    void createPenSurface() {
        glGenTextures(1, &penTexture_);
        glBindTexture(GL_TEXTURE_2D, penTexture_);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, stageW_, stageH_, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glGenFramebuffers(1, &penFramebuffer_);
        glBindFramebuffer(GL_FRAMEBUFFER, penFramebuffer_);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, penTexture_, 0);
        GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        if (status != GL_FRAMEBUFFER_COMPLETE) {
            glDeleteFramebuffers(1, &penFramebuffer_);
            glDeleteTextures(1, &penTexture_);
            penFramebuffer_ = penTexture_ = 0;
            throw std::runtime_error("OpenGL framebuffer objects are unavailable");
        }
        clearPen();
    }

public:
    void createPenShader() {
        auto compile = [](GLenum type, const char* src) -> GLuint {
            GLuint sh = glCreateShader(type);
            glShaderSource(sh, 1, &src, nullptr);
            glCompileShader(sh);
            GLint ok = 0;
            glGetShaderiv(sh, GL_COMPILE_STATUS, &ok);
            if (!ok) { glDeleteShader(sh); return 0; }
            return sh;
        };
        GLuint vs = compile(GL_VERTEX_SHADER, kPenVS);
        GLuint fs = compile(GL_FRAGMENT_SHADER, kPenFS);
        if (!vs || !fs) { if (vs) glDeleteShader(vs); if (fs) glDeleteShader(fs); return; }
        penProgram_ = glCreateProgram();
        glAttachShader(penProgram_, vs);
        glAttachShader(penProgram_, fs);
        glLinkProgram(penProgram_);
        glDeleteShader(vs);
        glDeleteShader(fs);
        GLint ok = 0;
        glGetProgramiv(penProgram_, GL_LINK_STATUS, &ok);
        if (!ok) { glDeleteProgram(penProgram_); penProgram_ = 0; return; }
        penPos_ = glGetAttribLocation(penProgram_, "a_pos");
        penP0_ = glGetAttribLocation(penProgram_, "a_p0");
        penP1_ = glGetAttribLocation(penProgram_, "a_p1");
        penColor_ = glGetAttribLocation(penProgram_, "a_color");
        penRadius_ = glGetAttribLocation(penProgram_, "a_radius");
    }

    void createEffectShader() {
        auto compile = [](GLenum type, const char* src) -> GLuint {
            GLuint sh = glCreateShader(type);
            glShaderSource(sh, 1, &src, nullptr);
            glCompileShader(sh);
            GLint ok = 0;
            glGetShaderiv(sh, GL_COMPILE_STATUS, &ok);
            if (!ok) {
                char log[1024] = {};
                glGetShaderInfoLog(sh, sizeof(log) - 1, nullptr, log);
                std::cerr << "effect shader compile failed: " << log << "\n";
                glDeleteShader(sh);
                return 0;
            }
            return sh;
        };
        GLuint vs = compile(GL_VERTEX_SHADER, kEffectVS);
        GLuint fs = compile(GL_FRAGMENT_SHADER, kEffectFS);
        if (!vs || !fs) {
            if (vs) glDeleteShader(vs);
            if (fs) glDeleteShader(fs);
            return;
        }
        effectProgram_ = glCreateProgram();
        glAttachShader(effectProgram_, vs);
        glAttachShader(effectProgram_, fs);
        glLinkProgram(effectProgram_);
        glDeleteShader(vs);
        glDeleteShader(fs);
        GLint ok = 0;
        glGetProgramiv(effectProgram_, GL_LINK_STATUS, &ok);
        if (!ok) {
            char log[1024] = {};
            glGetProgramInfoLog(effectProgram_, sizeof(log) - 1, nullptr, log);
            std::cerr << "effect shader link failed: " << log << "\n";
            glDeleteProgram(effectProgram_);
            effectProgram_ = 0;
            return;
        }
        effectTex_ = glGetUniformLocation(effectProgram_, "u_tex");
        effectWhirl_ = glGetUniformLocation(effectProgram_, "u_whirl");
        effectFish_ = glGetUniformLocation(effectProgram_, "u_fisheye");
        effectColor_ = glGetUniformLocation(effectProgram_, "u_color");
        effectBright_ = glGetUniformLocation(effectProgram_, "u_brightness");
        effectGhost_ = glGetUniformLocation(effectProgram_, "u_ghost");
        effectHasWhirl_ = glGetUniformLocation(effectProgram_, "u_hasWhirl");
        effectHasFish_ = glGetUniformLocation(effectProgram_, "u_hasFish");
        effectHasColor_ = glGetUniformLocation(effectProgram_, "u_hasColor");
        effectHasBright_ = glGetUniformLocation(effectProgram_, "u_hasBright");
    }

    void createFontAtlas() {
        constexpr int cw = 6, ch = 8, cols = 16, rows = 6;
        constexpr int W = cols * cw, H = rows * ch;
        std::vector<unsigned char> data((size_t)W * H * 4, 0);
        for (int code = 32; code <= 126; code++) {
            int idx = code - 32, cellX = idx % cols, cellY = idx / cols;
            for (int col = 0; col < 5; col++) {
                unsigned char bits = kFont5x7[idx][col];
                for (int row = 0; row < 8; row++) {
                    if (!(bits & (1u << row))) continue;
                    // Uploaded rows start at the bottom, so write top-down
                    // glyph rows into reversed memory rows.
                    int px = cellX * cw + col;
                    int py = H - 1 - (cellY * ch + row);
                    size_t p = ((size_t)py * W + px) * 4;
                    data[p] = data[p + 1] = data[p + 2] = data[p + 3] = 255;
                }
            }
        }
        glGenTextures(1, &fontTexture_);
        glBindTexture(GL_TEXTURE_2D, fontTexture_);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, W, H, 0, GL_RGBA, GL_UNSIGNED_BYTE, data.data());
    }

    // Draw 5x7 UI text with the top-left corner at (x, yTop) in stage units.
    void drawText(double x, double yTop, const std::string& text, double scale,
                  double r, double g, double b, double a) {
        if (!fontTexture_) return;
        glEnable(GL_TEXTURE_2D);
        glBindTexture(GL_TEXTURE_2D, fontTexture_);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        glColor4d(r, g, b, a);
        constexpr double atlasW = 96.0, atlasH = 48.0;
        double cx = x, cy = yTop;
        for (unsigned char raw : text) {
            if (raw == '\n') { cx = x; cy -= 10.0 * scale; continue; }
            int code = raw;
            if (code < 32 || code > 126) code = '?';
            int idx = code - 32, cellX = idx % 16, cellY = idx / 16;
            double u0 = cellX * 6.0 / atlasW, u1 = (cellX * 6.0 + 5.0) / atlasW;
            double vTop = (atlasH - cellY * 8.0) / atlasH;
            double vBottom = (atlasH - cellY * 8.0 - 8.0) / atlasH;
            double w = 5.0 * scale, h = 8.0 * scale;
            glBegin(GL_QUADS);
            glTexCoord2d(u0, vTop); glVertex2d(cx, cy);
            glTexCoord2d(u1, vTop); glVertex2d(cx + w, cy);
            glTexCoord2d(u1, vBottom); glVertex2d(cx + w, cy - h);
            glTexCoord2d(u0, vBottom); glVertex2d(cx, cy - h);
            glEnd();
            cx += 6.0 * scale;
        }
    }

public:
    void setClipboard(const std::string& text) {
        SDL_SetClipboardText(text.c_str());
    }

    std::string getClipboard() const {
        char* text = SDL_GetClipboardText();
        std::string out = text ? text : "";
        if (text) SDL_free(text);
        return out;
    }

    void fillRect(double l, double b, double r, double t,
                  double cr, double cg, double cb, double ca) {
        glDisable(GL_TEXTURE_2D);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        glColor4d(cr, cg, cb, ca);
        glBegin(GL_QUADS);
        glVertex2d(l, b); glVertex2d(r, b);
        glVertex2d(r, t); glVertex2d(l, t);
        glEnd();
        glEnable(GL_TEXTURE_2D);
    }

    void strokeRect(double l, double b, double r, double t,
                    double cr, double cg, double cb, double ca) {
        glDisable(GL_TEXTURE_2D);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        glColor4d(cr, cg, cb, ca);
        glBegin(GL_LINE_LOOP);
        glVertex2d(l, b); glVertex2d(r, b);
        glVertex2d(r, t); glVertex2d(l, t);
        glEnd();
        glEnable(GL_TEXTURE_2D);
    }

    void drawAskOverlay(const std::string& question, const std::string& input) {
        double scale = stageW_ >= 600 ? 2.0 : 1.5;
        size_t perLine = (size_t)std::max(20.0, (stageW_ - 24.0) / (6.0 * scale));
        std::vector<std::string> lines;
        std::string cur;
        for (char ch : question) {
            if (ch == '\n' || cur.size() >= perLine) {
                lines.push_back(cur);
                cur.clear();
                if (ch == '\n') continue;
            }
            cur += ch;
        }
        lines.push_back(cur);
        if (lines.size() > 4) {
            lines.resize(4);
            if (lines[3].size() > 3) lines[3] = lines[3].substr(0, lines[3].size() - 3) + "...";
        }
        double rowH = 10.0 * scale;
        double boxH = (lines.size() + 1) * rowH + 12.0;
        double left = -stageW_ / 2.0, right = stageW_ / 2.0;
        double bottom = -stageH_ / 2.0, top = bottom + boxH;

        glDisable(GL_TEXTURE_2D);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        glColor4f(0, 0, 0, 0.78f);
        glBegin(GL_QUADS);
        glVertex2d(left, top); glVertex2d(right, top);
        glVertex2d(right, bottom); glVertex2d(left, bottom);
        glEnd();
        glColor4f(0.9f, 0.9f, 0.9f, 1);
        glBegin(GL_LINES);
        glVertex2d(left, top); glVertex2d(right, top);
        glEnd();

        double y = top - 8.0;
        for (const std::string& line : lines) {
            drawText(left + 8.0, y, line, scale, 1, 1, 1, 1);
            y -= rowH;
        }
        std::string shown = input;
        if (shown.size() > perLine) shown = shown.substr(shown.size() - perLine);
        drawText(left + 8.0, y, "> " + shown + "_", scale, 0.75, 1.0, 0.75, 1);
        glEnable(GL_TEXTURE_2D);
    }

private:
    static std::vector<unsigned char> decodeBase64(const std::string& in) {
        static const std::string alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        std::vector<unsigned char> out;
        out.reserve(in.size() * 3 / 4);
        unsigned int accum = 0;
        int bits = 0;
        for (unsigned char c : in) {
            if (c == '=') break;
            size_t d = alphabet.find((char)c);
            if (d == std::string::npos) continue;
            accum = (accum << 6) | (unsigned int)d;
            bits += 6;
            if (bits >= 8) {
                bits -= 8;
                out.push_back((unsigned char)((accum >> bits) & 0xff));
            }
        }
        return out;
    }

    GLuint textureFor(const CostumeData& c) {
        auto it = textures_.find(&c);
        if (it != textures_.end()) return it->second;
        if (c.width <= 0 || c.height <= 0 || c.rgbaBase64.empty()) return 0;
        size_t expected = (size_t)c.width * (size_t)c.height * 4;
        std::vector<unsigned char> compressed = decodeBase64(c.rgbaBase64);
        std::vector<unsigned char> pixels(expected);
        uLongf outputSize = (uLongf)expected;
        if (uncompress(pixels.data(), &outputSize, compressed.data(), (uLong)compressed.size()) != Z_OK ||
            outputSize != expected)
            return 0;
        GLuint tex = 0;
        glGenTextures(1, &tex);
        glBindTexture(GL_TEXTURE_2D, tex);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        // GL_CLAMP samples the default border color at the edge and produces a
        // visible rectangle around otherwise-transparent costume pixels.
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        float sr = 0, sg = 0, sb = 0;
        bool seen = false, solid = true;
        for (size_t p = 0; p < pixels.size(); p += 4) {
            if (pixels[p + 3] == 0) continue;
            float r0 = pixels[p] / 255.0f, g0 = pixels[p + 1] / 255.0f, b0 = pixels[p + 2] / 255.0f;
            if (!seen) { sr = r0; sg = g0; sb = b0; seen = true; }
            else if (std::abs(r0 - sr) > 1e-4f || std::abs(g0 - sg) > 1e-4f ||
                     std::abs(b0 - sb) > 1e-4f) { solid = false; break; }
        }
        solidColour_[&c] = {sr, sg, sb, (seen && solid) ? 1.0f : 0.0f};
        // Store premultiplied alpha to avoid dark/gray fringes on filtered costume edges.
        for (size_t p = 0; p < pixels.size(); p += 4) {
            unsigned a = pixels[p + 3];
            pixels[p] = (unsigned char)((pixels[p] * a + 127) / 255);
            pixels[p + 1] = (unsigned char)((pixels[p + 1] * a + 127) / 255);
            pixels[p + 2] = (unsigned char)((pixels[p + 2] * a + 127) / 255);
        }
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, c.width, c.height, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
        textures_[&c] = tex;
        return tex;
    }

    // White RGB silhouette with the original alpha mask, used for Scratch's
    // colour effect.  Keeping it separate lets us use normal straight-alpha
    // modulation instead of GL_COMBINE, which some drivers mishandle.
    GLuint tintTextureFor(const CostumeData& c) {
        auto it = tintTextures_.find(&c);
        if (it != tintTextures_.end()) return it->second;
        if (c.width <= 0 || c.height <= 0 || c.rgbaBase64.empty()) return 0;
        size_t expected = (size_t)c.width * (size_t)c.height * 4;
        std::vector<unsigned char> compressed = decodeBase64(c.rgbaBase64);
        std::vector<unsigned char> pixels(expected);
        uLongf outputSize = (uLongf)expected;
        if (uncompress(pixels.data(), &outputSize, compressed.data(), (uLong)compressed.size()) != Z_OK ||
            outputSize != expected)
            return 0;
        for (size_t p = 0; p < pixels.size(); p += 4) {
            pixels[p] = pixels[p + 1] = pixels[p + 2] = 255;
        }
        GLuint tex = 0;
        glGenTextures(1, &tex);
        glBindTexture(GL_TEXTURE_2D, tex);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, c.width, c.height, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
        tintTextures_[&c] = tex;
        return tex;
    }

    void drawBackdrop(const Target* stage) {
        if (!stage || stage->def->costumes.empty()) {
            glDisable(GL_TEXTURE_2D);
            glColor3f(1, 1, 1);
            glBegin(GL_QUADS);
            glVertex2f(-stageW_ / 2.0f, -stageH_ / 2.0f);
            glVertex2f(stageW_ / 2.0f, -stageH_ / 2.0f);
            glVertex2f(stageW_ / 2.0f, stageH_ / 2.0f);
            glVertex2f(-stageW_ / 2.0f, stageH_ / 2.0f);
            glEnd();
            glEnable(GL_TEXTURE_2D);
            return;
        }
        int i = std::max(0, std::min((int)stage->def->costumes.size() - 1, stage->costume));
        const CostumeData& c = stage->def->costumes[(size_t)i];
        GLuint tex = textureFor(c);
        if (!tex) return;
        glBindTexture(GL_TEXTURE_2D, tex);
        glColor4f(1, 1, 1, 1);
        glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
        float hw = stageW_ / 2.0f, hh = stageH_ / 2.0f;
        glBegin(GL_QUADS);
        glTexCoord2f(0, 0); glVertex2f(-hw, hh);
        glTexCoord2f(1, 0); glVertex2f(hw, hh);
        glTexCoord2f(1, 1); glVertex2f(hw, -hh);
        glTexCoord2f(0, 1); glVertex2f(-hw, -hh);
        glEnd();
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    }

    // Scratch's colour effect is a hue rotation in HSV space, followed by a
    // brightness offset.  For a flat-colour costume the result is a single
    // colour, so the fixed-function pipeline can tint the texture exactly.
    static void effectColour(double r, double g, double b, double colourEffect,
                             double brightness, double& outR, double& outG, double& outB) {
        double mx = std::max(r, std::max(g, b));
        double mn = std::min(r, std::min(g, b));
        double chroma = mx - mn;
        double h = 0, s = mx > 0 ? chroma / mx : 0, v = mx;
        if (chroma > 0) {
            if (mx == r) h = std::fmod((g - b) / chroma, 6.0) / 6.0;
            else if (mx == g) h = ((b - r) / chroma + 2.0) / 6.0;
            else h = ((r - g) / chroma + 4.0) / 6.0;
            if (h < 0) h += 1.0;
        }
        if (v < 0.055) { h = 0; s = 1; v = 0.055; }
        else if (s < 0.09) { h = 0; s = 0.09; }
        double shift = colourEffect / 200.0;
        if (!std::isfinite(shift)) {
            // The shader's clamp(NaN) collapses the hue conversion to a grey
            // of value*(1-saturation).
            outR = outG = outB = v * (1.0 - s);
        } else {
            shift = std::fmod(shift, 1.0);
            double hh = h + shift;
            if (hh >= 1.0) hh -= 1.0;
            if (hh < 0.0) hh += 1.0;
            hsvToRgb(hh * 360.0, s, v, outR, outG, outB);
        }
        double br = std::max(-100.0, std::min(brightness, 100.0)) / 100.0;
        outR = std::max(0.0, std::min(1.0, outR + br));
        outG = std::max(0.0, std::min(1.0, outG + br));
        outB = std::max(0.0, std::min(1.0, outB + br));
    }

    // CPU fallback for drivers without GLSL.  Matches scratch-render's
    // texture-coordinate transform exactly, but is evaluated on a grid.
    static void warpUV(double u, double v, double whirl, double fisheye,
                       double& ou, double& ov) {
        if (whirl != 0.0) {
            double ox = u - 0.5, oy = v - 0.5;
            double mag = std::sqrt(ox * ox + oy * oy);
            double factor = std::max(1.0 - mag / 0.5, 0.0);
            double a = whirl * factor * factor;
            double cs = std::cos(a), sn = std::sin(a);
            u = 0.5 + ox * cs + oy * sn;
            v = 0.5 - ox * sn + oy * cs;
        }
        if (fisheye != 0.0) {
            double x = (u - 0.5) / 0.5, y = (v - 0.5) / 0.5;
            double len = std::sqrt(x * x + y * y);
            if (len > 1e-12) {
                double r = std::pow(std::min(len, 1.0), fisheye) * std::max(1.0, len);
                u = 0.5 + (r * x / len) * 0.5;
                v = 0.5 + (r * y / len) * 0.5;
            }
        }
        ou = u; ov = v;
    }

    void drawTarget(const Target& t, bool stamp = false) {
        if (t.def->costumes.empty()) return;
        int i = std::max(0, std::min((int)t.def->costumes.size() - 1, t.costume));
        const CostumeData& c = t.def->costumes[(size_t)i];
        GLuint tex = textureFor(c);
        if (!tex) return;

        double res = c.resolution > 0 ? c.resolution : 1.0;
        double cx = c.hasCenter ? c.cx : c.width / (2.0 * res);
        double cy = c.hasCenter ? c.cy : c.height / (2.0 * res);
        double w = c.width / res, h = c.height / res;
        double ghost = t.effects.size() > 6 ? t.effects[6] : 0;
        float alpha = (float)std::max(0.0, std::min(1.0, (100.0 - ghost) / 100.0));
        double colourEffect = t.effects.size() > 0 ? t.effects[0] : 0;
        double brightness = t.effects.size() > 5 ? t.effects[5] : 0;
        double whirl = t.effects.size() > 2 ? t.effects[2] : 0;
        double fisheye = t.effects.size() > 1 ? t.effects[1] : 0;
        bool finiteEffects = std::isfinite(colourEffect) && std::isfinite(brightness) &&
                             std::isfinite(whirl) && std::isfinite(fisheye);
        bool shapeWarp = (whirl != 0.0 || fisheye != 0.0) && w > 0 && h > 0 && finiteEffects;
        // The GPU path reproduces scratch-render's sprite shader exactly: whirl
        // and fisheye are per-fragment texture-coordinate warps, so even the
        // extreme values used by triangle-stamp projects are seamless.  It also
        // handles colour/brightness on non-solid textures (e.g. text glyphs).
        bool shaderEffects = effectProgram_ != 0 && finiteEffects &&
            (shapeWarp || colourEffect != 0.0 || brightness != 0.0);
        float tr = 1, tg = 1, tb = 1;
        bool useTint = false;
        auto solid = solidColour_.find(&c);
        if (!shaderEffects && solid != solidColour_.end() && solid->second[3] > 0.5f &&
            (colourEffect != 0.0 || brightness != 0.0)) {
            double rr, gg, bb;
            effectColour(solid->second[0], solid->second[1], solid->second[2],
                         colourEffect, brightness, rr, gg, bb);
            tr = (float)rr; tg = (float)gg; tb = (float)bb;
            useTint = true;
        }
        glPushMatrix();
        glTranslated(t.x, t.y, 0);
        glRotated(90.0 - t.dir, 0, 0, 1);
        double sx = t.size / 100.0;
        if (t.rottype == 2 && t.dir < 0) sx = -sx;
        glScaled(sx, t.size / 100.0, 1);
        if (stamp && stampOverlap_ > 0) {
            double sw = std::fabs(w * sx);
            double sh = std::fabs(h * (t.size / 100.0));
            if (sw > 1e-9 && sh > 1e-9)
                glScaled((sw + 2.0 * stampOverlap_) / sw,
                         (sh + 2.0 * stampOverlap_) / sh, 1.0);
        }
        if (useTint) {
            GLuint white = tintTextureFor(c);
            if (white) tex = white;
            else useTint = false;
        }
        glBindTexture(GL_TEXTURE_2D, tex);
        if (shaderEffects) {
            glUseProgram(effectProgram_);
            glUniform1i(effectTex_, 0);
            glUniform1f(effectWhirl_, (float)(-whirl * PI / 180.0));
            glUniform1f(effectFish_, (float)std::max(0.0, (fisheye + 100.0) / 100.0));
            glUniform1f(effectColor_, (float)std::fmod(colourEffect / 200.0, 1.0));
            glUniform1f(effectBright_, (float)(std::max(-100.0, std::min(brightness, 100.0)) / 100.0));
            glUniform1f(effectGhost_, alpha);
            glUniform1f(effectHasWhirl_, shapeWarp && whirl != 0.0 ? 1.0f : 0.0f);
            glUniform1f(effectHasFish_, shapeWarp && fisheye != 0.0 ? 1.0f : 0.0f);
            glUniform1f(effectHasColor_, colourEffect != 0.0 ? 1.0f : 0.0f);
            glUniform1f(effectHasBright_, brightness != 0.0 ? 1.0f : 0.0f);
            // The shader applies ghost itself, matching scratch-render.
            glColor4f(1, 1, 1, 1);
            glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
        } else if (useTint) {
            // White silhouette + straight alpha: modulate it with the effect
            // colour.  This preserves the glyph's transparent pixels.
            glColor4f(tr, tg, tb, alpha);
            glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        } else {
            // Costume textures are premultiplied when uploaded. Ghost scales
            // RGB and alpha together before premultiplied blending.
            glColor4f(alpha, alpha, alpha, alpha);
            glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
        }
        // rotationCenterY is measured from the top edge. In Scratch's local
        // y-up space the top is +cy and the bottom is -(h-cy).
        double uWhirl = -whirl * PI / 180.0;
        double uFish = std::max(0.0, (fisheye + 100.0) / 100.0);
        bool cpuWarp = shapeWarp && !shaderEffects;
        int grid = cpuWarp ? 12 : 1;
        int n = grid + 1;
        std::vector<double> warpU, warpV;
        if (cpuWarp) {
            warpU.resize((size_t)n * n);
            warpV.resize((size_t)n * n);
            for (int gy = 0; gy < n; gy++)
                for (int gx = 0; gx < n; gx++)
                    warpUV((double)gx / grid, (double)gy / grid, uWhirl, uFish,
                           warpU[(size_t)gy * n + gx], warpV[(size_t)gy * n + gx]);
        }
        glBegin(GL_QUADS);
        for (int gy = 0; gy < grid; gy++) {
            for (int gx = 0; gx < grid; gx++) {
                double u0 = (double)gx / grid, u1 = (double)(gx + 1) / grid;
                double v0 = (double)gy / grid, v1 = (double)(gy + 1) / grid;
                double tu0 = u0, tv0 = v0, tu1 = u1, tv1 = v0;
                double tu2 = u1, tv2 = v1, tu3 = u0, tv3 = v1;
                if (cpuWarp) {
                    tu0 = warpU[(size_t)gy * n + gx];       tv0 = warpV[(size_t)gy * n + gx];
                    tu1 = warpU[(size_t)gy * n + gx + 1];   tv1 = warpV[(size_t)gy * n + gx + 1];
                    tu2 = warpU[(size_t)(gy + 1) * n + gx + 1]; tv2 = warpV[(size_t)(gy + 1) * n + gx + 1];
                    tu3 = warpU[(size_t)(gy + 1) * n + gx]; tv3 = warpV[(size_t)(gy + 1) * n + gx];
                }
                glTexCoord2d(tu0, tv0); glVertex2d(-cx + w * u0, cy - h * v0);
                glTexCoord2d(tu1, tv1); glVertex2d(-cx + w * u1, cy - h * v0);
                glTexCoord2d(tu2, tv2); glVertex2d(-cx + w * u1, cy - h * v1);
                glTexCoord2d(tu3, tv3); glVertex2d(-cx + w * u0, cy - h * v1);
            }
        }
        glEnd();
        if (shaderEffects) glUseProgram(0);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        glPopMatrix();
    }

    void drawPenSurface() {
        flushPen();
        leavePenFbo();
        if (!penTexture_) return;
        glBindTexture(GL_TEXTURE_2D, penTexture_);
        glColor4f(1, 1, 1, 1);
        glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
        float hw = stageW_ / 2.0f, hh = stageH_ / 2.0f;
        glBegin(GL_QUADS);
        glTexCoord2f(0, 1); glVertex2f(-hw, hh);
        glTexCoord2f(1, 1); glVertex2f(hw, hh);
        glTexCoord2f(1, 0); glVertex2f(hw, -hh);
        glTexCoord2f(0, 0); glVertex2f(-hw, -hh);
        glEnd();
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    }
};
#endif

// A suspend point.  `redraw` marks a non-warp loop iteration, which is what makes
// the vanilla VM stop stepping after one pass per frame.
struct Tick {
    Runtime* rt = nullptr;
    bool suspend = true;
    bool redraw = false;
    bool waitFrame = false;

    bool await_ready() const noexcept { return !suspend; }
    void await_suspend(std::coroutine_handle<> h) const noexcept;
    void await_resume() const noexcept {}
};

// ===========================================================================
// Runtime
// ===========================================================================

class Runtime {
public:
    // ---- configuration ----
    bool turbo = false;
    bool warpAll = false;
    bool dump = false;
    bool benchmarkProject = false;   // set by the Scratch Benchmark codegen
    bool stats = false;
    bool printSay = false;
#ifdef SCRATCHCPP_GRAPHICS
    bool graphicsEnabled = true;      // graphics build: window by default
#else
    bool graphicsEnabled = false;     // headless build
#endif
    bool greenFlagOnStart = true;
    bool noInput = false;
    double frameInterval = 1.0 / 60.0;
    double maxSeconds = -1;
    long long maxFrames = -1;
    // TurboWarp allows custom stage sizes.  Defaults to Scratch's 480x360;
    // run() infers a widescreen size from full-stage backdrop costumes unless
    // --stage-size was given.
    double stageWidth = 480, stageHeight = 360;
    bool stageSizeSet = false;
    std::vector<std::string> initialKeys;
    double initialMouseX = 0, initialMouseY = 0;
    bool initialMouseDown = false;
    bool pointerLock = false;         // --pointerlock: relative mouse look
    bool stampTriangles = true;       // --no-stamp-triangles: force pen fallback
    double stampOverlap = 0.0;        // --stamp-overlap: optional seam overlap

    // ---- project ----
    std::vector<const SpriteDef*> sprites;
    std::vector<MonitorState> monitors;
    std::vector<Value> globals;
    std::vector<List> globalLists;
    const SpriteDef* stageDef = nullptr;
    std::vector<std::unique_ptr<Target>> targets;
    Target* stage = nullptr;

    // ---- threads ----
    std::vector<std::unique_ptr<Thread>> threads;
    std::unordered_map<std::uint64_t, Thread*> live;
    Thread* current = nullptr;
    std::uint64_t nextThreadId = 1;
    bool redrawRequested = false;

    // ---- input / state ----
    double mouseX = 0, mouseY = 0;
    bool mouseDown = false;
    bool paused = false;
    int draggingMonitor = -1;
    double pointerDX = 0, pointerDY = 0;   // accumulated movement this frame
    std::set<std::string> keys;
    std::string answer;
    std::string language = "en";
    bool askActive = false, askDone = false;
    std::string askQuestion, askInput;
    std::string toast;
    double toastUntil = 0;
    bool settingsOpen = false;
    int settingsSelected = 0;

    // ---- clocks ----
    std::chrono::steady_clock::time_point startClock{};
    double timerStart = 0;
    double frameNow = 0;      // Runtime.currentMSecs: sampled once per step
    double hatNow = 0;        // what edge hats see (previous step's sample)

    // ---- random ----
    std::mt19937_64 rng{std::random_device{}()};

#ifdef SCRATCHCPP_GRAPHICS
    std::unique_ptr<Graphics> graphics;
#endif

    // ---- stats ----
    long long frames = 0, passes = 0, startedThreads = 0, clonesMade = 0;
    int cloneCount = 0;

    // ---- setup ----
    void initProject() {
        targets.clear();
        threads.clear();
        live.clear();
        monitors.clear();
        globals.clear();
        globalLists.clear();
        stage = nullptr;
        stageDef = nullptr;
        cloneCount = 0;

        const SpriteDef* st = nullptr;
        for (const SpriteDef* d : sprites)
            if (d->isStage) st = d;
        if (!st) throw std::runtime_error("project has no stage");
        stageDef = st;

        for (const VarInit& v : st->vars)
            globals.push_back(v.name == "Stamp_Triangles_" ? stampTrianglesValue(v.init) : v.init);
        for (const ListInit& l : st->lists)
            globalLists.push_back(decodeListInit(l.encodedItems, l.itemCount));

        auto stg = makeTarget(st);
        stage = stg.get();
        targets.push_back(std::move(stg));

        std::vector<const SpriteDef*> order;
        for (const SpriteDef* d : sprites)
            if (!d->isStage) order.push_back(d);
        std::stable_sort(order.begin(), order.end(),
                         [](const SpriteDef* a, const SpriteDef* b) { return a->layer < b->layer; });
        for (const SpriteDef* d : order) targets.push_back(makeTarget(d));
    }

    std::unique_ptr<Target> makeTarget(const SpriteDef* d) {
        auto t = std::make_unique<Target>();
        t->def = d;
        if (!d->isStage) {
            t->vars.reserve(d->vars.size());
            for (const VarInit& v : d->vars)
                t->vars.push_back(v.name == "Stamp_Triangles_" ? stampTrianglesValue(v.init) : v.init);
            t->lists.reserve(d->lists.size());
            for (const ListInit& l : d->lists)
                t->lists.push_back(decodeListInit(l.encodedItems, l.itemCount));
        }
        int nc = (int)d->costumes.size();
        t->costume = nc > 0 ? std::max(0, std::min(nc - 1, d->costume)) : 0;
        t->volume = d->volume;
        t->x = d->x;
        t->y = d->y;
        t->dir = d->dir;
        t->size = d->size;
        t->visible = d->visible;
        t->draggable = d->draggable;
        t->rottype = d->rottype;
        t->effects.assign(7, 0.0);
        t->soundEffects.assign(2, 0.0);
        t->edgeState.assign(d->scripts.size(), 0);
        return t;
    }

    Value stampTrianglesValue(const Value& v) const {
        // The fast path relies on extreme fisheye/whirl values.  With the GPU
        // effect shader this is exact; without it the pen rasterizer is the
        // correct (much slower) fallback.
        return stampTriangles ? v : Value::num(0);
    }

    void setStampTrianglesFlag(bool on) {
        stampTriangles = on;
        Value v = Value::num(on ? 1 : 0);
        for (size_t i = 0; i < stageDef->vars.size() && i < globals.size(); i++)
            if (stageDef->vars[i].name == "Stamp_Triangles_") globals[i] = v;
        for (const auto& up : targets) {
            Target* t = up.get();
            for (size_t i = 0; i < t->def->vars.size() && i < t->vars.size(); i++)
                if (t->def->vars[i].name == "Stamp_Triangles_") t->vars[i] = v;
        }
    }

    void forceStampTrianglesOff() { setStampTrianglesFlag(false); }

    void addMonitor(const SpriteDef* owner, bool global, int index, bool isList,
                    const std::string& original, const std::string& mode,
                    double x, double y, bool visible,
                    double minValue, double maxValue, bool discrete,
                    double widthValue, double heightValue) {
        MonitorState m;
        m.owner = owner; m.global = global; m.index = index; m.isList = isList;
        m.original = original;
        m.mode = mode; m.x = x; m.y = y; m.width = widthValue; m.height = heightValue;
        m.visible = visible;
        m.sliderMin = minValue; m.sliderMax = maxValue; m.isDiscrete = discrete;
        monitors.push_back(std::move(m));
    }

    void setMonitorVisible(const SpriteDef* owner, bool global, int index,
                           bool isList, bool visible) {
        for (MonitorState& m : monitors)
            if (m.global == global && m.index == index && m.isList == isList &&
                (global || m.owner == owner))
                m.visible = visible;
    }

    Target* monitorTarget(const MonitorState& m) const {
        if (m.global) return nullptr;
        for (auto& up : targets)
            if (up->def == m.owner && !up->isClone) return up.get();
        return nullptr;
    }

    List* monitorList(const MonitorState& m) {
        if (m.global)
            return m.index >= 0 && (size_t)m.index < globalLists.size() ? &globalLists[(size_t)m.index] : nullptr;
        Target* t = monitorTarget(m);
        if (!t || m.index < 0 || (size_t)m.index >= t->lists.size()) return nullptr;
        return &t->lists[(size_t)m.index];
    }

    Value monitorValue(const MonitorState& m) const {
        if (m.isList) return Value();
        if (m.global)
            return m.index >= 0 && (size_t)m.index < globals.size() ? globals[(size_t)m.index] : Value();
        Target* t = monitorTarget(m);
        if (!t || m.index < 0 || (size_t)m.index >= t->vars.size()) return Value();
        return t->vars[(size_t)m.index];
    }

    void setMonitorValue(const MonitorState& m, const Value& v) {
        if (m.isList) return;
        if (m.global) {
            if (m.index >= 0 && (size_t)m.index < globals.size()) globals[(size_t)m.index] = v;
            return;
        }
        Target* t = monitorTarget(m);
        if (t && m.index >= 0 && (size_t)m.index < t->vars.size()) t->vars[(size_t)m.index] = v;
    }

    // ---- clock ----
    double nowSeconds() const {
        return std::chrono::duration<double>(std::chrono::steady_clock::now() - startClock).count();
    }
    double timerValue() const { return frameNow - timerStart; }       // timer reporter
    double hatTimerValue() const { return hatNow - timerStart; }      // whenGreater predicate
    void resetTimer() { timerStart = frameNow; }

    Tick tick() { return Tick{this, true, false, false}; }
    bool interrupted() const { return gInterrupted != 0; }
    Tick redrawTick() { return Tick{this, true, true, false}; }
    Tick frameTick() { return Tick{this, true, false, true}; }   // wait for the next frame

    bool warpSliceExpired() {
        if (!current) return false;
        double now = nowSeconds();
        if (now - current->warpSliceStart < 0.5) return false;
        current->warpSliceStart = now;
        return true;
    }

    bool isRecursive(int procId) const {
        if (!current) return false;
        return std::find(current->procStack.begin(), current->procStack.end(), procId) !=
               current->procStack.end();
    }
    Tick loopTick() {
        // Let Ctrl-C break out of even a "run without screen refresh" loop.
        if (gInterrupted && current) current->stopped = true;
        if ((current && current->warp) || warpAll) {
            if (warpSliceExpired()) return Tick{this, true, false, false};
            return Tick{this, false, false, false};
        }
        return Tick{this, true, true, false};
    }

    // ---- list access ----
    int listIndex(const Value& idx, size_t len, bool acceptAll) {
        double n;
        if (idx.k == Value::KText) {
            std::string s = lowerAscii(idx.asString());
            if (s == "last") n = (double)len;
            else if (s == "random" || s == "any") {
                if (len < 1) return -1;
                n = 1.0 + std::floor(randomDouble() * (double)len);
            } else {
                n = idx.asNumber();
            }
        } else {
            n = idx.asNumber();
        }
        n = std::floor(n);
        if (acceptAll && n == 0.0) n = (double)len + 1.0;
        if (!(n >= 1.0 && n <= (double)len + (acceptAll ? 1.0 : 0.0))) return -1;
        return (int)n;
    }

    static int listIndexNum(double n, size_t len, bool acceptAll = false) {
        n = std::floor(n);
        if (acceptAll && n == 0.0) n = (double)len + 1.0;
        if (!(n >= 1.0 && n <= (double)len + (acceptAll ? 1.0 : 0.0))) return -1;
        return (int)n;
    }

    double listItemNum(const List& l, double idx) {
        int i = listIndexNum(idx, l.size());
        if (i < 0) return 0.0;
        size_t k = (size_t)(i - 1);
        return l.numeric ? l.nums[k] : l.vals[k].asNumber();
    }

    void listReplace(List& l, double idx, const Value& item) {
        int i = listIndexNum(idx, l.size());
        if (i < 0) return;
        l.set((size_t)(i - 1), item);
    }

    void listInsert(List& l, double idx, const Value& item) {
        int i = listIndexNum(idx, l.size() + 1);
        if (i < 0) return;
        l.insertAt((size_t)(i - 1), item);
    }

    void listDelete(List& l, double idx) {
        int i = listIndexNum(idx, l.size(), true);
        if (i < 0 || (size_t)i > l.size()) return;
        l.eraseAt((size_t)(i - 1));
    }

    // scratch-vm's runtime has no list-size cap (the editor UI is what warns at
    // 200,000 items).  Large projects such as Minecraft's save queues and the
    // Linux-on-Scratch RAM image rely on lists far beyond that.
    void listAdd(List& l, const Value& item) { l.append(item); }
    double listLength(const List& l) { return (double)l.size(); }

    void listDelete(List& l, const Value& idx) {
        if (idx.k == Value::KText && lowerAscii(idx.asString()) == "all") {
            l.clear();
            return;
        }
        int i = listIndex(idx, l.size(), true);
        if (i < 0 || (size_t)i > l.size()) return;
        l.eraseAt((size_t)(i - 1));
    }

    void listClear(List& l) { l.clear(); }

    void listInsert(List& l, const Value& idx, const Value& item) {
        int i = listIndex(idx, l.size() + 1, false);
        if (i < 0) return;
        l.insertAt((size_t)(i - 1), item);
    }

    void listReplace(List& l, const Value& idx, const Value& item) {
        int i = listIndex(idx, l.size(), false);
        if (i < 0) return;
        l.set((size_t)(i - 1), item);
    }

    Value listItem(const List& l, const Value& idx) {
        int i = listIndex(idx, l.size(), false);
        if (i < 0) return Value::text("");
        return l.item((size_t)(i - 1));
    }

    // Numeric context fast path: avoids constructing a Value for every
    // arithmetic use of a list item.  Out-of-range items behave like "" -> 0.
    double listItemNum(const List& l, const Value& idx) {
        int i = listIndex(idx, l.size(), false);
        if (i < 0) return 0.0;
        size_t k = (size_t)(i - 1);
        return l.numeric ? l.nums[k] : l.vals[k].asNumber();
    }

    Value listIndexOf(const List& l, const Value& item) {
        if (!l.numeric && item.k == Value::KText && item.s && textIsAscii(*item.s) &&
            std::isnan(parseNumber(item.s->value))) {
            l.ensureTextLookup();
            if (l.textLookupUsable) {
                auto it = l.textLookup.find(lowerAscii(item.s->value));
                return Value::num(it == l.textLookup.end() ? 0.0 : (double)(it->second + 1));
            }
        }
        if (l.numeric && item.k == Value::KNum && !std::isnan(item.n)) {
            for (size_t i = 0; i < l.nums.size(); i++)
                if (l.nums[i] == item.n) return Value::num((double)(i + 1));
            return Value::num(0);
        }
        for (size_t i = 0; i < l.size(); i++)
            if (compareValues(l.item(i), item) == 0) return Value::num((double)(i + 1));
        return Value::num(0);
    }

    Value listContains(const List& l, const Value& item) {
        return Value::boolean(listIndexOfValue(l, item) != 0);
    }

    int listIndexOfValue(const List& l, const Value& item) {
        if (!l.numeric && item.k == Value::KText && item.s && textIsAscii(*item.s) &&
            std::isnan(parseNumber(item.s->value))) {
            l.ensureTextLookup();
            if (l.textLookupUsable) {
                auto it = l.textLookup.find(lowerAscii(item.s->value));
                return it == l.textLookup.end() ? 0 : it->second + 1;
            }
        }
        if (l.numeric && item.k == Value::KNum && !std::isnan(item.n)) {
            for (size_t i = 0; i < l.nums.size(); i++)
                if (l.nums[i] == item.n) return (int)i + 1;
            return 0;
        }
        for (size_t i = 0; i < l.size(); i++)
            if (compareValues(l.item(i), item) == 0) return (int)i + 1;
        return 0;
    }

    Value listContents(const List& l) {
        // scratch-vm: all items single-character strings -> no separator, otherwise
        // a space.  (The visual monitor is a separate code path.)
        bool allSingleLetters = true;
        for (size_t i = 0; i < l.size(); i++) {
            Value v = l.item(i);
            if (!(v.k == Value::KText && utf16Length(v.asString()) == 1)) {
                allSingleLetters = false;
                break;
            }
        }
        char sep = allSingleLetters ? '\0' : ' ';
        std::string out;
        for (size_t i = 0; i < l.size(); i++) {
            if (i && sep) out += sep;
            out += l.item(i).asString();
        }
        return Value::text(out);
    }

    // ---- random ----
    double randomDouble() {
        return std::uniform_real_distribution<double>(0.0, 1.0)(rng);
    }

    Value random(const Value& from, const Value& to) {
        double lo = from.asNumber(), hi = to.asNumber();
        if (std::isnan(lo) || std::isnan(hi)) return Value::num(std::nan(""));
        if (lo > hi) std::swap(lo, hi);
        if (lo == hi) return Value::num(lo);
        if (isIntValue(from) && isIntValue(to)) {
            double span = (hi + 1.0) - lo;
            return Value::num(lo + std::floor(randomDouble() * span));
        }
        return Value::num((randomDouble() * (hi - lo)) + lo);
    }

    // ---- targets ----
    Target* findSprite(const std::string& name) const {
        for (const auto& up : targets) {
            Target* t = up.get();
            if (!t->deleted && !t->def->isStage && !t->isClone && t->def->name == name) return t;
        }
        for (const auto& up : targets) {
            Target* t = up.get();
            if (!t->deleted && !t->def->isStage && t->def->name == name) return t;
        }
        return nullptr;
    }

    std::string costumeName(const Target* t, int idx) const {
        if (!t || idx < 0 || (size_t)idx >= t->def->costumes.size()) return "";
        return t->def->costumes[(size_t)idx].name;
    }

    Value costumeReporter(Target* t, const Value& menu) {
        if (lowerAscii(menu.asString()) == "name") return Value::text(costumeName(t, t->costume));
        return Value::num((double)t->costume + 1);
    }

    Value backdropReporter(const Value& menu) {
        if (lowerAscii(menu.asString()) == "name") return Value::text(costumeName(stage, stage->costume));
        return Value::num((double)stage->costume + 1);
    }

    const SoundInit* findSound(const SpriteDef* d, const Value& menu) const {
        if (d->sounds.empty()) return nullptr;
        std::string name = menu.asString();
        for (const SoundInit& s : d->sounds)
            if (s.name == name) return &s;
        // scratch-vm then treats the string as a 1-indexed sound number.
        char* end = nullptr;
        long long n = std::strtoll(name.c_str(), &end, 10);
        if (end == name.c_str()) return nullptr;         // no leading integer
        double w = wrapClampDouble((double)n - 1.0, 0, (double)d->sounds.size() - 1.0);
        return &d->sounds[(size_t)w];
    }

    double soundDuration(const Target* t, const Value& menu) const {
        const SoundInit* s = findSound(t->def, menu);
        if (!s || s->rate <= 0 || s->samples <= 0) return 0;
        double dur = s->samples / s->rate;
        // scratch-audio's PitchEffect: effect 120 = one octave (rate x2).
        double pitch = t->soundEffects.empty() ? 0.0 : t->soundEffects[0];
        if (pitch != 0) dur /= std::pow(2.0, pitch / 120.0);
        return dur;
    }

    // ---- threads ----
    Thread* addThread(Task&& task, Target* t, const ScriptDef* sd) {
        auto th = std::make_unique<Thread>(std::move(task), t, sd);
        th->id = nextThreadId++;
        Thread* p = th.get();
        live[p->id] = p;
        threads.push_back(std::move(th));
        startedThreads++;
        return p;
    }

    static bool hatRestarts(HatKind k) {
        // scratch-vm's getHats() metadata.
        return k == HatKind::Flag || k == HatKind::Click ||
               k == HatKind::Backdrop || k == HatKind::Broadcast;
    }

    // Create/restart one hat thread.  Returns null when a non-restarting hat is
    // already running (scratch-vm gives up in that case).
    Thread* startOneHat(Target* t, const ScriptDef& sd) {
        int existing = -1;
        for (size_t i = 0; i < threads.size(); i++) {
            Thread* th = threads[i].get();
            if (th->target == t && th->script == &sd && !th->done && !th->stopped) { existing = (int)i; break; }
        }
        bool restart = hatRestarts(sd.kind);
        if (existing >= 0 && !restart) return nullptr;

        if (existing >= 0 && restart) {
            Thread* old = threads[(size_t)existing].get();
            if (old == current) {
                // A script re-broadcast a message that restarts itself.  The old
                // frame is still on the C++ stack, so let it finish this step and
                // add the fresh one; cleanup removes the old thread.
                old->stopped = true;
                return addThread(sd.fn(*this, t), t, &sd);
            }
            old->stopped = true;
            cancelThread(old);
            live.erase(old->id);
            auto th = std::make_unique<Thread>(sd.fn(*this, t), t, &sd);
            th->id = nextThreadId++;
            Thread* p = th.get();
            live[p->id] = p;
            threads[(size_t)existing] = std::move(th);
            startedThreads++;
            return p;
        }

        return addThread(sd.fn(*this, t), t, &sd);
    }

    std::vector<std::uint64_t> startHats(HatKind kind, const std::string& arg = "", Target* only = nullptr) {
        std::vector<std::uint64_t> ids;
        // scratch-vm keeps executableTargets back-to-front and iterates them in
        // reverse, so the frontmost sprite's hats start first and the stage last.
        for (size_t ti = targets.size(); ti-- > 0;) {
            Target* t = targets[ti].get();
            if (t->deleted) continue;
            if (only && t != only) continue;
            for (const ScriptDef& sd : t->def->scripts) {
                if (sd.kind != kind) continue;
                if (sd.arg && (kind == HatKind::Key || kind == HatKind::Backdrop || kind == HatKind::Broadcast)) {
                    // scratch-vm compares these fields after toUpperCase().
                    if (lowerAscii(arg) != lowerAscii(sd.arg)) continue;
                }
                if (Thread* th = startOneHat(t, sd)) ids.push_back(th->id);
            }
        }
        return ids;
    }

    bool anyAlive(const std::vector<std::uint64_t>& ids) const {
        for (std::uint64_t id : ids) {
            auto it = live.find(id);
            if (it != live.end() && !it->second->done && !it->second->stopped) return true;
        }
        return false;
    }

    void cancelThread(Thread* th) {
        if (!th || th->done) return;
        if (!th->started) {
            th->done = true;          // never ran; Task's destructor will free it
            return;
        }
        Thread* saved = current;
        current = th;
        long long guard = 0;
        while (!th->task.done() && guard++ < 100000) {
            th->resumeHandle.resume();
        }
        current = saved;
        if (th->task.done()) th->done = true;
    }

    void stopAll() {
        if (current) current->stopped = true;
        for (auto& up : targets) {
            clearEffects(up.get());
            clearSoundEffects(up.get());
        }
        for (auto& up : threads) {
            if (up.get() == current) continue;
            if (!up->stopped) {
                up->stopped = true;
                cancelThread(up.get());
            }
        }
        for (auto& up : targets)
            if (up->isClone) markDelete(up.get());
        stopSounds();
    }

    void stopOther(Target* self) {
        for (auto& up : threads) {
            if (up.get() == current) continue;
            if (up->target == self && !up->stopped) {
                up->stopped = true;
                cancelThread(up.get());
            }
        }
    }

    bool deleteClone(Target* t) {
        if (!t || !t->isClone) return false;
        markDelete(t);
        if (current) current->stopped = true;
        return true;
    }

    void markDelete(Target* t) {
        if (!t || !t->isClone || t->deleted) return;
        t->deleted = true;
        t->soundEpoch++;
        if (cloneCount > 0) cloneCount--;
        for (auto& up : threads) {
            if (up->target == t && up.get() != current && !up->stopped) {
                up->stopped = true;
                cancelThread(up.get());
            }
        }
    }

    void createClone(Target* self, const Value& which) {
        std::string name = which.asString();
        Target* src = name == "_myself_" ? self : findSprite(name);
        if (!src || src->def->isStage) return;
        if (cloneCount >= 300) return;
        auto c = std::make_unique<Target>(*src);
        c->isClone = true;
        c->deleted = false;
        // scratch-vm copies _edgeActivatedHatValues, effects and variables, but a
        // fresh target starts at volume 100 and with no bubble.
        c->volume = 100;
        c->soundEnd = 0;
        c->bubbleSet = false;
        c->bubbleThink = false;
        c->bubble.clear();
        c->bubbleUsage = 0;
        Target* cp = c.get();
        auto at = std::find_if(targets.begin(), targets.end(),
                               [&](const std::unique_ptr<Target>& p) { return p.get() == src; });
        if (at == targets.end()) targets.push_back(std::move(c));
        else targets.insert(at, std::move(c));       // behind the original
        cloneCount++;
        clonesMade++;
        startHats(HatKind::Clone, "", cp);
    }

    // ---- hats ----
    void greenFlag() {
        stopAll();
        resetTimer();
#ifdef SCRATCHCPP_GRAPHICS
        if (graphicsEnabled && graphics) graphics->clearPen();
#endif
        for (auto& up : targets) {
            std::fill(up->edgeState.begin(), up->edgeState.end(), (unsigned char)0);
            clearEffects(up.get());
            clearSoundEffects(up.get());
        }
        startHats(HatKind::Flag);
    }

    void pressKey(std::string key) {
        key = lowerAscii(key);
        keys.insert(key);
        startHats(HatKind::Key, key);
        startHats(HatKind::Key, "any");
    }

    void releaseKey(std::string key) { keys.erase(lowerAscii(std::move(key))); }

    bool keyPressed(const Value& key) const {
        std::string k = lowerAscii(key.asString());
        if (k == "any") return !keys.empty();
        return keys.count(k) != 0;
    }

#ifdef SCRATCHCPP_GRAPHICS
    bool targetAtPoint(const Target* t, double x, double y) const {
        if (!t || t->deleted || t->def->isStage || !t->visible || t->def->costumes.empty()) return false;
        int i = std::max(0, std::min((int)t->def->costumes.size() - 1, t->costume));
        const CostumeData& c = t->def->costumes[(size_t)i];
        double res = c.resolution > 0 ? c.resolution : 1.0;
        double cx = c.hasCenter ? c.cx : c.width / (2.0 * res);
        double cy = c.hasCenter ? c.cy : c.height / (2.0 * res);
        double w = c.width / res * t->size / 100.0;
        double h = c.height / res * t->size / 100.0;
        return x >= t->x - cx * t->size / 100.0 &&
               x <= t->x + (c.width / res - cx) * t->size / 100.0 &&
               y >= t->y - (c.height / res - cy) * t->size / 100.0 &&
               y <= t->y + cy * t->size / 100.0 && w > 0 && h > 0;
    }

    void handleGraphicsEvents() {
        if (!graphics) return;
        for (const GraphicsEvent& e : graphics->pollEvents()) {
            switch (e.kind) {
                case GraphicsEvent::Quit:
                    gInterrupted = 1;
                    break;
                case GraphicsEvent::KeyDown:
                    if (e.key == "f5") {
                        settingsOpen = false;
                        restartGreenFlag();
                        break;
                    }
                    if (e.key == "f6") {
                        settingsOpen = false;
                        paused = !paused;
                        toast = paused ? "Paused (F6 to resume)" : "Resumed";
                        toastUntil = nowSeconds() + 1.5;
                        break;
                    }
                    if (e.key == "f7") {
                        settingsOpen = false;
                        stopAll();
                        toast = "Stopped (F5 to restart)";
                        toastUntil = nowSeconds() + 2.0;
                        break;
                    }
                    if (e.key == "f8" || e.key == "f10") {
                        settingsOpen = !settingsOpen;
                        settingsSelected = 0;
                        break;
                    }
                    if (settingsOpen) {
                        if (e.key == "escape") {
                            settingsOpen = false;
                        } else if (e.key == "up arrow") {
                            settingsSelected = (settingsSelected + kSettingsCount - 1) % kSettingsCount;
                        } else if (e.key == "down arrow") {
                            settingsSelected = (settingsSelected + 1) % kSettingsCount;
                        } else if (e.key == "enter" || e.key == "space") {
                            toggleSetting(settingsSelected);
                        }
                        break;
                    }
                    if (e.ctrl && e.key == "c") copyListMonitorAt(mouseX, mouseY);
                    if (askActive && e.ctrl && e.key == "v") {
                        std::string pasted = graphics ? graphics->getClipboard() : std::string();
                        for (char c : pasted)
                            if (c != '\r' && c != '\n' && (unsigned char)c >= 32) askInput += c;
                        if (askInput.size() > 2000000) askInput.resize(2000000);
                    } else if (askActive) {
                        if (e.key == "enter" || e.key == "keypad enter") askDone = true;
                        else if (e.key == "backspace" && !askInput.empty()) {
                            while (!askInput.empty() && ((unsigned char)askInput.back() & 0xC0) == 0x80)
                                askInput.pop_back();
                            if (!askInput.empty()) askInput.pop_back();
                        }
                    }
                    pressKey(e.key);
                    break;
                case GraphicsEvent::KeyUp:
                    releaseKey(e.key);
                    break;
                case GraphicsEvent::TextInput:
                    if (askActive) {
                        for (char c : e.key)
                            if ((unsigned char)c >= 32 && c != 127) askInput += c;
                        if (askInput.size() > 2000000) askInput.resize(2000000);
                    }
                    break;
                case GraphicsEvent::MouseMove:
                    if (pointerLock) {
                        pointerDX += e.x;
                        pointerDY += e.y;
                        mouseX = pointerDX;
                        mouseY = pointerDY;
                    } else {
                        mouseX = e.x;
                        mouseY = e.y;
                    }
                    if (settingsOpen) {
                        int row = settingsRowAt(mouseX, mouseY);
                        if (row >= 0) settingsSelected = row;
                        break;
                    }
                    if (draggingMonitor >= 0 && mouseDown)
                        setSliderFromMouse(draggingMonitor, mouseX);
                    break;
                case GraphicsEvent::MouseDown: {
                    if (e.hasPosition) {
                        mouseX = e.x;
                        mouseY = e.y;
                    }
                    if (settingsOpen) {
                        int row = settingsRowAt(mouseX, mouseY);
                        if (row >= 0) {
                            settingsSelected = row;
                            toggleSetting(row);
                        } else {
                            settingsOpen = false;
                        }
                        break;
                    }
                    mouseDown = true;
                    if ((e.button == 1 || e.button == 3) && e.hasPosition &&
                        copyListMonitorAt(mouseX, mouseY))
                        break;
                    int sliderIndex = -1;
                    if (monitorSliderHit(sliderIndex, mouseX, mouseY)) {
                        draggingMonitor = sliderIndex;
                        setSliderFromMouse(sliderIndex, mouseX);
                        break;
                    }
                    bool hit = false;
                    for (size_t i = targets.size(); i-- > 1;) {
                        Target* t = targets[i].get();
                        if (targetAtPoint(t, mouseX, mouseY)) {
                            startHats(HatKind::Click, "", t);
                            hit = true;
                            break;
                        }
                    }
                    if (!hit && stage) startHats(HatKind::Click, "", stage);
                    break;
                }
                case GraphicsEvent::MouseUp:
                    if (e.hasPosition) {
                        mouseX = e.x;
                        mouseY = e.y;
                    }
                    if (settingsOpen) break;
                    if (draggingMonitor >= 0) {
                        setSliderFromMouse(draggingMonitor, mouseX);
                        draggingMonitor = -1;
                    }
                    mouseDown = false;
                    break;
            }
        }
    }
#endif

    double monitorScale() const { return stageWidth >= 600 ? 1.6 : 1.5; }
    double monitorSliderWidth() const { return 124; }

    std::string monitorText(std::string s, size_t maxLen = 24) const {
        if (s.size() > maxLen) s = s.substr(0, maxLen - 3) + "...";
        return s;
    }

    struct MonitorBox { double l, b, r, t; };
    MonitorBox monitorBox(const MonitorState& m) {
        double scale = monitorScale();
        MonitorBox box{};
        box.l = -halfStageWidth() + m.x;
        box.t = halfStageHeight() - m.y;
        if (m.width > 0 && m.height > 0) {
            box.r = box.l + m.width;
            box.b = box.t - m.height;
            return box;
        }
        if (m.mode == "slider") {
            box.r = box.l + monitorSliderWidth();
            box.b = box.t - 48;
        } else if (m.mode == "large") {
            std::string v = monitorText(monitorValue(m).asString(), 18);
            box.r = box.l + std::max(60.0, 16.0 + v.size() * 6.0 * 2.0);
            box.b = box.t - 34;
        } else if (m.isList) {
            List* list = monitorList(m);
            size_t lines = list ? std::min<size_t>(10, list->size()) : 0;
            box.r = box.l + 210;
            box.b = box.t - (24.0 + lines * 9.0 * scale);
        } else {
            std::string label = monitorText(m.original, 18);
            std::string v = monitorText(monitorValue(m).asString(), 18);
            box.r = box.l + std::max(84.0, 16.0 + (label.size() + 1 + v.size()) * 6.0 * scale);
            box.b = box.t - (8.0 * scale + 12.0);
        }
        return box;
    }

    void drawMonitors() {
#ifdef SCRATCHCPP_GRAPHICS
        if (!graphicsEnabled || !graphics) return;
        double scale = monitorScale();
        for (const MonitorState& m : monitors) {
            if (!m.visible) continue;
            MonitorBox box = monitorBox(m);
            graphics->fillRect(box.l, box.b, box.r, box.t, 0.08, 0.08, 0.10, 0.82);
            graphics->strokeRect(box.l, box.b, box.r, box.t, 0.55, 0.55, 0.62, 0.9);
            if (m.mode == "slider") {
                std::string label = monitorText(m.original, 14);
                std::string v = monitorText(monitorValue(m).asString(), 10);
                graphics->drawText(box.l + 7, box.t - 9, label, scale, 1, 1, 1, 1);
                graphics->drawText(box.r - 7 - v.size() * 6.0 * scale, box.t - 9, v,
                                   scale, 1.0, 0.82, 0.35, 1);
                double barL = box.l + 9, barR = box.r - 9, barY = box.b + 12;
                graphics->fillRect(barL, barY - 3, barR, barY + 3, 0.28, 0.28, 0.32, 1);
                double lo = m.sliderMin, hi = m.sliderMax;
                double value = monitorValue(m).asNumber();
                double frac = hi != lo ? (value - lo) / (hi - lo) : 0;
                frac = std::max(0.0, std::min(1.0, frac));
                double knob = barL + frac * (barR - barL);
                graphics->fillRect(barL, barY - 3, knob, barY + 3, 1.0, 0.55, 0.12, 1);
                graphics->fillRect(knob - 4, barY - 8, knob + 4, barY + 8, 0.95, 0.95, 0.95, 1);
                graphics->strokeRect(knob - 4, barY - 8, knob + 4, barY + 8, 0.1, 0.1, 0.1, 1);
            } else if (m.isList) {
                List* list = monitorList(m);
                graphics->drawText(box.l + 7, box.t - 8, monitorText(m.original, 26),
                                   scale, 1, 1, 1, 1);
                double y = box.t - 8 - 10.0 * scale;
                double lineH = 9.0 * scale;
                size_t maxLines = (size_t)std::max(1.0, (box.t - box.b - 24.0) / lineH);
                size_t maxChars = (size_t)std::max(8.0, (box.r - box.l - 14.0) / (6.0 * scale));
                if (list) {
                    for (size_t i = 0; i < list->size() && i < maxLines; i++) {
                        graphics->drawText(box.l + 7, y, monitorText(list->item(i).asString(), maxChars),
                                           scale, 0.88, 0.88, 0.9, 1);
                        y -= lineH;
                    }
                }
            } else if (m.mode == "large") {
                std::string v = monitorText(monitorValue(m).asString(), 18);
                graphics->drawText(box.l + 8, box.t - 8, v, 2.0, 1.0, 0.58, 0.12, 1);
            } else {
                std::string label = monitorText(m.original, 18);
                std::string v = monitorText(monitorValue(m).asString(), 18);
                graphics->drawText(box.l + 8, box.t - 7, label, scale, 1, 1, 1, 1);
                double x = box.l + 8 + (label.size() + 1) * 6.0 * scale;
                graphics->drawText(x, box.t - 7, v, scale, 1.0, 0.82, 0.35, 1);
            }
        }
#endif
    }

    // Right-clicking a list monitor copies all of its items, mirroring the
    // "export list" workflow that save-code projects expect.
    bool copyListMonitorAt(double mx, double my) {
#ifdef SCRATCHCPP_GRAPHICS
        if (!graphicsEnabled || !graphics) return false;
        for (size_t i = monitors.size(); i-- > 0;) {
            MonitorState& m = monitors[i];
            if (!m.visible || !m.isList) continue;
            MonitorBox box = monitorBox(m);
            if (mx < box.l || mx > box.r || my < box.b || my > box.t) continue;
            List* list = monitorList(m);
            std::string text;
            if (list) {
                for (size_t k = 0; k < list->size(); k++) {
                    if (k) text += "\n";
                    text += list->item(k).asString();
                }
            }
            graphics->setClipboard(text);
            toast = "List copied to clipboard";
            toastUntil = nowSeconds() + 2.0;
            return true;
        }
#else
        (void)mx; (void)my;
#endif
        return false;
    }

    static constexpr int kSettingsCount = 3;

    void settingsPanel(double& l, double& t, double& r, double& b) const {
        double w = std::min(stageWidth - 40.0, 440.0);
        double h = 206.0;
        l = -w / 2.0;
        r = l + w;
        t = halfStageHeight() - 16.0;
        b = t - h;
    }

    int settingsRowAt(double x, double y) const {
        double l, t, r, b;
        settingsPanel(l, t, r, b);
        if (x < l || x > r || y < b || y > t) return -1;
        double top = t - 58.0;
        for (int i = 0; i < kSettingsCount; i++) {
            double rowTop = top - i * 38.0;
            if (y <= rowTop + 4.0 && y >= rowTop - 30.0) return i;
        }
        return -1;
    }

    void toggleSetting(int i) {
#ifdef SCRATCHCPP_GRAPHICS
        if (i == 0) {
            pointerLock = !pointerLock;
            if (graphics) graphics->setPointerLock(pointerLock);
            toast = pointerLock ? "Pointer lock: on" : "Pointer lock: off";
            toastUntil = nowSeconds() + 1.5;
        } else if (i == 1) {
            if (!graphics || !graphics->effectsAvailable()) {
                toast = "Effect shader unavailable";
                toastUntil = nowSeconds() + 2.0;
            } else {
                setStampTrianglesFlag(!stampTriangles);
                toast = stampTriangles ? "Stamp triangles: on" : "Stamp triangles: off";
                toastUntil = nowSeconds() + 1.5;
            }
        } else {
            settingsOpen = false;
        }
#else
        (void)i;
        settingsOpen = false;
#endif
    }

    void drawSettingsOverlay() {
#ifdef SCRATCHCPP_GRAPHICS
        if (!graphicsEnabled || !graphics || !settingsOpen) return;
        double l, t, r, b;
        settingsPanel(l, t, r, b);
        graphics->fillRect(l, b, r, t, 0.06, 0.07, 0.10, 0.96);
        graphics->strokeRect(l, b, r, t, 0.65, 0.68, 0.75, 1.0);
        graphics->drawText(l + 14, t - 26, "Settings", 2.2, 1, 1, 1, 1);

        auto row = [&](int i) -> std::pair<double, double> {
            double top = t - 58.0 - i * 38.0;
            return {top, top - 30.0};
        };
        std::string labels[kSettingsCount] = {
            std::string("Pointer lock: ") + (pointerLock ? "ON" : "OFF"),
            std::string("Stamp triangles: ") + (stampTriangles ? "ON" : "OFF"),
            "Close"
        };
        for (int i = 0; i < kSettingsCount; i++) {
            auto [rt, rb] = row(i);
            if (i == settingsSelected)
                graphics->fillRect(l + 8, rb, r - 8, rt + 2, 0.22, 0.32, 0.52, 0.95);
            graphics->drawText(l + 20, rt - 8, labels[i], 1.55, 1, 1, 1, 1);
        }
        graphics->drawText(l + 14, b + 16, "Up/Down select   Enter toggle   F8/Esc close",
                           1.25, 0.8, 0.82, 0.88, 1);
#endif
    }

    void drawToast() {
#ifdef SCRATCHCPP_GRAPHICS
        if (!graphicsEnabled || !graphics || toast.empty() || nowSeconds() > toastUntil) return;
        double scale = monitorScale();
        double w = toast.size() * 6.0 * scale + 16.0;
        double h = 8.0 * scale + 10.0;
        double l = -w / 2.0, t = halfStageHeight() - 6.0, b = t - h;
        graphics->fillRect(l, b, l + w, t, 0.05, 0.05, 0.07, 0.9);
        graphics->strokeRect(l, b, l + w, t, 0.6, 0.6, 0.65, 0.9);
        graphics->drawText(l + 8, t - 6, toast, scale, 1, 1, 1, 1);
#endif
    }

    void drawPauseOverlay() {
#ifdef SCRATCHCPP_GRAPHICS
        if (!graphicsEnabled || !graphics) return;
        double hw = halfStageWidth(), hh = halfStageHeight();
        graphics->fillRect(-hw, -hh, hw, hh, 0, 0, 0, 0.55);
        double scale = stageWidth >= 600 ? 3.0 : 2.5;
        std::string title = "PAUSED";
        graphics->drawText(-title.size() * 6.0 * scale / 2.0, 20.0, title,
                           scale, 1, 1, 1, 1);
        std::string hint = "F5 restart    F6 resume    F7 stop";
        graphics->drawText(-hint.size() * 6.0 * 1.5 / 2.0, -20.0, hint,
                           1.5, 0.9, 0.9, 0.9, 1);
#endif
    }

    void restartGreenFlag() {
        stopAll();
        threads.clear();
        live.clear();
        for (auto it = targets.begin(); it != targets.end();) {
            if ((*it)->isClone || (*it)->deleted) it = targets.erase(it);
            else ++it;
        }
        cloneCount = 0;
        draggingMonitor = -1;
        greenFlag();
        toast = "Green flag";
        toastUntil = nowSeconds() + 1.5;
    }

    bool monitorSliderHit(int& index, double mx, double my) const {
        for (size_t i = monitors.size(); i-- > 0;) {
            const MonitorState& m = monitors[i];
            if (!m.visible || m.mode != "slider") continue;
            double scale = stageWidth >= 600 ? 1.6 : 1.5;
            (void)scale;
            double l = -stageWidth / 2.0 + m.x;
            double t = stageHeight / 2.0 - m.y;
            double r = l + monitorSliderWidth(), b = t - 48;
            if (mx >= l && mx <= r && my >= b && my <= t) {
                index = (int)i;
                return true;
            }
        }
        return false;
    }

    void setSliderFromMouse(int index, double mx) {
        if (index < 0 || (size_t)index >= monitors.size()) return;
        MonitorState& m = monitors[(size_t)index];
        double l = -stageWidth / 2.0 + m.x;
        double r = l + monitorSliderWidth();
        double barL = l + 9, barR = r - 9;
        double frac = barR > barL ? (mx - barL) / (barR - barL) : 0;
        frac = std::max(0.0, std::min(1.0, frac));
        double v = m.sliderMin + frac * (m.sliderMax - m.sliderMin);
        if (m.isDiscrete) v = std::round(v);
        v = std::max(std::min(m.sliderMin, m.sliderMax), std::min(std::max(m.sliderMin, m.sliderMax), v));
        setMonitorValue(m, Value::num(v));
    }

    void pollHats() {
        for (size_t ti = targets.size(); ti-- > 0;) {
            Target* t = targets[ti].get();
            if (t->deleted) continue;
            for (size_t i = 0; i < t->def->scripts.size(); i++) {
                const ScriptDef& sd = t->def->scripts[i];
                if (!sd.poll) continue;
                bool on = sd.poll(*this, t);
                bool prev = t->edgeState[i] != 0;
                if (on && !prev) startOneHat(t, sd);
                t->edgeState[i] = on ? 1 : 0;
            }
        }
    }

    // ---- sensing / motion ----
    void randomEdgeXY(double& x, double& y) {
        int side = (int)(randomDouble() * 4.0);
        double hw = halfStageWidth(), hh = halfStageHeight();
        if (side == 0) { x = -hw; y = randomDouble() * stageHeight - hh; }
        else if (side == 1) { x = hw; y = randomDouble() * stageHeight - hh; }
        else if (side == 2) { x = randomDouble() * stageWidth - hw; y = hh; }
        else { x = randomDouble() * stageWidth - hw; y = -hh; }
    }

    bool resolveTargetXY(const Value& obj, double& x, double& y) {
        std::string s = obj.asString();
        if (s == "_mouse_") { x = mouseX; y = mouseY; return true; }
        if (s == "_random_") {
            x = std::floor(stageWidth * (randomDouble() - 0.5) + 0.5);
            y = std::floor(stageHeight * (randomDouble() - 0.5) + 0.5);
            return true;
        }
        if (s == "_edge_") { randomEdgeXY(x, y); return true; }
        Target* t = findSprite(s);
        if (!t) return false;
        x = t->x;
        y = t->y;
        return true;
    }

    Value distanceTo(Target* self, const Value& obj) {
        if (self->def->isStage) return Value::num(10000);
        double x, y;
        // Scratch reports 10000 when the menu target does not exist.  The mouse is
        // special: in a real browser it has a position even if no sprite is there.
        if (obj.asString() != "_mouse_" && !findSprite(obj.asString())) return Value::num(10000);
        if (!resolveTargetXY(obj, x, y)) return Value::num(10000);
        double dx = self->x - x, dy = self->y - y;
        return Value::num(std::sqrt(dx * dx + dy * dy));
    }

    struct TargetBounds { double left, right, bottom, top; bool valid; };

    // Costume bounds in stage coordinates.  Visibility is intentionally not
    // checked: Scratch's "touching edge?" uses the drawable bounds even for a
    // hidden sprite (Linux on Scratch depends on this while sizing the stage).
    TargetBounds boundsOf(const Target* t) const {
        if (!t || t->deleted) return {0, 0, 0, 0, false};
        double l, r, b, top;
        if (!relativeBounds(t, l, r, b, top)) return {0, 0, 0, 0, false};
        return {t->x + l, t->x + r, t->y + b, t->y + top, true};
    }

    // Bounding-box sensing uses only costume geometry, so it also works in
    // headless builds.  (Scratch would use exact silhouettes; the renderer
    // approximation here is deliberately geometric.)
    Value touching(Target* self, const Value& object) const {
        std::string name = object.asString();
        TargetBounds a = boundsOf(self);
        if (!a.valid) return Value::boolean(false);
        if (name == "_edge_")
            return Value::boolean(a.left < -halfStageWidth() || a.right > halfStageWidth() ||
                                  a.bottom < -halfStageHeight() || a.top > halfStageHeight());
        // The mouse test uses the drawable geometry even when hidden, matching
        // scratch-render's drawableTouching.  Sprite-to-sprite collisions, on
        // the other hand, ignore both hidden hitboxes and hidden candidates.
        if (name == "_mouse_")
            return Value::boolean(mouseX >= a.left && mouseX <= a.right &&
                                  mouseY >= a.bottom && mouseY <= a.top);
        if (!self->visible) return Value::boolean(false);
        Target* other = findSprite(name);
        if (!other) return Value::boolean(false);
        TargetBounds b = boundsOf(other);
        return Value::boolean(other->visible && b.valid &&
                              a.left <= b.right && a.right >= b.left &&
                              a.bottom <= b.top && a.top >= b.bottom);
    }

    void randomEdge(Target* t) {
        double x, y;
        randomEdgeXY(x, y);
        setXY(t, Value::num(x), Value::num(y));
    }

    void goTo(Target* self, const Value& v) {
        if (self->def->isStage) return;
        double x, y;
        if (resolveTargetXY(v, x, y)) setXY(self, Value::num(x), Value::num(y));
    }

    void pointTowards(Target* self, const Value& v) {
        if (self->def->isStage) return;
        if (v.asString() == "_random_") {
            setDirection(self, Value::num(std::floor(randomDouble() * 360.0 + 0.5) - 180.0));
            return;
        }
        double x, y;
        if (!resolveTargetXY(v, x, y)) return;
        double dx = x - self->x;
        double dy = y - self->y;
        double direction = 90.0 - (std::atan2(dy, dx) * 180.0 / PI);
        setDirection(self, Value::num(direction));
    }

    void move(Target* self, const Value& steps) {
        if (self->def->isStage) return;
        double d = steps.asNumber();
        double rad = self->dir * PI / 180.0;
        setXY(self, Value::num(self->x + d * std::sin(rad)),
              Value::num(self->y + d * std::cos(rad)));
    }

    void turn(Target* self, const Value& deg, bool right) {
        if (self->def->isStage) return;
        setDirection(self, Value::num(self->dir + (right ? deg.asNumber() : -deg.asNumber())));
    }

    void setDirection(Target* self, const Value& v) {
        if (self->def->isStage) return;
        double d = v.asNumber();
        if (!std::isfinite(d)) return;                 // scratch-vm ignores these
        self->dir = wrapDirection(d);
    }
    void penMoved(Target* self, double x0, double y0, double x1, double y1) {
#ifdef SCRATCHCPP_GRAPHICS
        if (graphicsEnabled && graphics && self->penDown)
            graphics->penLine(x0, y0, x1, y1, self->penSize,
                              self->penR, self->penG, self->penB, self->penA);
#else
        (void)self; (void)x0; (void)y0; (void)x1; (void)y1;
#endif
    }

    // Bounds of the current costume relative to the sprite's position.  Unlike
    // boundsOf() this does not require the sprite to be visible, because
    // scratch-vm fences invisible sprites too.
    bool relativeBounds(const Target* t, double& left, double& right,
                        double& bottom, double& top) const {
        if (!t || !t->def || t->def->costumes.empty()) return false;
        int i = std::max(0, std::min((int)t->def->costumes.size() - 1, t->costume));
        const CostumeData& c = t->def->costumes[(size_t)i];
        if (c.width <= 0 || c.height <= 0) {
            // Scratch treats a 0x0 costume as a point at the sprite position.
            // Projects use this to probe the stage bounds without drawing.
            left = right = bottom = top = 0;
            return true;
        }
        double res = c.resolution > 0 ? c.resolution : 1.0;
        double w = c.width / res, h = c.height / res;
        double cx = c.hasCenter ? c.cx : w * 0.5;
        double cy = c.hasCenter ? c.cy : h * 0.5;
        double sx = t->size / 100.0;
        double x0 = -cx * sx, x1 = (w - cx) * sx;
        double y0 = -(h - cy) * sx, y1 = cy * sx;
        left = std::min(x0, x1); right = std::max(x0, x1);
        bottom = std::min(y0, y1); top = std::max(y0, y1);
        if (t->rottype == 3) {
            double a = (90.0 - t->dir) * PI / 180.0;
            double cs = std::cos(a), sn = std::sin(a);
            double xs[4] = {x0, x1, x1, x0};
            double ys[4] = {y0, y0, y1, y1};
            left = bottom = std::numeric_limits<double>::infinity();
            right = top = -left;
            for (int k = 0; k < 4; k++) {
                double x = xs[k] * cs - ys[k] * sn;
                double y = xs[k] * sn + ys[k] * cs;
                left = std::min(left, x); right = std::max(right, x);
                bottom = std::min(bottom, y); top = std::max(top, y);
            }
        }
        return true;
    }

    // scratch-vm's RenderedTarget.setXY fences every position change through
    // scratch-render.  At least min(15, half the costume's smaller dimension)
    // pixels must stay on stage.  Without this, `go to x: Infinity y: Infinity`
    // stays at Infinity instead of being clamped to the stage edge, which
    // breaks projects that use it to detect the stage size (Linux on Scratch).
    void fenceXY(const Target* self, double& x, double& y) const {
        double l, r, b, t;
        if (!relativeBounds(self, l, r, b, t)) return;
        double inset = std::floor(std::min(r - l, t - b) / 2.0);
        double margin = std::min(15.0, inset);
        double sx = halfStageWidth() - margin;
        double sy = halfStageHeight() - margin;
        // Scratch tests the moved drawable's absolute edges against the
        // fences: (current + relative) + (target - current) = relative + target.
        // Using dx here instead of the target was wrong when a sprite moved
        // across the stage (large UI/pen sprites were clamped to the far edge,
        // shearing Minecraft and the raytracer).
        if (r + x < -sx) x = std::ceil(-sx - r);
        else if (l + x > sx) x = std::floor(sx - l);
        if (t + y < -sy) y = std::ceil(-sy - t);
        else if (b + y > sy) y = std::floor(sy - b);
    }

    void setXY(Target* self, const Value& x, const Value& y) {
        if (self->def->isStage) return;
        double ox = self->x, oy = self->y;
        double nx = x.asNumber(), ny = y.asNumber();
        fenceXY(self, nx, ny);          // uses the current position as reference
        self->x = nx; self->y = ny;
        penMoved(self, ox, oy, self->x, self->y);
    }
    void changeX(Target* self, const Value& d) {
        if (!self->def->isStage) setXY(self, Value::num(self->x + d.asNumber()), Value::num(self->y));
    }
    void setX(Target* self, const Value& v) {
        if (!self->def->isStage) setXY(self, v, Value::num(self->y));
    }
    void changeY(Target* self, const Value& d) {
        if (!self->def->isStage) setXY(self, Value::num(self->x), Value::num(self->y + d.asNumber()));
    }
    void setY(Target* self, const Value& v) {
        if (!self->def->isStage) setXY(self, Value::num(self->x), v);
    }

    void bounce(Target* self) {
        if (self->def->isStage) return;
        double ox = self->x, oy = self->y;
        double hw = halfStageWidth(), hh = halfStageHeight();
        if (self->x < -hw) { self->x = -hw; self->dir = -self->dir; }
        else if (self->x > hw) { self->x = hw; self->dir = -self->dir; }
        if (self->y > hh) { self->y = hh; self->dir = 180.0 - self->dir; }
        else if (self->y < -hh) { self->y = -hh; self->dir = 180.0 - self->dir; }
        self->dir = wrapDirection(self->dir);
        penMoved(self, ox, oy, self->x, self->y);
    }

    void setRotationStyle(Target* self, const Value& v) {
        if (self->def->isStage) return;
        std::string s = v.asString();
        if (s == "all around" || s == "3") self->rottype = 3;
        else if (s == "left-right" || s == "2") self->rottype = 2;
        else if (s == "don't rotate" || s == "1") self->rottype = 1;
    }

    // ---- looks ----
    void say(Target* self, const Value& text, bool think) {
        self->bubble = text.asString();
        self->bubbleSet = true;
        self->bubbleThink = think;
        self->bubbleUsage++;
        if (printSay) {
            std::cout << (think ? "THINK " : "SAY ") << self->def->name << ": "
                      << self->bubble << std::endl;
        }
    }

    static double wrapClampDouble(double n, double min, double max) {
        double range = (max - min) + 1.0;
        return n - (std::floor((n - min) / range) * range);
    }

    void setCostumeIndex(Target* t, double index) {
        int n = (int)t->def->costumes.size();
        if (n <= 0) return;
        double rounded = std::floor(index + 0.5);      // JS Math.round
        if (!std::isfinite(rounded)) rounded = 0;
        int i = (int)wrapClampDouble(rounded, 0, n - 1);
        t->costume = std::max(0, std::min(n - 1, i));
    }

    // scratch-vm's _setCostume / _setBackdrop.  A number is always an index;
    // a string is a name, then a special menu value, then a numeric index.
    void setCostumeValue(Target* t, const Value& v, bool backdrop) {
        int n = (int)t->def->costumes.size();
        if (n <= 0) return;
        if (v.k == Value::KNum) {
            setCostumeIndex(t, v.n - 1.0);
            return;
        }
        std::string s = v.asString();
        auto& cache = t->def->costumeNames;
        if (cache.empty()) {
            for (int i = 0; i < n; i++)
                cache.emplace(t->def->costumes[(size_t)i].name, i);
        }
        auto it = cache.find(s);
        if (it != cache.end()) { t->costume = it->second; return; }

        if (s == "next costume" || s == "next backdrop") { setCostumeIndex(t, t->costume + 1.0); return; }
        if (s == "previous costume" || s == "previous backdrop") { setCostumeIndex(t, t->costume - 1.0); return; }
        if (backdrop && s == "random backdrop") {
            if (n > 1) {
                int pick = (int)(randomDouble() * (n - 1));
                if (pick >= t->costume) pick++;
                t->costume = pick;
            }
            return;
        }
        if (!backdrop && s == "random costume") {
            t->costume = (int)(randomDouble() * n);
            return;
        }
        double d = v.jsNumber();
        if (std::isnan(d) || trimJS(s).empty()) return;
        setCostumeIndex(t, d - 1.0);
    }

    void setCostume(Target* t, const Value& v) { setCostumeValue(t, v, false); }

    void nextCostume(Target* t) { setCostumeIndex(t, t->costume + 1.0); }

    std::vector<std::uint64_t> setBackdrop(const Value& v) {
        setCostumeValue(stage, v, true);
        // scratch-vm starts whenBackdrop hats every time, even when the backdrop
        // did not change.
        return startHats(HatKind::Backdrop, costumeName(stage, stage->costume));
    }

    std::vector<std::uint64_t> nextBackdrop() {
        if (stage->def->costumes.empty()) return {};
        setCostumeIndex(stage, stage->costume + 1.0);
        return startHats(HatKind::Backdrop, costumeName(stage, stage->costume));
    }

    static int effectIndex(const std::string& raw) {
        std::string s = lowerAscii(raw);
        if (s == "color") return 0;
        if (s == "fisheye") return 1;
        if (s == "whirl") return 2;
        if (s == "pixelate") return 3;
        if (s == "mosaic") return 4;
        if (s == "brightness") return 5;
        if (s == "ghost") return 6;
        return -1;
    }

    void setEffect(Target* t, const Value& effect, const Value& value) {
        int i = effectIndex(effect.asString());
        if (i < 0) return;
        double v = value.asNumber();
        if (i == 6) v = jsClamp(v, 0.0, 100.0);          // ghost
        else if (i == 5) v = jsClamp(v, -100.0, 100.0);  // brightness
        // color/fisheye/whirl/pixelate/mosaic are not clamped by scratch-vm
        if ((size_t)i < t->effects.size()) t->effects[(size_t)i] = v;
    }

    void changeEffect(Target* t, const Value& effect, const Value& delta) {
        int i = effectIndex(effect.asString());
        if (i < 0 || (size_t)i >= t->effects.size()) return;
        setEffect(t, effect, Value::num(t->effects[(size_t)i] + delta.asNumber()));
    }

    void clearEffects(Target* t) { std::fill(t->effects.begin(), t->effects.end(), 0.0); }

    // ---- pen extension state and GPU drawing ----
    void updatePenColor(Target* t) {
        hsvToRgb(t->penHue * 3.6, t->penSaturation / 100.0, t->penBrightness / 100.0,
                 t->penR, t->penG, t->penB);
        t->penA = 1.0 - std::max(0.0, std::min(100.0, t->penTransparency)) / 100.0;
    }

    void penClear() {
#ifdef SCRATCHCPP_GRAPHICS
        if (graphicsEnabled && graphics) graphics->clearPen();
#endif
    }

    void penStamp(Target* t) {
#ifdef SCRATCHCPP_GRAPHICS
        if (graphicsEnabled && graphics) graphics->penStamp(*t);
#else
        (void)t;
#endif
    }

    void penDownBlock(Target* t) { t->penDown = true; }
    void penUpBlock(Target* t) { t->penDown = false; }

    void penSetSize(Target* t, const Value& size) {
        double n = size.asNumber();
        if (!std::isfinite(n)) n = 1;
        t->penSize = std::max(1.0, std::min(1200.0, n));  // scratch3_pen PEN_SIZE_RANGE
    }

    void penSetColor(Target* t, const Value& color) {
        std::string s = color.asString();
        if (s.size() == 7 && s[0] == '#') {
            char* end = nullptr;
            unsigned long c = std::strtoul(s.c_str() + 1, &end, 16);
            if (end == s.c_str() + 7) {
                t->penR = ((c >> 16) & 255) / 255.0;
                t->penG = ((c >> 8) & 255) / 255.0;
                t->penB = (c & 255) / 255.0;
                // Keep the HSB state in sync for later parameter changes.
                double mx = std::max(t->penR, std::max(t->penG, t->penB));
                double mn = std::min(t->penR, std::min(t->penG, t->penB));
                double delta = mx - mn;
                double h = 0;
                if (delta != 0) {
                    if (mx == t->penR) h = 60.0 * std::fmod((t->penG - t->penB) / delta, 6.0);
                    else if (mx == t->penG) h = 60.0 * (((t->penB - t->penR) / delta) + 2.0);
                    else h = 60.0 * (((t->penR - t->penG) / delta) + 4.0);
                }
                if (h < 0) h += 360.0;
                t->penHue = h / 3.6;
                t->penSaturation = mx == 0 ? 0 : delta * 100.0 / mx;
                t->penBrightness = mx * 100.0;
                t->penTransparency = 0;
                t->penA = 1.0;
                return;
            }
        }
        // Scratch color reporters are also allowed to return a packed number.
        // scratch-vm treats it as 0xAARRGGBB; an alpha byte of zero means
        // "plain RGB, opaque", not transparent.  Minecraft's pen image
        // renderer packs per-pixel alpha into the high byte, so honoring it
        // is required for texture cut-outs and the block-selection outline.
        double raw = color.asNumber();
        if (std::isfinite(raw)) {
            uint32_t u = (uint32_t)(uint64_t)raw;
            unsigned a = (u >> 24) & 255u;
            if (a == 0) a = 255;
            t->penR = ((u >> 16) & 255u) / 255.0;
            t->penG = ((u >> 8) & 255u) / 255.0;
            t->penB = (u & 255u) / 255.0;
            t->penA = a / 255.0;
            t->penTransparency = 100.0 * (1.0 - t->penA);
            double mx = std::max(t->penR, std::max(t->penG, t->penB));
            double mn = std::min(t->penR, std::min(t->penG, t->penB));
            double delta = mx - mn;
            double h = 0;
            if (delta != 0) {
                if (mx == t->penR) h = 60.0 * std::fmod((t->penG - t->penB) / delta, 6.0);
                else if (mx == t->penG) h = 60.0 * (((t->penB - t->penR) / delta) + 2.0);
                else h = 60.0 * (((t->penR - t->penG) / delta) + 4.0);
            }
            if (h < 0) h += 360.0;
            t->penHue = h / 3.6;
            t->penSaturation = mx == 0 ? 0 : delta * 100.0 / mx;
            t->penBrightness = mx * 100.0;
        }
    }

    void penSetParam(Target* t, const Value& param, const Value& value, bool change) {
        std::string p = lowerAscii(param.asString());
        double v = value.asNumber();
        if (p == "color") {
            if (change) t->penHue += v;
            else t->penHue = v;
            t->penHue = std::fmod(t->penHue, 100.0);
            if (t->penHue < 0) t->penHue += 100.0;
        } else if (p == "saturation") {
            t->penSaturation = jsClamp(t->penSaturation + (change ? v : v - t->penSaturation), 0, 100);
        } else if (p == "brightness") {
            t->penBrightness = jsClamp(t->penBrightness + (change ? v : v - t->penBrightness), 0, 100);
        } else if (p == "transparency") {
            t->penTransparency = jsClamp(t->penTransparency + (change ? v : v - t->penTransparency), 0, 100);
        } else if (p == "hue") { // legacy spelling used by older projects
            t->penHue += change ? v : v - t->penHue;
            t->penHue = std::fmod(t->penHue, 100.0);
            if (t->penHue < 0) t->penHue += 100.0;
        }
        updatePenColor(t);
    }

    void penSetHue(Target* t, const Value& v, bool change) {
        penSetParam(t, Value::text("color"), v, change);
    }

    void penSetShade(Target* t, const Value& v, bool change) {
        double n = v.asNumber();
        t->penBrightness = jsClamp(t->penBrightness + (change ? n : n - t->penBrightness), 0, 100);
        updatePenColor(t);
    }

    void setSize(Target* t, const Value& v) {
        if (t->def->isStage) return;
        // TurboWarp with fencing disabled (the setting large 3D projects rely
        // on) imposes no upper size limit.  Minecraft's triangle-stamp path
        // sets sizes in the thousands of percent for faces near the camera; a
        // flat 1000% cap made those stamps too small and left triangular holes.
        double n = v.asNumber();
        if (!std::isfinite(n)) n = 0;
        t->size = std::min(std::max(0.0, n), 1.0e7);
    }

    void changeSize(Target* t, const Value& v) { setSize(t, Value::num(t->size + v.asNumber())); }

    void goToLayer(Target* t, const Value& where) {
        if (!t || t->def->isStage) return;
        auto it = std::find_if(targets.begin(), targets.end(),
                               [&](const std::unique_ptr<Target>& p) { return p.get() == t; });
        if (it == targets.end()) return;
        auto up = std::move(*it);
        targets.erase(it);
        if (lowerAscii(where.asString()) == "back") targets.insert(targets.begin() + 1, std::move(up));
        else targets.push_back(std::move(up));
    }

    void moveLayers(Target* t, const Value& dirV, const Value& nV) {
        if (!t || t->def->isStage) return;
        double raw = nV.asNumber();
        long long n = std::isnan(raw) ? 0 : (long long)std::floor(raw);
        if (n < 0) n = 0;
        bool forward = lowerAscii(dirV.asString()) == "forward";
        for (long long k = 0; k < n; k++) {
            auto it = std::find_if(targets.begin(), targets.end(),
                                   [&](const std::unique_ptr<Target>& p) { return p.get() == t; });
            if (it == targets.end()) return;
            size_t i = (size_t)(it - targets.begin());
            if (forward) {
                if (i + 1 < targets.size()) std::swap(targets[i], targets[i + 1]);
                else break;
            } else {
                if (i > 1) std::swap(targets[i], targets[i - 1]);
                else break;
            }
        }
    }

    // ---- sound ----
    void playSound(Target* t, const Value& name) {
        double d = soundDuration(t, name);
        t->soundEnd = nowSeconds() + d;
    }

    void stopSounds() {
        for (auto& up : targets) {
            up->soundEnd = 0;
            up->soundEpoch++;                     // interrupts play-until-done
        }
    }

    void setVolume(Target* t, const Value& v) {
        t->volume = jsClamp(v.asNumber(), 0.0, 100.0);
    }

    void changeVolume(Target* t, const Value& v) { setVolume(t, Value::num(t->volume + v.asNumber())); }

    void setSoundEffect(Target* t, const Value& effect, const Value& v) {
        std::string e = lowerAscii(effect.asString());
        int i = e == "pitch" ? 0 : e == "pan" ? 1 : -1;
        if (i < 0) return;
        t->soundEffects[(size_t)i] = i == 0 ? jsClamp(v.asNumber(), -360.0, 360.0)
                                            : jsClamp(v.asNumber(), -100.0, 100.0);
    }

    void changeSoundEffect(Target* t, const Value& effect, const Value& v) {
        std::string e = lowerAscii(effect.asString());
        int i = e == "pitch" ? 0 : e == "pan" ? 1 : -1;
        if (i < 0) return;
        setSoundEffect(t, effect, Value::num(t->soundEffects[(size_t)i] + v.asNumber()));
    }

    void clearSoundEffects(Target* t) { std::fill(t->soundEffects.begin(), t->soundEffects.end(), 0.0); }

    void setDragMode(Target* t, const Value& v) {
        if (t->def->isStage) return;
        t->draggable = lowerAscii(v.asString()) == "draggable";
    }

    // ---- events ----
    void broadcast(const Value& name) { startHats(HatKind::Broadcast, name.asString()); }

    // ---- sensing ----
    Value attrOf(Target* self, const Value& propV, const Value& objV) {
        (void)self;
        std::string prop = propV.asString();
        std::string obj = objV.asString();
        Target* t = (obj == "_stage_" || obj == "Stage") ? stage : findSprite(obj);
        if (!t) return Value::num(0);

        if (t->def->isStage) {
            if (prop == "background #" || prop == "backdrop #") return Value::num((double)t->costume + 1);
            if (prop == "backdrop name") return Value::text(costumeName(t, t->costume));
            if (prop == "volume") return Value::num(t->volume);
        } else {
            if (prop == "x position") return Value::num(t->x);
            if (prop == "y position") return Value::num(t->y);
            if (prop == "direction") return Value::num(t->dir);
            if (prop == "costume #") return Value::num((double)t->costume + 1);
            if (prop == "costume name") return Value::text(costumeName(t, t->costume));
            if (prop == "size") return Value::num(t->size);
            if (prop == "volume") return Value::num(t->volume);
        }

        // A scalar variable by its Scratch-visible name.  scratch-vm uses
        // lookupVariableByNameAndType(name, '', true), so this deliberately skips
        // lists and, for sprites, skips the stage's globals.
        if (t == stage) {
            for (size_t i = 0; i < stageDef->vars.size(); i++) {
                const VarInit& v = stageDef->vars[i];
                if ((v.original.empty() ? v.name : v.original) == prop) return globals[i];
            }
        } else {
            for (size_t i = 0; i < t->def->vars.size(); i++) {
                const VarInit& v = t->def->vars[i];
                if ((v.original.empty() ? v.name : v.original) == prop) return t->vars[i];
            }
        }
        return Value::num(0);
    }

    Value currentValue(const Value& menu) {
        std::time_t tt = std::time(nullptr);
        std::tm tmv{};
#if defined(_WIN32)
        localtime_s(&tmv, &tt);
#else
        localtime_r(&tt, &tmv);
#endif
        std::string m = lowerAscii(menu.asString());
        if (m == "year") return Value::num(tmv.tm_year + 1900);
        if (m == "month") return Value::num(tmv.tm_mon + 1);
        if (m == "date") return Value::num(tmv.tm_mday);
        if (m == "dayofweek") return Value::num(tmv.tm_wday + 1);  // Scratch: 1=Sunday
        if (m == "hour") return Value::num(tmv.tm_hour);
        if (m == "minute") return Value::num(tmv.tm_min);
        if (m == "second") return Value::num(tmv.tm_sec);
        return Value::num(0);
    }

    Value viewerLanguage() const { return Value::text(language); }

    Value translateText(const Value& words, const Value& toLanguage) const {
        (void)toLanguage;
        // Scratch's Translate extension uses an online service. Keep the reporter
        // well-defined offline by returning its input unchanged.
        return Value::text(words.asString());
    }

    Value daysSince2000() {
        // scratch-vm starts at local midnight 2000-01-01 and adds the start
        // timezone offset back, so this is "days since UTC 2000-01-01".
        std::tm start{};
        start.tm_year = 100;
        start.tm_mon = 0;
        start.tm_mday = 1;
        start.tm_isdst = -1;
        std::time_t startLocal = std::mktime(&start);
        std::tm startUtc = start;
        startUtc.tm_isdst = 0;
#if defined(_WIN32)
        std::time_t startUtcEpoch = _mkgmtime(&startUtc);
#else
        std::time_t startUtcEpoch = timegm(&startUtc);
#endif
        double offsetMinutes = std::difftime(startLocal, startUtcEpoch) / 60.0;
        auto now = std::chrono::system_clock::now();
        double ms = std::chrono::duration<double, std::milli>(now.time_since_epoch()).count();
        double startMs = (double)startLocal * 1000.0 - offsetMinutes * 60000.0;
        return Value::num((ms - startMs) / 86400000.0);
    }

    Task askAndWait(const Value& question) {
        askQuestion = question.asString();
        if (noInput) {
            answer.clear();
            co_return;
        }
        if (!graphicsEnabled) {
            // Headless stays line-oriented so scripts/tests can pipe answers.
            if (!askQuestion.empty()) std::cerr << askQuestion << "\n";
            std::string line;
            if (std::getline(std::cin, line)) answer = line;
            else answer.clear();
            co_return;
        }
        askInput.clear();
        askDone = false;
        askActive = true;
        while (!askDone) {
            if (gInterrupted || (current && current->stopped)) {
                askActive = false;
                co_return;
            }
            co_await tick();
        }
        answer = askInput;
        askActive = false;
    }

    // ---- coroutine helpers ----
    Task waitSeconds(Value secsV) {
        double secs = secsV.asNumber();
        if (std::isnan(secs) || secs < 0) secs = 0;
        double end = nowSeconds() + secs;
        // scratch-vm's control_wait requests a redraw on its first tick, so even
        // wait(0) consumes a frame.  Later ticks do not request a redraw.
        bool first = true;
        do {
            if (first) { first = false; co_await redrawTick(); }
            else co_await tick();
            if (current && current->stopped) co_return;
        } while (nowSeconds() < end);
    }

    Task sayFor(Target* self, Value text, Value secs, bool think) {
        say(self, text, think);
        long long usage = self->bubbleUsage;
        double s = secs.asNumber();
        if (std::isnan(s) || s < 0) s = 0;
        double end = nowSeconds() + s;
        // scratch-vm uses setTimeout, which can only fire between frames.
        do {
            co_await frameTick();
            if (current && current->stopped) co_return;
        } while (nowSeconds() < end);
        if (self->bubbleUsage == usage) {
            self->bubbleSet = false;
            self->bubble.clear();
        }
    }

    Task glideToXY(Target* self, Value secsV, double tx, double ty) {
        if (self->def->isStage) co_return;
        double secs = secsV.asNumber();
        if (std::isnan(secs) || secs < 0) secs = 0;
        if (secs == 0) {
            setXY(self, Value::num(tx), Value::num(ty));
            co_return;
        }
        double sx = self->x, sy = self->y;
        double start = nowSeconds();
        double end = start + secs;
        for (;;) {
            double elapsed = nowSeconds() - start;
            if (elapsed >= secs) break;
            double f = elapsed / secs;
            setXY(self, Value::num(sx + f * (tx - sx)), Value::num(sy + f * (ty - sy)));
            co_await tick();
            if (current && current->stopped) co_return;
        }
        setXY(self, Value::num(tx), Value::num(ty));
        (void)end;
    }

    Task glideTo(Target* self, Value secs, Value which) {
        if (self->def->isStage) co_return;
        double tx = 0, ty = 0;
        if (!resolveTargetXY(which, tx, ty)) co_return;
        co_await glideToXY(self, secs, tx, ty);
    }

    Task playSoundAndWait(Target* self, Value name) {
        double dur = soundDuration(self, name);
        if (!(dur > 0)) co_return;
        long long epoch = self->soundEpoch;
        self->soundEnd = nowSeconds() + dur;
        double end = self->soundEnd;
        do {
            co_await tick();
            if (current && current->stopped) co_return;
            if (self->soundEpoch != epoch) co_return;      // stop all sounds
        } while (nowSeconds() < end);
    }

    Task broadcastAndWait(Value name) {
        std::vector<std::uint64_t> ids = startHats(HatKind::Broadcast, name.asString());
        if (ids.empty()) co_return;
        do {
            co_await tick();
            if (current && current->stopped) co_return;
        } while (anyAlive(ids));
    }

    Task setBackdropAndWait(Value v) {
        std::vector<std::uint64_t> ids = setBackdrop(v);
        if (ids.empty()) co_return;
        do {
            co_await tick();
            if (current && current->stopped) co_return;
        } while (anyAlive(ids));
    }

    // ---- scheduler ----
    bool hasPollingHats() const {
        // whenTouching can never fire without a renderer, so it must not keep a
        // headless program alive forever.  whenGreater (timer/loudness) can.
        for (const SpriteDef* d : sprites)
            for (const ScriptDef& sd : d->scripts)
                if (sd.kind == HatKind::Greater && sd.arg && lowerAscii(sd.arg) == "timer") return true;
        return false;
    }

    void stepFrame() {
        redrawRequested = false;
        pollHats();                       // uses the previous step's timestamp
        frameNow = nowSeconds();          // Runtime.updateCurrentMSecs()
        hatNow = frameNow;
        for (auto& up : threads) up->waitNextFrame = false;

        double budget = 0.75 * frameInterval;
        double start = nowSeconds();
        for (;;) {
            passes++;
            bool any = false;
            // Live size: threads started during this pass may run in the same pass,
            // which is what the VM's sequencer does.
            for (size_t i = 0; i < threads.size(); i++) {
                Thread* th = threads[i].get();
                if (th->done || th->stopped || th->waitNextFrame) continue;
                any = true;
                Thread* saved = current;
                current = th;
                if (!th->started) th->warpSliceStart = nowSeconds();
                th->started = true;
                th->resumeHandle.resume();
                if (th->task.done()) {
                    th->done = true;
                    if (std::exception_ptr e = th->task.error()) {
                        current = saved;
                        std::rethrow_exception(e);
                    }
                }
                current = saved;
            }
            if (!any) break;
            if (redrawRequested && !turbo) break;
            if (nowSeconds() - start >= budget) break;
        }
        cleanupThreads();
        frames++;
    }

    void cleanupThreads() {
        for (auto& up : threads) {
            Thread* th = up.get();
            if (th->stopped && !th->done) cancelThread(th);
        }
        for (auto it = threads.begin(); it != threads.end();) {
            Thread* th = it->get();
            if (th->done || th->task.done()) {
                live.erase(th->id);
                it = threads.erase(it);
            } else {
                ++it;
            }
        }
        for (auto it = targets.begin(); it != targets.end();) {
            Target* t = it->get();
            bool referenced = false;
            if (t->deleted) {
                for (auto& up : threads)
                    if (up->target == t) { referenced = true; break; }
            }
            if (t->deleted && !referenced) it = targets.erase(it);
            else ++it;
        }
    }

    // A Scratch/TurboWarp backdrop is normally saved at the stage's pixel size
    // (with bitmapResolution applied).  Find the most common 360-high backdrop
    // at least 480 units wide.  This recognizes TurboWarp widescreen projects
    // (e.g. 1320x720 at resolution 2 = 660x360) while ignoring ordinary
    // oversized artwork and SVG decorations.
    void detectStageSize() {
        if (stageSizeSet || !stageDef) return;
        struct Candidate { int w; int count; };
        std::vector<Candidate> candidates;
        for (const CostumeData& c : stageDef->costumes) {
            double res = c.resolution > 0 ? c.resolution : 1.0;
            double w = c.width / res, h = c.height / res;
            if (w < 480 || std::fabs(h - 360.0) > 0.5) continue;
            int iw = (int)std::llround(w);
            bool found = false;
            for (Candidate& k : candidates)
                if (k.w == iw) { k.count++; found = true; break; }
            if (!found) candidates.push_back({iw, 1});
        }
        int bestW = 480, bestCount = 0;
        for (const Candidate& k : candidates)
            if (k.count > bestCount || (k.count == bestCount && k.w < bestW)) {
                bestW = k.w; bestCount = k.count;
            }
        if (bestCount > 0) { stageWidth = bestW; stageHeight = 360; }
    }

    double halfStageWidth() const { return stageWidth / 2.0; }
    double halfStageHeight() const { return stageHeight / 2.0; }

    void run() {
        startClock = std::chrono::steady_clock::now();
        timerStart = 0;
        frameNow = 0;
        hatNow = 0;
        mouseX = initialMouseX;
        mouseY = initialMouseY;
        mouseDown = initialMouseDown;
        detectStageSize();

#ifdef SCRATCHCPP_GRAPHICS
        if (graphicsEnabled) {
            graphics = std::make_unique<Graphics>();
            graphics->init(stageDef ? stageDef->name : "Scratch project",
                           (int)stageWidth, (int)stageHeight);
            graphics->setStampOverlap(stampOverlap);
            if (!graphics->effectsAvailable()) {
                forceStampTrianglesOff();
                std::cerr << "warning: GPU effect shader unavailable; using the exact pen "
                             "rasterizer for triangle stamps\n";
            }
            if (pointerLock) graphics->setPointerLock(true);
            graphics->render(targets, stage);
            drawMonitors();
            graphics->present();
        }
#endif
        if (greenFlagOnStart) greenFlag();
        for (const std::string& k : initialKeys) pressKey(k);

        double deadline = maxSeconds >= 0 ? nowSeconds() + maxSeconds : -1;

        while (true) {
            if (gInterrupted) break;
            if (maxFrames >= 0 && frames >= maxFrames) break;
            if (deadline >= 0 && nowSeconds() >= deadline) break;
#ifdef SCRATCHCPP_GRAPHICS
            if (threads.empty() && !hasPollingHats() && !graphicsEnabled) break;
            if (graphicsEnabled) handleGraphicsEvents();
#else
            if (threads.empty() && !hasPollingHats()) break;
#endif

            double frameStart = nowSeconds();
            if (!paused) stepFrame();
            if (pointerLock && graphicsEnabled) {
                // TurboWarp's mouse reporters return movement since the last
                // frame, then reset to 0 for the next one.
                pointerDX = pointerDY = 0;
                mouseX = mouseY = 0;
            }
#ifdef SCRATCHCPP_GRAPHICS
            if (graphicsEnabled && graphics) {
                graphics->render(targets, stage);
                drawMonitors();
                if (paused) drawPauseOverlay();
                drawToast();
                if (settingsOpen) drawSettingsOverlay();
                if (askActive) graphics->drawAskOverlay(askQuestion, askInput);
                graphics->present();
            }
#endif
            if (maxFrames >= 0 && frames >= maxFrames) break;
            if (deadline >= 0 && nowSeconds() >= deadline) break;

            double next = frameStart + frameInterval;
            double t = nowSeconds();
            if (t < next) {
                double ms = (next - t) * 1000.0;
                if (ms > 0)
                    std::this_thread::sleep_for(std::chrono::duration<double, std::milli>(ms));
            }
        }

        for (auto& up : threads) {
            up->stopped = true;
            if (!up->task.done()) cancelThread(up.get());
        }
        threads.clear();
        live.clear();

        if (dump) dumpState();
        if (stats) {
            std::cerr << "frames=" << frames << " passes=" << passes
                      << " seconds=" << nowSeconds() << " threads=" << startedThreads
                      << " clones=" << clonesMade << "\n";
        }

        targets.clear();
        stage = nullptr;
    }

    static void dumpValue(std::ostream& o, const Value& v) {
        if (v.k == Value::KText) {
            o << '"';
            for (char c : v.asString()) {
                if (c == '"' || c == '\\') o << '\\' << c;
                else if (c == '\n') o << "\\n";
                else o << c;
            }
            o << '"';
        } else {
            o << v.asString();
        }
    }

    void dumpState() {
        for (auto& up : targets) {
            Target* t = up.get();
            if (t->deleted || t->isClone) continue;
            std::cout << "# " << t->def->name << "\n";
            if (t->def->isStage) {
                for (size_t i = 0; i < stageDef->vars.size(); i++) {
                    const VarInit& v = stageDef->vars[i];
                    std::cout << (v.original.empty() ? v.name : v.original) << " = ";
                    dumpValue(std::cout, globals[i]);
                    std::cout << "\n";
                }
                for (size_t i = 0; i < stageDef->lists.size(); i++) {
                    const ListInit& l = stageDef->lists[i];
                    std::cout << (l.original.empty() ? l.name : l.original) << " = [";
                    for (size_t k = 0; k < globalLists[i].size(); k++) {
                        if (k) std::cout << ", ";
                        dumpValue(std::cout, globalLists[i].item(k));
                    }
                    std::cout << "]\n";
                }
            } else {
                for (size_t i = 0; i < t->def->vars.size(); i++) {
                    const VarInit& v = t->def->vars[i];
                    std::cout << (v.original.empty() ? v.name : v.original) << " = ";
                    dumpValue(std::cout, t->vars[i]);
                    std::cout << "\n";
                }
                for (size_t i = 0; i < t->def->lists.size(); i++) {
                    const ListInit& l = t->def->lists[i];
                    std::cout << (l.original.empty() ? l.name : l.original) << " = [";
                    for (size_t k = 0; k < t->lists[i].size(); k++) {
                        if (k) std::cout << ", ";
                        dumpValue(std::cout, t->lists[i].item(k));
                    }
                    std::cout << "]\n";
                }
            }
        }
    }

    static volatile std::sig_atomic_t gInterrupted;
};

volatile std::sig_atomic_t Runtime::gInterrupted = 0;

inline void Tick::await_suspend(std::coroutine_handle<> h) const noexcept {
    if (redraw) rt->redrawRequested = true;
    if (rt->current) {
        rt->current->resumeHandle = h;
        if (waitFrame) rt->current->waitNextFrame = true;
    }
}

// Applies "run without screen refresh" for the duration of a custom block.
struct WarpGuard {
    Runtime& rt;
    bool old;
    WarpGuard(Runtime& r, bool warp) : rt(r), old(r.current ? r.current->warp : false) {
        if (warp && r.current) {
            if (!r.current->warp) r.current->warpSliceStart = r.nowSeconds();
            r.current->warp = true;
        }
    }
    ~WarpGuard() {
        if (rt.current) rt.current->warp = old;
    }
};

// Tracks the procedure call chain so recursive calls in normal-mode threads can
// yield, as scratch-vm's Sequencer.stepToProcedure does.
struct ProcGuard {
    Runtime& rt;
    int id;
    ProcGuard(Runtime& r, int i) : rt(r), id(i) {
        if (rt.current) rt.current->procStack.push_back(id);
    }
    ~ProcGuard() {
        if (rt.current && !rt.current->procStack.empty()) rt.current->procStack.pop_back();
    }
};

// ===========================================================================
// Command line
// ===========================================================================

inline void signalHandler(int) { Runtime::gInterrupted = 1; }

inline void printUsage(const char* argv0) {
    std::cout
        << "usage: " << argv0 << " [options]\n"
        << "  --fps N             frames per second (default 60, like Scratch 3)\n"
        << "  --seconds S         stop after S seconds of wall time\n"
        << "  --frames N          stop after N frames\n"
        << "  --turbo             Scratch turbo mode (loops do not force one pass per frame)\n"
        << "  --warp              run every loop without screen refresh (max speed)\n"
        << "  --dump              print final variables/lists\n"
        << "  --say               print say/think bubbles to stdout\n"
        << "  --stats             print frame/thread counters to stderr\n"
        << "  --key NAME          hold a key down at startup (repeatable)\n"
        << "  --mouse X Y         set the mouse position\n"
        << "  --mouse-down        start with the mouse button down\n"
        << "  --no-input          'ask and wait' answers \"\" without reading stdin\n"
        << "  --language CODE     viewer-language reporter (default en)\n"
        << "  --stage-size WxH    logical stage size (e.g. 660x360; auto-detected\n"
        << "                      from full-stage backdrop costumes by default)\n"
        << "  --pointerlock       lock/hide the cursor; mouse x/y report motion\n"
        << "  --no-stamp-triangles  force the (slower) exact pen rasterizer\n"
        << "  --stamp-overlap PX    optional stamp-edge overlap in stage units\n"
        << "  --graphics          open the SDL2/OpenGL renderer (graphics build only)\n"
        << "  --headless          disable graphics (graphics build)\n"
        << "  --no-green-flag     do not start whenFlag scripts\n"
        << "  --seed N            seed the random generator\n"
        << "  --help              this message\n";
}

inline int runProgramImpl(int argc, char** argv, void (*build)(Runtime&)) {
    Runtime rt;
    std::signal(SIGINT, signalHandler);

    try {
        bool fpsExplicit = false;
        for (int i = 1; i < argc; i++) {
            std::string a = argv[i];
            auto need = [&](int n) {
                if (i + n >= argc) throw std::runtime_error("missing argument after " + a);
            };
            if (a == "--help" || a == "-h") { printUsage(argv[0]); return 0; }
            else if (a == "--fps") { need(1); rt.frameInterval = 1.0 / std::stod(argv[++i]); fpsExplicit = true; }
            else if (a == "--seconds") { need(1); rt.maxSeconds = std::stod(argv[++i]); }
            else if (a == "--frames") { need(1); rt.maxFrames = std::stoll(argv[++i]); }
            else if (a == "--turbo") { rt.turbo = true; }
            else if (a == "--warp") { rt.warpAll = true; }
            else if (a == "--dump") { rt.dump = true; }
            else if (a == "--say") { rt.printSay = true; }
            else if (a == "--stats") { rt.stats = true; }
            else if (a == "--key") { need(1); rt.initialKeys.push_back(argv[++i]); }
            else if (a == "--mouse") {
                need(2);
                rt.initialMouseX = std::stod(argv[++i]);
                rt.initialMouseY = std::stod(argv[++i]);
            }
            else if (a == "--mouse-down") { rt.initialMouseDown = true; }
            else if (a == "--no-input") { rt.noInput = true; }
            else if (a == "--language") { need(1); rt.language = argv[++i]; }
            else if (a == "--stage-size" || a == "--stage") {
                need(1);
                std::string s = argv[++i];
                size_t sep = s.find_first_of("xX*,");
                if (sep == std::string::npos) throw std::runtime_error("--stage-size needs WIDTHxHEIGHT");
                double w = std::stod(s.substr(0, sep));
                double h = std::stod(s.substr(sep + 1));
                if (!(w > 0) || !(h > 0)) throw std::runtime_error("--stage-size needs positive dimensions");
                rt.stageWidth = w; rt.stageHeight = h; rt.stageSizeSet = true;
            }
            else if (a == "--pointerlock") { rt.pointerLock = true; }
            else if (a == "--stamp-triangles") { rt.stampTriangles = true; }
            else if (a == "--no-stamp-triangles") { rt.stampTriangles = false; }
            else if (a == "--stamp-overlap") { need(1); rt.stampOverlap = std::max(0.0, std::stod(argv[++i])); }
            else if (a == "--graphics") {
#ifdef SCRATCHCPP_GRAPHICS
                rt.graphicsEnabled = true;
#else
                throw std::runtime_error("--graphics needs a build with SCRATCHCPP_GRAPHICS");
#endif
            }
            else if (a == "--headless") { rt.graphicsEnabled = false; }
            else if (a == "--no-green-flag") { rt.greenFlagOnStart = false; }
            else if (a == "--seed") { need(1); rt.rng.seed((std::uint64_t)std::stoull(argv[++i])); }
            else throw std::runtime_error("unknown option: " + a);
        }
        if (rt.frameInterval <= 0) rt.frameInterval = 1.0 / 60.0;

        build(rt);
        if (rt.benchmarkProject && !fpsExplicit) rt.frameInterval = 1.0 / 240.0;
        rt.run();
    } catch (const std::exception& e) {
        std::cerr << "error: " << e.what() << "\n";
        return 1;
    }
    return 0;
}

#if defined(__linux__) || defined(__APPLE__)
struct BigStackRun {
    int argc;
    char** argv;
    void (*build)(Runtime&);
    int result;
};

inline void* bigStackEntry(void* p) {
    BigStackRun* r = static_cast<BigStackRun*>(p);
    r->result = runProgramImpl(r->argc, r->argv, r->build);
    return nullptr;
}
#endif

inline int runProgram(int argc, char** argv, void (*build)(Runtime&)) {
#if defined(__linux__) || defined(__APPLE__)
    // Deeply recursive custom blocks (e.g. 3D renderers and the compiled-function
    // interpreters used by large projects) exhaust the default main-thread stack.
    // Some newer projects need well over 512 MB; try a few sizes and fall back
    // if the address space cannot be reserved.
    for (size_t mb : {(size_t)2048, (size_t)1024, (size_t)512}) {
        pthread_attr_t attr;
        if (pthread_attr_init(&attr) != 0) break;
        bool ok = pthread_attr_setstacksize(&attr, mb * 1024 * 1024) == 0;
        if (ok) {
            BigStackRun run{argc, argv, build, 1};
            pthread_t thread;
            if (pthread_create(&thread, &attr, bigStackEntry, &run) == 0) {
                pthread_join(thread, nullptr);
                pthread_attr_destroy(&attr);
                return run.result;
            }
        }
        pthread_attr_destroy(&attr);
    }
#endif
    return runProgramImpl(argc, argv, build);
}

}  // namespace sc
)__SC__";
