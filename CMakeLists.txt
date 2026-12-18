cmake_minimum_required(VERSION 3.15)
project(minigo CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(MSVC)
    add_compile_options(/W4)
else()
    add_compile_options(-Wall -Wextra -pedantic -Wno-unused-parameter)
endif()

include_directories(include)

set(MINIGO_FRONT_SOURCES
    src/common.cpp
    src/token.cpp
    src/lexer.cpp
    src/ast.cpp
    src/parser.cpp
    src/typecheck.cpp
    src/interp.cpp
)

set(MINIGO_BACK_SOURCES
    src/tac.cpp
    src/cfg.cpp
    src/ssa.cpp
    src/opt.cpp
    src/codegen_ssa.cpp
)

add_library(minigo_lib STATIC ${MINIGO_FRONT_SOURCES} ${MINIGO_BACK_SOURCES})

add_executable(minigo src/main.cpp)
target_link_libraries(minigo PRIVATE minigo_lib)
if(MINGW)
    target_link_options(minigo PRIVATE -static -Wl,--stack,268435456)
endif()

# Tests
add_executable(test_lexer tests/test_lexer.cpp)
target_link_libraries(test_lexer PRIVATE minigo_lib)
