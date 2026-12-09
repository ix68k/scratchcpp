// s2ir -- Scratch project  ->  IR (a single .ir file, or a project folder)
//
// Build (from the s2ir folder):
//   g++ -std=c++17 -O2 -Wall -Wextra main.cpp -o s2ir
// (or just run `make` in the folder above)
//
// Usage:
//   s2ir project.sb3                  prints the IR to the screen
//   s2ir project.sb3 out.ir           writes just the IR text
//   s2ir project.sb3 myproject        writes a project FOLDER: myproject/project.ir
//                                     plus myproject/assets/ with the costumes and sounds
//
// The output is a single file if the name ends in .ir, otherwise a folder.
// The input is recognised by its contents, not its name: a zip (an .sb3) works, and so does
// a bare, already-extracted project.json (its assets are looked for next to it).
//
// Shared files live in ../common (ir.h, blocks.h, zip_read.h, bundle.h).

#include "../common/bundle.h"
#include "../common/ir.h"
#include "../common/zip_read.h"
#include "sb3_to_ir.h"

#include <fstream>
#include <iostream>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <string>

static bool endsWith(const std::string& s, const std::string& suffix) {
    return s.size() >= suffix.size() && s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

// Every costume and sound file the project refers to, with its bytes.
// Comes from inside the .sb3 if there is one, otherwise from the folder next to project.json.
static std::map<std::string, std::string> collectAssets(const Project& p, const ziprd::Zip* zip,
                                                        const std::string& jsonDir) {
    std::set<std::string> names;
    for (const Target& t : p.targets) {
        for (const Costume& c : t.costumes) names.insert(c.file);
        for (const Sound& so : t.sounds)    names.insert(so.file);
    }

    std::map<std::string, std::string> out;
    for (const std::string& name : names) {
        if (!bundle::isSafeAssetName(name)) {
            std::cerr << "warning: skipping asset with an unsafe name '" << name << "'\n";
            continue;
        }
        std::string bytes;
        bool ok = false;
        if (zip) {
            if (zip->has(name)) { bytes = zip->read(name); ok = true; }
        } else {
            std::ifstream f(jsonDir + "/" + name, std::ios::binary);
            if (f) {
                std::ostringstream ss;
                ss << f.rdbuf();
                bytes = ss.str();
                ok = true;
            }
        }
        if (!ok || bytes.empty()) {
            std::cerr << "warning: asset '" << name << "' was not found, so it is not in the output\n";
            continue;
        }
        out[name] = std::move(bytes);
    }
    return out;
}

int main(int argc, char** argv) {
    if (argc < 2 || argc > 3) {
        std::cerr << "usage: " << argv[0] << " project.sb3|project.json [out.ir | project-folder]\n";
        return 1;
    }
    try {
        std::ifstream in(argv[1], std::ios::binary);
        if (!in) fail(std::string("cannot open ") + argv[1]);
        std::ostringstream buf;
        buf << in.rdbuf();
        std::string bytes = buf.str();

        nlohmann::json root;
        std::unique_ptr<ziprd::Zip> zip;
        if (ziprd::looksLikeZip(bytes)) {
            zip.reset(new ziprd::Zip(std::move(bytes)));   // an .sb3: project.json is inside
            root = nlohmann::json::parse(zip->read("project.json"));
        } else {
            try {
                root = nlohmann::json::parse(bytes);       // plain project.json
            } catch (const nlohmann::json::parse_error& e) {
                fail(std::string(argv[1]) + " is neither a Scratch .sb3 (zip) nor valid JSON: " + e.what());
            }
        }

        Project p = sb3toir::convert(root);

        if (argc == 2) {
            printProject(std::cout, p);
            return 0;
        }

        const std::string out = argv[2];
        if (endsWith(out, ".ir")) {                        // just the IR text
            std::ofstream f(out);
            if (!f) fail("cannot write " + out);
            printProject(f, p);
            std::cout << "wrote " << std::filesystem::absolute(out).string()
                      << "  (IR text only: no folder, no assets. Leave off the .ir for a project folder)\n";
            return 0;
        }
        if (endsWith(out, ".sb3") || endsWith(out, ".json") || endsWith(out, ".zip"))
            fail("s2ir writes a .ir file or a project folder, not '" + out + "' (use ir2s to make an .sb3)");

        // a project folder: project.ir + assets/
        std::ostringstream irText;
        printProject(irText, p);
        std::string jsonDir = std::filesystem::path(argv[1]).has_parent_path()
                                  ? std::filesystem::path(argv[1]).parent_path().string() : ".";
        auto assets = collectAssets(p, zip.get(), jsonDir);
        bundle::write(out, irText.str(), assets);
        // print the FULL path: a relative name lands in the program's working directory, which
        // in an IDE is usually the build folder, not where you expect
        std::cout << "wrote " << std::filesystem::absolute(out).string() << "/  (project.ir + "
                  << assets.size() << " asset file(s))\n";
    } catch (const std::exception& e) {
        std::cerr << "error: " << e.what() << "\n";
        return 1;
    }
    return 0;
}
