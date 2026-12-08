if (TARGET external_hunspell_bundled)
    find_package(Git REQUIRED)
    set(hunspell_source "${third_party_loc}/hunspell/src/hunspell/affixmgr.cxx")
    set(hunspell_patch "${third_party_loc}/patches/hunspell.patch")
    set(hunspell_gen "${CMAKE_CURRENT_BINARY_DIR}/hunspell")
    configure_file("${hunspell_source}" "${hunspell_gen}/work/affixmgr.cxx" COPYONLY)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${hunspell_patch}")
    execute_process(
        COMMAND "${CMAKE_COMMAND}" -E env --unset=GIT_DIR --unset=GIT_WORK_TREE
            "GIT_CEILING_DIRECTORIES=${hunspell_gen}"
            "${GIT_EXECUTABLE}" apply --no-index --ignore-space-change -p3 "${hunspell_patch}"
        WORKING_DIRECTORY "${hunspell_gen}/work"
        COMMAND_ERROR_IS_FATAL ANY)
    configure_file("${hunspell_gen}/work/affixmgr.cxx" "${hunspell_gen}/affixmgr.cxx" COPYONLY)
    set_source_files_properties("${hunspell_source}"
        TARGET_DIRECTORY external_hunspell_bundled
        PROPERTIES HEADER_FILE_ONLY ON)
    target_sources(external_hunspell_bundled PRIVATE "${hunspell_gen}/affixmgr.cxx")
endif()
