add_executable(ir2cpp main.cpp ir_to_cpp.h runtime_src.h)
target_compile_options(ir2cpp PRIVATE -Wall -Wextra)
target_link_libraries(ir2cpp PRIVATE ZLIB::ZLIB)
