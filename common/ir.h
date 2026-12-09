// ir.h -- the IR data structures and the IR text printer.
// Every tool in the project (sb3 -> IR, IR text -> IR, IR -> sb3) shares these.
#pragma once

#include <cstdio>
#include <cstdlib>
#include <ostream>
#include <stdexcept>
#include <string>
#include <vector>

// ============================================================================
// IR
// ============================================================================

struct Expr {
    // Literal: 10 / "hello"     Var/List: a variable or list by name
    // Arg: custom-block argument  Ident: a bare name (procedure names, or a
    //                             variable/list when parsed from text)
    // Call: add(a, b), gt(a, b), ...
    enum Kind { Literal, Var, List, Arg, Ident, Call } kind = Literal;
    std::string text;
    std::vector<Expr> args;  // only used for Call
    bool quoted = false;     // Literal only: written in quotes (text) rather than bare (number); set by the parser

    static Expr lit(std::string s)   { return {Literal, std::move(s), {}}; }
    static Expr var(std::string s)   { return {Var,     std::move(s), {}}; }
    static Expr list(std::string s)  { return {List,    std::move(s), {}}; }
    static Expr arg(std::string s)   { return {Arg,     std::move(s), {}}; }
    static Expr ident(std::string s) { return {Ident,   std::move(s), {}}; }
    static Expr call(std::string s, std::vector<Expr> a) { return {Call, std::move(s), std::move(a)}; }
};

struct Stmt {
    std::string name;                       // "setVar", "repeat", ...
    std::vector<Expr> args;
    std::vector<std::vector<Stmt>> bodies;  // nested stacks (repeat = 1, ifElse = 2)
};

struct Script {
    std::string hat;                        // "whenFlag", "whenKey", "define", ...
    std::vector<Expr> hatArgs;
    std::vector<Stmt> body;
};

// A starting value for a variable or a list item. 10 (a number) and "10" (text) are different,
// and a project can depend on that (e.g. "007" must stay text), so the kind is kept.
struct Value {
    std::string text = "0";
    bool isString = false;
};

// `name` is the safe identifier the IR code uses; `original` is what the variable is called in Scratch
// (it can contain spaces; other sprites can look it up by that name).
struct VarDecl {
    std::string name;
    std::string original;
    Value value;
};

struct ListDecl {
    std::string name;
    std::string original;
    std::vector<Value> items;
};

struct Costume {
    std::string name;            // what blocks like setCostume("Black") match on
    std::string file;            // the asset file, e.g. 927d6729....svg
    double cx = 0, cy = 0;       // rotation centre
    bool hasCenter = false;      // false = not given (hand-written IR); work it out from the file
    double res = 1;              // bitmap resolution
};

struct Sound {
    std::string name;
    std::string file;
    int rate = 22050;
    int samples = 0;
    bool hasMeta = false;        // false = not given; read it from the file
};

struct Monitor {
    std::string name;              // safe identifier in this target's scope
    std::string original;          // Scratch variable/list name
    std::string mode = "default";  // default, large, slider, list
    bool isList = false;
    double x = 5, y = 5;           // Scratch monitor position (top-left, stage pixels)
    double width = 0, height = 0;  // 0 = choose a size from the content
    bool visible = false;
    double sliderMin = 0, sliderMax = 100;
    bool isDiscrete = true;
};

struct Target {
    bool isStage = false;
    std::string name;
    std::vector<VarDecl> variables;
    std::vector<ListDecl> lists;
    std::vector<Monitor> monitors;
    std::vector<Costume> costumes;
    std::vector<Sound> sounds;
    int costume = 0;
    int layer = 0;
    double volume = 100;
    double x = 0, y = 0, dir = 90;          // sprite only
    double size = 100;                      // sprite only
    bool visible = true;                    // sprite only
    bool draggable = false;
    int rottype = 3;
    std::vector<Script> scripts;
};

struct Project {
    std::vector<Target> targets;
};

// ============================================================================
// Small shared helpers
// ============================================================================

[[noreturn]] inline void fail(const std::string& msg) { throw std::runtime_error(msg); }

// "my variable" -> "my_variable"
inline std::string sanitize(const std::string& s) {
    std::string out;
    for (char c : s) out += (isalnum((unsigned char)c) || c == '_') ? c : '_';
    if (out.empty() || isdigit((unsigned char)out[0])) out = "_" + out;
    return out;
}

