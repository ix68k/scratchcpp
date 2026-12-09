// ir_to_sb3.h -- Project (IR)  ->  Scratch project.json  (+ assets, as an .sb3 zip)
//
// Layout:
//   1. Byte helpers: md5, crc32, a tiny zip writer (no external libraries)
//   2. Assets: costumes and sounds (placeholders are generated if a file is missing)
//   3. TargetBuilder: turns one Target's scripts into the blocks JSON
//   4. build(): the whole project
#pragma once

#include "../common/ir.h"
#include "../common/blocks.h"
#include "../common/zip_read.h"

#include <nlohmann/json.hpp>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <sstream>
#include <unordered_map>

namespace irtosb3 {

using json = nlohmann::json;

// ============================================================================
// 1. Byte helpers
// ============================================================================

// MD5, because Scratch names every asset file after the md5 of its contents.
inline std::string md5hex(const std::string& data) {
    static const int S[64] = {7,12,17,22,7,12,17,22,7,12,17,22,7,12,17,22,
                              5,9,14,20,5,9,14,20,5,9,14,20,5,9,14,20,
                              4,11,16,23,4,11,16,23,4,11,16,23,4,11,16,23,
                              6,10,15,21,6,10,15,21,6,10,15,21,6,10,15,21};
    uint32_t K[64];
    for (int i = 0; i < 64; i++) K[i] = (uint32_t)(std::fabs(std::sin(i + 1.0)) * 4294967296.0);

    uint32_t a0 = 0x67452301, b0 = 0xefcdab89, c0 = 0x98badcfe, d0 = 0x10325476;

    std::string msg = data;
    msg += (char)0x80;
    while (msg.size() % 64 != 56) msg += '\0';
    uint64_t bits = (uint64_t)data.size() * 8;
    for (int i = 0; i < 8; i++) msg += (char)((bits >> (8 * i)) & 0xff);

    for (size_t off = 0; off < msg.size(); off += 64) {
        uint32_t M[16];
        for (int i = 0; i < 16; i++) {
            const unsigned char* p = (const unsigned char*)msg.data() + off + i * 4;
            M[i] = p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24);
        }
        uint32_t A = a0, B = b0, C = c0, D = d0;
        for (int i = 0; i < 64; i++) {
            uint32_t F, g;
            if (i < 16)      { F = (B & C) | (~B & D); g = i; }
            else if (i < 32) { F = (D & B) | (~D & C); g = (5 * i + 1) % 16; }
            else if (i < 48) { F = B ^ C ^ D;          g = (3 * i + 5) % 16; }
            else             { F = C ^ (B | ~D);       g = (7 * i) % 16; }
            F = F + A + K[i] + M[g];
            A = D; D = C; C = B;
            B = B + ((F << S[i]) | (F >> (32 - S[i])));
        }
        a0 += A; b0 += B; c0 += C; d0 += D;
    }

    static const char* hex = "0123456789abcdef";
    std::string out;
    for (uint32_t v : {a0, b0, c0, d0})
        for (int i = 0; i < 4; i++) {
            unsigned char byte = (v >> (8 * i)) & 0xff;
            out += hex[byte >> 4];
            out += hex[byte & 15];
        }
    return out;
}

inline uint32_t crc32(const std::string& data) { return ziprd::crc32(data); }

struct ZipEntry {
    std::string name;
    std::string data;
};

inline void le16(std::string& o, uint32_t v) { o += (char)(v & 0xff); o += (char)((v >> 8) & 0xff); }
inline void le32(std::string& o, uint32_t v) { for (int i = 0; i < 4; i++) o += (char)((v >> (8 * i)) & 0xff); }

// A "stored" (uncompressed) zip. An .sb3 is just a zip, and Scratch / TurboWarp
// read stored entries fine, so no compression library is needed.
inline std::string makeZip(const std::vector<ZipEntry>& entries) {
    std::string out, central;
    for (const ZipEntry& e : entries) {
        uint32_t crc = crc32(e.data);
        uint32_t size = (uint32_t)e.data.size();
        uint32_t offset = (uint32_t)out.size();

        // local file header
        le32(out, 0x04034b50);
        le16(out, 20); le16(out, 0); le16(out, 0);      // version, flags, method (0 = stored)
        le16(out, 0); le16(out, 0x21);                  // time, date (1980-01-01)
        le32(out, crc); le32(out, size); le32(out, size);
        le16(out, (uint32_t)e.name.size()); le16(out, 0);
        out += e.name;
        out += e.data;

        // central directory entry
        le32(central, 0x02014b50);
        le16(central, 20); le16(central, 20); le16(central, 0); le16(central, 0);
        le16(central, 0); le16(central, 0x21);
        le32(central, crc); le32(central, size); le32(central, size);
        le16(central, (uint32_t)e.name.size());
        le16(central, 0); le16(central, 0);             // extra, comment
        le16(central, 0); le16(central, 0); le32(central, 0);  // disk, internal attrs, external attrs
        le32(central, offset);
        central += e.name;
    }
    uint32_t cdOffset = (uint32_t)out.size();
    out += central;
    le32(out, 0x06054b50);
    le16(out, 0); le16(out, 0);
    le16(out, (uint32_t)entries.size()); le16(out, (uint32_t)entries.size());
    le32(out, (uint32_t)central.size()); le32(out, cdOffset);
    le16(out, 0);
    return out;
}

