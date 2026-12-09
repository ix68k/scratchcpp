// ir_parse.h -- IR text  ->  Project (the structs in ir.h)
//
// Accepts exactly what printProject() writes, plus a few conveniences for
// writing IR by hand:
//   - blank lines and lines starting with '#' are ignored
//   - `list:` is accepted as a spelling of `lists:`
//   - if/else bodies may leave out the `else:` part
//   - declarations can be short:  a bare  score  is a variable starting at 0, and a costume or
//     sound can be just a quoted file name. The full forms are
//         var(name, value, "original name")      list(name, "original name", item, item, ...)
//         costume("name", "file", cx, cy, res)   sound("name", "file", rate, samples)
//
// Names are NOT classified here: a bare `score` parses as an Ident. Whether it is
// a variable, a list or a custom block name is decided later, when the names in
// scope are known.
#pragma once

#include "ir.h"
#include "blocks.h"

#include <cctype>
#include <cstring>
#include <sstream>
#include <string>
#include <vector>

namespace irparse {

struct Line {
    int no;          // 1-based line number in the file (for error messages)
    int indent;      // leading spaces
    std::string text;
    int depth = 0;   // filled in for code lines: nesting level below `code:`
};

[[noreturn]] static void err(int line, const std::string& msg) {
    fail("line " + std::to_string(line) + ": " + msg);
}

static std::string trim(const std::string& s) {
    size_t a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return "";
    size_t b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}

static std::vector<Line> splitLines(const std::string& src) {
    std::vector<Line> out;
    std::istringstream in(src);
    std::string raw;
    int no = 0;
    while (std::getline(in, raw)) {
        no++;
        size_t i = 0;
        while (i < raw.size() && raw[i] == ' ') i++;
        if (i < raw.size() && raw[i] == '\t') err(no, "tabs are not allowed, indent with 4 spaces");
        std::string text = trim(raw);
        if (text.empty() || text[0] == '#') continue;
        out.push_back({no, (int)i, text});
    }
    return out;
}

// ---- expression / statement-line parser -------------------------------------

class Parser {
public:
    Parser(const std::string& s, int line) : s_(s), line_(line) {}

    // `name`, `name(args)`, each optionally followed by ':'
    struct Head {
        std::string name;
        std::vector<Expr> args;
        bool parens = false;   // written as name(...) rather than a bare name
        bool colon = false;
    };

    Head parseHead() {
        Head h;
        skipWs();
        h.name = ident("a block name");
        skipWs();
        if (peek() == '(') { h.parens = true; h.args = parseArgs(); }
        skipWs();
        if (peek() == ':') { h.colon = true; p_++; skipWs(); }
        if (p_ != s_.size()) err(line_, "unexpected text '" + s_.substr(p_) + "'");
        return h;
    }

private:
    const std::string& s_;
    int line_;
    size_t p_ = 0;

    char peek() const { return p_ < s_.size() ? s_[p_] : '\0'; }
    void skipWs() { while (p_ < s_.size() && (s_[p_] == ' ' || s_[p_] == '\t')) p_++; }
    static bool isIdentChar(char c) { return isalnum((unsigned char)c) || c == '_'; }

    std::string ident(const char* what) {
        size_t start = p_;
        while (p_ < s_.size() && isIdentChar(s_[p_])) p_++;
        if (start == p_) err(line_, std::string("expected ") + what + " but found '" + std::string(1, peek()) + "'");
        return s_.substr(start, p_ - start);
    }

    std::vector<Expr> parseArgs() {
        std::vector<Expr> args;
        p_++;  // '('
        skipWs();
        if (peek() == ')') { p_++; return args; }
        while (true) {
            args.push_back(parseExpr());
            skipWs();
            if (peek() == ',') { p_++; continue; }
            if (peek() == ')') { p_++; break; }
            err(line_, "expected ',' or ')' in argument list");
        }
        return args;
    }

    Expr parseExpr() {
        skipWs();
        char c = peek();
        if (c == '"') {
            Expr e = Expr::lit(parseString());
            e.quoted = true;                 // "10" is text; a bare 10 is a number
            return e;
        }
        if (c == '$') {
            p_++;
            if (peek() == '"') return Expr::arg(parseString());    // $"is compiled?"
            return Expr::arg(ident("an argument name after '$'"));
        }
        if (isdigit((unsigned char)c) || c == '-' || c == '+' || c == '.') return Expr::lit(parseNumber());
        if (isIdentChar(c)) {
            std::string name = ident("a name");
            if (peek() == '(') return Expr::call(name, parseArgs());
            return Expr::ident(name);
        }
        if (c == '\0') err(line_, "unexpected end of line, expected a value");
        err(line_, std::string("unexpected character '") + c + "'");
    }

