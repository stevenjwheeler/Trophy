# Delegate source selection, import paths, resources and type registration
# dependencies to the Qt-generated module lint target.
if(TARGET ${PROJECT_NAME}_qmllint_json)
    add_custom_target(qml-lint
        COMMAND Qt6::qmllint --version
        COMMAND "${CMAKE_COMMAND}" -E echo
            "QML lint report: ${CMAKE_BINARY_DIR}/${PROJECT_NAME}_qmllint.json"
        DEPENDS ${PROJECT_NAME}_qmllint_json
        VERBATIM)
else()
    message(WARNING "Qt's QML module lint target is unavailable: qml-lint is disabled")
endif()

if(NOT TARGET Qt6::qmlformat)
    message(WARNING "Qt's qmlformat is unavailable: QML format targets are disabled")
    return()
endif()

qt6_query_qml_module(${PROJECT_NAME} QML_FILES qml_sources)
set(TROPHY_QML_FORMAT_FILES "" CACHE STRING
    "Semicolon-separated production QML source paths for the QML format targets")
set(qml_check_files "${qml_sources}")
if(TROPHY_QML_FORMAT_FILES)
    set(qml_check_files "")
    foreach(path IN LISTS TROPHY_QML_FORMAT_FILES)
        cmake_path(ABSOLUTE_PATH path BASE_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
            NORMALIZE OUTPUT_VARIABLE source)
        if(NOT source IN_LIST qml_sources)
            message(FATAL_ERROR "Not a production QML source: ${path}")
        endif()
        list(APPEND qml_check_files "${source}")
    endforeach()
    list(REMOVE_DUPLICATES qml_check_files)
endif()

add_custom_target(qml-format-check
    COMMAND Qt6::qmlformat --version
    COMMAND "${CMAKE_COMMAND}"
        "-DFORMATTER=$<TARGET_FILE:Qt6::qmlformat>"
        "-DQML_FILES=${qml_check_files}"
        "-DREPORT=${CMAKE_BINARY_DIR}/qml-format-drift.txt"
        -P "${CMAKE_CURRENT_LIST_DIR}/TrophyQmlFormatCheck.cmake"
    COMMENT "Checking Trophy QML formatting"
    VERBATIM)

# Formatting is opt-in for explicitly selected source files during adoption.
if(TROPHY_QML_FORMAT_FILES)
    add_custom_target(qml-format
        COMMAND Qt6::qmlformat -i ${qml_check_files}
        COMMENT "Formatting the selected Trophy QML files"
        VERBATIM)
endif()
