add_executable(ir2s main.cpp ir_to_sb3.h)
target_link_libraries(ir2s PRIVATE nlohmann_json::nlohmann_json)
target_compile_options(ir2s PRIVATE -Wall -Wextra)
