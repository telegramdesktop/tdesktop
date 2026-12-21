set(sqlcipher_source ${CMAKE_CURRENT_LIST_DIR}/../ThirdParty/sqlcipher)
set(sqlcipher_generated ${CMAKE_CURRENT_BINARY_DIR}/gen/td_sqlcipher)
find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_custom_command(
    OUTPUT ${sqlcipher_generated}/sqlite3.c ${sqlcipher_generated}/sqlite3.h
    COMMAND Python3::Interpreter ${sqlcipher_source}/namespace.py
        ${sqlcipher_source} ${sqlcipher_generated}
    DEPENDS ${sqlcipher_source}/namespace.py
        ${sqlcipher_source}/sqlite3.c ${sqlcipher_source}/sqlite3.h
    VERBATIM
)
add_library(td_sqlcipher STATIC ${sqlcipher_generated}/sqlite3.c)
set_target_properties(td_sqlcipher PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(td_sqlcipher INTERFACE ${CMAKE_CURRENT_BINARY_DIR}/gen)
target_compile_definitions(td_sqlcipher PRIVATE
    SQLITE_EXTRA_INIT=tdesktop_sqlcipher_extra_init
    SQLITE_EXTRA_INIT_MUTEXED=tdesktop_sqlcipher_extra_init
    SQLITE_EXTRA_SHUTDOWN=tdesktop_sqlcipher_extra_shutdown
    SQLITE_DEFAULT_FILE_PERMISSIONS=0600
    SQLITE_THREADSAFE=1
    SQLITE_TEMP_STORE=2
    SQLITE_OMIT_DECLTYPE
    SQLITE_OMIT_DEPRECATED
    SQLITE_OMIT_DESERIALIZE
    SQLITE_OMIT_JSON
    SQLITE_OMIT_LOAD_EXTENSION
    SQLITE_ENABLE_FTS5
    SQLCIPHER_CRYPTO_OPENSSL
)
target_compile_definitions(td_sqlcipher PRIVATE SQLITE_HAS_CODEC)
set_source_files_properties(
    ${CMAKE_CURRENT_SOURCE_DIR}/SourceFiles/storage/details/storage_secret_chat_database.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/SourceFiles/storage/details/storage_secret_chat_database_deadline.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/SourceFiles/storage/details/storage_secret_chat_database_heads.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/SourceFiles/storage/details/storage_secret_chat_database_inbound.cpp
    PROPERTIES COMPILE_DEFINITIONS SQLITE_HAS_CODEC
)
target_link_libraries(td_sqlcipher PRIVATE desktop-app::external_openssl_crypto)
