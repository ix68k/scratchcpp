// sb3_to_ir.h -- Scratch project.json  ->  IR
//
// Layout:
//   1. Helpers
//   2. Unique naming for variables / lists
//   3. Conversion context
//   4. Custom handlers (blocks too weird for the shared table)
//   5. Generic plumbing (inputs, chains, dispatch)
//   6. Target / project conversion
#pragma once

#include "../common/ir.h"
#include "../common/blocks.h"

#include <nlohmann/json.hpp>
#include <algorithm>
#include <functional>
#include <iostream>
#include <map>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace sb3toir {

using json = nlohmann::json;

// ============================================================================
// 1. Helpers
// ============================================================================

// JSON number-or-string -> string
static std::string primToString(const json& j) {
    if (j.is_string()) return j.get<std::string>();
    return j.dump();
}

// A variable's or list item's saved value. Text stays text and numbers stay numbers.
static Value toValue(const json& j) {
    Value v;
    if (j.is_string())              { v.text = j.get<std::string>(); v.isString = true; }
    else if (j.is_number())         { v.text = j.dump(); }
    else if (j.is_boolean())        { v.text = j.get<bool>() ? "true" : "false"; v.isString = true; }
    else if (!j.is_null())          { v.text = j.dump(); v.isString = true; }
    return v;
}

// Block "mutation" holds extra data (custom blocks use it). Values are strings.
static std::string mutationStr(const json& b, const char* key) {
    if (!b.contains("mutation") || !b["mutation"].contains(key))
        fail(std::string("missing mutation key: ") + key);
    return primToString(b["mutation"][key]);
}

// ...and lists inside a mutation are JSON *encoded as a string*: "[\"id1\",\"id2\"]"
static std::vector<std::string> mutationList(const json& b, const char* key) {
    return json::parse(mutationStr(b, key)).get<std::vector<std::string>>();
}

// ============================================================================
// 2. Unique naming for variables and lists
// ============================================================================
//
// sanitize() can map different Scratch names to the same identifier ("my variable"
// and "my_variable" both become my_variable). assignNames() fixes that: any group
// of names that collide is renamed base1, base2, ... (every member gets a number).
// Names that don't collide keep their plain sanitized name.
//
// Variables and lists share ONE namespace here, since both become C++ identifiers.
// `used` holds names already taken by an outer scope (the stage's globals), so a
// sprite-local variable can't clash with a global either.

struct NameEntry {
    std::string id;        // Scratch's random ID for it
    std::string original;  // the name as typed in Scratch
    bool isList;
};

static void assignNames(const std::vector<NameEntry>& entries,
                        std::unordered_set<std::string>& used,
                        std::unordered_map<std::string, std::string>& varNames,
                        std::unordered_map<std::string, std::string>& listNames) {
    // Group by sanitized name. std::map keeps the groups in a stable order.
    std::map<std::string, std::vector<const NameEntry*>> groups;
    for (auto& e : entries) groups[sanitize(e.original)].push_back(&e);

    auto assign = [&](const NameEntry& e, const std::string& name) {
        used.insert(name);
        (e.isList ? listNames : varNames)[e.id] = name;
    };

    // Pass 1: names that are alone and not already taken keep their plain name.
    // Doing this first means pass 2 can never hand out a number that an
    // innocent name (like a variable literally called "my_variable1") already owns.
    std::vector<std::pair<std::string, std::vector<const NameEntry*>*>> colliding;
    for (auto& [base, group] : groups) {
        if (group.size() == 1 && !used.count(base)) assign(*group[0], base);
        else colliding.push_back({base, &group});
    }

    // Pass 2: collisions get base1, base2, ... skipping anything already used.
    // Sorting by original name makes the numbering the same on every run.
    for (auto& [base, group] : colliding) {
        std::sort(group->begin(), group->end(), [](const NameEntry* a, const NameEntry* b) {
            return std::tie(a->original, a->isList, a->id) < std::tie(b->original, b->isList, b->id);
        });
        int n = 1;
        for (const NameEntry* e : *group) {
            std::string candidate;
            do { candidate = base + std::to_string(n++); } while (used.count(candidate));
            assign(*e, candidate);
        }
    }
}