// ============================================================================
// 2. Assets
// ============================================================================

struct Registry;
inline bool readFile(const std::string& path, std::string& out);

struct Registry {
    std::string assetsDir = ".";
    const ziprd::Zip* assetsZip = nullptr;          // if set, assets come from this .sb3 instead of assetsDir
    std::map<std::string, std::string> broadcasts;  // message name -> id
    std::map<std::string, std::string> files;       // md5ext -> bytes (go into the zip)
    bool usesPen = false;

    // Find a costume/sound file by name: inside the zip if there is one, else in the folder
    bool readAsset(const std::string& name, std::string& out) const {
        if (assetsZip) {
            if (!assetsZip->has(name)) return false;
            out = assetsZip->read(name);
            return !out.empty();
        }
        return readFile(assetsDir + "/" + name, out);
    }

    std::string bcId(const std::string& name) {
        auto it = broadcasts.find(name);
        if (it != broadcasts.end()) return it->second;
        std::string id = "bc" + std::to_string(broadcasts.size() + 1);
        broadcasts[name] = id;
        return id;
    }
};

// Returns false if the file is missing, unreadable (e.g. a directory) or empty.
inline bool readFile(const std::string& path, std::string& out) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    std::ostringstream ss;
    ss << f.rdbuf();
    out = ss.str();
    return !out.empty();
}

inline std::string lower(std::string s) { for (char& c : s) c = (char)tolower((unsigned char)c); return s; }

inline std::string extOf(const std::string& file) {
    size_t dot = file.rfind('.');
    return dot == std::string::npos ? "" : lower(file.substr(dot + 1));
}
inline std::string stemOf(const std::string& file) {
    size_t slash = file.find_last_of("/\\");
    std::string base = slash == std::string::npos ? file : file.substr(slash + 1);
    size_t dot = base.rfind('.');
    return dot == std::string::npos ? base : base.substr(0, dot);
}
inline bool isHex32(const std::string& s) {
    if (s.size() != 32) return false;
    for (char c : s) if (!isxdigit((unsigned char)c)) return false;
    return true;
}

// Rotation centre of an SVG: the middle of its viewBox (or width/height)
inline void svgCenter(const std::string& svg, double& cx, double& cy) {
    cx = cy = 0;
    size_t v = svg.find("viewBox=\"");
    if (v != std::string::npos) {
        double x, y, w, h;
        if (sscanf(svg.c_str() + v + 9, "%lf %lf %lf %lf", &x, &y, &w, &h) == 4) { cx = w / 2; cy = h / 2; return; }
    }
    size_t w = svg.find(" width=\""), h = svg.find(" height=\"");
    if (w != std::string::npos && h != std::string::npos) {
        double ww = 0, hh = 0;
        if (sscanf(svg.c_str() + w + 8, "%lf", &ww) == 1 && sscanf(svg.c_str() + h + 9, "%lf", &hh) == 1) {
            cx = ww / 2; cy = hh / 2;
        }
    }
}

// Rotation centre of a PNG: the middle of the image (width/height are in the IHDR chunk)
inline void pngCenter(const std::string& png, double& cx, double& cy) {
    cx = cy = 0;
    if (png.size() < 24) return;
    auto be32 = [&](size_t o) {
        return ((uint32_t)(unsigned char)png[o] << 24) | ((uint32_t)(unsigned char)png[o + 1] << 16) |
               ((uint32_t)(unsigned char)png[o + 2] << 8) | (uint32_t)(unsigned char)png[o + 3];
    };
    cx = be32(16) / 2.0;
    cy = be32(20) / 2.0;
}

// Placeholder art, used when the IR names a costume file that doesn't exist.
inline const char* BLANK_BACKDROP =
    "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"480\" height=\"360\" viewBox=\"0 0 480 360\">"
    "<rect width=\"480\" height=\"360\" fill=\"#ffffff\"/></svg>";
inline const char* PLACEHOLDER_SPRITE =
    "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"40\" height=\"40\" viewBox=\"0 0 40 40\">"
    "<circle cx=\"20\" cy=\"20\" r=\"18\" fill=\"#4c97ff\" stroke=\"#3373cc\" stroke-width=\"2\"/>"
    "<path d=\"M20 6 L26 20 L14 20 Z\" fill=\"#ffffff\"/></svg>";

