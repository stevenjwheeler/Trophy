cmake_minimum_required(VERSION 3.21)

# The input files use qmlformat's standard upward .qmlformat.ini lookup.
# Compare bytes using a build-tree scratch file. The formatter runs read-only.
if(NOT FORMATTER OR NOT QML_FILES OR NOT REPORT)
    message(FATAL_ERROR "Set FORMATTER, QML_FILES and REPORT")
endif()

file(WRITE "${REPORT}" "")
set(drift_count 0)
set(scratch "${REPORT}.formatted")
foreach(source IN LISTS QML_FILES)
    execute_process(COMMAND "${FORMATTER}" "${source}"
        OUTPUT_FILE "${scratch}"
        RESULT_VARIABLE result)
    if(NOT result STREQUAL "0")
        file(REMOVE "${scratch}")
        message(FATAL_ERROR "qmlformat failed on ${source}: ${result}")
    endif()
    execute_process(COMMAND "${CMAKE_COMMAND}" -E compare_files "${source}" "${scratch}"
        RESULT_VARIABLE different)
    if(NOT different STREQUAL "0")
        file(APPEND "${REPORT}" "${source}\n")
        math(EXPR drift_count "${drift_count} + 1")
    endif()
endforeach()
file(REMOVE "${scratch}")
list(LENGTH QML_FILES checked_count)
if(drift_count)
    message(FATAL_ERROR "${drift_count}/${checked_count} QML files need formatting. See ${REPORT}")
endif()
message(STATUS "Checked ${checked_count} QML files")