// Collect a target's variables and lists as NameEntry records
static std::vector<NameEntry> collectNames(const json& t) {
    std::vector<NameEntry> entries;
    for (auto& [id, v] : t.at("variables").items()) entries.push_back({id, v.at(0).get<std::string>(), false});
    for (auto& [id, l] : t.at("lists").items())     entries.push_back({id, l.at(0).get<std::string>(), true});
    return entries;
}

// ============================================================================
// 3. Conversion context (one per target)
// ============================================================================

struct Ctx {
    const json* blocks = nullptr;                            // this target's "blocks"
    std::unordered_map<std::string, std::string> varNames;   // variable ID -> name
    std::unordered_map<std::string, std::string> listNames;  // list ID -> name
    std::unordered_map<std::string, std::string> varOriginal;  // variable ID -> Scratch name
    std::unordered_map<std::string, std::string> listOriginal; // list ID -> Scratch name
    std::vector<VarDecl> extraVars;                          // ids referenced but not declared
    std::vector<ListDecl> extraLists;
    std::unordered_set<std::string> definedProcs;            // proccodes with a definition
    std::string targetName;                                  // for error messages

    const json& block(const std::string& id) const {
        if (!blocks->contains(id)) fail("missing block id: " + id);
        return (*blocks)[id];
    }
};

static Expr arg(Ctx& c, const json& block, const std::string& name);
static Expr parseInput(Ctx& c, const json& block, const std::string& name);
static std::vector<Stmt> parseSubstack(Ctx& c, const json& block, const std::string& name);
static std::vector<Stmt> parseChain(Ctx& c, const json& startId);

// ============================================================================
// 4. Custom handlers (blocks that need actual logic)
// ============================================================================
// Everything simple is described in blocks.h. Only the odd ones are here.

using StmtHandler = std::function<Stmt(Ctx&, const json& block)>;
using ExprHandler = std::function<Expr(Ctx&, const json& block)>;
using HatHandler  = std::function<Script(Ctx&, const json& block)>;

static Script mkHat(const std::string& name, std::vector<Expr> args = {}) {
    Script s;
    s.hat = name;
    s.hatArgs = std::move(args);
    return s;
}

static const std::unordered_map<std::string, HatHandler> HATS = {
    // Custom block definition. The hat's input points at a "prototype" block that
    // carries the name, argument names and warp flag in its mutation.
    {"procedures_definition", [](Ctx& c, const json& b) {
        const json& proto = c.block(b.at("inputs").at("custom_block").at(1).get<std::string>());
        bool warp = mutationStr(proto, "warp") == "true";
        std::vector<Expr> args = { procNameExpr(mutationStr(proto, "proccode")) };
        for (auto& n : mutationList(proto, "argumentnames")) args.push_back(Expr::arg(n));
        return mkHat(warp ? "defineWarp" : "define", std::move(args));
    }},
};

static const std::unordered_map<std::string, StmtHandler> STMTS = {
    // Store the rotation style as a number to match the IR's `rottype`
    {"motion_setrotationstyle", [](Ctx& c, const json& b) {
        Stmt s; s.name = "setRotStyle";
        Expr style = arg(c, b, "STYLE");
        s.args = { Expr::lit(std::to_string(rotTypeFromString(style.text))) };
        return s;
    }},

    // Custom block call. Its inputs are keyed by the *argument IDs* listed in the mutation.
    {"procedures_call", [](Ctx& c, const json& b) {
        std::string code = mutationStr(b, "proccode");
        // scratch-vm treats a call whose definition is missing as a no-op.
        // Dropping it here keeps the IR loadable by ir2s/ir2cpp.
        if (!c.definedProcs.count(code)) return Stmt{};
        Stmt s; s.name = "call";
        s.args.push_back(procNameExpr(code));
        for (auto& id : mutationList(b, "argumentids")) s.args.push_back(parseInput(c, b, id));
        return s;
    }},
};