// A number for the JSON: 240 stays 240, not 240.0
inline json numJson(double d) {
    if (std::floor(d) == d && std::fabs(d) < 1e15) return (long long)d;
    return d;
}

// A starting value for the JSON: text stays text, numbers stay numbers
inline json valueToJson(const Value& v) {
    if (v.isString) return v.text;
    const std::string& s = v.text;
    if (s.empty()) return s;
    char* end = nullptr;
    if (s.find_first_of(".eE") == std::string::npos) {          // whole numbers stay whole numbers
        errno = 0;
        long long n = std::strtoll(s.c_str(), &end, 10);
        if (errno == 0 && end == s.c_str() + s.size()) return n;
    }
    double d = std::strtod(s.c_str(), &end);
    if (end == s.c_str() + s.size()) return d;
    return s;                                                    // not a number after all: keep as text
}

// One costume entry. Reads the file from assetsDir if it exists, else generates a placeholder.
inline json makeCostume(Registry& reg, const Costume& c, bool isBackdrop, int index) {
    std::string bytes, ext = extOf(c.file);
    bool found = !c.file.empty() && reg.readAsset(c.file, bytes);
    double cx = 0, cy = 0;

    if (!found) {
        ext = "svg";
        bytes = isBackdrop ? BLANK_BACKDROP : PLACEHOLDER_SPRITE;
    }
    if (ext == "svg")      svgCenter(bytes, cx, cy);
    else if (ext == "png") pngCenter(bytes, cx, cy);
    else if (ext.empty())  ext = "svg";

    // The IR remembers the real rotation centre. Trust it when the real artwork is here;
    // a placeholder is a different size, so it keeps its own centre.
    if (found && c.hasCenter) { cx = c.cx; cy = c.cy; }

    std::string md5 = md5hex(bytes);
    std::string md5ext = md5 + "." + ext;
    reg.files[md5ext] = bytes;

    // Hand-written IR may leave the name out: a hash-named file gets Scratch's default name
    // ("costume1", "backdrop1"...), anything else is named after the file.
    std::string name = c.name;
    if (name.empty()) {
        std::string stem = stemOf(c.file);
        name = (isHex32(stem) || stem.empty()) ? std::string(isBackdrop ? "backdrop" : "costume") + std::to_string(index + 1)
                                               : stem;
    }
    return {{"name", name}, {"bitmapResolution", numJson(found ? c.res : 1)}, {"dataFormat", ext},
            {"assetId", md5}, {"md5ext", md5ext}, {"rotationCenterX", numJson(cx)}, {"rotationCenterY", numJson(cy)}};
}

// Silent placeholder: 0.1 s of mono 16-bit audio
inline std::string silentWav(uint32_t rate, uint32_t samples) {
    std::string w;
    uint32_t dataBytes = samples * 2;
    w += "RIFF"; le32(w, 36 + dataBytes); w += "WAVE";
    w += "fmt "; le32(w, 16); le16(w, 1); le16(w, 1); le32(w, rate); le32(w, rate * 2); le16(w, 2); le16(w, 16);
    w += "data"; le32(w, dataBytes); w.append(dataBytes, '\0');
    return w;
}

inline json makeSound(Registry& reg, const Sound& snd, int index) {
    std::string bytes, ext = extOf(snd.file);
    uint32_t rate = 22050, samples = 0;
    bool found = !snd.file.empty() && reg.readAsset(snd.file, bytes);

    if (!found) {
        ext = "wav";
        rate = 22050; samples = 2205;
        bytes = silentWav(rate, samples);
    } else if (snd.hasMeta) {
        rate = (uint32_t)snd.rate;           // the IR remembers the real values
        samples = (uint32_t)snd.samples;
    } else if (ext == "wav" && bytes.size() >= 44 && bytes.compare(0, 4, "RIFF") == 0) {
        // walk the RIFF chunks for the sample rate and the data length
        uint32_t channels = 1, bits = 16;
        size_t pos = 12;
        while (pos + 8 <= bytes.size()) {
            uint32_t sz; std::memcpy(&sz, bytes.data() + pos + 4, 4);
            std::string id = bytes.substr(pos, 4);
            if (id == "fmt " && pos + 24 <= bytes.size()) {
                uint16_t ch, bt; uint32_t rt;
                std::memcpy(&ch, bytes.data() + pos + 10, 2);
                std::memcpy(&rt, bytes.data() + pos + 12, 4);
                std::memcpy(&bt, bytes.data() + pos + 22, 2);
                channels = ch; rate = rt; bits = bt;
            } else if (id == "data") {
                uint32_t frame = channels * (bits / 8);
                samples = frame ? sz / frame : 0;
                break;
            }
            pos += 8 + sz + (sz & 1);
        }
    }

    std::string md5 = md5hex(bytes);
    std::string md5ext = md5 + "." + ext;
    reg.files[md5ext] = bytes;

    std::string name = snd.name;
    if (name.empty()) {
        std::string stem = stemOf(snd.file);
        name = (isHex32(stem) || stem.empty()) ? "sound" + std::to_string(index + 1) : stem;
    }
    return {{"name", name}, {"assetId", md5}, {"dataFormat", ext}, {"format", ""},
            {"rate", rate}, {"sampleCount", samples}, {"md5ext", md5ext}};
}