// ---- custom block names -------------------------------------------------------
// The IR spells a custom block's text "my block %s %b" as the bare name my_block__s__b
// ("__s"/"__b" = an argument slot, any other "_" = a space). That only works when the
// round trip reproduces the text exactly; otherwise the exact text is written quoted.
inline std::string procIdent(const std::string& proccode) {
    std::string s;
    for (size_t i = 0; i < proccode.size(); i++) {
        if (proccode[i] == '%' && i + 1 < proccode.size() && (proccode[i + 1] == 's' || proccode[i + 1] == 'b')) {
            s += "_";
            s += proccode[i + 1];
            i++;
        } else {
            s += proccode[i];
        }
    }
    return sanitize(s);
}

inline std::string procCodeFromIdent(const std::string& n) {
    std::string out;
    size_t i = 0;
    while (i < n.size()) {
        auto isTok = [&](size_t at, char kind) {
            return n.compare(at, 3, std::string("__") + kind) == 0 && (at + 3 == n.size() || n[at + 3] == '_');
        };
        bool leadingArg = i == 0 && n.size() >= 2 && n[0] == '_' && (n[1] == 's' || n[1] == 'b') &&
                          (n.size() == 2 || n[2] == '_');
        if (leadingArg)         { out += std::string("%") + n[1]; i += 2; }
        else if (isTok(i, 's')) { out += " %s"; i += 3; }
        else if (isTok(i, 'b')) { out += " %b"; i += 3; }
        else if (n[i] == '_')   { out += ' '; i++; }
        else                    { out += n[i]; i++; }
    }
    return out;
}

// How the IR names a custom block: a bare name if that survives the round trip, else the quoted text
inline Expr procNameExpr(const std::string& proccode) {
    std::string id = procIdent(proccode);
    return procCodeFromIdent(id) == proccode ? Expr::ident(id) : Expr::lit(proccode);
}

// rotation style <-> the number stored in the IR's `rottype`
inline int rotTypeFromString(const std::string& s) {
    if (s == "all around") return 3;
    if (s == "left-right") return 2;
    return 1;  // "don't rotate"
}
inline std::string rotStyleFromType(int t) {
    if (t == 3) return "all around";
    if (t == 2) return "left-right";
    return "don't rotate";
}

// ============================================================================
// IR printer
// ============================================================================

// 12, -3.5, 1e3 print bare; everything else is quoted ("hello world")
inline bool looksNumeric(const std::string& s) {
    if (s.empty()) return false;
    for (char ch : s)
        if (!(isdigit((unsigned char)ch) || ch == '+' || ch == '-' || ch == '.' || ch == 'e' || ch == 'E'))
            return false;
    char* end = nullptr;
    std::strtod(s.c_str(), &end);
    return end == s.c_str() + s.size();
}

inline std::string quote(const std::string& s) {
    std::string out = "\"";
    for (char ch : s) {
        if (ch == '"' || ch == '\\') { out += '\\'; out += ch; }
        else if (ch == '\n') out += "\\n";
        else out += ch;
    }
    return out + "\"";
}

// true if `s` can be written bare (letters, digits, underscore)
inline bool isPlainName(const std::string& s) {
    if (s.empty()) return false;
    for (char c : s)
        if (!(isalnum((unsigned char)c) || c == '_')) return false;
    return true;
}

// A number written so that reading it back gives exactly the same value (30.74937882782359, not 30.7494)
inline std::string fmtNum(double d) {
    char buf[40];
    for (int prec = 15; prec <= 17; prec++) {
        std::snprintf(buf, sizeof buf, "%.*g", prec, d);
        if (std::strtod(buf, nullptr) == d) break;
    }
    return buf;
}

// A starting value: text in quotes, numbers bare
inline std::string valueStr(const Value& v) { return v.isString ? quote(v.text) : v.text; }

inline std::string exprStr(const Expr& e) {
    switch (e.kind) {
        case Expr::Literal: return looksNumeric(e.text) ? e.text : quote(e.text);
        case Expr::Var:
        case Expr::List:
        case Expr::Ident:   return e.text;
        case Expr::Arg:     return "$" + (isPlainName(e.text) ? e.text : quote(e.text));   // $n  or  $"is compiled?"
        case Expr::Call: {
            std::string s = e.text + "(";
            for (size_t i = 0; i < e.args.size(); i++) s += (i ? ", " : "") + exprStr(e.args[i]);
            return s + ")";
        }
    }
    return "";
}

