// ir2s -- IR (a project folder, or a .ir file)  ->  Scratch project (.sb3, or a bare project.json)
//
// Build (from the ir2s folder):
//   g++ -std=c++17 -O2 -Wall -Wextra main.cpp -o ir2s
// (or just run `make` in the folder above)
//
// Usage:
//   ir2s myproject  out.sb3                    myproject/ is a folder made by s2ir:
//                                              reads myproject/project.ir, assets from myproject/assets
//   ir2s project.ir out.sb3                    a plain .ir file: assets come from an "assets" folder
//                                              next to it if there is one, else from its own folder
//   ir2s project.ir out.json                   ... as a bare project.json (no zip)
//
//   --assets PATH   override where the costume/sound files come from. PATH is a folder, or the
//                   original .sb3 (so `ir2s a.ir b.sb3 --assets a.sb3` keeps the real artwork).
//
// Files that can't be found get generated placeholders.
// Shared files live in ../common (ir.h, blocks.h, ir_parse.h, zip_read.h, bundle.h).

#include "../common/bundle.h"
#include "../common/ir.h"
#include "../common/ir_parse.h"
#include "ir_to_sb3.h"

#include <fstream>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

static std::string readText(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) fail("cannot open " + path);
    std::ostringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

static void writeBinary(const std::string& path, const std::string& data) {
    std::ofstream f(path, std::ios::binary);
    if (!f) fail("cannot write " + path);
    f << data;
}

static bool endsWith(const std::string& s, const std::string& suffix) {
    return s.size() >= suffix.size() && s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

int main(int argc, char** argv) {
    std::string assets;
    std::vector<std::string> pos;
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        if (a == "--assets" && i + 1 < argc) assets = argv[++i];
        else pos.push_back(a);
    }
    if (pos.size() != 2) {
        std::cerr << "error: expected 2 arguments (the project folder or .ir file, then the output file) but got "
                  << pos.size() << ".\n"
                  << "usage: " << argv[0] << " <project-folder | project.ir> out.sb3|out.json [--assets DIR|file.sb3]\n";
        return 1;
    }
    const std::string& outPath = pos[1];

    // Guard against swapped arguments clobbering the IR file
    if (!endsWith(outPath, ".sb3") && !endsWith(outPath, ".json")) {
        std::cerr << "error: the output file must end in .sb3 or .json (got '" << outPath << "'),\n"
                  << "so nothing was written.\n";
        return 1;
    }

    try {
        bundle::Input in = bundle::resolve(pos[0]);
        Project p = irparse::parse(readText(in.irPath));

        irtosb3::Registry reg;
        reg.assetsDir = assets.empty() ? in.assetsPath : assets;

        // --assets pointing at a zip (.sb3) means "read the assets from inside it"
        std::unique_ptr<ziprd::Zip> assetsZip;
        std::string assetBytes;
        if (!assets.empty() && irtosb3::readFile(assets, assetBytes) && ziprd::looksLikeZip(assetBytes)) {
            assetsZip.reset(new ziprd::Zip(std::move(assetBytes)));
            reg.assetsZip = assetsZip.get();
        }

        nlohmann::json project = irtosb3::build(p, reg);

        // replace (not throw) on any invalid UTF-8 in text
        std::string text = project.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);

        if (endsWith(outPath, ".json")) {
            writeBinary(outPath, text);
        } else {
            std::vector<irtosb3::ZipEntry> entries;
            entries.push_back({"project.json", text});
            for (auto& [name, bytes] : reg.files) entries.push_back({name, bytes});
            writeBinary(outPath, irtosb3::makeZip(entries));
        }
    } catch (const std::exception& e) {
        std::cerr << "error: " << e.what() << "\n";
        return 1;
    }
    return 0;
}