// ============================================================================
// 3. TargetBuilder
// ============================================================================

// Custom block info, gathered before any call is converted (calls can come
// before the definition in the file).
struct ProcInfo {
    std::string proccode;               // "my block %s %b"
    std::vector<std::string> argIds;
    std::vector<std::string> argNames;
    std::vector<bool> argIsBool;
    bool warp = false;
};

// Which argument slots a proccode has, in order: true = boolean (%b), false = text/number (%s)
inline std::vector<bool> argTypesOf(const std::string& proccode) {
    std::vector<bool> out;
    for (size_t i = 0; i + 1 < proccode.size(); i++)
        if (proccode[i] == '%' && (proccode[i + 1] == 's' || proccode[i + 1] == 'b')) {
            out.push_back(proccode[i + 1] == 'b');
            i++;
        }
    return out;
}

inline int countStmts(const std::vector<Stmt>& v) {
    int n = 0;
    for (const Stmt& s : v) {
        n++;
        for (const auto& b : s.bodies) n += countStmts(b);
    }
    return n;
}

class TargetBuilder {
public:
    TargetBuilder(const Project& proj, const Target& tgt, int index, Registry& reg)
        : tgt_(tgt), reg_(reg) {
        // Globals first (the stage's ids always start "v0_"), then this target's own
        // names, which win if they clash.
        for (const Target& t : proj.targets) {
            if (!t.isStage) continue;
            for (auto& d : t.variables) declare(varIds_, varShown_, d.name, d.original, "v0_");
            for (auto& d : t.lists)     declare(listIds_, listShown_, d.name, d.original, "l0_");
        }
        if (!tgt.isStage) {
            for (auto& d : tgt.variables) declare(varIds_, varShown_, d.name, d.original, "v" + std::to_string(index) + "_");
            for (auto& d : tgt.lists)     declare(listIds_, listShown_, d.name, d.original, "l" + std::to_string(index) + "_");
        }
    }

    json build() {
        try {
            return buildImpl();
        } catch (const std::exception& e) {
            fail(std::string("in '") + tgt_.name + "': " + e.what());
        }
    }

private:
    const Target& tgt_;
    Registry& reg_;
    json blocks_ = json::object();
    int nextId_ = 0;
    std::map<std::string, std::string> varIds_, listIds_;      // IR name -> Scratch id
    std::map<std::string, std::string> varShown_, listShown_;  // IR name -> the name Scratch shows (can have spaces)

    static void declare(std::map<std::string, std::string>& ids, std::map<std::string, std::string>& shown,
                        const std::string& name, const std::string& original, const std::string& idPrefix) {
        ids[name] = idPrefix + name;
        shown[name] = original.empty() ? name : original;
    }
    std::map<std::string, ProcInfo> procs_;
    std::map<std::string, bool> curArgs_;  // arguments of the custom block being defined -> isBool

    std::string newId() { return "b" + std::to_string(++nextId_); }

    json mkBlock(const std::string& opcode, const json& parent, bool shadow = false, bool top = false) {
        if (opcode.rfind("pen_", 0) == 0) reg_.usesPen = true;
        return {{"opcode", opcode}, {"next", nullptr}, {"parent", parent},
                {"inputs", json::object()}, {"fields", json::object()},
                {"shadow", shadow}, {"topLevel", top}};
    }

    // ---- names -----------------------------------------------------------------

    // [12|13, name, id] : how a variable/list reporter appears inside an input
    json nameRef(const std::string& name) {
        auto v = varIds_.find(name);
        if (v != varIds_.end()) return json::array({12, varShown_.at(name), v->second});
        auto l = listIds_.find(name);
        if (l != listIds_.end()) return json::array({13, listShown_.at(name), l->second});
        fail("unknown variable or list '" + name + "'");
    }

    static const std::string& nameOf(const Expr& e, const char* slot) {
        if (e.kind == Expr::Ident || e.kind == Expr::Var || e.kind == Expr::List || e.kind == Expr::Literal) return e.text;
        fail(std::string("'") + slot + "' needs a variable or list name");
    }

    // ---- custom blocks ----------------------------------------------------------

    static std::string procCodeOf(const Expr& e) {
        if (e.kind == Expr::Literal) return e.text;                    // "my block %s"
        if (e.kind == Expr::Ident)   return procCodeFromIdent(e.text); // my_block__s
        fail("a custom block name must be a bare name or a quoted block text");
    }

