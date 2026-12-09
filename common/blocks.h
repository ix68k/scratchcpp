// blocks.h -- the ONE table describing every supported Scratch block.
//
// Both directions read it:
//   sb3 -> IR   uses opcode -> IR name, and the slot NAMES (to know what to read)
//   IR -> sb3   uses IR name -> opcode, and the slot TYPES (to know what JSON to write)
//
// To add a block, add one line to all() below. Nothing else needs to change
// (unless the block is weird enough to need a custom handler).
#pragma once

#include <string>
#include <unordered_map>
#include <vector>

namespace blk {

// What kind of socket / dropdown a slot is. This matters when writing JSON:
// a number socket is stored as [4,"10"], a text socket as [10,"hi"], a dropdown
// as a field, and so on.
enum class SlotType {
    Num,             // round number socket                  -> [4, "10"]
    PosNum,          // positive-number socket               -> [5, "1"]
    WholeNum,        // whole-number socket                  -> [6, "10"]
    Int,             // integer socket                       -> [7, "1"]
    Angle,           // angle socket                         -> [8, "90"]
    Color,           // colour picker                        -> [9, "#ff0000"]
    Text,            // text socket                          -> [10, "hello"]
    Bool,            // hexagonal socket (blocks only, no literal)
    Menu,            // socket holding a hidden "menu" shadow block (goto, touching, ...)
    Broadcast,       // broadcast socket                     -> [11, "name", "id"]
    Field,           // dropdown stored directly on the block
    Var,             // variable dropdown  (field = [name, id])
    List,            // list dropdown      (field = [name, id])
    BroadcastField   // broadcast dropdown on a hat (field = [name, id])
};

struct Slot {
    const char* name;           // input or field name in the JSON
    SlotType type;
    const char* menuOp = nullptr;     // Menu only: opcode of the hidden menu block
    const char* menuField = nullptr;  // Menu only: field name inside that block
};

enum class BlockKind { Stmt, Expr, Hat };

struct BlockDef {
    const char* opcode;
    const char* ir;             // name used in the IR
    BlockKind kind;
    std::vector<Slot> slots;    // in IR argument order
    int substacks;              // 0 = normal, 1 = C-block, 2 = if/else
};

// ---- tiny constructors so the table below stays readable ---------------------
inline Slot N(const char* n)    { return {n, SlotType::Num}; }
inline Slot PN(const char* n)   { return {n, SlotType::PosNum}; }
inline Slot WN(const char* n)   { return {n, SlotType::WholeNum}; }
inline Slot I(const char* n)    { return {n, SlotType::Int}; }
inline Slot ANG(const char* n)  { return {n, SlotType::Angle}; }
inline Slot COL(const char* n)  { return {n, SlotType::Color}; }
inline Slot T(const char* n)    { return {n, SlotType::Text}; }
inline Slot B(const char* n)    { return {n, SlotType::Bool}; }
inline Slot BC(const char* n)   { return {n, SlotType::Broadcast}; }
inline Slot F(const char* n)    { return {n, SlotType::Field}; }
inline Slot V(const char* n)    { return {n, SlotType::Var}; }
inline Slot L(const char* n)    { return {n, SlotType::List}; }
inline Slot BF(const char* n)   { return {n, SlotType::BroadcastField}; }
inline Slot M(const char* n, const char* menuOp, const char* menuField) {
    return {n, SlotType::Menu, menuOp, menuField};
}

inline BlockDef S(const char* op, const char* ir, std::vector<Slot> s = {}, int sub = 0) {
    return {op, ir, BlockKind::Stmt, std::move(s), sub};
}
inline BlockDef E(const char* op, const char* ir, std::vector<Slot> s = {}) {
    return {op, ir, BlockKind::Expr, std::move(s), 0};
}
inline BlockDef H(const char* op, const char* ir, std::vector<Slot> s = {}) {
    return {op, ir, BlockKind::Hat, std::move(s), 0};
}

// ============================================================================
// The table
// ============================================================================
//
// NOT in here (they need real logic, so they live in the converters):
//   procedures_definition / procedures_call / argument reporters   (custom blocks)
//   operator_mathop                                                (dropdown -> call name)
//   motion_setrotationstyle is listed (so IR -> sb3 finds it) but sb3 -> IR
//   overrides it to turn the style into a number.

inline const std::vector<BlockDef>& all() {
    static const std::vector<BlockDef> defs = {
        // ---- hats ------------------------------------------------------------
        H("event_whenflagclicked",        "whenFlag"),
        H("event_whenthisspriteclicked",  "whenClicked"),
        H("event_whenstageclicked",       "whenClicked"),
        H("control_start_as_clone",       "whenClone"),
        H("event_whenkeypressed",         "whenKey",       {F("KEY_OPTION")}),
        H("event_whenbackdropswitchesto", "whenBackdrop",  {F("BACKDROP")}),
        H("event_whenbroadcastreceived",  "whenBroadcast", {BF("BROADCAST_OPTION")}),
        H("event_whengreaterthan",        "whenGreater",   {F("WHENGREATERTHANMENU"), N("VALUE")}),
        H("event_whentouchingobject",     "whenTouching",
          {M("TOUCHINGOBJECTMENU", "event_touchingobjectmenu", "TOUCHINGOBJECTMENU")}),

        // ---- motion ----------------------------------------------------------
        S("motion_movesteps",        "move",         {N("STEPS")}),
        S("motion_turnright",        "turnRight",    {N("DEGREES")}),
        S("motion_turnleft",         "turnLeft",     {N("DEGREES")}),
        S("motion_goto",             "goTo",         {M("TO", "motion_goto_menu", "TO")}),
        S("motion_gotoxy",           "goToXY",       {N("X"), N("Y")}),
        S("motion_glideto",          "glideTo",      {N("SECS"), M("TO", "motion_glideto_menu", "TO")}),
        S("motion_glidesecstoxy",    "glideToXY",    {N("SECS"), N("X"), N("Y")}),
        S("motion_pointindirection", "pointDir",     {ANG("DIRECTION")}),
        S("motion_pointtowards",     "pointTowards", {M("TOWARDS", "motion_pointtowards_menu", "TOWARDS")}),
        S("motion_changexby",        "changeX",      {N("DX")}),
        S("motion_setx",             "setX",         {N("X")}),
        S("motion_changeyby",        "changeY",      {N("DY")}),
        S("motion_sety",             "setY",         {N("Y")}),
        S("motion_ifonedgebounce",   "bounce"),
        S("motion_setrotationstyle", "setRotStyle",  {F("STYLE")}),
        E("motion_xposition",        "xPos"),
        E("motion_yposition",        "yPos"),
        E("motion_direction",        "direction"),

        // ---- looks -----------------------------------------------------------
        S("looks_say",                     "say",             {T("MESSAGE")}),
        S("looks_sayforsecs",              "sayFor",          {T("MESSAGE"), N("SECS")}),
        S("looks_think",                   "think",           {T("MESSAGE")}),
        S("looks_thinkforsecs",            "thinkFor",        {T("MESSAGE"), N("SECS")}),
        S("looks_show",                    "show"),
        S("looks_hide",                    "hide"),
        S("looks_switchcostumeto",         "setCostume",      {M("COSTUME", "looks_costume", "COSTUME")}),
        S("looks_switchbackdropto",        "setBackdrop",     {M("BACKDROP", "looks_backdrops", "BACKDROP")}),
        S("looks_switchbackdroptoandwait", "setBackdropWait", {M("BACKDROP", "looks_backdrops", "BACKDROP")}),
        S("looks_nextcostume",             "nextCostume"),
        S("looks_nextbackdrop",            "nextBackdrop"),
        S("looks_changeeffectby",          "changeEffect",    {F("EFFECT"), N("CHANGE")}),
        S("looks_seteffectto",             "setEffect",       {F("EFFECT"), N("VALUE")}),
        S("looks_cleargraphiceffects",     "clearEffects"),
        S("looks_changesizeby",            "changeSize",      {N("CHANGE")}),
        S("looks_setsizeto",               "setSize",         {N("SIZE")}),
        S("looks_gotofrontback",           "goToLayer",       {F("FRONT_BACK")}),
        S("looks_goforwardbackwardlayers", "moveLayers",      {F("FORWARD_BACKWARD"), I("NUM")}),
        E("looks_size",                    "size"),
        E("looks_costumenumbername",       "costume",         {F("NUMBER_NAME")}),
        E("looks_backdropnumbername",      "backdrop",        {F("NUMBER_NAME")}),

        // ---- sound -----------------------------------------------------------
        S("sound_play",           "playSound",         {M("SOUND_MENU", "sound_sounds_menu", "SOUND_MENU")}),
        S("sound_playuntildone",  "playSoundWait",     {M("SOUND_MENU", "sound_sounds_menu", "SOUND_MENU")}),
        S("sound_stopallsounds",  "stopSounds"),
        S("sound_seteffectto",    "setSoundEffect",    {F("EFFECT"), N("VALUE")}),
        S("sound_changeeffectby", "changeSoundEffect", {F("EFFECT"), N("VALUE")}),
        S("sound_cleareffects",   "clearSoundEffects"),
        S("sound_setvolumeto",    "setVolume",         {N("VOLUME")}),
        S("sound_changevolumeby", "changeVolume",      {N("VOLUME")}),
        E("sound_volume",         "volume"),

        // ---- events ----------------------------------------------------------
        S("event_broadcast",        "broadcast",     {BC("BROADCAST_INPUT")}),
        S("event_broadcastandwait", "broadcastWait", {BC("BROADCAST_INPUT")}),

        // ---- control ---------------------------------------------------------
        S("control_wait",              "wait",        {PN("DURATION")}),
        S("control_repeat",            "repeat",      {WN("TIMES")}, 1),
        S("control_forever",           "forever",     {}, 1),
        S("control_if",                "if",          {B("CONDITION")}, 1),
        S("control_if_else",           "ifElse",      {B("CONDITION")}, 2),
        S("control_wait_until",        "waitUntil",   {B("CONDITION")}),
        S("control_repeat_until",      "repeatUntil", {B("CONDITION")}, 1),
        S("control_while",             "while",       {B("CONDITION")}, 1),
        S("control_for_each",          "forEach",     {V("VARIABLE"), WN("VALUE")}, 1),
        S("control_stop",              "stop",        {F("STOP_OPTION")}),
        S("control_create_clone_of",   "createClone", {M("CLONE_OPTION", "control_create_clone_of_menu", "CLONE_OPTION")}),
        S("control_delete_this_clone", "deleteClone"),

        // ---- sensing ---------------------------------------------------------
        S("sensing_askandwait",  "ask",         {T("QUESTION")}),
        S("sensing_resettimer",  "resetTimer"),
        S("sensing_setdragmode", "setDragMode", {F("DRAG_MODE")}),
        E("sensing_touchingobject",       "touching",
          {M("TOUCHINGOBJECTMENU", "sensing_touchingobjectmenu", "TOUCHINGOBJECTMENU")}),
        E("sensing_touchingcolor",        "touchingColor", {COL("COLOR")}),
        E("sensing_coloristouchingcolor", "colorTouching", {COL("COLOR"), COL("COLOR2")}),
        E("sensing_distanceto",           "distanceTo",
          {M("DISTANCETOMENU", "sensing_distancetomenu", "DISTANCETOMENU")}),
        E("sensing_timer",                "timer"),
        E("sensing_of",                   "attrOf",
          {F("PROPERTY"), M("OBJECT", "sensing_of_object_menu", "OBJECT")}),
        E("sensing_mousex",               "mouseX"),
        E("sensing_mousey",               "mouseY"),
        E("sensing_mousedown",            "mouseDown"),
        E("sensing_keypressed",           "keyPressed",
          {M("KEY_OPTION", "sensing_keyoptions", "KEY_OPTION")}),
        E("sensing_current",              "current",       {F("CURRENTMENU")}),
        E("sensing_dayssince2000",        "daysSince2000"),
        E("sensing_loudness",             "loudness"),
        E("sensing_answer",               "answer"),
        E("sensing_username",             "username"),

        // Translate extension. The headless runtime falls back to the source text.
        E("translate_getTranslate",      "translate",
          {T("WORDS"), M("LANGUAGE", "translate_menu_languages", "languages")}),
        E("translate_getViewerLanguage", "viewerLanguage"),

        // ---- operators -------------------------------------------------------
        E("operator_add",       "add",      {N("NUM1"), N("NUM2")}),
        E("operator_subtract",  "sub",      {N("NUM1"), N("NUM2")}),
        E("operator_multiply",  "mul",      {N("NUM1"), N("NUM2")}),
        E("operator_divide",    "div",      {N("NUM1"), N("NUM2")}),
        E("operator_mod",       "mod",      {N("NUM1"), N("NUM2")}),
        E("operator_lt",        "lt",       {T("OPERAND1"), T("OPERAND2")}),
        E("operator_equals",    "eq",       {T("OPERAND1"), T("OPERAND2")}),
        E("operator_gt",        "gt",       {T("OPERAND1"), T("OPERAND2")}),
        E("operator_and",       "and",      {B("OPERAND1"), B("OPERAND2")}),
        E("operator_or",        "or",       {B("OPERAND1"), B("OPERAND2")}),
        E("operator_not",       "not",      {B("OPERAND")}),
        E("operator_random",    "random",   {N("FROM"), N("TO")}),
        E("operator_join",      "join",     {T("STRING1"), T("STRING2")}),
        E("operator_letter_of", "letterOf", {WN("LETTER"), T("STRING")}),
        E("operator_length",    "length",   {T("STRING")}),
        E("operator_contains",  "contains", {T("STRING1"), T("STRING2")}),
        E("operator_round",     "round",    {N("NUM")}),

        // ---- variables & lists (variable/list first, to match `setVar(my_variable, 0)`)
        S("data_setvariableto",     "setVar",      {V("VARIABLE"), T("VALUE")}),
        S("data_changevariableby",  "addVar",      {V("VARIABLE"), N("VALUE")}),
        S("data_showvariable",      "showVar",     {V("VARIABLE")}),
        S("data_hidevariable",      "hideVar",     {V("VARIABLE")}),
        S("data_addtolist",         "listAdd",     {L("LIST"), T("ITEM")}),
        S("data_deleteoflist",      "listDelete",  {L("LIST"), I("INDEX")}),
        S("data_deletealloflist",   "listClear",   {L("LIST")}),
        S("data_insertatlist",      "listInsert",  {L("LIST"), I("INDEX"), T("ITEM")}),
        S("data_replaceitemoflist", "listReplace", {L("LIST"), I("INDEX"), T("ITEM")}),
        S("data_showlist",          "showList",    {L("LIST")}),
        S("data_hidelist",          "hideList",    {L("LIST")}),
        E("data_itemoflist",        "listItem",     {L("LIST"), I("INDEX")}),
        E("data_itemnumoflist",     "listIndexOf",  {L("LIST"), T("ITEM")}),
        E("data_lengthoflist",      "listLength",   {L("LIST")}),
        E("data_listcontainsitem",  "listContains", {L("LIST"), T("ITEM")}),

        // ---- pen (extension) -------------------------------------------------
        S("pen_clear",                 "penClear"),
        S("pen_stamp",                 "penStamp"),
        S("pen_penDown",               "penDown"),
        S("pen_penUp",                 "penUp"),
        S("pen_setPenColorToColor",    "penSetColor",    {COL("COLOR")}),
        S("pen_changePenColorParamBy", "penChangeParam",
          {M("COLOR_PARAM", "pen_menu_colorParam", "colorParam"), N("VALUE")}),
        S("pen_setPenColorParamTo",    "penSetParam",
          {M("COLOR_PARAM", "pen_menu_colorParam", "colorParam"), N("VALUE")}),
        S("pen_changePenSizeBy",       "penChangeSize",  {N("SIZE")}),
        S("pen_setPenSizeTo",          "penSetSize",     {N("SIZE")}),
        S("pen_setPenShadeToNumber",   "penSetShade",    {N("SHADE")}),
        S("pen_changePenShadeBy",      "penChangeShade", {N("SHADE")}),
        S("pen_setPenHueToNumber",     "penSetHue",      {N("HUE")}),
        S("pen_changePenHueBy",        "penChangeHue",   {N("HUE")}),
    };
    return defs;
}

// ---- lookup indexes (built once, on first use) ----------------------------
struct Index {
    std::unordered_map<std::string, const BlockDef*> stmtByOp, stmtByIr;
    std::unordered_map<std::string, const BlockDef*> exprByOp, exprByIr;
    std::unordered_map<std::string, const BlockDef*> hatByOp, hatByIr;
};

inline const Index& index() {
    static const Index idx = [] {
        Index x;
        for (const BlockDef& d : all()) {
            auto& byOp = d.kind == BlockKind::Stmt ? x.stmtByOp : d.kind == BlockKind::Expr ? x.exprByOp : x.hatByOp;
            auto& byIr = d.kind == BlockKind::Stmt ? x.stmtByIr : d.kind == BlockKind::Expr ? x.exprByIr : x.hatByIr;
            byOp.emplace(d.opcode, &d);
            byIr.emplace(d.ir, &d);   // first one wins (matters for whenClicked)
        }
        return x;
    }();
    return idx;
}

// "define"/"defineWarp" are hats too, but handled by the custom-block code
inline bool isHatName(const std::string& ir) {
    return ir == "define" || ir == "defineWarp" || index().hatByIr.count(ir) > 0;
}

}  // namespace blk