    std::string parseString() {
        p_++;  // opening quote
        std::string out;
        while (p_ < s_.size() && s_[p_] != '"') {
            if (s_[p_] == '\\' && p_ + 1 < s_.size()) {
                p_++;
                out += (s_[p_] == 'n') ? '\n' : s_[p_];
            } else {
                out += s_[p_];
            }
            p_++;
        }
        if (p_ >= s_.size()) err(line_, "string is missing its closing quote");
        p_++;  // closing quote
        return out;
    }

    std::string parseNumber() {
        size_t start = p_;
        while (p_ < s_.size() && strchr("0123456789+-.eE", s_[p_])) p_++;
        std::string tok = s_.substr(start, p_ - start);
        char* end = nullptr;
        std::strtod(tok.c_str(), &end);
        if (end != tok.c_str() + tok.size()) err(line_, "'" + tok + "' is not a valid number");
        return tok;
    }
};

// ---- code blocks --------------------------------------------------------------

static bool isElseLine(const Line& l) { return l.text == "else:"; }

// Parse the statements at `depth`, starting at lines[i]. Advances i.
// stopAtHat: at the top level of a script, a new hat line ends the script.
static std::vector<Stmt> parseStmts(const std::vector<Line>& lines, size_t& i, int depth, bool stopAtHat) {
    std::vector<Stmt> out;
    while (i < lines.size() && lines[i].depth == depth) {
        const Line& L = lines[i];
        if (isElseLine(L)) err(L.no, "'else:' without a matching ifElse");
        Parser::Head h = Parser(L.text, L.no).parseHead();
        if (stopAtHat && blk::isHatName(h.name)) break;

        Stmt s;
        s.name = h.name;
        s.args = std::move(h.args);
        i++;
        if (h.colon) {
            s.bodies.push_back(parseStmts(lines, i, depth + 1, false));
            while (i < lines.size() && lines[i].depth == depth && isElseLine(lines[i])) {
                i++;
                s.bodies.push_back(parseStmts(lines, i, depth + 1, false));
            }
        }
        out.push_back(std::move(s));
    }
    if (i < lines.size() && lines[i].depth > depth)
        err(lines[i].no, "unexpected extra indentation (a block can only be indented under a line ending in ':')");
    return out;
}

static std::vector<Script> parseScripts(const std::vector<Line>& lines) {
    std::vector<Script> out;
    size_t i = 0;
    while (i < lines.size()) {
        const Line& L = lines[i];
        if (L.depth != 0) err(L.no, "unexpected extra indentation");
        Parser::Head h = Parser(L.text, L.no).parseHead();
        if (!blk::isHatName(h.name))
            err(L.no, "'" + h.name + "' is outside of a script. Start each script with a hat such as whenFlag.");
        if (h.colon) err(L.no, "hat blocks don't take a ':'");
        Script s;
        s.hat = h.name;
        s.hatArgs = std::move(h.args);
        i++;
        s.body = parseStmts(lines, i, 0, true);
        out.push_back(std::move(s));
    }
    return out;
}

// ---- properties ---------------------------------------------------------------

static std::string unquote(const std::string& t, int line) {
    if (t.size() >= 2 && t.front() == '"' && t.back() == '"') {
        std::string out;
        for (size_t k = 1; k + 1 < t.size(); k++) {
            if (t[k] == '\\' && k + 2 < t.size()) { k++; out += (t[k] == 'n') ? '\n' : t[k]; }
            else out += t[k];
        }
        return out;
    }
    if (!t.empty() && t.front() == '"') err(line, "string is missing its closing quote");
    return t;
}

static double toDouble(const std::string& v, int line, const std::string& key) {
    char* end = nullptr;
    double d = std::strtod(v.c_str(), &end);
    if (v.empty() || end != v.c_str() + v.size()) err(line, "'" + key + "' needs a number, got '" + v + "'");
    return d;
}

// ---- declarations (variables, lists, costumes, sounds) -----------------------

static const std::string& textOf(const Expr& e, int line, const char* what) {
    if (e.kind != Expr::Literal) err(line, std::string("expected ") + what + " here");
    return e.text;
}

static double numberOf(const Expr& e, int line, const char* what) {
    const std::string& t = textOf(e, line, what);
    char* end = nullptr;
    double d = std::strtod(t.c_str(), &end);
    if (t.empty() || end != t.c_str() + t.size()) err(line, std::string(what) + " must be a number, got '" + t + "'");
    return d;
}

static Value valueOf(const Expr& e, int line) {
    if (e.kind != Expr::Literal) err(line, "a starting value must be a number or quoted text");
    Value v;
    v.text = e.text;
    v.isString = e.quoted;
    return v;
}

// `name`  or  var(name, value, "original name")
static std::vector<VarDecl> varDecls(const std::vector<Line>& children) {
    std::vector<VarDecl> out;
    for (auto& c : children) {
        VarDecl d;
        if (c.text[0] == '"') {
            d.name = unquote(c.text, c.no);
        } else {
            Parser::Head h = Parser(c.text, c.no).parseHead();
            if (!h.parens) {
                d.name = h.name;
            } else {
                if (h.name != "var" || h.args.empty() || h.args.size() > 3 || h.args[0].kind != Expr::Ident)
                    err(c.no, "expected a name, or var(name, value, \"original name\")");
                d.name = h.args[0].text;
                if (h.args.size() >= 2) d.value = valueOf(h.args[1], c.no);
                if (h.args.size() == 3) d.original = textOf(h.args[2], c.no, "the original name");
            }
        }
        out.push_back(d);
    }
    return out;
}

// `name`  or  list(name, "original name", item, item, ...)
static std::vector<ListDecl> listDecls(const std::vector<Line>& children) {
    std::vector<ListDecl> out;
    for (auto& c : children) {
        ListDecl d;
        if (c.text[0] == '"') {
            d.name = unquote(c.text, c.no);
        } else {
            Parser::Head h = Parser(c.text, c.no).parseHead();
            if (!h.parens) {
                d.name = h.name;
            } else {
                if (h.name != "list" || h.args.empty() || h.args[0].kind != Expr::Ident)
                    err(c.no, "expected a name, or list(name, \"original name\", items...)");
                d.name = h.args[0].text;
                if (h.args.size() >= 2) d.original = textOf(h.args[1], c.no, "the original name");
                for (size_t i = 2; i < h.args.size(); i++) d.items.push_back(valueOf(h.args[i], c.no));
            }
        }
        out.push_back(d);
    }
    return out;
}

// monitor(name, "mode", x, y, visible, min, max, discrete)
// listmonitor(name, "mode", x, y, visible)
static std::vector<Monitor> monitorDecls(const std::vector<Line>& children) {
    std::vector<Monitor> out;
    for (auto& c : children) {
        Parser::Head h = Parser(c.text, c.no).parseHead();
        bool isList = h.name == "listmonitor";
        if (!h.parens || (h.name != "monitor" && !isList))
            err(c.no, "expected monitor(name, \"mode\", x, y, visible, ...)");
        size_t needArgs = isList ? 5 : 8;
        if (h.args.size() != needArgs && h.args.size() != needArgs + 2)
            err(c.no, isList ? "listmonitor needs name, mode, x, y, visible[, width, height]"
                             : "monitor needs name, mode, x, y, visible, min, max, discrete[, width, height]");
        Monitor m;
        m.isList = isList;
        if (h.args[0].kind == Expr::Ident || h.args[0].kind == Expr::Literal) m.name = h.args[0].text;
        else err(c.no, "monitor name must be an identifier");
        m.mode = textOf(h.args[1], c.no, "the monitor mode");
        m.x = numberOf(h.args[2], c.no, "the monitor x");
        m.y = numberOf(h.args[3], c.no, "the monitor y");
        if (h.args[4].kind != Expr::Ident || (h.args[4].text != "true" && h.args[4].text != "false"))
            err(c.no, "monitor visibility must be true or false");
        m.visible = h.args[4].text == "true";
        if (!isList) {
            m.sliderMin = numberOf(h.args[5], c.no, "the slider minimum");
            m.sliderMax = numberOf(h.args[6], c.no, "the slider maximum");
            if (h.args[7].kind != Expr::Ident || (h.args[7].text != "true" && h.args[7].text != "false"))
                err(c.no, "monitor discreteness must be true or false");
            m.isDiscrete = h.args[7].text == "true";
        }
        if (h.args.size() == needArgs + 2) {
            m.width = numberOf(h.args[needArgs], c.no, "the monitor width");
            m.height = numberOf(h.args[needArgs + 1], c.no, "the monitor height");
        }
        out.push_back(std::move(m));
    }
    return out;
}

// "file.svg"  or  costume("name", "file.svg", cx, cy, res)
static std::vector<Costume> costumeDecls(const std::vector<Line>& children) {
    std::vector<Costume> out;
    for (auto& c : children) {
        Costume co;
        if (c.text[0] == '"') {
            co.file = unquote(c.text, c.no);
        } else {
            Parser::Head h = Parser(c.text, c.no).parseHead();
            if (!h.parens || h.name != "costume" || h.args.size() < 2 || h.args.size() > 5 || h.args.size() == 3)
                err(c.no, "expected a quoted file name, or costume(\"name\", \"file\", cx, cy, res)");
            co.name = textOf(h.args[0], c.no, "the costume name");
            co.file = textOf(h.args[1], c.no, "the costume file");
            if (h.args.size() >= 4) {
                co.cx = numberOf(h.args[2], c.no, "the rotation centre x");
                co.cy = numberOf(h.args[3], c.no, "the rotation centre y");
                co.hasCenter = true;
            }
            if (h.args.size() == 5) co.res = numberOf(h.args[4], c.no, "the bitmap resolution");
        }
        out.push_back(co);
    }
    return out;
}

// "file.wav"  or  sound("name", "file.wav", rate, samples)
static std::vector<Sound> soundDecls(const std::vector<Line>& children) {
    std::vector<Sound> out;
    for (auto& c : children) {
        Sound so;
        if (c.text[0] == '"') {
            so.file = unquote(c.text, c.no);
        } else {
            Parser::Head h = Parser(c.text, c.no).parseHead();
            if (!h.parens || h.name != "sound" || h.args.size() < 2 || h.args.size() > 4 || h.args.size() == 3)
                err(c.no, "expected a quoted file name, or sound(\"name\", \"file\", rate, samples)");
            so.name = textOf(h.args[0], c.no, "the sound name");
            so.file = textOf(h.args[1], c.no, "the sound file");
            if (h.args.size() == 4) {
                so.rate = (int)numberOf(h.args[2], c.no, "the sample rate");
                so.samples = (int)numberOf(h.args[3], c.no, "the sample count");
                so.hasMeta = true;
            }
        }
        out.push_back(so);
    }
    return out;
}

inline Project parse(const std::string& src) {
    std::vector<Line> lines = splitLines(src);
    Project p;
    Target* cur = nullptr;
    size_t i = 0;

    while (i < lines.size()) {
        const Line& L = lines[i];

        // target header: `global:` or `Sprite1:`
        if (L.indent == 0) {
            if (L.text.back() != ':') err(L.no, "expected a target name followed by ':' (like `Sprite1:` or `global:`)");
            p.targets.emplace_back();
            cur = &p.targets.back();
            std::string name = trim(L.text.substr(0, L.text.size() - 1));
            cur->isStage = (name == "global");
            cur->name = cur->isStage ? "Stage" : name;
            i++;
            continue;
        }

        if (!cur) err(L.no, "expected a target name (like `global:`) before this line");
        if (L.indent != 4) err(L.no, "expected a property indented by 4 spaces");

        // property: `key:` or `key: value`
        size_t colon = L.text.find(':');
        if (colon == std::string::npos) err(L.no, "expected 'key: value'");
        std::string key = trim(L.text.substr(0, colon));
        std::string value = trim(L.text.substr(colon + 1));
        int propLine = L.no;
        i++;

        std::vector<Line> children;
        while (i < lines.size() && lines[i].indent > 4) children.push_back(lines[i++]);

        if      (key == "volume")    cur->volume    = toDouble(value, propLine, key);
        else if (key == "x")         cur->x         = toDouble(value, propLine, key);
        else if (key == "y")         cur->y         = toDouble(value, propLine, key);
        else if (key == "dir")       cur->dir       = toDouble(value, propLine, key);
        else if (key == "costume")   cur->costume   = (int)toDouble(value, propLine, key);
        else if (key == "layer")     cur->layer     = (int)toDouble(value, propLine, key);
        else if (key == "rottype")   cur->rottype   = (int)toDouble(value, propLine, key);
        else if (key == "draggable") {
            if (value != "true" && value != "false") err(propLine, "'draggable' must be true or false");
            cur->draggable = (value == "true");
        }
        else if (key == "size")      cur->size      = toDouble(value, propLine, key);
        else if (key == "visible") {
            if (value != "true" && value != "false") err(propLine, "'visible' must be true or false");
            cur->visible = (value == "true");
        }
        else if (key == "sounds")    cur->sounds    = soundDecls(children);
        else if (key == "costumes")  cur->costumes  = costumeDecls(children);
        else if (key == "variables") cur->variables = varDecls(children);
        else if (key == "lists" || key == "list") cur->lists = listDecls(children);
        else if (key == "monitors") cur->monitors = monitorDecls(children);
        else if (key == "code") {
            for (auto& c : children) {
                if (c.indent < 8 || (c.indent - 8) % 4 != 0)
                    err(c.no, "code must be indented by 8 spaces, then 4 more for each nesting level");
                c.depth = (c.indent - 8) / 4;
            }
            cur->scripts = parseScripts(children);
        }
        else err(propLine, "unknown property '" + key + "'");
    }

    // Monitors are written by identifier; recover the Scratch-visible name
    // from the matching variable/list declaration.
    for (Target& t : p.targets) {
        for (Monitor& m : t.monitors) {
            if (m.isList) {
                for (const ListDecl& l : t.lists)
                    if (l.name == m.name) { m.original = l.original.empty() ? l.name : l.original; break; }
            } else {
                for (const VarDecl& v : t.variables)
                    if (v.name == m.name) { m.original = v.original.empty() ? v.name : v.original; break; }
            }
            if (m.original.empty()) m.original = m.name;
        }
    }
    return p;
}

}  // namespace irparse