    void registerProcs() {
        for (const Script& sc : tgt_.scripts) {
            if (sc.hat != "define" && sc.hat != "defineWarp") continue;
            if (sc.hatArgs.empty()) fail(sc.hat + " needs the block's name as its first argument");
            ProcInfo pi;
            pi.proccode = procCodeOf(sc.hatArgs[0]);
            pi.warp = sc.hat == "defineWarp";
            pi.argIsBool = argTypesOf(pi.proccode);
            if (pi.argIsBool.size() != sc.hatArgs.size() - 1)
                fail("custom block '" + pi.proccode + "' has " + std::to_string(pi.argIsBool.size()) +
                     " argument slot(s) but " + std::to_string(sc.hatArgs.size() - 1) + " were declared");
            for (size_t i = 1; i < sc.hatArgs.size(); i++) {
                if (sc.hatArgs[i].kind != Expr::Arg) fail("custom block arguments must look like $name");
                pi.argNames.push_back(sc.hatArgs[i].text);
                pi.argIds.push_back("p" + std::to_string(procs_.size()) + "_" + std::to_string(i - 1));
            }
            if (procs_.count(pi.proccode)) fail("custom block '" + pi.proccode + "' is defined twice");
            procs_[pi.proccode] = pi;
        }
    }

    json procMutation(const ProcInfo& pi, bool withNames) {
        json m = {{"tagName", "mutation"}, {"children", json::array()}, {"proccode", pi.proccode},
                  {"argumentids", json(pi.argIds).dump()}};
        if (withNames) {
            std::vector<std::string> defaults;
            for (bool b : pi.argIsBool) defaults.push_back(b ? "false" : "");
            m["argumentnames"] = json(pi.argNames).dump();
            m["argumentdefaults"] = json(defaults).dump();
        }
        m["warp"] = pi.warp ? "true" : "false";
        return m;
    }

    json makeCall(const Stmt& s, const std::string& id, const json& parent) {
        if (s.args.empty()) fail("call needs the custom block's name as its first argument");
        std::string code = procCodeOf(s.args[0]);
        auto it = procs_.find(code);
        if (it == procs_.end()) fail("call to a custom block that is never defined: '" + code + "'");
        const ProcInfo& pi = it->second;
        if (s.args.size() - 1 != pi.argIds.size())
            fail("custom block '" + code + "' takes " + std::to_string(pi.argIds.size()) + " argument(s), got " +
                 std::to_string(s.args.size() - 1));
        json b = mkBlock("procedures_call", parent);
        for (size_t i = 0; i < pi.argIds.size(); i++)
            applySlot(b, id, {pi.argIds[i].c_str(), pi.argIsBool[i] ? blk::SlotType::Bool : blk::SlotType::Text}, s.args[i + 1]);
        b["mutation"] = procMutation(pi, false);
        return b;
    }

    // ---- reporters and inputs ---------------------------------------------------

    // [name -> OPERATOR dropdown value] for the math dropdown
    static const char* mathopValue(const std::string& n) {
        static const std::map<std::string, const char*> m = {
            {"abs", "abs"}, {"floor", "floor"}, {"ceil", "ceiling"}, {"sqrt", "sqrt"}, {"sin", "sin"},
            {"cos", "cos"}, {"tan", "tan"}, {"asin", "asin"}, {"acos", "acos"}, {"atan", "atan"},
            {"ln", "ln"}, {"log", "log"}, {"exp", "e ^"}, {"pow10", "10 ^"}};
        auto it = m.find(n);
        return it == m.end() ? nullptr : it->second;
    }

    // Build a reporter block; returns its id
    // wantsBool: the slot this goes into is a true/false slot (used for arguments that no custom
    // block declares, see below)
    std::string makeReporter(const Expr& e, const std::string& parentId, bool wantsBool = false) {
        std::string id = newId();
        if (e.kind == Expr::Arg) {
            // An argument declared by the custom block being defined has a known type. Any other
            // argument reporter is free-standing: legal in Scratch (it just reports 0), and
            // projects use it on purpose, e.g. TurboWarp's boolean "is compiled?". Its name is
            // kept exactly, and its type comes from the slot it sits in.
            auto it = curArgs_.find(e.text);
            bool isBool = it != curArgs_.end() ? it->second : wantsBool;
            json b = mkBlock(isBool ? "argument_reporter_boolean" : "argument_reporter_string_number", parentId);
            b["fields"]["VALUE"] = json::array({e.text, nullptr});
            blocks_[id] = b;
            return id;
        }

        json b;
        if (const char* mv = mathopValue(e.text)) {
            if (e.args.size() != 1) fail(e.text + "() takes 1 argument");
            b = mkBlock("operator_mathop", parentId);
            b["fields"]["OPERATOR"] = json::array({std::string(mv), nullptr});
            applySlot(b, id, blk::N("NUM"), e.args[0]);
        } else {
            auto it = blk::index().exprByIr.find(e.text);
            if (it == blk::index().exprByIr.end()) fail("unknown reporter '" + e.text + "'");
            b = mkBlock(it->second->opcode, parentId);
            fillSlots(b, id, *it->second, e.args, e.text);
        }
        blocks_[id] = b;
        return id;
    }

