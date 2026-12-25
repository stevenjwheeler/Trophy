include_guard(GLOBAL)

# Optional developer tooling. This file is included only when explicitly
# requested, so normal builds neither search for nor depend on these programs.
set(TROPHY_CLANG_FORMAT_VERSION "18.1.3")
find_program(TROPHY_CLANG_FORMAT_EXECUTABLE NAMES clang-format-18 clang-format)
find_program(TROPHY_CLANG_TIDY_EXECUTABLE NAMES clang-tidy)
find_program(TROPHY_CPPCHECK_EXECUTABLE NAMES cppcheck)

if(TROPHY_CLANG_FORMAT_EXECUTABLE)
    execute_process(
        COMMAND "${TROPHY_CLANG_FORMAT_EXECUTABLE}" --version
        OUTPUT_VARIABLE TROPHY_CLANG_FORMAT_VERSION_OUTPUT
        ERROR_VARIABLE TROPHY_CLANG_FORMAT_VERSION_ERROR
        RESULT_VARIABLE TROPHY_CLANG_FORMAT_VERSION_RESULT
        OUTPUT_STRIP_TRAILING_WHITESPACE
    )
    if(NOT TROPHY_CLANG_FORMAT_VERSION_RESULT EQUAL 0)
        message(FATAL_ERROR "Cannot execute clang-format: ${TROPHY_CLANG_FORMAT_VERSION_ERROR}")
    endif()
    string(REGEX MATCH "[0-9]+\\.[0-9]+\\.[0-9]+"
        TROPHY_CLANG_FORMAT_DETECTED_VERSION
        "${TROPHY_CLANG_FORMAT_VERSION_OUTPUT}")
    if(NOT TROPHY_CLANG_FORMAT_DETECTED_VERSION STREQUAL TROPHY_CLANG_FORMAT_VERSION)
        message(FATAL_ERROR
            "Trophy formatting requires clang-format ${TROPHY_CLANG_FORMAT_VERSION}; "
            "found ${TROPHY_CLANG_FORMAT_VERSION_OUTPUT}. Install clang-format-18 "
            "or set TROPHY_CLANG_FORMAT_EXECUTABLE to the pinned binary.")
    endif()
endif()

file(GLOB_RECURSE TROPHY_FORMAT_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/*.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/*.h"
)
list(SORT TROPHY_FORMAT_SOURCES)

set(TROPHY_ANALYSIS_SOURCES ${TROPHY_FORMAT_SOURCES})
list(FILTER TROPHY_ANALYSIS_SOURCES INCLUDE REGEX "/src/.*\\.cpp$")

if(TROPHY_CLANG_FORMAT_EXECUTABLE)
    add_custom_target(format
        COMMAND "${TROPHY_CLANG_FORMAT_EXECUTABLE}" -i ${TROPHY_FORMAT_SOURCES}
        COMMENT "Formatting Trophy C++ sources"
        VERBATIM
        USES_TERMINAL
    )
    add_custom_target(format-check
        COMMAND "${TROPHY_CLANG_FORMAT_EXECUTABLE}" --dry-run --Werror
            ${TROPHY_FORMAT_SOURCES}
        COMMENT "Checking Trophy C++ formatting"
        VERBATIM
        USES_TERMINAL
    )
else()
    message(WARNING "clang-format not found: format targets are unavailable")
endif()

if(TROPHY_CLANG_TIDY_EXECUTABLE)
    set(TROPHY_CLANG_TIDY_DATABASE_DIR "${CMAKE_BINARY_DIR}/clang-tidy")
    add_custom_target(clang-tidy
        COMMAND "${CMAKE_COMMAND}" -E make_directory
            "${TROPHY_CLANG_TIDY_DATABASE_DIR}"
        COMMAND "${CMAKE_COMMAND}"
            "-DINPUT=${CMAKE_BINARY_DIR}/compile_commands.json"
            "-DOUTPUT=${TROPHY_CLANG_TIDY_DATABASE_DIR}/compile_commands.json"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/TrophyClangTidyCompileCommands.cmake"
        COMMAND "${TROPHY_CLANG_TIDY_EXECUTABLE}"
            -p "${TROPHY_CLANG_TIDY_DATABASE_DIR}" ${TROPHY_ANALYSIS_SOURCES}
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        COMMENT "Running focused clang-tidy analysis on production sources"
        VERBATIM
        USES_TERMINAL
    )
else()
    message(WARNING "clang-tidy not found: clang-tidy target is unavailable")
endif()

if(TROPHY_CPPCHECK_EXECUTABLE)
    add_custom_target(static-analysis
        COMMAND "${TROPHY_CPPCHECK_EXECUTABLE}"
            --project=${CMAKE_BINARY_DIR}/compile_commands.json
            --file-filter=*/src/*
            --enable=warning,portability
            --std=c++20
            --library=qt
            # Cppcheck does not discover this function-like FFmpeg version
            # macro from the compile database. Defining it preserves analysis
            # of version-gated code without suppressing syntax diagnostics.
            "-DAV_VERSION_INT(a,b,c)=(((a)<<16)|((b)<<8)|(c))"
            --inline-suppr
            --suppress=missingIncludeSystem
            --error-exitcode=1
            --quiet
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        COMMENT "Running cppcheck on production sources"
        VERBATIM
        USES_TERMINAL
    )
else()
    message(WARNING "cppcheck not found: static-analysis target is unavailable")
endif()