inline void printStmts(std::ostream& o, const std::vector<Stmt>& v, int indent) {
    std::string pad(indent * 4, ' ');
    for (auto& s : v) {
        o << pad << s.name << "(";
        for (size_t i = 0; i < s.args.size(); i++) o << (i ? ", " : "") << exprStr(s.args[i]);
        o << ")";
        if (s.bodies.empty()) { o << "\n"; continue; }
        o << ":\n";
        for (size_t i = 0; i < s.bodies.size(); i++) {
            if (i > 0) o << pad << "else:\n";
            printStmts(o, s.bodies[i], indent + 1);
        }
    }
}

inline bool isDefaultVar(const VarDecl& v) {
    return (v.original.empty() || v.original == v.name) && v.value.text == "0" && !v.value.isString;
}

inline void printProject(std::ostream& o, const Project& p) {
    for (auto& t : p.targets) {
        o << (t.isStage ? "global" : t.name) << ":\n";
        o << "    volume: " << fmtNum(t.volume) << "\n";
        if (!t.isStage) {
            o << "    x: " << fmtNum(t.x) << "\n    y: " << fmtNum(t.y) << "\n    dir: " << fmtNum(t.dir)
              << "\n    size: " << fmtNum(t.size) << "\n    visible: " << (t.visible ? "true" : "false") << "\n";
        }

        o << "    sounds:\n";
        for (auto& s : t.sounds)
            o << "        sound(" << quote(s.name) << ", " << quote(s.file) << ", " << s.rate << ", " << s.samples << ")\n";

        // plain `name` when nothing needs saying; var(name, value, "original name") otherwise
        o << "    variables:\n";
        for (auto& v : t.variables) {
            if (isDefaultVar(v)) { o << "        " << v.name << "\n"; continue; }
            o << "        var(" << v.name << ", " << valueStr(v.value);
            if (!v.original.empty() && v.original != v.name) o << ", " << quote(v.original);
            o << ")\n";
        }

        o << "    lists:\n";
        for (auto& l : t.lists) {
            bool sameName = l.original.empty() || l.original == l.name;
            if (l.items.empty() && sameName) { o << "        " << l.name << "\n"; continue; }
            o << "        list(" << l.name << ", " << quote(sameName ? l.name : l.original);
            for (auto& it : l.items) o << ", " << valueStr(it);
            o << ")\n";
        }

        if (!t.monitors.empty()) {
            o << "    monitors:\n";
            for (auto& m : t.monitors) {
                o << "        " << (m.isList ? "listmonitor" : "monitor") << "(" << m.name
                  << ", " << quote(m.mode) << ", " << fmtNum(m.x) << ", " << fmtNum(m.y)
                  << ", " << (m.visible ? "true" : "false");
                if (!m.isList)
                    o << ", " << fmtNum(m.sliderMin) << ", " << fmtNum(m.sliderMax)
                      << ", " << (m.isDiscrete ? "true" : "false");
                if (m.width > 0 || m.height > 0)
                    o << ", " << fmtNum(m.width) << ", " << fmtNum(m.height);
                o << ")\n";
            }
        }

        o << "    costumes:\n";
        for (auto& c : t.costumes)
            o << "        costume(" << quote(c.name) << ", " << quote(c.file) << ", " << fmtNum(c.cx) << ", "
              << fmtNum(c.cy) << ", " << fmtNum(c.res) << ")\n";

        o << "    costume: " << t.costume << "\n    layer: " << t.layer << "\n";
        if (!t.isStage)
            o << "    draggable: " << (t.draggable ? "true" : "false") << "\n    rottype: " << t.rottype << "\n";
        o << "    code:\n";
        for (auto& s : t.scripts) {
            o << "        " << s.hat;
            if (!s.hatArgs.empty()) {
                o << "(";
                for (size_t i = 0; i < s.hatArgs.size(); i++) o << (i ? ", " : "") << exprStr(s.hatArgs[i]);
                o << ")";
            }
            o << "\n";
            printStmts(o, s.body, 2);
        }
    }
}