static const std::unordered_map<std::string, ExprHandler> EXPRS = {
    // Variable/list reporters are normally primitives in the JSON, but handle the block form too.
    {"data_variable",     [](Ctx& c, const json& b) { return arg(c, b, "VARIABLE"); }},
    {"data_listcontents", [](Ctx& c, const json& b) { return arg(c, b, "LIST"); }},

    // Custom block arguments. The name is kept exactly: the IR writes odd names quoted, $"final x",
    // and projects rely on exact names (TurboWarp and forkphorus report true for a boolean argument
    // named "is compiled?" / "is TurboWarp?" used outside any custom block).
    {"argument_reporter_string_number", [](Ctx&, const json& b) {
        return Expr::arg(primToString(b.at("fields").at("VALUE").at(0)));
    }},
    {"argument_reporter_boolean", [](Ctx&, const json& b) {
        return Expr::arg(primToString(b.at("fields").at("VALUE").at(0)));
    }},

    // [abs, floor, sqrt, ...] dropdown becomes the call name: abs(x), floor(x), ...
    {"operator_mathop", [](Ctx& c, const json& b) {
        std::string op = arg(c, b, "OPERATOR").text;
        if (op == "e ^")    op = "exp";
        if (op == "10 ^")   op = "pow10";
        if (op == "ceiling") op = "ceil";
        return Expr::call(op, { arg(c, b, "NUM") });
    }},
};

// ============================================================================
// 5. Generic plumbing
// ============================================================================

static Expr convertExpr(Ctx& c, const json& b);  // fwd

// Scratch's lookupOrCreateVariable: a block can reference a variable ID that is
// not in the target's variable table (usually after deleting/duplicating a
// variable).  Scratch creates a fresh variable in that case.  Projects commonly
// also have two IDs with the same display name; prefer the declared variable
// with that name, which is what the project author almost certainly meant.
static std::string uniqueName(const std::string& base, const Ctx& c) {
    auto taken = [&](const std::string& n) {
        for (const auto& [id, name] : c.varNames) if (name == n) return true;
        for (const auto& [id, name] : c.listNames) if (name == n) return true;
        return false;
    };
    std::string name = sanitize(base.empty() ? "variable" : base);
    if (!taken(name)) return name;
    for (int n = 2;; n++) {
        std::string candidate = name + std::to_string(n);
        if (!taken(candidate)) return candidate;
    }
}

static Expr resolveVar(Ctx& c, const json& field) {
    std::string id = field.at(1).get<std::string>();
    auto it = c.varNames.find(id);
    if (it != c.varNames.end()) return Expr::var(it->second);
    std::string original = primToString(field.at(0));
    // Same display name but a stale/different ID: use the declared variable.
    for (const auto& [vid, name] : c.varNames) {
        auto o = c.varOriginal.find(vid);
        if (o != c.varOriginal.end() && o->second == original) return Expr::var(name);
    }
    std::string name = uniqueName(original, c);
    c.varNames[id] = name;
    c.varOriginal[id] = original;
    VarDecl d;
    d.name = name;
    d.original = original;
    c.extraVars.push_back(d);
    return Expr::var(name);
}
static Expr resolveList(Ctx& c, const json& field) {
    std::string id = field.at(1).get<std::string>();
    auto it = c.listNames.find(id);
    if (it != c.listNames.end()) return Expr::list(it->second);
    std::string original = primToString(field.at(0));
    for (const auto& [lid, name] : c.listNames) {
        auto o = c.listOriginal.find(lid);
        if (o != c.listOriginal.end() && o->second == original) return Expr::list(name);
    }
    std::string name = uniqueName(original, c);
    c.listNames[id] = name;
    c.listOriginal[id] = original;
    ListDecl d;
    d.name = name;
    d.original = original;
    c.extraLists.push_back(d);
    return Expr::list(name);
}

// Primitive: [type, value, (id)]
//   4-8 number-ish, 9 color, 10 string, 11 broadcast, 12 variable, 13 list
static Expr parsePrimitive(Ctx& c, const json& p) {
    int type = p.at(0).get<int>();
    switch (type) {
        case 4: case 5: case 6: case 7: case 8: case 9: case 10: case 11:
            return Expr::lit(primToString(p.at(1)));
        case 12: return resolveVar(c, json::array({p.at(1), p.at(2)}));
        case 13: return resolveList(c, json::array({p.at(1), p.at(2)}));
        default: fail("unknown primitive type " + std::to_string(type));
    }
}

