// bundle.h -- the "project folder" format shared by s2ir, ir2s and ir2cpp.
//
//   myproject/
//     project.ir          the IR text (edit this!)
//     assets/             costume and sound files, named as in the IR
//       927d6729....svg
//       ...
//
// s2ir writes one of these; ir2s and ir2cpp read one. Every tool also still accepts a
// plain .ir file, so the folder is a convenience and never a requirement.
//
// Needs <filesystem> (C++17; GCC 9 or newer).
#pragma once

#include "ir.h"

#include <filesystem>
#include <fstream>
#include <map>
#include <string>

namespace bundle {

namespace fs = std::filesystem;

inline const char* IR_FILE = "project.ir";
inline const char* ASSETS_DIR = "assets";

// Where a tool should read from, worked out from the path the user typed
struct Input {
    std::string irPath;      // the .ir file to parse
    std::string assetsPath;  // the folder to look for costume/sound files in
    bool isBundle = false;   // true if the user gave a project folder
};

// `path` may be a project folder or a .ir file.
//   folder:  <folder>/project.ir, assets in <folder>/assets
//   .ir file: that file; assets in an "assets" folder next to it if there is one,
//             otherwise in the same folder as the file
inline Input resolve(const std::string& path) {
    fs::path p(path);
    Input in;
    if (fs::is_directory(p)) {
        fs::path ir = p / IR_FILE;
        if (!fs::exists(ir)) fail("'" + path + "' is a folder but has no " + IR_FILE + " inside");
        in.irPath = ir.string();
        in.assetsPath = (p / ASSETS_DIR).string();
        in.isBundle = true;
    } else {
        in.irPath = path;
        fs::path dir = p.has_parent_path() ? p.parent_path() : fs::path(".");
        fs::path sibling = dir / ASSETS_DIR;
        in.assetsPath = fs::is_directory(sibling) ? sibling.string() : dir.string();
    }
    return in;
}

// Asset names come from inside project files, so treat them as untrusted: a name like
// "../../.bashrc" must never become a path outside the bundle.
inline bool isSafeAssetName(const std::string& name) {
    if (name.empty() || name == "." || name == "..") return false;
    for (char c : name)
        if (c == '/' || c == '\\' || c == '\0') return false;
    return true;
}

inline void writeFile(const fs::path& path, const std::string& data) {
    std::ofstream f(path, std::ios::binary);
    if (!f) fail("cannot write " + path.string());
    f << data;
}

// Create (or update) a project folder. Existing files with the same names are
// overwritten; anything else already in the folder is left alone.
inline void write(const std::string& dir, const std::string& irText,
                  const std::map<std::string, std::string>& assets) {
    fs::path root(dir);
    if (fs::exists(root) && !fs::is_directory(root)) fail("'" + dir + "' already exists and is not a folder");
    fs::create_directories(root / ASSETS_DIR);
    writeFile(root / IR_FILE, irText);
    for (auto& [name, bytes] : assets) {
        if (!isSafeAssetName(name)) fail("refusing to write unsafe asset name '" + name + "'");
        writeFile(root / ASSETS_DIR / name, bytes);
    }
}

}  // namespace bundle
