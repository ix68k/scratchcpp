add_executable(s2ir main.cpp sb3_to_ir.h)
target_link_libraries(s2ir PRIVATE nlohmann_json::nlohmann_json)
target_compile_options(s2ir PRIVATE -Wall -Wextra)