// inputs[NAME] = [mode, a, (b)] where `a` is a block id or a primitive array.
// A missing/empty socket acts like "" in Scratch (0 as a number, false as a boolean).
static Expr parseInput(Ctx& c, const json& block, const std::string& name) {
    if (!block.contains("inputs") || !block["inputs"].contains(name)) return Expr::lit("");
    const json& in = block["inputs"][name];
    if (!in.is_array() || in.size() < 2) return Expr::lit("");
    const json& a = in.at(1);
    if (a.is_string()) return convertExpr(c, c.block(a.get<std::string>()));
    if (a.is_array())  return parsePrimitive(c, a);
    return Expr::lit("");
}

// Reads a slot by name: tries inputs first, then fields (dropdowns).
// So the table in blocks.h only needs slot names, not "input or field".
static Expr arg(Ctx& c, const json& block, const std::string& name) {
    if (block.contains("inputs") && block["inputs"].contains(name)) return parseInput(c, block, name);
    if (block.contains("fields") && block["fields"].contains(name)) {
        const json& f = block["fields"][name];
        if (name == "VARIABLE") return resolveVar(c, f);
        if (name == "LIST")     return resolveList(c, f);
        return Expr::lit(primToString(f.at(0)));  // plain dropdown value; broadcasts use the name
    }
    return Expr::lit("");
}

static Expr convertExpr(Ctx& c, const json& b) {
    std::string op = b.at("opcode").get<std::string>();

    auto custom = EXPRS.find(op);
    if (custom != EXPRS.end()) return custom->second(c, b);

    auto spec = blk::index().exprByOp.find(op);
    if (spec != blk::index().exprByOp.end()) {
        std::vector<Expr> args;
        for (const blk::Slot& slot : spec->second->slots) args.push_back(arg(c, b, slot.name));
        return Expr::call(spec->second->ir, std::move(args));
    }

    // Menu blocks (costume menu, touching menu, ...) are "shadow" blocks with one dropdown field.
    // We don't need them as blocks, only their chosen value.
    if (b.value("shadow", false) && b.contains("fields") && !b["fields"].empty())
        return Expr::lit(primToString(b["fields"].begin().value().at(0)));

    fail("unsupported reporter opcode: " + op + " (in " + c.targetName + ")");
}

static Stmt convertStmt(Ctx& c, const json& b) {
    std::string op = b.at("opcode").get<std::string>();

    auto custom = STMTS.find(op);
    if (custom != STMTS.end()) return custom->second(c, b);

    auto spec = blk::index().stmtByOp.find(op);
    if (spec == blk::index().stmtByOp.end())
        fail("unsupported statement opcode: " + op + " (in " + c.targetName + ")");

    const blk::BlockDef& def = *spec->second;
    Stmt s;
    s.name = def.ir;
    for (const blk::Slot& slot : def.slots) s.args.push_back(arg(c, b, slot.name));
    for (int i = 0; i < def.substacks; i++)
        s.bodies.push_back(parseSubstack(c, b, i == 0 ? "SUBSTACK" : "SUBSTACK2"));
    return s;
}

// Returns false if `b` is not a hat we know
static bool convertHat(Ctx& c, const json& b, Script& out) {
    std::string op = b.at("opcode").get<std::string>();

    auto custom = HATS.find(op);
    if (custom != HATS.end()) { out = custom->second(c, b); return true; }

    auto spec = blk::index().hatByOp.find(op);
    if (spec == blk::index().hatByOp.end()) return false;

    std::vector<Expr> args;
    for (const blk::Slot& slot : spec->second->slots) args.push_back(arg(c, b, slot.name));
    out = mkHat(spec->second->ir, std::move(args));
    return true;
}

static std::vector<Stmt> parseSubstack(Ctx& c, const json& block, const std::string& name) {
    if (!block.contains("inputs") || !block["inputs"].contains(name)) return {};
    const json& in = block["inputs"][name];
    if (in.size() < 2 || in.at(1).is_null()) return {};
    return parseChain(c, in.at(1));
}

// Walk a `next` chain
static std::vector<Stmt> parseChain(Ctx& c, const json& startId) {
    std::vector<Stmt> out;
    json cur = startId;
    while (cur.is_string()) {
        const json& b = c.block(cur.get<std::string>());
        Stmt stmt = convertStmt(c, b);
        if (!stmt.name.empty()) out.push_back(std::move(stmt));
        cur = b.at("next");
    }
    return out;
}

// ============================================================================
// 6. Target / project conversion
// ============================================================================

