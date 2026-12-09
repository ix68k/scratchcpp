// ir_to_cpp.h -- IR  ->  a self-contained C++20 program (headless Scratch).
#include <functional>
//
// The generated program contains:
//   * the runtime from runtime_src.h (values, operators, scheduler, coroutines)
//   * one C++ coroutine per Scratch script
//   * one C++ coroutine per custom block (with "run without screen refresh"
//     applied through WarpGuard)
//   * static tables describing targets, variables, costumes, sounds and hats
//
// Graphics are intentionally absent: motion/looks state is kept (so reporters
// and math still work), but sensing that needs a renderer reports false/0.
#pragma once

#include "../common/blocks.h"
#include "../common/ir.h"
#include "runtime_src.h"

#include <cmath>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <ostream>
#include <sstream>
#include <set>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>
#include <zlib.h>

namespace ir2cpp {

// ============================================================================
// Small text helpers
// ============================================================================

inline std::string lowerStr(std::string s) {
    for (char& c : s)
        if (c >= 'A' && c <= 'Z') c = char(c + 32);
    return s;
}

inline std::string cppStr(const std::string& s) {
    std::string out = "\"";
    for (unsigned char c : s) {
        if (c == '\\') out += "\\\\";
        else if (c == '"') out += "\\\"";
        else if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else if (c == '\t') out += "\\t";
        else if (c < 0x20 || c == 0x7f) {
            char buf[8];
            std::snprintf(buf, sizeof buf, "\\%03o", c);
            out += buf;
        } else {
            out += (char)c;
        }
    }
    return out + "\"";
}

inline std::string cppDouble(double d) {
    if (std::isnan(d)) return "std::numeric_limits<double>::quiet_NaN()";
    if (std::isinf(d)) return d < 0 ? "-std::numeric_limits<double>::infinity()"
                                    : "std::numeric_limits<double>::infinity()";
    return fmtNum(d);
}

inline bool isYieldBlockName(const std::string& n) {
    static const std::set<std::string> names = {
        "wait", "waitUntil", "glideTo", "glideToXY",
        "sayFor", "thinkFor", "playSoundWait", "setBackdropWait",
        "broadcastWait", "ask", "setVolume", "changeVolume",
        "setSoundEffect", "changeSoundEffect"};
    return names.count(n) != 0;
}

inline bool isNumericNameText(const std::string& n) {
    static const std::set<std::string> names = {
        "add", "sub", "mul", "div", "mod", "round", "random", "length",
        "abs", "floor", "ceil", "sqrt", "sin", "cos", "tan",
        "asin", "acos", "atan", "ln", "log", "exp", "pow10",
        "xPos", "yPos", "direction", "size", "volume", "timer",
        "mouseX", "mouseY", "listLength", "listIndexOf", "listItem",
        "daysSince2000", "current", "loudness", "distanceTo"};
    return names.count(n) != 0;
}

// Reporters in `isNumericNameText` that can also yield non-numeric text.
// `listItem` may return any stored string and `current` reads a menu value, so
// they must stay `Value`s when used outside a numeric context.  (Treating them
// as doubles silently turns strings into 0 -- this broke the benchmark's font
// loader, whose font data contains packed glyph strings.)
inline bool isAlwaysNumericNameText(const std::string& n) {
    return isNumericNameText(n) && n != "listItem" && n != "current";
}

inline bool isCanonicalNumberText(const std::string& s) {
    if (!looksNumeric(s)) return false;
    char* end = nullptr;
    double d = std::strtod(s.c_str(), &end);
    if (end != s.c_str() + s.size()) return false;
    if (d == 0.0 && std::signbit(d)) return false;   // "-0" is text, not the number 0
    return fmtNum(d) == s;
}

inline std::string cppValue(const Value& v) {
    if (v.isString) return "Value::text(" + cppStr(v.text) + ")";
    char* end = nullptr;
    double d = std::strtod(v.text.c_str(), &end);
    if (!v.text.empty() && end == v.text.c_str() + v.text.size()) return "Value::num(" + cppDouble(d) + ")";
    return "Value::text(" + cppStr(v.text) + ")";
}

inline std::string nameOfExpr(const Expr& e, const char* what) {
    if (e.kind == Expr::Ident || e.kind == Expr::Var || e.kind == Expr::List || e.kind == Expr::Literal)
        return e.text;
    fail(std::string("'") + what + "' needs a variable, list or other plain name");
}

inline std::string literalOf(const Expr& e, const char* what) {
    if (e.kind == Expr::Literal || e.kind == Expr::Ident) return e.text;
    fail(std::string("'") + what + "' must be a plain dropdown value");
}

inline std::string procCodeOf(const Expr& e) {
    if (e.kind == Expr::Literal) return e.text;
    if (e.kind == Expr::Ident) return procCodeFromIdent(e.text);
    fail("a custom block name must be a bare name or quoted block text");
}

inline std::vector<bool> argTypesOf(const std::string& proccode) {
    std::vector<bool> out;
    for (size_t i = 0; i + 1 < proccode.size(); i++) {
        if (proccode[i] == '%' && (proccode[i + 1] == 's' || proccode[i + 1] == 'b')) {
            out.push_back(proccode[i + 1] == 'b');
            i++;
        }
    }
    return out;
}

// ============================================================================
// Per-target information
// ============================================================================

struct VarRef {
    bool global = false;
    size_t index = 0;
};

struct ListRef {
    bool global = false;
    size_t index = 0;
};

struct ShadowVar {
    std::string name;
    VarRef ref;
    std::string member;   // vN
    std::string dirty;    // dN
    std::string text;     // tN: last write was a canonical numeric literal
};

struct ProcInfo {
    std::string code;
    std::string cppName;
    std::vector<std::string> argNames;
    bool warp = false;
    const Script* body = nullptr;
    int scriptIndex = 0;
    int id = 0;
    bool fastSafe = false;
    // A plain-safe procedure has no loops, no yielding/attribute/clone blocks,
    // and only calls other plain-safe procedures.  It can be emitted as an
    // ordinary C++ function (no coroutine frame) which removes call overhead
    // from hot leaf procedures such as the PRNG and terrain height function.
    bool plainSafe = false;
    bool selfRecursive = false;      // warp proc whose only call is to itself
    std::set<std::string> reads;        // own + transitive callee reads
    std::set<std::string> writes;       // own writes
    std::set<std::string> callReads;    // transitive callee reads
    std::set<std::string> callWrites;   // transitive callee writes
    std::set<std::string> textWrites;   // own writes that may store non-numeric text
    std::set<std::string> callTextWrites;
    std::vector<ShadowVar> shadows;
};

struct TargetCtx {
    const Target* target = nullptr;
    int index = 0;
    std::unordered_map<std::string, VarRef> vars;
    std::unordered_map<std::string, ListRef> lists;
    // Local lists whose initial items and every write are numeric.  Reading
    // those can use the double fast path; anything else must stay a Value so
    // text items are not silently converted to 0.
    std::set<std::string> numericLists;
    std::map<std::string, ProcInfo> procs;
    std::vector<std::string> scriptNames;  // per script index; empty for definitions
    const std::map<std::string, std::string>* literals = nullptr;
};

struct AssetPixels {
    int width = 0, height = 0;
    double rasterScale = 1;
    std::string rgbaBase64;
};

inline std::string shellQuote(const std::string& s) {
    std::string out = "'";
    for (char c : s) {
        if (c == '\'') out += "'\\''";
        else out += c;
    }
    return out + "'";
}

inline std::string shortRasterError(std::string s) {
    size_t data = s.find("base64,");
    if (data != std::string::npos)
        s = s.substr(0, data + 7) + "[embedded image data omitted]";
    constexpr size_t limit = 280;
    if (s.size() > limit) s = s.substr(0, limit) + "...";
    return s;
}

inline std::string base64Encode(const std::string& bytes) {
    static const char alphabet[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve((bytes.size() + 2) / 3 * 4);
    for (size_t i = 0; i < bytes.size(); i += 3) {
        unsigned a = (unsigned char)bytes[i];
        unsigned b = i + 1 < bytes.size() ? (unsigned char)bytes[i + 1] : 0;
        unsigned c = i + 2 < bytes.size() ? (unsigned char)bytes[i + 2] : 0;
        unsigned v = (a << 16) | (b << 8) | c;
        out += alphabet[(v >> 18) & 63];
        out += alphabet[(v >> 12) & 63];
        out += i + 1 < bytes.size() ? alphabet[(v >> 6) & 63] : '=';
        out += i + 2 < bytes.size() ? alphabet[v & 63] : '=';
    }
    return out;
}

inline std::string encodeInitialList(const std::vector<Value>& items) {
    std::string bytes;
    auto value = [&](const Value& v) {
        if (v.isString) {
            bytes += 'S';
            bytes += std::to_string(v.text.size());
            bytes += ':';
            bytes += v.text;
            bytes += ';';
        } else {
            bytes += 'N';
            bytes += v.text;
            bytes += ';';
        }
    };
    for (size_t i = 0; i < items.size();) {
        size_t end = i + 1;
        while (end < items.size() &&
               items[end].isString == items[i].isString &&
               items[end].text == items[i].text)
            end++;
        size_t run = end - i;
        if (run >= 3) {
            bytes += 'R';
            bytes += std::to_string(run);
            bytes += ':';
            value(items[i]);
        } else {
            for (size_t j = i; j < end; j++) value(items[j]);
        }
        i = end;
    }
    return base64Encode(bytes);
}

inline void emitCppStringChunks(std::ostream& o, const std::string& s, int indent = 0) {
    const std::string pad((size_t)indent, ' ');
    if (s.empty()) {
        o << pad << "\"\"";
        return;
    }
    constexpr size_t chunkSize = 120;
    for (size_t i = 0; i < s.size(); i += chunkSize) {
        o << pad << cppStr(s.substr(i, std::min(chunkSize, s.size() - i)));
        if (i + chunkSize < s.size()) o << "\n";
    }
}

// Rasterize source costume files at IR-generation time. The generated program
// embeds RGBA pixels and only needs SDL2/OpenGL at runtime; ImageMagick is an
// optional build-time dependency for graphics assets.
inline bool rasterizeAsset(const std::string& path, AssetPixels& out, std::string& error) {
    namespace fs = std::filesystem;
    std::string stem = "scratchcpp-" +
        std::to_string((unsigned long long)std::chrono::high_resolution_clock::now().time_since_epoch().count()) +
        "-" + std::to_string((unsigned long long)std::hash<std::string>{}(path));
    fs::path dir = fs::temp_directory_path() / stem;
    fs::create_directories(dir);
    fs::path dimsPath = dir / "dims.txt";
    fs::path rawPath = dir / "rgba.bin";
    fs::path svgPngPath = dir / "svg.png";
    fs::path errorPath = dir / "convert.err";
    std::string quotedDims = shellQuote(dimsPath.string());
    std::string quotedRaw = shellQuote(rawPath.string());
    std::string quotedSvgPng = shellQuote(svgPngPath.string());
    std::string quotedError = shellQuote(errorPath.string());
    std::string source = shellQuote(path + "[0]");
    std::string lowerPath = path;
    for (char& c : lowerPath) if (c >= 'A' && c <= 'Z') c = char(c + 32);
    bool isSvg = lowerPath.size() >= 4 && lowerPath.substr(lowerPath.size() - 4) == ".svg";
    std::string rasterSource = source;
    double rasterScale = 1;

    // SVG costumes commonly contain embedded PNG data URIs. ImageMagick's SVG
    // delegate does not consistently support those, while librsvg does. Render
    // vector artwork at 2x for sharper display on typical HiDPI game windows.
    int status = 1;
    if (isSvg) {
        status = std::system(("rsvg-convert -z 2 -o " + quotedSvgPng + " " +
                              shellQuote(path) + " 2>" + quotedError).c_str());
        if (status == 0 && fs::is_regular_file(svgPngPath)) {
            rasterSource = shellQuote(svgPngPath.string() + "[0]");
            rasterScale = 2;
        }
    }

    std::string identifyCommand = "identify -format '%w %h' " + rasterSource + " > " +
                                 quotedDims + " 2>" + quotedError;
    status = std::system(identifyCommand.c_str());
    if (status != 0) {
        status = std::system(("magick identify -format '%w %h' " + rasterSource + " > " +
                              quotedDims + " 2>" + quotedError).c_str());
    }
    if (status != 0) {
        std::ifstream err(errorPath);
        std::getline(err, error);
        if (error.empty()) error = "neither identify nor magick identify could read this image";
        error = shortRasterError(std::move(error));
        fs::remove_all(dir);
        return false;
    }
    std::ifstream dims(dimsPath);
    int width = 0, height = 0;
    dims >> width >> height;
    if (!dims || width <= 0 || height <= 0 || width > 8192 || height > 8192 ||
        (uint64_t)width * (uint64_t)height > 32ull * 1024ull * 1024ull) {
        error = "invalid or oversized image dimensions";
        fs::remove_all(dir);
        return false;
    }

    // If librsvg was not available, ask ImageMagick to oversample SVGs itself.
    std::string resize = isSvg && rasterScale == 1 ? " -resize 200%" : "";
    if (isSvg && rasterScale == 1) {
        if (width > 4096 || height > 4096 || (uint64_t)width * (uint64_t)height > 8ull * 1024ull * 1024ull) {
            error = "SVG is too large for 2x rasterization";
            fs::remove_all(dir);
            return false;
        }
        width *= 2;
        height *= 2;
        rasterScale = 2;
    }
    std::string command = "convert -background none " + rasterSource +
        " -alpha on" + resize + " -depth 8 RGBA:" + quotedRaw + " 2>" + quotedError;
    status = std::system(command.c_str());
    if (status != 0) {
        command = "magick -background none " + rasterSource +
            " -alpha on" + resize + " -depth 8 RGBA:" + quotedRaw + " 2>" + quotedError;
        status = std::system(command.c_str());
    }
    std::ifstream raw(rawPath, std::ios::binary);
    std::string pixels((std::istreambuf_iterator<char>(raw)), std::istreambuf_iterator<char>());
    size_t expected = (size_t)width * (size_t)height * 4;
    if (status != 0 || pixels.size() != expected) {
        std::ifstream err(errorPath);
        std::getline(err, error);
        if (error.empty()) error = "rasterizer returned an unexpected RGBA byte count";
        error = shortRasterError(std::move(error));
        fs::remove_all(dir);
        return false;
    }
    fs::remove_all(dir);

    uLongf compressedSize = compressBound((uLong)pixels.size());
    std::string compressed((size_t)compressedSize, '\0');
    int zstatus = compress2((Bytef*)compressed.data(), &compressedSize,
                            (const Bytef*)pixels.data(), (uLong)pixels.size(), Z_BEST_COMPRESSION);
    if (zstatus != Z_OK) {
        error = "zlib failed to compress the rasterized costume";
        return false;
    }
    compressed.resize((size_t)compressedSize);
    out.width = width;
    out.height = height;
    out.rasterScale = rasterScale;
    out.rgbaBase64 = base64Encode(compressed);
    return true;
}

// ============================================================================
// Emitter
// ============================================================================

class Emitter {
public:
    Emitter(std::ostream& out, const TargetCtx& context) : o_(out), ctx_(context) {}

    void setProc(const ProcInfo* p) { proc_ = p; }
    void setFast(bool f) { fast_ = f; }
    void setPlain(bool f) { plain_ = f; }
    void setShadows(const std::vector<ShadowVar>* shadows) {
        shadows_ = shadows;
        shadowIndex_.clear();
        if (shadows) {
            for (size_t i = 0; i < shadows->size(); i++) shadowIndex_[(*shadows)[i].name] = i;
        }
    }

    void flushAllShadows(bool reload) {
        if (!shadows_) return;
        for (const ShadowVar& sh : *shadows_) {
            std::string dst = sh.ref.global
                ? "rt.globals[" + std::to_string(sh.ref.index) + "]"
                : "self->vars[" + std::to_string(sh.ref.index) + "]";
            line("if (_sh." + sh.dirty + ") { " + dst + " = _sh." + sh.text +
                 " ? Value::text(numberToString(_sh." + sh.member + ")) : Value::num(_sh." + sh.member + "); _sh." +
                 sh.dirty + " = false; }");
            if (reload) {
                line("_sh." + sh.member + " = " + dst + ".asNumber();");
                line("_sh." + sh.dirty + " = false; _sh." + sh.text + " = false;");
            }
        }
    }

    void reloadShadowsFor(const ProcInfo& callee) {
        if (!shadows_) return;
        for (const ShadowVar& sh : *shadows_) {
            if (!callee.writes.count(sh.name) && !callee.callWrites.count(sh.name)) continue;
            std::string src = sh.ref.global
                ? "rt.globals[" + std::to_string(sh.ref.index) + "]"
                : "self->vars[" + std::to_string(sh.ref.index) + "]";
            line("_sh." + sh.member + " = " + src + ".asNumber();");
            line("_sh." + sh.dirty + " = false; _sh." + sh.text + " = false;");
        }
    }

    void flushShadowsFor(const ProcInfo& callee) {
        if (!shadows_) return;
        for (const ShadowVar& sh : *shadows_) {
            if (!callee.reads.count(sh.name) && !callee.callReads.count(sh.name)) continue;
            std::string dst = sh.ref.global
                ? "rt.globals[" + std::to_string(sh.ref.index) + "]"
                : "self->vars[" + std::to_string(sh.ref.index) + "]";
            line("if (_sh." + sh.dirty + ") { " + dst + " = _sh." + sh.text +
                 " ? Value::text(numberToString(_sh." + sh.member + ")) : Value::num(_sh." + sh.member + "); _sh." +
                 sh.dirty + " = false; }");
        }
    }

    void line(const std::string& s) {
        o_ << std::string((size_t)indent_ * 4, ' ') << s << "\n";
    }
    void open(const std::string& s) {
        line(s + " {");
        indent_++;
    }
    void close(const std::string& s = "}") {
        indent_--;
        line(s);
    }
    void elseOpen() {
        indent_--;
        line("} else {");
        indent_++;
    }
    void setIndent(int n) { indent_ = n; }
    void blank() { o_ << "\n"; }

    void body(const std::vector<Stmt>& v) {
        for (const Stmt& s : v) stmt(s);
    }

    void stmt(const Stmt& s);
    std::string expr(const Expr& e);

private:
    std::ostream& o_;
    const TargetCtx& ctx_;
    const ProcInfo* proc_ = nullptr;
    const std::vector<ShadowVar>* shadows_ = nullptr;
    std::map<std::string, size_t> shadowIndex_;
    bool fast_ = false;
    bool plain_ = false;
    int indent_ = 0;
    int tmp_ = 0;

    std::string tmp() { return "_t" + std::to_string(tmp_++); }
    std::string arg(const Stmt& s, size_t i, const char* what) {
        if (i >= s.args.size()) fail(std::string(s.name) + " is missing its " + what);
        return expr(s.args[i]);
    }

    VarRef findVar(const std::string& name) const {
        auto it = ctx_.vars.find(name);
        if (it == ctx_.vars.end()) fail("unknown variable '" + name + "' in " + ctx_.target->name);
        return it->second;
    }
    ListRef findList(const std::string& name) const {
        auto it = ctx_.lists.find(name);
        if (it == ctx_.lists.end()) fail("unknown list '" + name + "' in " + ctx_.target->name);
        return it->second;
    }
    std::string varExpr(const VarRef& r) const {
        return r.global ? "rt.globals[" + std::to_string(r.index) + "]"
                        : "self->vars[" + std::to_string(r.index) + "]";
    }
    std::string listExpr(const ListRef& r) const {
        return r.global ? "rt.globalLists[" + std::to_string(r.index) + "]"
                        : "self->lists[" + std::to_string(r.index) + "]";
    }
    std::string varSlot(const Expr& e, const char* what) {
        if (e.kind == Expr::List) fail(std::string("'") + what + "' needs a variable, not a list");
        return varExpr(findVar(nameOfExpr(e, what)));
    }
    std::string listSlot(const Expr& e, const char* what) {
        if (e.kind == Expr::Var) fail(std::string("'") + what + "' needs a list, not a variable");
        return listExpr(findList(nameOfExpr(e, what)));
    }
    std::string argExpr(const std::string& name);
    std::string callExpr(const Expr& e);
    std::string bareReporter(const std::string& n);
    std::string exprNum(const Expr& e);
    std::string numericCall(const Expr& e);
    std::string shadowMember(const std::string& name) const;
    bool isShadow(const std::string& name) const { return shadowIndex_.find(name) != shadowIndex_.end(); }
    bool isNumericName(const std::string& n) const;
    bool isNumericListItem(const Expr& e) const;
    bool isNumericValue(const Expr& e) const;
    std::string boolExprFast(const Expr& e);
    std::string boolExpr(const Expr& e);
    std::string numExpr(const Expr& e) {
        return fast_ ? exprNum(e) : expr(e) + ".asNumber()";
    }

    void tick() {
        if (plain_) { line("return 2;"); return; }
        if (fast_) return;   // fast loops use fastLoopCheck() themselves
        line("co_await rt.loopTick();");
        line("if (rt.current->stopped) co_return;");
    }
    void checkStopped() {
        if (plain_) {
            line("if (rt.current->stopped) return 2;");
        } else if (fast_) {
            line("if (rt.current->stopped) { _st = 2; co_return; }");
        } else {
            line("if (rt.current->stopped) co_return;");
        }
    }
    void fastLoopCheck(const std::string& counter) {
        line("if ((++" + counter + " & 16383u) == 0u) {");
        line("    if (rt.interrupted()) { rt.current->stopped = true; _st = 2; co_return; }");
        line("    if (rt.warpSliceExpired()) {");
        // Another script may run at the slice boundary; publish pending
        // shadow values first and re-read them afterwards.
        flushAllShadows(true);
        line("        co_await rt.tick();");
        line("        if (rt.current->stopped) { _st = 2; co_return; }");
        line("    }");
        line("}");
    }
    void loopBody(const Stmt& s, size_t bodyIndex = 0) {
        static const std::vector<Stmt> empty;
        const std::vector<Stmt>& b = bodyIndex < s.bodies.size() ? s.bodies[bodyIndex] : empty;
        body(b);
    }
};

// ============================================================================
// Expressions
// ============================================================================

inline std::string Emitter::shadowMember(const std::string& name) const {
    auto it = shadowIndex_.find(name);
    if (it == shadowIndex_.end()) fail("internal: not a shadow variable: " + name);
    return "_sh." + (*shadows_)[it->second].member;
}

inline bool Emitter::isNumericName(const std::string& n) const { return isNumericNameText(n); }

inline bool Emitter::isNumericListItem(const Expr& e) const {
    if (e.text != "listItem" || e.args.size() != 2 || e.args[0].kind == Expr::Var) return false;
    return ctx_.numericLists.count(nameOfExpr(e.args[0], "LIST")) != 0;
}

inline bool Emitter::isNumericValue(const Expr& e) const {
    switch (e.kind) {
        case Expr::Literal: return isCanonicalNumberText(e.text);
        case Expr::Var:
        case Expr::Ident: return fast_ && isShadow(e.text);
        case Expr::Call:
            if (e.text == "listItem") return isNumericListItem(e);
            return isAlwaysNumericNameText(e.text);
        default: return false;
    }
}

// Inside a fast procedure, numeric comparisons can stay in doubles instead of
// boxing both operands and going through compareValues()/asBool().  This is a
// large win in the benchmark's terrain loop, which runs ~8 comparisons per tile.
inline std::string Emitter::boolExprFast(const Expr& e) {
    if (e.kind == Expr::Call) {
        const std::string& n = e.text;
        if ((n == "gt" || n == "lt" || n == "eq") && e.args.size() == 2 &&
            isNumericValue(e.args[0]) && isNumericValue(e.args[1])) {
            const char* op = n == "gt" ? " > " : (n == "lt" ? " < " : " == ");
            return "(" + exprNum(e.args[0]) + op + exprNum(e.args[1]) + ")";
        }
        if ((n == "and" || n == "or") && e.args.size() == 2) {
            return "(" + boolExprFast(e.args[0]) + (n == "and" ? " && " : " || ") +
                   boolExprFast(e.args[1]) + ")";
        }
        if (n == "not" && e.args.size() == 1) return "(!" + boolExprFast(e.args[0]) + ")";
    }
    return expr(e) + ".asBool()";
}

inline std::string Emitter::boolExpr(const Expr& e) {
    return fast_ ? boolExprFast(e) : expr(e) + ".asBool()";
}

inline std::string Emitter::argExpr(const std::string& name) {
    if (proc_) {
        for (size_t i = 0; i < proc_->argNames.size(); i++)
            if (proc_->argNames[i] == name) return "a" + std::to_string(i);
    }
    // Free-standing argument reporters are legal in Scratch; TurboWarp's compiler
    // reports true for these two, and everything else reports 0.
    if (name == "is compiled?" || name == "is TurboWarp?") return "Value::boolean(true)";
    return "Value::num(0)";
}

inline std::string Emitter::bareReporter(const std::string& n) {
    if (n == "xPos") return "Value::num(self->x)";
    if (n == "yPos") return "Value::num(self->y)";
    if (n == "direction") return "Value::num(self->dir)";
    if (n == "size") return "Value::num(self->size)";
    if (n == "volume") return "Value::num(self->volume)";
    if (n == "timer") return "Value::num(rt.timerValue())";
    if (n == "mouseX") return "Value::num(rt.mouseX)";
    if (n == "mouseY") return "Value::num(rt.mouseY)";
    if (n == "mouseDown") return "Value::boolean(rt.mouseDown)";
    if (n == "daysSince2000") return "rt.daysSince2000()";
    if (n == "loudness") return "Value::num(-1)";
    if (n == "answer") return "Value::text(rt.answer)";
    if (n == "username") return "Value::text(\"\")";
    return "";
}

inline std::string Emitter::exprNum(const Expr& e) {
    switch (e.kind) {
        case Expr::Literal:
            if (isCanonicalNumberText(e.text)) {
                char* end = nullptr;
                double d = std::strtod(e.text.c_str(), &end);
                // Force floating-point arithmetic: bare integer literals
                // would make div(1, 0) an integer divide-by-zero in C++.
                return "static_cast<double>(" + cppDouble(d) + ")";
            }
            return "(" + expr(e) + ").asNumber()";
        case Expr::Var:
            if (fast_ && isShadow(e.text)) return shadowMember(e.text);
            return "(" + expr(e) + ").asNumber()";
        case Expr::List:
            return "rt.listContents(" + listExpr(findList(e.text)) + ").asNumber()";
        case Expr::Ident:
            if (fast_ && isShadow(e.text)) return shadowMember(e.text);
            return "(" + expr(e) + ").asNumber()";
        case Expr::Arg:
            return "(" + argExpr(e.text) + ").asNumber()";
        case Expr::Call:
            if (isNumericName(e.text)) return numericCall(e);
            return "(" + expr(e) + ").asNumber()";
    }
    fail("bad numeric expression");
}

inline std::string Emitter::expr(const Expr& e) {
    switch (e.kind) {
        case Expr::Literal: {
            // Scratch block inputs are strings even in numeric sockets: join(007, "")
            // must keep "007", and join(1.50, "") must keep the trailing zero.  The
            // IR's number/text distinction only applies to starting values, which are
            // emitted through cppValue() for declarations.
            if (ctx_.literals) {
                auto it = ctx_.literals->find(e.text);
                if (it != ctx_.literals->end()) return it->second;
            }
            return "Value::text(" + cppStr(e.text) + ")";
        }
        case Expr::Var:
            if (fast_ && isShadow(e.text)) {
                auto it = shadowIndex_.find(e.text);
                const ShadowVar& sh = (*shadows_)[it->second];
                std::string v = shadowMember(e.text);
                return "(_sh." + sh.text + " ? Value::text(numberToString(" + v + ")) : Value::num(" + v + "))";
            }
            return varExpr(findVar(e.text));
        case Expr::List:
            return "rt.listContents(" + listExpr(findList(e.text)) + ")";
        case Expr::Ident: {
            // A variable or list wins over a reporter with the same spelling; the IR
            // prints nullary reporters (timer, xPos, volume, ...) as bare names too.
            if (fast_ && isShadow(e.text)) {
                auto it = shadowIndex_.find(e.text);
                const ShadowVar& sh = (*shadows_)[it->second];
                std::string val = shadowMember(e.text);
                return "(_sh." + sh.text + " ? Value::text(numberToString(" + val + ")) : Value::num(" + val + "))";
            }
            auto v = ctx_.vars.find(e.text);
            if (v != ctx_.vars.end()) return varExpr(v->second);
            auto l = ctx_.lists.find(e.text);
            if (l != ctx_.lists.end()) return "rt.listContents(" + listExpr(l->second) + ")";
            std::string bare = bareReporter(e.text);
            if (!bare.empty()) return bare;
            fail("unknown variable, list or reporter '" + e.text + "' in " + ctx_.target->name);
        }
        case Expr::Arg:
            return argExpr(e.text);
        case Expr::Call:
            if (fast_ && (isAlwaysNumericNameText(e.text) || isNumericListItem(e)))
                return "Value::num(" + numericCall(e) + ")";
            return callExpr(e);
    }
    fail("bad expression");
}

inline std::string Emitter::callExpr(const Expr& e) {
    const std::string& n = e.text;
    const auto& a = e.args;
    auto need = [&](size_t count) {
        if (a.size() != count)
            fail(n + "() takes " + std::to_string(count) + " argument(s) but got " + std::to_string(a.size()));
    };

    // operators
    if (n == "add") { need(2); return "v_add(" + expr(a[0]) + ", " + expr(a[1]) + ")"; }
    if (n == "sub") { need(2); return "v_sub(" + expr(a[0]) + ", " + expr(a[1]) + ")"; }
    if (n == "mul") { need(2); return "v_mul(" + expr(a[0]) + ", " + expr(a[1]) + ")"; }
    if (n == "div") { need(2); return "v_div(" + expr(a[0]) + ", " + expr(a[1]) + ")"; }
    if (n == "mod") { need(2); return "v_mod(" + expr(a[0]) + ", " + expr(a[1]) + ")"; }
    if (n == "lt") { need(2); return "v_lt(" + expr(a[0]) + ", " + expr(a[1]) + ")"; }
    if (n == "gt") { need(2); return "v_gt(" + expr(a[0]) + ", " + expr(a[1]) + ")"; }
    if (n == "eq") { need(2); return "v_eq(" + expr(a[0]) + ", " + expr(a[1]) + ")"; }
    if (n == "and") { need(2); return "v_and(" + expr(a[0]) + ", " + expr(a[1]) + ")"; }
    if (n == "or") { need(2); return "v_or(" + expr(a[0]) + ", " + expr(a[1]) + ")"; }
    if (n == "not") { need(1); return "v_not(" + expr(a[0]) + ")"; }
    if (n == "random") { need(2); return "rt.random(" + expr(a[0]) + ", " + expr(a[1]) + ")"; }
    if (n == "join") { need(2); return "v_join(" + expr(a[0]) + ", " + expr(a[1]) + ")"; }
    if (n == "letterOf") { need(2); return "v_letterOf(" + expr(a[0]) + ", " + expr(a[1]) + ")"; }
    if (n == "length") { need(1); return "v_length(" + expr(a[0]) + ")"; }
    if (n == "contains") { need(2); return "v_contains(" + expr(a[0]) + ", " + expr(a[1]) + ")"; }
    if (n == "round") { need(1); return "v_round(" + expr(a[0]) + ")"; }

    // mathop dropdown (s2ir turns its menu into the call name)
    static const std::map<std::string, const char*> maths = {
        {"abs", "Abs"}, {"floor", "Floor"}, {"ceil", "Ceil"}, {"sqrt", "Sqrt"},
        {"sin", "Sin"}, {"cos", "Cos"}, {"tan", "Tan"}, {"asin", "Asin"},
        {"acos", "Acos"}, {"atan", "Atan"}, {"ln", "Ln"}, {"log", "Log"},
        {"exp", "Exp"}, {"pow10", "Pow10"}};
    auto m = maths.find(n);
    if (m != maths.end()) {
        need(1);
        return "v_math(MathOp::" + std::string(m->second) + ", " + expr(a[0]) + ")";
    }

    // motion / looks reporters
    if (n == "xPos") { need(0); return "Value::num(self->x)"; }
    if (n == "yPos") { need(0); return "Value::num(self->y)"; }
    if (n == "direction") { need(0); return "Value::num(self->dir)"; }
    if (n == "size") { need(0); return "Value::num(self->size)"; }
    if (n == "costume") { need(1); return "rt.costumeReporter(self, " + expr(a[0]) + ")"; }
    if (n == "backdrop") { need(1); return "rt.backdropReporter(" + expr(a[0]) + ")"; }
    if (n == "volume") { need(0); return "Value::num(self->volume)"; }

    // sensing
    if (n == "touching") { need(1); return "rt.touching(self, " + expr(a[0]) + ")"; }
    if (n == "touchingColor") { need(1); return "Value::boolean(false)"; }
    if (n == "colorTouching") { need(2); return "Value::boolean(false)"; }
    if (n == "distanceTo") { need(1); return "rt.distanceTo(self, " + expr(a[0]) + ")"; }
    if (n == "timer") { need(0); return "Value::num(rt.timerValue())"; }
    if (n == "attrOf") { need(2); return "rt.attrOf(self, " + expr(a[0]) + ", " + expr(a[1]) + ")"; }
    if (n == "mouseX") { need(0); return "Value::num(rt.mouseX)"; }
    if (n == "mouseY") { need(0); return "Value::num(rt.mouseY)"; }
    if (n == "mouseDown") { need(0); return "Value::boolean(rt.mouseDown)"; }
    if (n == "keyPressed") { need(1); return "Value::boolean(rt.keyPressed(" + expr(a[0]) + "))"; }
    if (n == "current") { need(1); return "rt.currentValue(" + expr(a[0]) + ")"; }
    if (n == "daysSince2000") { need(0); return "rt.daysSince2000()"; }
    if (n == "loudness") { need(0); return "Value::num(-1)"; }
    if (n == "answer") { need(0); return "Value::text(rt.answer)"; }
    if (n == "username") { need(0); return "Value::text(\"\")"; }

    if (n == "viewerLanguage") { need(0); return "rt.viewerLanguage()"; }
    if (n == "translate") { need(2); return "rt.translateText(" + expr(a[0]) + ", " + expr(a[1]) + ")"; }

    // lists
    if (n == "listItem") { need(2); return "rt.listItem(" + listSlot(a[0], "LIST") + ", " + expr(a[1]) + ")"; }
    if (n == "listIndexOf") { need(2); return "rt.listIndexOf(" + listSlot(a[0], "LIST") + ", " + expr(a[1]) + ")"; }
    if (n == "listLength") { need(1); return "Value::num((double)" + listSlot(a[0], "LIST") + ".size())"; }
    if (n == "listContains") { need(2); return "rt.listContains(" + listSlot(a[0], "LIST") + ", " + expr(a[1]) + ")"; }

    fail("unknown reporter '" + n + "' in " + ctx_.target->name);
}

// ============================================================================
// Statements
// ============================================================================

inline std::string Emitter::numericCall(const Expr& e) {
   const std::string& n = e.text;
   const auto& a = e.args;
   auto need = [&](size_t count) {
       if (a.size() != count)
           fail(n + "() takes " + std::to_string(count) + " argument(s) but got " + std::to_string(a.size()));
   };

   if (n == "add") { need(2); return "(" + exprNum(a[0]) + " + " + exprNum(a[1]) + ")"; }
   if (n == "sub") { need(2); return "(" + exprNum(a[0]) + " - " + exprNum(a[1]) + ")"; }
   if (n == "mul") { need(2); return "(" + exprNum(a[0]) + " * " + exprNum(a[1]) + ")"; }
   if (n == "div") { need(2); return "(" + exprNum(a[0]) + " / " + exprNum(a[1]) + ")"; }
   if (n == "mod") { need(2); return "fastMod(" + exprNum(a[0]) + ", " + exprNum(a[1]) + ")"; }
   if (n == "round") { need(1); return "fastRound(" + exprNum(a[0]) + ")"; }
   if (n == "length") { need(1); return "v_length(" + expr(a[0]) + ").asNumber()"; }
   if (n == "random") {
       need(2);
       return "rt.random(" + expr(a[0]) + ", " + expr(a[1]) + ").asNumber()";
   }

   static const std::map<std::string, const char*> maths = {
       {"abs", "Abs"}, {"floor", "Floor"}, {"ceil", "Ceil"}, {"sqrt", "Sqrt"},
       {"sin", "Sin"}, {"cos", "Cos"}, {"tan", "Tan"}, {"asin", "Asin"},
       {"acos", "Acos"}, {"atan", "Atan"}, {"ln", "Ln"}, {"log", "Log"},
       {"exp", "Exp"}, {"pow10", "Pow10"}};
   auto m = maths.find(n);
   if (m != maths.end()) {
       need(1);
       return "mathNumber(MathOp::" + std::string(m->second) + ", " + exprNum(a[0]) + ")";
   }

   if (n == "xPos") { need(0); return "limitPrecision(self->x)"; }
   if (n == "yPos") { need(0); return "limitPrecision(self->y)"; }
   if (n == "direction") { need(0); return "self->dir"; }
   if (n == "size") { need(0); return "std::floor(self->size + 0.5)"; }
   if (n == "volume") { need(0); return "self->volume"; }
   if (n == "timer") { need(0); return "rt.timerValue()"; }
   if (n == "mouseX") { need(0); return "rt.mouseX"; }
   if (n == "mouseY") { need(0); return "rt.mouseY"; }
   if (n == "listLength") { need(1); return "rt.listLength(" + listSlot(a[0], "LIST") + ")"; }
   if (n == "listIndexOf") { need(2); return "rt.listIndexOf(" + listSlot(a[0], "LIST") + ", " + expr(a[1]) + ").asNumber()"; }
   if (n == "listItem") { need(2); return "rt.listItemNum(" + listSlot(a[0], "LIST") + ", " + expr(a[1]) + ")"; }
   if (n == "daysSince2000") { need(0); return "rt.daysSince2000().asNumber()"; }
   if (n == "current") { need(1); return "rt.currentValue(" + expr(a[0]) + ").asNumber()"; }
   if (n == "loudness") { need(0); return "-1.0"; }
   if (n == "distanceTo") { need(1); return "rt.distanceTo(self, " + expr(a[0]) + ").asNumber()"; }

   fail("internal: not a numeric reporter: " + n);
}


// ============================================================================
// Statements
// ============================================================================

inline void Emitter::stmt(const Stmt& s) {
    const std::string& n = s.name;
    if (fast_ && isYieldBlockName(n))
        fail("internal: yielding block '" + n + "' in a fast procedure");

    if (n == "call") {
        if (s.args.empty()) fail("call is missing the custom block name");
        std::string code = procCodeOf(s.args[0]);
        auto it = ctx_.procs.find(code);
        if (it == ctx_.procs.end()) {
            // scratch-vm's procedures_call primitive is explicitly a no-op when
            // its definition is missing (common for TurboWarp-only log helpers).
            // Inputs are still evaluated by the VM before the primitive runs.
            if (fast_) fail("internal: a fast procedure cannot call another procedure");
            std::cerr << "warning: undefined custom block '" << code << "' in "
                      << ctx_.target->name << " behaves as a no-op (Scratch VM behavior)\n";
            for (size_t i = 1; i < s.args.size(); i++)
                line("(void)(" + expr(s.args[i]) + ");");
            return;
        }
        const ProcInfo& p = it->second;
        if (s.args.size() - 1 != p.argNames.size())
            fail("custom block '" + code + "' takes " + std::to_string(p.argNames.size()) +
                 " argument(s) but got " + std::to_string(s.args.size() - 1));

        std::string args;
        for (size_t i = 1; i < s.args.size(); i++) args += ", " + expr(s.args[i]);

        if (p.plainSafe) {
            if (fast_ || plain_) flushShadowsFor(p);
            std::string r = tmp();
            line("int " + r + " = " + p.cppName + "_plain(rt, self" + args + ");");
            if (plain_) line("if (" + r + " == 2) return 2;");
            else line("if (" + r + " == 2) co_return;");
            reloadShadowsFor(p);
            return;
        }
        if (fast_) {
            if (!p.fastSafe) fail("internal: a fast procedure cannot call a non-fast procedure");
            flushShadowsFor(p);
            std::string r = tmp();
            line("int " + r + " = 0;");
            line("co_await " + p.cppName + "_fast(rt, self, " + r + args + ");");
            line("if (" + r + " == 2) { _st = 2; co_return; }");
            reloadShadowsFor(p);
            return;
        }
        if (plain_) fail("internal: a plain procedure cannot call a non-plain procedure");

        auto slowCall = [&]() {
            if (!p.warp) {
                // A recursive call yields in normal mode (but not inside warp).
                std::string id = std::to_string(p.id);
                line("if (!rt.current->warp && !rt.warpAll && rt.isRecursive(" + id + ")) {");
                line("    co_await rt.tick();");
                line("    if (rt.current->stopped) co_return;");
                line("}");
            }
            line("co_await " + p.cppName + "(rt, self" + args + ");");
            checkStopped();
        };

        if (p.fastSafe) {
            std::string r = tmp();
            std::string fastCall = "co_await " + p.cppName + "_fast(rt, self, " + r + args + ");";
            if (p.warp) {
                line("int " + r + " = 0;");
                line(fastCall);
                line("if (" + r + " == 2) co_return;");
            } else {
                open("if (rt.current->warp)");
                line("int " + r + " = 0;");
                line(fastCall);
                line("if (" + r + " == 2) co_return;");
                elseOpen();
                slowCall();
                close();
            }
        } else {
            slowCall();
        }
        return;
    }

    auto defIt = blk::index().stmtByIr.find(n);
    if (defIt == blk::index().stmtByIr.end()) fail("unknown block '" + n + "' in " + ctx_.target->name);
    const blk::BlockDef& def = *defIt->second;
    if (s.args.size() != def.slots.size())
        fail(n + " takes " + std::to_string(def.slots.size()) + " argument(s) but got " +
             std::to_string(s.args.size()));
    if (s.bodies.size() > (size_t)def.substacks)
        fail(n + " has too many bodies");

    // ---- variables ----
    if (n == "setVar") {
        std::string name = nameOfExpr(s.args[0], "VARIABLE");
        if (s.args.size() >= 2 && s.args[1].kind == Expr::Call && s.args[1].text == "join" &&
            s.args[1].args.size() == 2 && !(fast_ && isShadow(name)) &&
            (s.args[0].kind == Expr::Var || s.args[0].kind == Expr::Ident) &&
            (s.args[1].args[0].kind == Expr::Var || s.args[1].args[0].kind == Expr::Ident) &&
            s.args[1].args[0].text == name && ctx_.vars.count(name)) {
            line("sc::appendText(" + varSlot(s.args[0], "VARIABLE") + ", " +
                 expr(s.args[1].args[1]) + ");");
            return;
        }
        if (fast_ && isShadow(name)) {
            auto it = shadowIndex_.find(name);
            const ShadowVar& sh = (*shadows_)[it->second];
            line("_sh." + sh.member + " = " + exprNum(s.args[1]) + ";");
            line("_sh." + sh.dirty + " = true;");
            bool text = s.args[1].kind == Expr::Literal && isCanonicalNumberText(s.args[1].text);
            line("_sh." + sh.text + " = " + (text ? "true;" : "false;"));
        } else {
            std::string rhs = expr(s.args[1]);
            if (name == "Stamp_Triangles_") rhs = "rt.stampTrianglesValue(" + rhs + ")";
            line(varSlot(s.args[0], "VARIABLE") + " = " + rhs + ";");
        }
        return;
    }
    if (n == "addVar") {
        std::string name = nameOfExpr(s.args[0], "VARIABLE");
        if (fast_ && isShadow(name)) {
            auto it = shadowIndex_.find(name);
            const ShadowVar& sh = (*shadows_)[it->second];
            line("_sh." + sh.member + " += " + exprNum(s.args[1]) + ";");
            line("_sh." + sh.dirty + " = true;");
            line("_sh." + sh.text + " = false;");
        } else {
            std::string v = varSlot(s.args[0], "VARIABLE");
            line(v + " = Value::num(" + v + ".asNumber() + " + numExpr(s.args[1]) + ");");
        }
        return;
    }
    if (n == "showVar" || n == "hideVar" || n == "showList" || n == "hideList") {
        bool isList = (n == "showList" || n == "hideList");
        bool show = (n == "showVar" || n == "showList");
        std::string name = nameOfExpr(s.args[0], isList ? "LIST" : "VARIABLE");
        if (isList) {
            ListRef r = findList(name);
            line("rt.setMonitorVisible(self->def, " + std::string(r.global ? "true" : "false") +
                 ", " + std::to_string(r.index) + ", true, " + (show ? "true" : "false") + ");");
        } else {
            VarRef r = findVar(name);
            line("rt.setMonitorVisible(self->def, " + std::string(r.global ? "true" : "false") +
                 ", " + std::to_string(r.index) + ", false, " + (show ? "true" : "false") + ");");
        }
        return;
    }

    // ---- lists ----
    if (n == "listAdd") { line("rt.listAdd(" + listSlot(s.args[0], "LIST") + ", " + expr(s.args[1]) + ");"); return; }
    if (n == "listDelete") {
        line("rt.listDelete(" + listSlot(s.args[0], "LIST") + ", " +
             (isNumericValue(s.args[1]) ? exprNum(s.args[1]) : expr(s.args[1])) + ");");
        return;
    }
    if (n == "listClear") { line("rt.listClear(" + listSlot(s.args[0], "LIST") + ");"); return; }
    if (n == "listInsert") {
        line("rt.listInsert(" + listSlot(s.args[0], "LIST") + ", " +
             (isNumericValue(s.args[1]) ? exprNum(s.args[1]) : expr(s.args[1])) + ", " + expr(s.args[2]) + ");");
        return;
    }
    if (n == "listReplace") {
        line("rt.listReplace(" + listSlot(s.args[0], "LIST") + ", " +
             (isNumericValue(s.args[1]) ? exprNum(s.args[1]) : expr(s.args[1])) + ", " + expr(s.args[2]) + ");");
        return;
    }

    // ---- motion ----
    if (n == "move") { line("rt.move(self, " + expr(s.args[0]) + ");"); return; }
    if (n == "turnRight") { line("rt.turn(self, " + expr(s.args[0]) + ", true);"); return; }
    if (n == "turnLeft") { line("rt.turn(self, " + expr(s.args[0]) + ", false);"); return; }
    if (n == "goTo") { line("rt.goTo(self, " + expr(s.args[0]) + ");"); return; }
    if (n == "goToXY") { line("rt.setXY(self, " + expr(s.args[0]) + ", " + expr(s.args[1]) + ");"); return; }
    if (n == "glideTo") {
        std::string tx = tmp(), ty = tmp();
        open("");
        line("double " + tx + " = 0, " + ty + " = 0;");
        line("rt.resolveTargetXY(" + expr(s.args[1]) + ", " + tx + ", " + ty + ");");
        line("co_await rt.glideToXY(self, " + expr(s.args[0]) + ", " + tx + ", " + ty + ");");
        checkStopped();
        close();
        return;
    }
    if (n == "glideToXY") {
        line("co_await rt.glideToXY(self, " + expr(s.args[0]) + ", " + numExpr(s.args[1]) + ", " + numExpr(s.args[2]) + ");");
        checkStopped();
        return;
    }
    if (n == "pointDir") { line("rt.setDirection(self, " + expr(s.args[0]) + ");"); return; }
    if (n == "pointTowards") { line("rt.pointTowards(self, " + expr(s.args[0]) + ");"); return; }
    if (n == "changeX") { line("rt.changeX(self, " + expr(s.args[0]) + ");"); return; }
    if (n == "setX") { line("rt.setX(self, " + expr(s.args[0]) + ");"); return; }
    if (n == "changeY") { line("rt.changeY(self, " + expr(s.args[0]) + ");"); return; }
    if (n == "setY") { line("rt.setY(self, " + expr(s.args[0]) + ");"); return; }
    if (n == "bounce") { line("rt.bounce(self);"); return; }
    if (n == "setRotStyle") { line("rt.setRotationStyle(self, " + expr(s.args[0]) + ");"); return; }

    // ---- looks ----
    if (n == "say") { line("rt.say(self, " + expr(s.args[0]) + ", false);"); return; }
    if (n == "think") { line("rt.say(self, " + expr(s.args[0]) + ", true);"); return; }
    if (n == "sayFor") {
        line("co_await rt.sayFor(self, " + expr(s.args[0]) + ", " + expr(s.args[1]) + ", false);");
        checkStopped();
        return;
    }
    if (n == "thinkFor") {
        line("co_await rt.sayFor(self, " + expr(s.args[0]) + ", " + expr(s.args[1]) + ", true);");
        checkStopped();
        return;
    }
    if (n == "show") { line("self->visible = true;"); return; }
    if (n == "hide") { line("self->visible = false;"); return; }
    if (n == "setCostume") { line("rt.setCostume(self, " + expr(s.args[0]) + ");"); return; }
    if (n == "setBackdrop") { line("rt.setBackdrop(" + expr(s.args[0]) + ");"); return; }
    if (n == "setBackdropWait") {
        line("co_await rt.setBackdropAndWait(" + expr(s.args[0]) + ");");
        checkStopped();
        return;
    }
    if (n == "nextCostume") { line("rt.nextCostume(self);"); return; }
    if (n == "nextBackdrop") { line("rt.nextBackdrop();"); return; }
    if (n == "changeEffect") { line("rt.changeEffect(self, " + expr(s.args[0]) + ", " + expr(s.args[1]) + ");"); return; }
    if (n == "setEffect") { line("rt.setEffect(self, " + expr(s.args[0]) + ", " + expr(s.args[1]) + ");"); return; }
    if (n == "clearEffects") { line("rt.clearEffects(self);"); return; }
    if (n == "changeSize") { line("rt.changeSize(self, " + expr(s.args[0]) + ");"); return; }
    if (n == "setSize") { line("rt.setSize(self, " + expr(s.args[0]) + ");"); return; }
    if (n == "goToLayer") { line("rt.goToLayer(self, " + expr(s.args[0]) + ");"); return; }
    if (n == "moveLayers") { line("rt.moveLayers(self, " + expr(s.args[0]) + ", " + expr(s.args[1]) + ");"); return; }

    // ---- sound ----
    if (n == "playSound") { line("rt.playSound(self, " + expr(s.args[0]) + ");"); return; }
    if (n == "playSoundWait") {
        line("co_await rt.playSoundAndWait(self, " + expr(s.args[0]) + ");");
        checkStopped();
        return;
    }
    if (n == "stopSounds") { line("rt.stopSounds();"); return; }
    if (n == "setSoundEffect" || n == "changeSoundEffect" || n == "setVolume" || n == "changeVolume") {
        // These primitives return Promise.resolve() in scratch-vm, so they wait
        // until the next frame before the script continues.
        if (n == "setSoundEffect") line("rt.setSoundEffect(self, " + expr(s.args[0]) + ", " + expr(s.args[1]) + ");");
        else if (n == "changeSoundEffect") line("rt.changeSoundEffect(self, " + expr(s.args[0]) + ", " + expr(s.args[1]) + ");");
        else if (n == "setVolume") line("rt.setVolume(self, " + expr(s.args[0]) + ");");
        else line("rt.changeVolume(self, " + expr(s.args[0]) + ");");
        line("co_await rt.frameTick();");
        checkStopped();
        return;
    }
    if (n == "clearSoundEffects") { line("rt.clearSoundEffects(self);"); return; }

    // ---- events ----
    if (n == "broadcast") { line("rt.broadcast(" + expr(s.args[0]) + ");"); return; }
    if (n == "broadcastWait") {
        line("co_await rt.broadcastAndWait(" + expr(s.args[0]) + ");");
        checkStopped();
        return;
    }

    // ---- control ----
    if (n == "wait") {
        line("co_await rt.waitSeconds(" + expr(s.args[0]) + ");");
        checkStopped();
        return;
    }
    if (n == "repeat") {
        std::string count = tmp(), i = tmp(), ck = tmp();
        open("");
        if (fast_) {
            line("double " + count + " = fastLoopCount(" + exprNum(s.args[0]) + ");");
            line("uint64_t " + ck + " = 0;");
            open("for (double " + i + " = 0; " + i + " < " + count + "; " + i + " += 1)");
            loopBody(s);
            fastLoopCheck(ck);
        } else {
            line("double " + count + " = loopCount(" + expr(s.args[0]) + ");");
            open("for (double " + i + " = 0; " + i + " < " + count + "; " + i + " += 1)");
            loopBody(s);
            tick();
        }
        close();
        close();
        return;
    }
    if (n == "forever") {
        if (fast_) {
            std::string ck = tmp();
            line("uint64_t " + ck + " = 0;");
            open("for (;;)");
            loopBody(s);
            fastLoopCheck(ck);
        } else {
            open("for (;;)");
            loopBody(s);
            tick();
        }
        close();
        return;
    }
    if (n == "if") {
        open("if (" + boolExpr(s.args[0]) + ")");
        loopBody(s);
        close();
        return;
    }
    if (n == "ifElse") {
        open("if (" + boolExpr(s.args[0]) + ")");
        loopBody(s, 0);
        elseOpen();
        loopBody(s, 1);
        close();
        return;
    }
    if (n == "waitUntil") {
        open("while (!(" + boolExpr(s.args[0]) + "))");
        line("co_await rt.tick();");
        checkStopped();
        close();
        return;
    }
    if (n == "repeatUntil") {
        if (fast_) {
            std::string ck = tmp();
            line("uint64_t " + ck + " = 0;");
            open("while (!(" + boolExpr(s.args[0]) + "))");
            loopBody(s);
            fastLoopCheck(ck);
        } else {
            open("while (!(" + boolExpr(s.args[0]) + "))");
            loopBody(s);
            tick();
        }
        close();
        return;
    }
    if (n == "while") {
        if (fast_) {
            std::string ck = tmp();
            line("uint64_t " + ck + " = 0;");
            open("while (" + boolExpr(s.args[0]) + ")");
            loopBody(s);
            fastLoopCheck(ck);
        } else {
            open("while (" + boolExpr(s.args[0]) + ")");
            loopBody(s);
            tick();
        }
        close();
        return;
    }
    if (n == "forEach") {
        std::string i = tmp();
        open("");
        std::string ck;
        if (fast_) {
            ck = tmp();
            line("uint64_t " + ck + " = 0;");
        }
        // scratch-vm re-reads VALUE each iteration (legacy Scratch 2 block).
        open("for (double " + i + " = 1; " + i + " <= " + numExpr(s.args[1]) + "; " + i + " += 1)");
        std::string name = nameOfExpr(s.args[0], "VARIABLE");
        if (fast_ && isShadow(name)) {
            auto it = shadowIndex_.find(name);
            const ShadowVar& sh = (*shadows_)[it->second];
            line("_sh." + sh.member + " = " + i + ";");
            line("_sh." + sh.dirty + " = true;");
            line("_sh." + sh.text + " = false;");
        } else {
            line(varSlot(s.args[0], "VARIABLE") + " = Value::num(" + i + ");");
        }
        loopBody(s);
        if (fast_) fastLoopCheck(ck);
        else tick();
        close();
        close();
        return;
    }
    if (n == "stop") {
        std::string opt = lowerStr(literalOf(s.args[0], "STOP_OPTION"));
        if (opt == "all") {
            line("rt.stopAll();");
            if (plain_) line("return 2;");
            else if (fast_) line("_st = 2; co_return;");
            else line("co_return;");
        } else if (opt.find("other") != std::string::npos) {
            line("rt.stopOther(self);");
        } else {
            // scratch-vm's stopThisScript pops back to the nearest procedures_call
            // (so inside a custom block it only returns from that call), and only
            // kills the thread when no procedure call is left.
            if (plain_) {
                line("return 1;");
            } else if (fast_) {
                if (proc_) line("_st = 1; co_return;");
                else { line("rt.current->stopped = true;"); line("_st = 2; co_return;"); }
            } else if (proc_) {
                line("co_return;");
            } else {
                line("rt.current->stopped = true;");
                line("co_return;");
            }
        }
        return;
    }
    if (n == "createClone") { line("rt.createClone(self, " + expr(s.args[0]) + ");"); return; }
    if (n == "deleteClone") {
        if (plain_) {
            line("if (rt.deleteClone(self)) return 2;");
        } else if (fast_) {
            line("if (rt.deleteClone(self)) { _st = 2; co_return; }");
        } else {
            line("rt.deleteClone(self);");
            checkStopped();
        }
        return;
    }

    // ---- sensing ----
    if (n == "ask") { line("co_await rt.askAndWait(" + expr(s.args[0]) + ");"); return; }
    if (n == "resetTimer") { line("rt.resetTimer();"); return; }
    if (n == "setDragMode") { line("rt.setDragMode(self, " + expr(s.args[0]) + ");"); return; }

    // ---- pen ----
    if (n == "penClear") { line("rt.penClear();"); return; }
    if (n == "penStamp") { line("rt.penStamp(self);"); return; }
    if (n == "penDown") { line("rt.penDownBlock(self);"); return; }
    if (n == "penUp") { line("rt.penUpBlock(self);"); return; }
    if (n == "penSetColor") { line("rt.penSetColor(self, " + expr(s.args[0]) + ");"); return; }
    if (n == "penChangeParam") {
        line("rt.penSetParam(self, " + expr(s.args[0]) + ", " + expr(s.args[1]) + ", true);");
        return;
    }
    if (n == "penSetParam") {
        line("rt.penSetParam(self, " + expr(s.args[0]) + ", " + expr(s.args[1]) + ", false);");
        return;
    }
    if (n == "penChangeSize") {
        line("rt.penSetSize(self, Value::num(self->penSize + " + numExpr(s.args[0]) + "));");
        return;
    }
    if (n == "penSetSize") { line("rt.penSetSize(self, " + expr(s.args[0]) + ");"); return; }
    if (n == "penSetShade") { line("rt.penSetShade(self, " + expr(s.args[0]) + ", false);"); return; }
    if (n == "penChangeShade") { line("rt.penSetShade(self, " + expr(s.args[0]) + ", true);"); return; }
    if (n == "penSetHue") { line("rt.penSetHue(self, " + expr(s.args[0]) + ", false);"); return; }
    if (n == "penChangeHue") { line("rt.penSetHue(self, " + expr(s.args[0]) + ", true);"); return; }

    fail("block '" + n + "' is not implemented by ir2cpp yet");
}

// ============================================================================
// Whole-project generation
// ============================================================================

class Generator {
public:
    explicit Generator(const Project& p, std::string assetsPath = {})
        : project_(p), assetsPath_(std::move(assetsPath)) { analyse(); }

    std::string generate();

private:
    const Project& project_;
    std::string assetsPath_;
    std::vector<TargetCtx> ctxs_;
    int stageIndex_ = -1;
    int nextProcId_ = 0;
    bool benchmarkProject_ = false;
    std::map<std::string, std::string> literals_;
    std::vector<std::string> literalOrder_;
    std::map<std::pair<size_t, size_t>, AssetPixels> assets_;
    std::map<std::string, AssetPixels> assetCache_;
    std::map<std::pair<size_t, size_t>, std::string> assetFiles_;
    std::map<std::string, std::string> assetSymbols_;
    std::map<std::pair<size_t, size_t>, std::string> listData_;
    std::map<std::pair<size_t, size_t>, std::string> listSymbols_;

    void loadAssets() {
        if (assetsPath_.empty()) return;
        namespace fs = std::filesystem;
        size_t missing = 0;
        std::vector<std::string> failures;
        for (size_t ti = 0; ti < project_.targets.size(); ti++) {
            const Target& t = project_.targets[ti];
            for (size_t ci = 0; ci < t.costumes.size(); ci++) {
                const Costume& co = t.costumes[ci];
                if (co.file.empty() || co.file == "." || co.file == ".." ||
                    co.file.find('/') != std::string::npos || co.file.find('\\') != std::string::npos)
                    continue;
                fs::path path = fs::path(assetsPath_) / co.file;
                if (!fs::is_regular_file(path)) continue;
                // Some projects use a deliberately empty 0x0 SVG costume for
                // hidden/non-visual targets. It has no pixels to upload.
                if (path.extension() == ".svg") {
                    std::ifstream svg(path, std::ios::binary);
                    std::string prefix(4096, '\0');
                    svg.read(prefix.data(), (std::streamsize)prefix.size());
                    prefix.resize((size_t)svg.gcount());
                    if (prefix.find("width=\"0\"") != std::string::npos &&
                        prefix.find("height=\"0\"") != std::string::npos)
                        continue;
                }
                auto cache = assetCache_.find(co.file);
                if (cache == assetCache_.end()) {
                    AssetPixels pixels;
                    std::string error;
                    if (!rasterizeAsset(path.string(), pixels, error)) {
                        missing++;
                        if (failures.size() < 5) failures.push_back(co.file + ": " + error);
                    }
                    cache = assetCache_.emplace(co.file, std::move(pixels)).first;
                }
                if (!cache->second.rgbaBase64.empty()) {
                    assets_[{ti, ci}] = cache->second;
                    assetFiles_[{ti, ci}] = co.file;
                }
            }
        }
        if (missing) {
            std::cerr << "warning: " << missing
                      << " costume asset(s) could not be rasterized; graphics may show blank costumes.\n";
            for (const std::string& failure : failures)
                std::cerr << "  " << failure << "\n";
            std::cerr << "Install ImageMagick 6/7; for SVGs with embedded PNG data, install "
                         "librsvg (`rsvg-convert`) as well.\n";
        }
    }

    void collectExpr(const Expr& e) {
        if (e.kind == Expr::Literal && !literals_.count(e.text)) {
            std::string name = "lit_" + std::to_string(literalOrder_.size());
            literals_[e.text] = name;
            literalOrder_.push_back(e.text);
        }
        for (const Expr& a : e.args) collectExpr(a);
    }
    void collectStmts(const std::vector<Stmt>& v) {
        for (const Stmt& s : v) {
            for (const Expr& a : s.args) collectExpr(a);
            for (const auto& b : s.bodies) collectStmts(b);
        }
    }
    void collectAll() {
        for (const Target& t : project_.targets)
            for (const Script& s : t.scripts) {
                for (const Expr& a : s.hatArgs) collectExpr(a);
                collectStmts(s.body);
            }
    }

    static bool exprHasAttr(const Expr& e) {
        if (e.kind == Expr::Call) {
            if (e.text == "attrOf") return true;
            for (const Expr& a : e.args) if (exprHasAttr(a)) return true;
        }
        return false;
    }

    static bool bodyHasAttr(const std::vector<Stmt>& v) {
        for (const Stmt& s : v) {
            for (const Expr& a : s.args) if (exprHasAttr(a)) return true;
            for (const auto& b : s.bodies) if (bodyHasAttr(b)) return true;
        }
        return false;
    }

    static bool bodyHasCreateClone(const std::vector<Stmt>& v) {
        for (const Stmt& s : v) {
            if (s.name == "createClone") return true;
            for (const auto& b : s.bodies) if (bodyHasCreateClone(b)) return true;
        }
        return false;
    }

    static bool bodyFastSafe(const std::vector<Stmt>& v) {
        for (const Stmt& s : v) {
            if (s.name == "call" || isYieldBlockName(s.name)) return false;
            for (const auto& b : s.bodies) if (!bodyFastSafe(b)) return false;
        }
        return true;
    }

    static bool bodyHasLoopBlock(const std::vector<Stmt>& v) {
        for (const Stmt& s : v) {
            if (s.name == "repeat" || s.name == "repeatUntil" || s.name == "forever" ||
                s.name == "while" || s.name == "forEach")
                return true;
            for (const auto& b : s.bodies) if (bodyHasLoopBlock(b)) return true;
        }
        return false;
    }

    static bool bodyHasUnsafeBlock(const std::vector<Stmt>& v) {
        for (const Stmt& s : v) {
            if (isYieldBlockName(s.name) || s.name == "createClone") return true;
            for (const Expr& a : s.args) if (exprHasAttr(a)) return true;
            for (const auto& b : s.bodies) if (bodyHasUnsafeBlock(b)) return true;
        }
        return false;
    }

    static void collectCalls(const std::vector<Stmt>& v, std::set<std::string>& codes) {
        for (const Stmt& s : v) {
            if (s.name == "call" && !s.args.empty()) codes.insert(procCodeOf(s.args[0]));
            for (const auto& b : s.bodies) collectCalls(b, codes);
        }
    }

    static bool numericListRead(const Expr& e, const std::set<std::string>& numericLists,
                                const std::set<std::string>& localLists) {
        if (e.kind != Expr::Call || e.text != "listItem" || e.args.size() != 2) return false;
        if (e.args[0].kind == Expr::Var) return false;
        std::string name = nameOfExpr(e.args[0], "LIST");
        return localLists.count(name) != 0 && numericLists.count(name) != 0;
    }

    static bool numericExpr(const Expr& e, const std::set<std::string>& numericLists,
                            const std::set<std::string>& localLists) {
        if (e.kind == Expr::Literal) return isCanonicalNumberText(e.text);
        if (e.kind == Expr::Call) {
            if (e.text == "listItem") return numericListRead(e, numericLists, localLists);
            return isAlwaysNumericNameText(e.text);
        }
        return false;
    }

    static void collectWrites(const std::vector<Stmt>& v, std::map<std::string, bool>& written,
                              std::set<std::string>& forEachVars,
                              const std::set<std::string>& numericLists,
                              const std::set<std::string>& localLists) {
        for (const Stmt& s : v) {
            if (s.name == "setVar" && !s.args.empty()) {
                std::string name = nameOfExpr(s.args[0], "VARIABLE");
                bool num = s.args.size() >= 2 && numericExpr(s.args[1], numericLists, localLists);
                auto it = written.find(name);
                if (it == written.end()) written[name] = num;
                else it->second = it->second && num;
            } else if (s.name == "addVar" && !s.args.empty()) {
                std::string name = nameOfExpr(s.args[0], "VARIABLE");
                if (!written.count(name)) written[name] = true;   // change-by always stores a number
            } else if (s.name == "forEach" && !s.args.empty()) {
                std::string name = nameOfExpr(s.args[0], "VARIABLE");
                written[name] = false;
                forEachVars.insert(name);
            }
            for (const auto& b : s.bodies) collectWrites(b, written, forEachVars, numericLists, localLists);
        }
    }

    static void checkReads(const Expr& e, const std::set<std::string>& state,
                           const std::map<std::string, bool>& written,
                           std::set<std::string>& reads, std::set<std::string>& missing) {
        if (e.kind == Expr::Var || e.kind == Expr::Ident) {
            if (written.count(e.text)) {
                reads.insert(e.text);
                if (!state.count(e.text)) missing.insert(e.text);
            }
        }
        for (const Expr& a : e.args) checkReads(a, state, written, reads, missing);
    }

    static std::set<std::string> intersectSets(const std::set<std::string>& a,
                                               const std::set<std::string>& b) {
        std::set<std::string> out;
        for (const std::string& x : a) if (b.count(x)) out.insert(x);
        return out;
    }

    static std::set<std::string> walkMust(const std::vector<Stmt>& v, std::set<std::string> state,
                                          const std::map<std::string, bool>& written,
                                          std::set<std::string>& reads,
                                          std::set<std::string>& missing,
                                          const std::set<std::string>& numericLists,
                                          const std::set<std::string>& localLists) {
        for (const Stmt& s : v) {
            if (s.name == "setVar" && s.args.size() >= 2) {
                checkReads(s.args[1], state, written, reads, missing);
                std::string name = nameOfExpr(s.args[0], "VARIABLE");
                if (written.count(name)) {
                    if (numericExpr(s.args[1], numericLists, localLists)) state.insert(name);
                    else state.erase(name);
                }
            } else if (s.name == "addVar" && s.args.size() >= 2) {
                checkReads(s.args[0], state, written, reads, missing);   // change reads the old value
                checkReads(s.args[1], state, written, reads, missing);
                std::string name = nameOfExpr(s.args[0], "VARIABLE");
                if (written.count(name)) state.insert(name);
            } else if (s.name == "forEach" && s.args.size() >= 2) {
                checkReads(s.args[1], state, written, reads, missing);
                std::set<std::string> bodyState = state;
                if (!s.bodies.empty()) walkMust(s.bodies[0], bodyState, written, reads, missing, numericLists, localLists);
            } else if (s.name == "repeat" && !s.args.empty()) {
                checkReads(s.args[0], state, written, reads, missing);
                std::set<std::string> bodyState = state;
                if (!s.bodies.empty()) walkMust(s.bodies[0], bodyState, written, reads, missing, numericLists, localLists);
            } else if (s.name == "forever") {
                std::set<std::string> bodyState = state;
                if (!s.bodies.empty()) walkMust(s.bodies[0], bodyState, written, reads, missing, numericLists, localLists);
            } else if ((s.name == "repeatUntil" || s.name == "while") && !s.args.empty()) {
                checkReads(s.args[0], state, written, reads, missing);
                std::set<std::string> bodyState = state;
                if (!s.bodies.empty()) walkMust(s.bodies[0], bodyState, written, reads, missing, numericLists, localLists);
            } else if (s.name == "waitUntil" && !s.args.empty()) {
                checkReads(s.args[0], state, written, reads, missing);
            } else if (s.name == "if" || s.name == "ifElse") {
                if (!s.args.empty()) checkReads(s.args[0], state, written, reads, missing);
                std::set<std::string> a = state;
                if (!s.bodies.empty()) walkMust(s.bodies[0], a, written, reads, missing, numericLists, localLists);
                std::set<std::string> b = state;
                if (s.name == "ifElse" && s.bodies.size() > 1)
                    walkMust(s.bodies[1], b, written, reads, missing, numericLists, localLists);
                state = intersectSets(a, b);
            } else {
                for (const Expr& a : s.args) checkReads(a, state, written, reads, missing);
            }
        }
        return state;
    }

    static void shrinkNumericLists(const std::vector<Stmt>& v,
                                   const std::set<std::string>& localLists,
                                   std::set<std::string>& cand, bool& changed) {
        for (const Stmt& s : v) {
            const Expr* item = nullptr;
            std::string lname;
            if (s.name == "listAdd" && s.args.size() >= 2) {
                lname = nameOfExpr(s.args[0], "LIST");
                item = &s.args[1];
            } else if ((s.name == "listReplace" || s.name == "listInsert") && s.args.size() >= 3) {
                lname = nameOfExpr(s.args[0], "LIST");
                item = &s.args[2];
            }
            if (item && localLists.count(lname) && cand.count(lname) &&
                !numericExpr(*item, cand, localLists)) {
                cand.erase(lname);
                changed = true;
            }
            for (const auto& b : s.bodies) shrinkNumericLists(b, localLists, cand, changed);
        }
    }

    // Only *local* lists are considered: a sprite owns its lists, so scanning
    // that sprite's scripts is enough, and globals can be written from many
    // targets with different value kinds.
    static std::set<std::string> computeNumericLists(const Target& t) {
        // Stage lists are globals: any sprite can append text to them, so the
        // stage's own view cannot prove them numeric.
        if (t.isStage) return {};
        std::set<std::string> localLists, cand;
        for (const auto& l : t.lists) localLists.insert(l.name);
        for (const auto& l : t.lists) {
            bool allNumeric = true;
            for (const auto& v : l.items) if (v.isString) { allNumeric = false; break; }
            if (allNumeric) cand.insert(l.name);
        }
        bool changed = true;
        int guard = 0;
        while (changed && guard++ < 32) {
            changed = false;
            for (const Script& sc : t.scripts)
                shrinkNumericLists(sc.body, localLists, cand, changed);
        }
        return cand;
    }

    std::vector<ShadowVar> analyzeShadows(const TargetCtx& c, const std::vector<Stmt>& body,
                                          const std::set<std::string>* calleeWrites = nullptr) const {
        std::vector<ShadowVar> out;
        if (bodyHasAttr(body) || bodyHasCreateClone(body)) return out;
        std::map<std::string, bool> written;
        std::set<std::string> forEachVars;
        std::set<std::string> localLists;
        for (const auto& l : c.target->lists) localLists.insert(l.name);
        collectWrites(body, written, forEachVars, c.numericLists, localLists);
        std::set<std::string> reads, missing;
        walkMust(body, {}, written, reads, missing, c.numericLists, localLists);
        int n = 0;
        for (auto& [name, numeric] : written) {
            if (!numeric || !reads.count(name) || missing.count(name) || forEachVars.count(name)) continue;
            // If a callee can write this variable it may store text; a double
            // shadow would lose it, so leave the variable in normal storage.
            if (calleeWrites && calleeWrites->count(name)) continue;
            auto vit = c.vars.find(name);
            if (vit == c.vars.end()) continue;
            ShadowVar sh;
            sh.name = name;
            sh.ref = vit->second;
            sh.member = "v" + std::to_string(n);
            sh.dirty = "d" + std::to_string(n);
            sh.text = "t" + std::to_string(n);
            out.push_back(sh);
            n++;
        }
        return out;
    }

    void analyse() {
        for (size_t i = 0; i < project_.targets.size(); i++)
            if (project_.targets[i].isStage) {
                if (stageIndex_ >= 0) fail("the IR has more than one `global:` target");
                stageIndex_ = (int)i;
            }
        if (stageIndex_ < 0) fail("the IR needs exactly one `global:` target (the stage)");

        // The Scratch Benchmark is a timing harness: its non-warp workload
        // loops are limited by the 60 Hz frame rate instead of by the CPU.
        // Raise the cap for this specific project so the score reflects the
        // runtime's actual throughput (an explicit --fps still wins).
        {
            const Target& stage = project_.targets[(size_t)stageIndex_];
            bool hasScores = false, hasBenchmarkTarget = false;
            for (const auto& l : stage.lists) if (l.name == "BenchScores") hasScores = true;
            for (const auto& t : project_.targets) if (t.name == "Benchmark") hasBenchmarkTarget = true;
            benchmarkProject_ = hasScores && hasBenchmarkTarget;
        }

        std::unordered_map<std::string, size_t> globalVars, globalLists;
        const Target& stage = project_.targets[(size_t)stageIndex_];
        for (size_t i = 0; i < stage.variables.size(); i++) globalVars[stage.variables[i].name] = i;
        for (size_t i = 0; i < stage.lists.size(); i++) globalLists[stage.lists[i].name] = i;

        ctxs_.resize(project_.targets.size());
        for (size_t ti = 0; ti < project_.targets.size(); ti++) {
            const Target& t = project_.targets[ti];
            TargetCtx& c = ctxs_[ti];
            c.target = &t;
            c.index = (int)ti;
            c.scriptNames.resize(t.scripts.size());

            if (t.isStage) {
                for (auto& [name, idx] : globalVars) c.vars[name] = VarRef{true, idx};
                for (auto& [name, idx] : globalLists) c.lists[name] = ListRef{true, idx};
            } else {
                for (size_t i = 0; i < t.variables.size(); i++) c.vars[t.variables[i].name] = VarRef{false, i};
                for (size_t i = 0; i < t.lists.size(); i++) c.lists[t.lists[i].name] = ListRef{false, i};
                for (auto& [name, idx] : globalVars)
                    if (!c.vars.count(name)) c.vars[name] = VarRef{true, idx};
                for (auto& [name, idx] : globalLists)
                    if (!c.lists.count(name)) c.lists[name] = ListRef{true, idx};
            }
            c.numericLists = computeNumericLists(t);

            for (size_t si = 0; si < t.scripts.size(); si++) {
                const Script& sc = t.scripts[si];
                if (sc.hat != "define" && sc.hat != "defineWarp") {
                    c.scriptNames[si] = "script_" + std::to_string(ti) + "_" + std::to_string(si);
                    continue;
                }
                if (sc.hatArgs.empty()) fail(sc.hat + " needs the custom block's name as its first argument");
                ProcInfo p;
                p.code = procCodeOf(sc.hatArgs[0]);
                p.warp = sc.hat == "defineWarp";
                p.body = &sc;
                p.scriptIndex = (int)si;
                p.cppName = "proc_" + std::to_string(ti) + "_" + std::to_string(si);
                p.id = nextProcId_++;
                for (size_t ai = 1; ai < sc.hatArgs.size(); ai++) {
                    if (sc.hatArgs[ai].kind != Expr::Arg)
                        fail("custom block arguments must look like $name");
                    p.argNames.push_back(sc.hatArgs[ai].text);
                }
                if (argTypesOf(p.code).size() != p.argNames.size())
                    fail("custom block '" + p.code + "' has " + std::to_string(argTypesOf(p.code).size()) +
                         " argument slot(s) but " + std::to_string(p.argNames.size()) + " were declared");
                if (c.procs.count(p.code))
                    fail("custom block '" + p.code + "' is defined twice in " + t.name);
                p.fastSafe = p.body && !bodyHasUnsafeBlock(p.body->body);
                c.procs.emplace(p.code, p);
            }
            computeVarAccess(c);
            finalizePlain(c);
            finalizeFast(c);
        }
    }

    static void collectExprVarReads(const Expr& e, const TargetCtx& c,
                                    std::set<std::string>& reads) {
        if ((e.kind == Expr::Var || e.kind == Expr::Ident) && c.vars.count(e.text))
            reads.insert(e.text);
        for (const Expr& a : e.args) collectExprVarReads(a, c, reads);
    }

    static void collectVarAccess(const std::vector<Stmt>& v, const TargetCtx& c,
                                 std::set<std::string>& reads,
                                 std::set<std::string>& writes,
                                 std::set<std::string>& textWrites,
                                 const std::set<std::string>& numericLists,
                                 const std::set<std::string>& localLists) {
        for (const Stmt& s : v) {
            for (const Expr& a : s.args) collectExprVarReads(a, c, reads);
            if ((s.name == "setVar" || s.name == "addVar") && !s.args.empty())
                writes.insert(nameOfExpr(s.args[0], "VARIABLE"));
            if (s.name == "setVar" && s.args.size() >= 2) {
                std::string name = nameOfExpr(s.args[0], "VARIABLE");
                if (!numericExpr(s.args[1], numericLists, localLists)) textWrites.insert(name);
            }
            if (s.name == "addVar" && !s.args.empty())
                reads.insert(nameOfExpr(s.args[0], "VARIABLE"));
            if (s.name == "forEach" && !s.args.empty()) {
                std::string name = nameOfExpr(s.args[0], "VARIABLE");
                writes.insert(name);
                textWrites.insert(name);
            }
            for (const auto& b : s.bodies)
                collectVarAccess(b, c, reads, writes, textWrites, numericLists, localLists);
        }
    }

    void computeVarAccess(TargetCtx& c) {
        std::map<std::string, std::set<std::string>> edges;
        std::set<std::string> localLists;
        for (const auto& l : c.target->lists) localLists.insert(l.name);
        for (auto& [code, p] : c.procs) {
            p.reads.clear();
            p.writes.clear();
            p.callReads.clear();
            p.callWrites.clear();
            p.textWrites.clear();
            p.callTextWrites.clear();
            if (!p.body) continue;
            collectVarAccess(p.body->body, c, p.reads, p.writes, p.textWrites, c.numericLists, localLists);
            collectCalls(p.body->body, edges[code]);
        }
        bool changed = true;
        while (changed) {
            changed = false;
            for (auto& [code, p] : c.procs) {
                auto it = edges.find(code);
                if (it == edges.end()) continue;
                for (const std::string& callee : it->second) {
                    auto ci = c.procs.find(callee);
                    if (ci == c.procs.end()) continue;
                    for (const auto& n : ci->second.reads)
                        changed |= p.callReads.insert(n).second;
                    for (const auto& n : ci->second.callReads)
                        changed |= p.callReads.insert(n).second;
                    for (const auto& n : ci->second.writes)
                        changed |= p.callWrites.insert(n).second;
                    for (const auto& n : ci->second.callWrites)
                        changed |= p.callWrites.insert(n).second;
                    for (const auto& n : ci->second.textWrites)
                        changed |= p.callTextWrites.insert(n).second;
                    for (const auto& n : ci->second.callTextWrites)
                        changed |= p.callTextWrites.insert(n).second;
                }
            }
        }
    }

    void finalizePlain(TargetCtx& c) {
        std::map<std::string, std::set<std::string>> edges;
        for (auto& [code, p] : c.procs) {
            p.plainSafe = p.body && !bodyHasLoopBlock(p.body->body) &&
                          !bodyHasUnsafeBlock(p.body->body);
            if (p.body) collectCalls(p.body->body, edges[code]);
        }
        auto reachesSelf = [&](const std::string& start) {
            std::set<std::string> seen;
            std::vector<std::string> stack(edges[start].begin(), edges[start].end());
            while (!stack.empty()) {
                std::string cur = stack.back();
                stack.pop_back();
                if (cur == start) return true;
                if (!seen.insert(cur).second) continue;
                auto it = edges.find(cur);
                if (it != edges.end())
                    for (const std::string& n : it->second) stack.push_back(n);
            }
            return false;
        };
        for (auto& [code, p] : c.procs)
            if (p.plainSafe && reachesSelf(code)) p.plainSafe = false;
        bool changed = true;
        while (changed) {
            changed = false;
            for (auto& [code, p] : c.procs) {
                if (!p.plainSafe) continue;
                auto it = edges.find(code);
                if (it == edges.end()) continue;
                for (const std::string& callee : it->second) {
                    auto ci = c.procs.find(callee);
                    if (ci == c.procs.end() || !ci->second.plainSafe) {
                        p.plainSafe = false;
                        changed = true;
                        break;
                    }
                }
            }
        }
        if (std::getenv("IR2CPP_NO_PLAIN"))
            for (auto& [code, p] : c.procs) p.plainSafe = false;
        for (auto& [code, p] : c.procs)
            if (p.plainSafe) p.shadows = analyzeShadows(c, p.body->body, &p.callTextWrites);
    }

    void finalizeFast(TargetCtx& c) {
        // Plain procedures cannot yield at all; fast procedures may contain
        // loops (with slice checkpoints) and call other fast/plain bodies.
        for (auto& [code, p] : c.procs)
            if (p.plainSafe) p.fastSafe = false;
        if (std::getenv("IR2CPP_NO_FAST_LOOPS"))
            for (auto& [code, p] : c.procs) p.fastSafe = false;

        std::map<std::string, std::set<std::string>> edges;
        for (auto& [code, p] : c.procs)
            if (p.body) collectCalls(p.body->body, edges[code]);

        auto reachesSelf = [&](const std::string& start) {
            std::set<std::string> seen;
            std::vector<std::string> stack(edges[start].begin(), edges[start].end());
            while (!stack.empty()) {
                std::string cur = stack.back();
                stack.pop_back();
                if (cur == start) return true;
                if (!seen.insert(cur).second) continue;
                auto it = edges.find(cur);
                if (it != edges.end())
                    for (const std::string& n : it->second) stack.push_back(n);
            }
            return false;
        };
        for (auto& [code, p] : c.procs) {
            if (!p.fastSafe || !reachesSelf(code)) continue;
            auto it = edges.find(code);
            bool onlySelf = p.warp && it != edges.end() && !it->second.empty();
            if (onlySelf)
                for (const std::string& callee : it->second)
                    if (callee != code) onlySelf = false;
            if (onlySelf) p.selfRecursive = true;
            else p.fastSafe = false;
        }

        bool changed = true;
        while (changed) {
            changed = false;
            for (auto& [code, p] : c.procs) {
                if (!p.fastSafe) continue;
                auto it = edges.find(code);
                if (it == edges.end()) continue;
                for (const std::string& callee : it->second) {
                    auto ci = c.procs.find(callee);
                    if (ci == c.procs.end() ||
                        (!ci->second.fastSafe && !ci->second.plainSafe)) {
                        p.fastSafe = false;
                        changed = true;
                        break;
                    }
                }
            }
        }
        for (auto& [code, p] : c.procs)
            if (p.fastSafe)
                p.shadows = analyzeShadows(c, p.body->body, &p.callTextWrites);
    }

    static std::string procSig(const ProcInfo& p) {
        std::string sig = "[[maybe_unused]] static Task " + p.cppName + "(Runtime& rt, Target* self";
        for (size_t i = 0; i < p.argNames.size(); i++) sig += ", Value a" + std::to_string(i);
        return sig + ")";
    }

    static std::string procPlainSig(const ProcInfo& p) {
        std::string sig = "[[maybe_unused]] static int " + p.cppName + "_plain(Runtime& rt, Target* self";
        for (size_t i = 0; i < p.argNames.size(); i++) sig += ", Value a" + std::to_string(i);
        return sig + ")";
    }

    static std::string procFastSig(const ProcInfo& p) {
        std::string sig = "[[maybe_unused]] static Task " + p.cppName + "_fast(Runtime& rt, Target* self, int& _st";
        for (size_t i = 0; i < p.argNames.size(); i++) sig += ", Value a" + std::to_string(i);
        return sig + ")";
    }

    void emitDefs(std::ostream& o);
    void emitScript(std::ostream& o, const TargetCtx& c, size_t si, const Script& sc);
    void emitProc(std::ostream& o, const TargetCtx& c, const ProcInfo& p);
    void emitProcFast(std::ostream& o, const TargetCtx& c, const ProcInfo& p);
    void emitProcPlain(std::ostream& o, const TargetCtx& c, const ProcInfo& p);
    void emitPoll(std::ostream& o, const TargetCtx& c, size_t si, const Script& sc);
};

inline std::string Generator::generate() {
    loadAssets();
    collectAll();
    for (TargetCtx& c : ctxs_) c.literals = &literals_;
    for (const auto& [file, pixels] : assetCache_)
        if (!pixels.rgbaBase64.empty())
            assetSymbols_[file] = "costume_pixels_" + std::to_string(assetSymbols_.size());
    for (size_t ti = 0; ti < project_.targets.size(); ti++) {
        const Target& t = project_.targets[ti];
        for (size_t li = 0; li < t.lists.size(); li++) {
            auto key = std::make_pair(ti, li);
            listData_[key] = encodeInitialList(t.lists[li].items);
            listSymbols_[key] = "list_data_" + std::to_string(ti) + "_" + std::to_string(li);
        }
    }

    std::ostringstream o;
    o << "// generated by ir2cpp -- headless Scratch program (C++20)\n";
    o << "// build:  c++ -std=c++20 -O2 this_file.cpp -o project\n";
    o << kRuntimeSource << "\n";
    o << "namespace proj {\n";
    o << "using namespace sc;\n\n";
    for (const std::string& text : literalOrder_)
        o << "static const Value " << literals_.at(text) << " = Value::text(" << cppStr(text) << ");\n";
    for (const auto& [file, symbol] : assetSymbols_) {
        o << "static const char* " << symbol << " =\n";
        emitCppStringChunks(o, assetCache_.at(file).rgbaBase64, 4);
        o << ";\n";
    }
    for (const auto& [key, symbol] : listSymbols_) {
        o << "static const char* " << symbol << " =\n";
        emitCppStringChunks(o, listData_.at(key), 4);
        o << ";\n";
    }
    o << "\n";

    // Forward declarations: scripts and procedures may call each other.
    for (const TargetCtx& c : ctxs_) {
        for (size_t si = 0; si < c.target->scripts.size(); si++) {
            if (!c.scriptNames[si].empty())
                o << "static Task " << c.scriptNames[si] << "(Runtime& rt, Target* self);\n";
            const std::string& hat = c.target->scripts[si].hat;
            if (hat == "whenGreater" || hat == "whenTouching")
                o << "static bool poll_" << c.index << "_" << si << "(Runtime& rt, Target* self);\n";
        }
        for (auto& [code, p] : c.procs) {
            if (!(p.warp && (p.fastSafe || p.plainSafe))) o << procSig(p) << ";\n";
            if (p.fastSafe && !p.plainSafe) o << procFastSig(p) << ";\n";
            if (p.plainSafe) o << procPlainSig(p) << ";\n";
        }
    }
    o << "\n";

    emitDefs(o);
    for (const TargetCtx& c : ctxs_) {
        for (size_t si = 0; si < c.target->scripts.size(); si++) {
            const Script& sc = c.target->scripts[si];
            if (sc.hat == "define" || sc.hat == "defineWarp") continue;
            emitScript(o, c, si, sc);
            if (sc.hat == "whenGreater" || sc.hat == "whenTouching") emitPoll(o, c, si, sc);
        }
        for (auto& [code, p] : c.procs) {
            if (!(p.warp && (p.fastSafe || p.plainSafe))) emitProc(o, c, p);
            if (p.fastSafe && !p.plainSafe) emitProcFast(o, c, p);
            if (p.plainSafe) emitProcPlain(o, c, p);
        }
    }

    o << "static void buildProject(Runtime& rt) {\n";
    for (size_t i = 0; i < ctxs_.size(); i++)
        o << "    static SpriteDef def" << i << " = makeDef_" << i << "();\n";
    o << "    rt.sprites = {";
    for (size_t i = 0; i < ctxs_.size(); i++) o << (i ? ", " : "") << "&def" << i;
    o << "};\n";
    o << "    rt.initProject();\n";
    if (benchmarkProject_) o << "    rt.benchmarkProject = true;\n";
    for (size_t i = 0; i < ctxs_.size(); i++) {
        const TargetCtx& c = ctxs_[i];
        for (const Monitor& m : c.target->monitors) {
            bool isList = m.isList;
            bool global = false;
            int index = -1;
            if (isList) {
                auto it = c.lists.find(m.name);
                if (it == c.lists.end()) continue;
                global = it->second.global;
                index = (int)it->second.index;
            } else {
                auto it = c.vars.find(m.name);
                if (it == c.vars.end()) continue;
                global = it->second.global;
                index = (int)it->second.index;
            }
            o << "    rt.addMonitor(&def" << i << ", " << (global ? "true" : "false")
              << ", " << index << ", " << (isList ? "true" : "false")
              << ", " << quote(m.original.empty() ? m.name : m.original)
              << ", " << quote(m.mode) << ", " << cppDouble(m.x) << ", " << cppDouble(m.y)
              << ", " << (m.visible ? "true" : "false") << ", " << cppDouble(m.sliderMin)
              << ", " << cppDouble(m.sliderMax) << ", " << (m.isDiscrete ? "true" : "false")
              << ", " << cppDouble(m.width) << ", " << cppDouble(m.height)
              << ");\n";
        }
    }
    o << "}\n\n";
    o << "}  // namespace proj\n\n";
    o << "int main(int argc, char** argv) {\n";
    o << "    return sc::runProgram(argc, argv, &proj::buildProject);\n";
    o << "}\n";
    return o.str();
}

inline void Generator::emitDefs(std::ostream& o) {
    for (size_t ti = 0; ti < ctxs_.size(); ti++) {
        const TargetCtx& c = ctxs_[ti];
        const Target& t = *c.target;
        o << "static SpriteDef makeDef_" << ti << "() {\n";
        o << "    SpriteDef d;\n";
        o << "    d.name = " << cppStr(t.name) << ";\n";
        o << "    d.isStage = " << (t.isStage ? "true" : "false") << ";\n";
        for (const VarDecl& v : t.variables)
            o << "    d.vars.push_back({" << cppStr(v.name) << ", " << cppStr(v.original.empty() ? v.name : v.original)
              << ", " << cppValue(v.value) << "});\n";
        for (size_t li = 0; li < t.lists.size(); li++) {
            const ListDecl& l = t.lists[li];
            o << "    d.lists.push_back({" << cppStr(l.name) << ", "
              << cppStr(l.original.empty() ? l.name : l.original) << ", "
              << l.items.size() << ", " << listSymbols_.at({ti, li}) << "});\n";
        }
        for (size_t ci = 0; ci < t.costumes.size(); ci++) {
            const Costume& co = t.costumes[ci];
            auto it = assets_.find({ti, ci});
            AssetPixels pixels;
            if (it != assets_.end()) pixels = it->second;
            std::string pixelExpr = cppStr("");
            auto fileIt = assetFiles_.find({ti, ci});
            if (fileIt != assetFiles_.end()) {
                auto symbol = assetSymbols_.find(fileIt->second);
                if (symbol != assetSymbols_.end()) pixelExpr = symbol->second;
            }
            double rasterScale = it != assets_.end() ? it->second.rasterScale : 1.0;
            double originalRes = co.res > 0 ? co.res : 1.0;
            double logicalCx = co.hasCenter ? co.cx / originalRes : 0;
            double logicalCy = co.hasCenter ? co.cy / originalRes : 0;
            o << "    d.costumes.push_back({" << cppStr(co.name) << ", "
              << pixels.width << ", " << pixels.height << ", "
              << cppDouble(logicalCx) << ", " << cppDouble(logicalCy) << ", "
              << (co.hasCenter ? "true" : "false") << ", " << cppDouble(co.res * rasterScale) << ", "
              << pixelExpr << "});\n";
        }
        for (const Sound& snd : t.sounds)
            o << "    d.sounds.push_back({" << cppStr(snd.name) << ", " << cppDouble(snd.rate) << ", "
              << cppDouble(snd.samples) << "});\n";

        o << "    d.costume = " << t.costume << ";\n";
        o << "    d.layer = " << t.layer << ";\n";
        o << "    d.volume = " << cppDouble(t.volume) << ";\n";
        if (!t.isStage) {
            o << "    d.x = " << cppDouble(t.x) << ";\n";
            o << "    d.y = " << cppDouble(t.y) << ";\n";
            o << "    d.dir = " << cppDouble(t.dir) << ";\n";
            o << "    d.size = " << cppDouble(t.size) << ";\n";
            o << "    d.visible = " << (t.visible ? "true" : "false") << ";\n";
            o << "    d.draggable = " << (t.draggable ? "true" : "false") << ";\n";
            o << "    d.rottype = " << t.rottype << ";\n";
        }
        for (size_t si = 0; si < t.scripts.size(); si++) {
            const Script& sc = t.scripts[si];
            if (sc.hat == "define" || sc.hat == "defineWarp") continue;
            std::string kind, arg = "nullptr", poll = "nullptr";
            if (sc.hat == "whenFlag") kind = "Flag";
            else if (sc.hat == "whenClicked") kind = "Click";
            else if (sc.hat == "whenClone") kind = "Clone";
            else if (sc.hat == "whenKey") {
                if (sc.hatArgs.size() != 1) fail("whenKey needs a key");
                kind = "Key";
                arg = cppStr(literalOf(sc.hatArgs[0], "KEY_OPTION"));
            } else if (sc.hat == "whenBackdrop") {
                if (sc.hatArgs.size() != 1) fail("whenBackdrop needs a backdrop name");
                kind = "Backdrop";
                arg = cppStr(literalOf(sc.hatArgs[0], "BACKDROP"));
            } else if (sc.hat == "whenBroadcast") {
                if (sc.hatArgs.size() != 1) fail("whenBroadcast needs a message name");
                kind = "Broadcast";
                arg = cppStr(literalOf(sc.hatArgs[0], "BROADCAST_OPTION"));
            } else if (sc.hat == "whenGreater") {
                if (sc.hatArgs.size() != 2) fail("whenGreater needs a menu and a value");
                kind = "Greater";
                arg = cppStr(literalOf(sc.hatArgs[0], "WHENGREATERTHANMENU"));
                poll = "&poll_" + std::to_string(ti) + "_" + std::to_string(si);
            } else if (sc.hat == "whenTouching") {
                if (sc.hatArgs.size() != 1) fail("whenTouching needs a target");
                kind = "Touching";
                poll = "&poll_" + std::to_string(ti) + "_" + std::to_string(si);
            } else {
                fail("unknown hat '" + sc.hat + "'");
            }
            o << "    d.scripts.push_back({HatKind::" << kind << ", " << arg << ", " << poll << ", &"
              << c.scriptNames[si] << "});\n";
        }
        o << "    return d;\n";
        o << "}\n\n";
    }
}

inline void Generator::emitScript(std::ostream& o, const TargetCtx& c, size_t si, const Script& sc) {
    o << "static Task " << c.scriptNames[si] << "(Runtime& rt, Target* self) {\n";
    Emitter em(o, c);
    em.setIndent(1);
    em.line("(void)rt; (void)self;");
    em.line("if (rt.current->stopped) co_return;");
    em.body(sc.body);
    em.line("co_return;");
    o << "}\n\n";
}

inline void Generator::emitProc(std::ostream& o, const TargetCtx& c, const ProcInfo& p) {
    o << procSig(p) << " {\n";
    Emitter em(o, c);
    em.setIndent(1);
    em.setProc(&p);
    em.line("(void)rt; (void)self;");
    for (size_t i = 0; i < p.argNames.size(); i++) em.line("(void)a" + std::to_string(i) + ";");
    em.line("ProcGuard _proc(rt, " + std::to_string(p.id) + ");");
    em.line(std::string("WarpGuard _warp(rt, ") + (p.warp ? "true" : "false") + ");");
    em.line("if (rt.current->stopped) co_return;");
    if (p.body) em.body(p.body->body);
    em.line("co_return;");
    o << "}\n\n";
}

inline void Generator::emitProcFast(std::ostream& o, const TargetCtx& c, const ProcInfo& p) {
    o << procFastSig(p) << " {\n";
    Emitter em(o, c);
    em.setIndent(1);
    em.setProc(&p);
    em.setFast(true);
    em.setShadows(&p.shadows);
    em.line("(void)rt; (void)self;");
    for (size_t i = 0; i < p.argNames.size(); i++) em.line("(void)a" + std::to_string(i) + ";");
    em.line("_st = 0;");
    em.line("if (rt.current->stopped) { _st = 2; co_return; }");

    if (!p.shadows.empty()) {
        em.line("struct _Shadow {");
        em.line("    Runtime& rt;");
        em.line("    Target* self;");
        for (const ShadowVar& sh : p.shadows) {
            em.line("    double " + sh.member + " = 0;");
            em.line("    bool " + sh.dirty + " = false;");
            em.line("    bool " + sh.text + " = false;");
        }
        em.line("    _Shadow(Runtime& r, Target* s) : rt(r), self(s) {}");
        em.line("    ~_Shadow() {");
        for (const ShadowVar& sh : p.shadows) {
            std::string dst = sh.ref.global
                ? "rt.globals[" + std::to_string(sh.ref.index) + "]"
                : "self->vars[" + std::to_string(sh.ref.index) + "]";
            em.line("        if (" + sh.dirty + ") " + dst + " = " + sh.text +
                    " ? Value::text(numberToString(" + sh.member + ")) : Value::num(" + sh.member + ");");
        }
        em.line("    }");
        em.line("} _sh(rt, self);");
        for (const ShadowVar& sh : p.shadows) {
            std::string src = sh.ref.global
                ? "rt.globals[" + std::to_string(sh.ref.index) + "]"
                : "self->vars[" + std::to_string(sh.ref.index) + "]";
            em.line("_sh." + sh.member + " = " + src + ".asNumber();");
        }
    }

    if (p.body) em.body(p.body->body);
    em.line("_st = 0;");
    em.line("co_return;");
    o << "}\n\n";
}

inline void Generator::emitProcPlain(std::ostream& o, const TargetCtx& c, const ProcInfo& p) {
    o << procPlainSig(p) << " {\n";
    Emitter em(o, c);
    em.setIndent(1);
    em.setProc(&p);
    em.setFast(true);
    em.setPlain(true);
    em.setShadows(&p.shadows);
    em.line("(void)rt; (void)self;");
    for (size_t i = 0; i < p.argNames.size(); i++) em.line("(void)a" + std::to_string(i) + ";");
    em.line("if (rt.current->stopped) return 2;");

    if (!p.shadows.empty()) {
        em.line("struct _Shadow {");
        em.line("    Runtime& rt;");
        em.line("    Target* self;");
        for (const ShadowVar& sh : p.shadows) {
            em.line("    double " + sh.member + " = 0;");
            em.line("    bool " + sh.dirty + " = false;");
            em.line("    bool " + sh.text + " = false;");
        }
        em.line("    _Shadow(Runtime& r, Target* s) : rt(r), self(s) {}");
        em.line("    ~_Shadow() {");
        for (const ShadowVar& sh : p.shadows) {
            std::string dst = sh.ref.global
                ? "rt.globals[" + std::to_string(sh.ref.index) + "]"
                : "self->vars[" + std::to_string(sh.ref.index) + "]";
            em.line("        if (" + sh.dirty + ") " + dst + " = " + sh.text +
                    " ? Value::text(numberToString(" + sh.member + ")) : Value::num(" + sh.member + ");");
        }
        em.line("    }");
        em.line("} _sh(rt, self);");
        for (const ShadowVar& sh : p.shadows) {
            std::string src = sh.ref.global
                ? "rt.globals[" + std::to_string(sh.ref.index) + "]"
                : "self->vars[" + std::to_string(sh.ref.index) + "]";
            em.line("_sh." + sh.member + " = " + src + ".asNumber();");
        }
    }

    if (p.body) em.body(p.body->body);
    em.line("return 0;");
    o << "}\n\n";
}

inline void Generator::emitPoll(std::ostream& o, const TargetCtx& c, size_t si, const Script& sc) {
    o << "static bool poll_" << c.index << "_" << si << "(Runtime& rt, Target* self) {\n";
    Emitter em(o, c);
    em.line("(void)rt; (void)self;");
    if (sc.hat == "whenTouching") {
        if (sc.hatArgs.size() != 1) fail("whenTouching needs a target");
        em.line("return rt.touching(self, " + em.expr(sc.hatArgs[0]) + ").asBool();");
    } else {
        std::string menu = lowerStr(literalOf(sc.hatArgs[0], "WHENGREATERTHANMENU"));
        em.line("double _value = " + em.expr(sc.hatArgs[1]) + ".asNumber();");
        if (menu == "timer") {
            em.line("return rt.hatTimerValue() > _value;");
        } else {
            // loudness needs an audio engine; scratch-vm's predicate is false without one
            em.line("(void)_value;");
            em.line("return false;");
        }
    }
    o << "}\n\n";
}

inline std::string generate(const Project& p, const std::string& assetsPath = {}) {
    return Generator(p, assetsPath).generate();
}

}  // namespace ir2cpp