    // What goes in an input slot for a non-literal expression: a block id, or a
    // [12|13, name, id] primitive for variables and lists.
    json refOf(const Expr& e, const std::string& parentId, bool wantsBool = false) {
        if (e.kind == Expr::Call || e.kind == Expr::Arg) return makeReporter(e, parentId, wantsBool);
        return nameRef(e.text);  // Ident / Var / List
    }

    static int primType(blk::SlotType t) {
        switch (t) {
            case blk::SlotType::Num:      return 4;
            case blk::SlotType::PosNum:   return 5;
            case blk::SlotType::WholeNum: return 6;
            case blk::SlotType::Int:      return 7;
            case blk::SlotType::Angle:    return 8;
            case blk::SlotType::Color:    return 9;
            default:                      return 10;  // Text
        }
    }

    // Fill one slot of `b` from one IR argument.
    void applySlot(json& b, const std::string& blkId, const blk::Slot& slot, const Expr& e) {
        using T = blk::SlotType;
        switch (slot.type) {
            case T::Field: {
                if (e.kind != Expr::Literal) fail(std::string("'") + slot.name + "' is a dropdown and needs a plain value");
                b["fields"][slot.name] = json::array({e.text, nullptr});
                return;
            }
            case T::Var: {
                const std::string& n = nameOf(e, slot.name);
                auto it = varIds_.find(n);
                if (it == varIds_.end()) fail("unknown variable '" + n + "'");
                b["fields"][slot.name] = json::array({varShown_.at(n), it->second});
                return;
            }
            case T::List: {
                const std::string& n = nameOf(e, slot.name);
                auto it = listIds_.find(n);
                if (it == listIds_.end()) fail("unknown list '" + n + "'");
                b["fields"][slot.name] = json::array({listShown_.at(n), it->second});
                return;
            }
            case T::BroadcastField: {
                if (e.kind != Expr::Literal) fail("a broadcast hat needs a plain message name");
                b["fields"][slot.name] = json::array({e.text, reg_.bcId(e.text)});
                return;
            }
            case T::Menu: {
                // hidden shadow block holding the dropdown choice
                std::string mid = newId();
                bool lit = e.kind == Expr::Literal;
                json m = mkBlock(slot.menuOp, blkId, true);
                m["fields"][slot.menuField] = json::array({lit ? e.text : std::string(), nullptr});
                blocks_[mid] = m;
                if (lit) b["inputs"][slot.name] = json::array({1, mid});
                else     b["inputs"][slot.name] = json::array({3, refOf(e, blkId), mid});
                return;
            }
            case T::Broadcast: {
                if (e.kind == Expr::Literal) {
                    b["inputs"][slot.name] = json::array({1, json::array({11, e.text, reg_.bcId(e.text)})});
                } else {
                    json ref = refOf(e, blkId);
                    b["inputs"][slot.name] = json::array({3, ref, json::array({11, "message1", reg_.bcId("message1")})});
                }
                return;
            }
            case T::Bool: {
                if (e.kind == Expr::Literal) {
                    if (e.text.empty()) return;  // empty hexagon: leave the input out
                    fail(std::string("'") + slot.name + "' is a true/false slot and needs a condition like gt(a, b), not '" + e.text + "'");
                }
                b["inputs"][slot.name] = json::array({2, refOf(e, blkId, true)});
                return;
            }
            default: {  // Num, PosNum, WholeNum, Int, Angle, Color, Text
                int ty = primType(slot.type);
                if (e.kind == Expr::Literal) {
                    b["inputs"][slot.name] = json::array({1, json::array({ty, e.text})});
                } else {
                    json ref = refOf(e, blkId);
                    b["inputs"][slot.name] = json::array({3, ref, json::array({ty, ""})});
                }
                return;
            }
        }
    }

    void fillSlots(json& b, const std::string& id, const blk::BlockDef& def, const std::vector<Expr>& args,
                   const std::string& irName) {
        if (args.size() != def.slots.size())
            fail(irName + " takes " + std::to_string(def.slots.size()) + " argument(s) but got " + std::to_string(args.size()));
        for (size_t i = 0; i < def.slots.size(); i++) applySlot(b, id, def.slots[i], args[i]);
    }

    // ---- statements -------------------------------------------------------------