// Monitors live at project level but belong to the stage (globals) or to a
// named sprite (locals).  Resolve their Scratch variable name back to the IR
// identifier after the target's variables/lists have been created.
static void attachMonitors(Target& out, const json& monitors) {
    if (!monitors.is_array()) return;
    for (const json& m : monitors) {
        std::string sprite;
        if (m.contains("spriteName") && m["spriteName"].is_string())
            sprite = m["spriteName"].get<std::string>();
        if ((sprite.empty() && !out.isStage) || (!sprite.empty() && sprite != out.name))
            continue;
        bool isList = m.value("opcode", "") == "data_listcontents";
        const json& params = m.value("params", json::object());
        std::string original = isList ? params.value("LIST", "") : params.value("VARIABLE", "");
        if (original.empty()) continue;
        std::string name;
        if (isList) {
            for (const ListDecl& l : out.lists)
                if (l.original == original) { name = l.name; break; }
        } else {
            for (const VarDecl& v : out.variables)
                if (v.original == original) { name = v.name; break; }
        }
        if (name.empty()) continue;
        Monitor mon;
        mon.name = name;
        mon.original = original;
        mon.isList = isList;
        mon.mode = m.value("mode", isList ? "list" : "default");
        mon.x = m.value("x", 5.0);
        mon.y = m.value("y", 5.0);
        mon.width = m.value("width", 0.0);
        mon.height = m.value("height", 0.0);
        mon.visible = m.value("visible", false);
        mon.sliderMin = m.value("sliderMin", 0.0);
        mon.sliderMax = m.value("sliderMax", 100.0);
        mon.isDiscrete = m.value("isDiscrete", true);
        out.monitors.push_back(std::move(mon));
    }
}

