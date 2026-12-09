// ir2cpp -- IR text  ->  C++20 source (headless, optionally SDL2/OpenGL).
//
// Usage:
//   ir2cpp <project-folder | project.ir> [out.cpp]
//
// With no output file the generated source is printed to stdout. Costume pixels
// are embedded (ImageMagick is used at generation time when available).
// Headless build:
//
//   c++ -std=c++20 -O2 out.cpp -o project
//
// A project folder is what s2ir writes: project.ir plus an assets/ folder.

#include "../common/bundle.h"
#include "../common/ir.h"
#include "../common/ir_parse.h"
#include "ir_to_cpp.h"

#include <fstream>
#include <iostream>
#include <sstream>
#include <string>

int main(int argc, char** argv) {
    if (argc < 2 || argc > 3) {
        std::cerr << "usage: " << argv[0] << " <project-folder | project.ir> [out.cpp]\n";
        return 1;
    }
    try {
        bundle::Input src = bundle::resolve(argv[1]);   // folder or .ir file

        std::ifstream in(src.irPath);
        if (!in) fail("cannot open " + src.irPath);
        std::ostringstream ss;
        ss << in.rdbuf();

        Project p = irparse::parse(ss.str());
        std::string code = ir2cpp::generate(p, src.assetsPath);

        if (argc == 3) {
            std::ofstream out(argv[2], std::ios::binary);
            if (!out) fail(std::string("cannot write ") + argv[2]);
            out << code;
            if (!out) fail(std::string("error writing ") + argv[2]);
            std::cerr << "wrote " << argv[2] << " (" << code.size() << " bytes)\n";
            std::cerr << "headless: c++ -std=c++20 -O2 -pthread " << argv[2] << " -o project\n";
            std::cerr << "graphics: c++ -std=c++20 -O2 -pthread -DSCRATCHCPP_GRAPHICS "
                      << "`pkg-config --cflags sdl2 gl` " << argv[2]
                      << " -o project `pkg-config --libs sdl2 gl` -lz\n";
        } else {
            std::cout << code;
        }
    } catch (const std::exception& e) {
        std::cerr << "error: " << e.what() << "\n";
        return 1;
    }
    return 0;
}