    void makeStmt(const Stmt& s, const std::string& id, const json& parent) {
        json b;
        if (s.name == "call") {
            b = makeCall(s, id, parent);
        } else {
            auto it = blk::index().stmtByIr.find(s.name);
            if (it == blk::index().stmtByIr.end()) fail("unknown block '" + s.name + "'");
            const blk::BlockDef& def = *it->second;
            b = mkBlock(def.opcode, parent);

            std::vector<Expr> args = s.args;
            if (s.name == "setRotStyle" && args.size() == 1 && args[0].kind == Expr::Literal)
                args[0].text = rotStyleFromLiteral(args[0].text);
            fillSlots(b, id, def, args, s.name);

            if (std::string(def.opcode) == "control_stop") {
                bool hasNext = !args.empty() && args[0].text == "other scripts in sprite";
                b["mutation"] = {{"tagName", "mutation"}, {"children", json::array()},
                                   {"hasnext", hasNext ? "true" : "false"}};
            }

            if ((int)s.bodies.size() > def.substacks)
                fail(s.name + (def.substacks == 0 ? " doesn't take an indented body" : " has too many bodies"));
            for (int i = 0; i < def.substacks; i++) {
                if (i >= (int)s.bodies.size()) break;   // e.g. an `if/else` written without `else:`
                std::string first = makeChain(s.bodies[i], id);
                if (!first.empty()) b["inputs"][i == 0 ? "SUBSTACK" : "SUBSTACK2"] = json::array({2, first});
            }
        }
        blocks_[id] = b;
    }

    // setRotStyle(3) in the IR is a number; the project wants the dropdown text
    static std::string rotStyleFromLiteral(const std::string& v) {
        if (v == "1" || v == "2" || v == "3") return rotStyleFromType(std::atoi(v.c_str()));
        return v;   // already text like "left-right"
    }

    // A stack of statements joined by `next`. Returns the id of the first block ("" if empty).
    std::string makeChain(const std::vector<Stmt>& stmts, const json& parent) {
        std::string first, prev;
        for (const Stmt& s : stmts) {
            // Older Linux-on-Scratch IR can contain a call to a procedure the
            // project never defined. scratch-vm treats those as no-ops.
            if (s.name == "call") {
                if (s.args.empty()) fail("call needs the custom block's name as its first argument");
                if (!procs_.count(procCodeOf(s.args[0]))) continue;
            }
            std::string id = newId();
            makeStmt(s, id, prev.empty() ? parent : json(prev));
            if (first.empty()) first = id;
            else blocks_[prev]["next"] = id;
            prev = id;
        }
        return first;
    }

    // ---- scripts ----------------------------------------------------------------

    const blk::BlockDef* hatDef(const std::string& name) {
        if (name == "whenClicked") {
            const auto& m = blk::index().hatByOp;
            return m.at(tgt_.isStage ? "event_whenstageclicked" : "event_whenthisspriteclicked");
        }
        auto it = blk::index().hatByIr.find(name);
        if (it == blk::index().hatByIr.end()) fail("unknown hat block '" + name + "'");
        return it->second;
    }

    void buildScript(const Script& sc, int x, int y) {
        const blk::BlockDef* d = hatDef(sc.hat);
        std::string id = newId();
        json b = mkBlock(d->opcode, nullptr, false, true);
        b["x"] = x;
        b["y"] = y;
        fillSlots(b, id, *d, sc.hatArgs, sc.hat);
        std::string first = makeChain(sc.body, id);
        if (!first.empty()) b["next"] = first;
        blocks_[id] = b;
    }

    // A custom block definition = a hat + a "prototype" block that lists the arguments
    void buildDefine(const Script& sc, int x, int y) {
        const ProcInfo& pi = procs_.at(procCodeOf(sc.hatArgs[0]));
        std::string defId = newId(), protoId = newId();

        json def = mkBlock("procedures_definition", nullptr, false, true);
        def["x"] = x;
        def["y"] = y;
        def["inputs"]["custom_block"] = json::array({1, protoId});

        json proto = mkBlock("procedures_prototype", defId, true);
        curArgs_.clear();
        for (size_t i = 0; i < pi.argIds.size(); i++) {
            std::string rid = newId();
            json r = mkBlock(pi.argIsBool[i] ? "argument_reporter_boolean" : "argument_reporter_string_number", protoId, true);
            r["fields"]["VALUE"] = json::array({pi.argNames[i], nullptr});
            blocks_[rid] = r;
            proto["inputs"][pi.argIds[i]] = json::array({1, rid});
            curArgs_[pi.argNames[i]] = pi.argIsBool[i];
        }
        proto["mutation"] = procMutation(pi, true);
        blocks_[protoId] = proto;

        std::string first = makeChain(sc.body, defId);
        if (!first.empty()) def["next"] = first;
        blocks_[defId] = def;
        curArgs_.clear();
    }

    // ---- the whole target ---------------------------------------------------------