static Target convertTarget(const json& t,
                            const std::unordered_map<std::string, std::string>& globalVars,
                            const std::unordered_map<std::string, std::string>& globalLists,
                            const std::unordered_set<std::string>& globalUsed,
                            const json& monitors) {
    Target out;
    out.isStage = t.at("isStage").get<bool>();
    out.name    = t.at("name").get<std::string>();
    out.costume = t.value("currentCostume", 0);
    out.layer   = t.value("layerOrder", 0);
    out.volume  = t.value("volume", 100.0);

    if (!out.isStage) {
        out.x = t.value("x", 0.0);
        out.y = t.value("y", 0.0);
        out.dir = t.value("direction", 90.0);
        out.size = t.value("size", 100.0);
        out.visible = t.value("visible", true);
        out.draggable = t.value("draggable", false);
        out.rottype = rotTypeFromString(t.value("rotationStyle", "all around"));
    }

    Ctx ctx;
    ctx.targetName = out.name;
    ctx.varNames = globalVars;
    ctx.listNames = globalLists;

    // The stage's names were already assigned in convert(). A sprite names its
    // own locals now, avoiding every global name and each other.
    if (!out.isStage) {
        std::unordered_set<std::string> used = globalUsed;
        assignNames(collectNames(t), used, ctx.varNames, ctx.listNames);
    }
    for (const NameEntry& e : collectNames(t))
        (e.isList ? ctx.listOriginal : ctx.varOriginal)[e.id] = e.original;

    // variables: { id: [name, value] }     lists: { id: [name, [items]] }
    for (auto& [id, v] : t.at("variables").items()) {
        VarDecl d;
        d.name = ctx.varNames.at(id);
        d.original = v.at(0).get<std::string>();
        if (v.size() > 1) d.value = toValue(v.at(1));
        out.variables.push_back(d);
    }
    for (auto& [id, l] : t.at("lists").items()) {
        ListDecl d;
        d.name = ctx.listNames.at(id);
        d.original = l.at(0).get<std::string>();
        if (l.size() > 1 && l.at(1).is_array())
            for (auto& item : l.at(1)) d.items.push_back(toValue(item));
        out.lists.push_back(d);
    }
    // Scratch's IDs are random, so the JSON order means nothing. Sorting by name makes the
    // IR the same every time (and identical after a round trip).
    std::sort(out.variables.begin(), out.variables.end(), [](const VarDecl& a, const VarDecl& b) { return a.name < b.name; });
    std::sort(out.lists.begin(), out.lists.end(), [](const ListDecl& a, const ListDecl& b) { return a.name < b.name; });
    attachMonitors(out, monitors);

    for (auto& c : t.at("costumes")) {
        Costume co;
        co.name = c.value("name", "");
        co.file = c.at("md5ext").get<std::string>();
        co.hasCenter = c.contains("rotationCenterX");
        co.cx = c.value("rotationCenterX", 0.0);
        co.cy = c.value("rotationCenterY", 0.0);
        co.res = c.value("bitmapResolution", 1.0);
        out.costumes.push_back(co);
    }
    for (auto& s : t.at("sounds")) {
        Sound so;
        so.name = s.value("name", "");
        so.file = s.at("md5ext").get<std::string>();
        so.hasMeta = s.contains("rate");
        so.rate = s.value("rate", 22050);
        so.samples = s.value("sampleCount", 0);
        out.sounds.push_back(so);
    }

    const json& blocks = t.at("blocks");
    ctx.blocks = &blocks;
    for (auto& [id, b] : blocks.items()) {
        if (!b.is_object() || b.value("opcode", "") != "procedures_definition") continue;
        if (!b.contains("inputs") || !b["inputs"].contains("custom_block")) continue;
        const json& in = b["inputs"]["custom_block"];
        if (in.size() < 2 || !in.at(1).is_string()) continue;
        const std::string& protoId = in.at(1).get_ref<const std::string&>();
        if (!blocks.contains(protoId)) continue;
        const json& proto = blocks[protoId];
        if (proto.contains("mutation") && proto["mutation"].contains("proccode"))
            ctx.definedProcs.insert(mutationStr(proto, "proccode"));
    }
    const blk::Index& ix = blk::index();

    // Scratch's block IDs are random, so the order they come out of the JSON means nothing.
    // Scripts are listed in editor order instead (top to bottom, then left to right), which
    // is meaningful and stays the same after a round trip.
    struct Placed { double x, y; std::string id; Script script; };
    std::vector<Placed> placed;
    for (auto& [id, b] : blocks.items()) {
        // loose reporters are stored as bare arrays; they never run
        if (!b.is_object() || !b.value("topLevel", false)) continue;
        std::string op = b.at("opcode").get<std::string>();

        Script s;
        if (!convertHat(ctx, b, s)) {
            // A top-level block that isn't a hat is dead code (never runs). Skip it,
            // but warn if it's an opcode we don't know at all.
            if (!ix.stmtByOp.count(op) && !STMTS.count(op) && !ix.exprByOp.count(op) && !EXPRS.count(op))
                std::cerr << "warning: skipping unknown top-level opcode " << op << " in " << out.name << "\n";
            continue;
        }
        s.body = parseChain(ctx, b.at("next"));
        placed.push_back({b.value("x", 0.0), b.value("y", 0.0), id, std::move(s)});
    }
    std::sort(placed.begin(), placed.end(), [](const Placed& a, const Placed& b) {
        return std::tie(a.y, a.x, a.id) < std::tie(b.y, b.x, b.id);
    });
    for (Placed& pl : placed) out.scripts.push_back(std::move(pl.script));
    // IDs referenced by blocks but absent from the variable table (Scratch
    // creates them on demand).  Add them now so codegen has declarations.
    for (const VarDecl& d : ctx.extraVars) out.variables.push_back(d);
    for (const ListDecl& d : ctx.extraLists) out.lists.push_back(d);
    std::sort(out.variables.begin(), out.variables.end(), [](const VarDecl& a, const VarDecl& b) { return a.name < b.name; });
    std::sort(out.lists.begin(), out.lists.end(), [](const ListDecl& a, const ListDecl& b) { return a.name < b.name; });
    return out;
}

inline Project convert(const json& root) {
    Project p;
    const json& targets = root.at("targets");

    // Stage variables/lists are global: sprites refer to them by ID
    std::unordered_map<std::string, std::string> gVars, gLists;
    std::unordered_set<std::string> gUsed;
    for (auto& t : targets) {
        if (t.at("isStage").get<bool>()) assignNames(collectNames(t), gUsed, gVars, gLists);
    }

    const json monitors = root.contains("monitors") ? root.at("monitors") : json::array();
    for (auto& t : targets) p.targets.push_back(convertTarget(t, gVars, gLists, gUsed, monitors));
    return p;
}

}  // namespace sb3toir
