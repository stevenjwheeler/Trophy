# Create clang-tidy's private compile database without altering the real build.
# Some GCC toolchains inject this hardening flag through CXXFLAGS; Clang does
# not recognize it. The repository's .clangd configuration removes it too.
if(NOT DEFINED INPUT OR NOT EXISTS "${INPUT}")
    message(FATAL_ERROR "compile_commands.json is required for clang-tidy")
endif()
if(NOT DEFINED OUTPUT)
    message(FATAL_ERROR "OUTPUT is required for clang-tidy")
endif()
file(READ "${INPUT}" TROPHY_COMPILE_COMMANDS)
string(REPLACE "-mno-direct-extern-access" "" TROPHY_COMPILE_COMMANDS
    "${TROPHY_COMPILE_COMMANDS}")
file(WRITE "${OUTPUT}" "${TROPHY_COMPILE_COMMANDS}")