    json buildImpl() {
        registerProcs();

        int y = 40;
        for (const Script& sc : tgt_.scripts) {
            curArgs_.clear();
            if (sc.hat == "define" || sc.hat == "defineWarp") buildDefine(sc, 40, y);
            else buildScript(sc, 40, y);
            y += 90 + 45 * countStmts(sc.body);   // rough stacking so scripts don't overlap
        }

        json t = json::object();
        t["isStage"] = tgt_.isStage;
        t["name"] = tgt_.isStage ? std::string("Stage") : tgt_.name;

        json vars = json::object(), lists = json::object();
        for (auto& d : tgt_.variables) vars[varIds_.at(d.name)] = json::array({varShown_.at(d.name), valueToJson(d.value)});
        for (auto& d : tgt_.lists) {
            json items = json::array();
            for (auto& item : d.items) items.push_back(valueToJson(item));
            lists[listIds_.at(d.name)] = json::array({listShown_.at(d.name), items});
        }
        t["variables"] = vars;
        t["lists"] = lists;
        t["broadcasts"] = json::object();   // the stage's is filled in by build()
        t["blocks"] = blocks_;
        t["comments"] = json::object();

        json costumes = json::array(), sounds = json::array();
        std::vector<Costume> costumeList = tgt_.costumes;
        if (costumeList.empty()) costumeList.push_back(Costume());   // every target needs at least one costume
        for (size_t i = 0; i < costumeList.size(); i++) costumes.push_back(makeCostume(reg_, costumeList[i], tgt_.isStage, (int)i));
        for (size_t i = 0; i < tgt_.sounds.size(); i++) sounds.push_back(makeSound(reg_, tgt_.sounds[i], (int)i));

        int cur = tgt_.costume;
        if (cur < 0 || cur >= (int)costumes.size()) cur = 0;
        t["currentCostume"] = cur;
        t["costumes"] = costumes;
        t["sounds"] = sounds;
        t["volume"] = numJson(tgt_.volume);
        t["layerOrder"] = tgt_.isStage ? 0 : (tgt_.layer < 1 ? 1 : tgt_.layer);

        if (tgt_.isStage) {
            t["tempo"] = 60;
            t["videoTransparency"] = 50;
            t["videoState"] = "on";
            t["textToSpeechLanguage"] = nullptr;
        } else {
            t["visible"] = tgt_.visible;
            t["x"] = numJson(tgt_.x);
            t["y"] = numJson(tgt_.y);
            t["size"] = numJson(tgt_.size);
            t["direction"] = numJson(tgt_.dir);
            t["draggable"] = tgt_.draggable;
            t["rotationStyle"] = rotStyleFromType(tgt_.rottype);
        }
        return t;
    }
};

// ============================================================================
// 4. The whole project
// ============================================================================

inline json build(const Project& p, Registry& reg) {
    // The stage must come first in the file
    std::vector<size_t> order;
    for (size_t i = 0; i < p.targets.size(); i++) if (p.targets[i].isStage) order.push_back(i);
    if (order.size() != 1) fail("the IR needs exactly one `global:` target (the stage)");
    for (size_t i = 0; i < p.targets.size(); i++) if (!p.targets[i].isStage) order.push_back(i);

    json targets = json::array();
    for (size_t k = 0; k < order.size(); k++) {
        TargetBuilder tb(p, p.targets[order[k]], (int)k, reg);
        targets.push_back(tb.build());
    }

    // Every broadcast message lives in the stage's table
    json bc = json::object();
    for (auto& [name, id] : reg.broadcasts) bc[id] = name;
    targets[0]["broadcasts"] = bc;

    json ext = json::array();
    if (reg.usesPen) ext.push_back("pen");

    json monitors = json::array();
    int monIndex = 0;
    for (size_t k = 0; k < order.size(); k++) {
        const Target& tgt = p.targets[order[k]];
        for (const Monitor& m : tgt.monitors) {
            std::string prefix = m.isList ? "l" : "v";
            std::string id = prefix + std::to_string(tgt.isStage ? 0 : (int)k) + "_" + m.name;
            json params = m.isList ? json{{"LIST", m.original}}
                                   : json{{"VARIABLE", m.original}};
            json j = {
                {"id", "mon" + std::to_string(monIndex++)},
                {"mode", m.mode},
                {"opcode", m.isList ? "data_listcontents" : "data_variable"},
                {"params", params},
                {"spriteName", tgt.isStage ? json(nullptr) : json(tgt.name)},
                {"value", 0},
                {"width", numJson(m.width)}, {"height", numJson(m.height)},
                {"x", numJson(m.x)}, {"y", numJson(m.y)},
                {"visible", m.visible}
            };
            if (!m.isList) {
                j["sliderMin"] = numJson(m.sliderMin);
                j["sliderMax"] = numJson(m.sliderMax);
                j["isDiscrete"] = m.isDiscrete;
            }
            monitors.push_back(std::move(j));
        }
    }

    return {{"targets", targets}, {"monitors", monitors}, {"extensions", ext},
            {"meta", {{"semver", "3.0.0"}, {"vm", "0.2.0"}, {"agent", ""}}}};
}

}  // namespace irtosb3
