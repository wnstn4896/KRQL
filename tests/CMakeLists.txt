include(FetchContent)

FetchContent_Declare(
  googletest
  URL https://github.com/google/googletest/releases/download/v1.17.0/googletest-1.17.0.tar.gz
  URL_HASH SHA256=65fab701d9829d38cb77c14acdc431d2108bfdbf8979e40eb8ae567edf10b27c
  SYSTEM)
set(INSTALL_GTEST OFF)
find_program(KRQL_SH sh REQUIRED)
FetchContent_MakeAvailable(googletest)
include(GoogleTest)

add_executable(krql_tests
  parser/lexer_test.cpp
  parser/parser_test.cpp)
krql_program(krql_tests)
target_include_directories(krql_tests PRIVATE .)
target_link_libraries(krql_tests PRIVATE krql_parser krql_warnings GTest::gtest_main)
# 예시 문장을 테스트가 직접 읽는다.
target_compile_definitions(krql_tests PRIVATE
  KRQL_PARSER_EXAMPLES="${CMAKE_CURRENT_SOURCE_DIR}/data/parser_examples.txt")
gtest_discover_tests(krql_tests)

add_test(NAME KrqlParse.CommandLine
  COMMAND ${KRQL_SH} ${CMAKE_CURRENT_SOURCE_DIR}/parser/krql_parse_test.sh $<TARGET_FILE:krql-parse>)

add_executable(krql_storage_tests
  storage/btree_test.cpp
  storage/buffer_pool_test.cpp
  storage/file_view_test.cpp
  storage/page_file_test.cpp
  storage/page_test.cpp
  storage/slotted_page_test.cpp
  storage/table_test.cpp)
krql_program(krql_storage_tests)
target_include_directories(krql_storage_tests PRIVATE .)
target_link_libraries(krql_storage_tests PRIVATE krql_storage krql_warnings GTest::gtest_main)
target_compile_definitions(krql_storage_tests PRIVATE
  KRQL_PAGE_EXAMPLES="${CMAKE_CURRENT_SOURCE_DIR}/data/page_examples.txt")
gtest_discover_tests(krql_storage_tests)

add_executable(krql_recovery_tests
  recovery/crash_test.cpp
  recovery/transaction_test.cpp
  recovery/wal_test.cpp)
krql_program(krql_recovery_tests)
target_include_directories(krql_recovery_tests PRIVATE .)
target_link_libraries(krql_recovery_tests PRIVATE krql_admin krql_warnings GTest::gtest_main)
target_compile_definitions(krql_recovery_tests PRIVATE
  KRQL_PAGE_EXAMPLES="${CMAKE_CURRENT_SOURCE_DIR}/data/page_examples.txt"
  KRQL_WAL_EXAMPLES="${CMAKE_CURRENT_SOURCE_DIR}/data/wal_examples.txt")
gtest_discover_tests(krql_recovery_tests)

add_test(NAME Krql.KilledProcess
  COMMAND ${KRQL_SH} ${CMAKE_CURRENT_SOURCE_DIR}/recovery/krql_kill_test.sh
          $<TARGET_FILE:krql> $<TARGET_FILE:krql-wal>)

add_executable(krql_executor_tests
  executor/access_path_test.cpp
  executor/catalog_test.cpp
  executor/executor_random_test.cpp
  executor/executor_test.cpp
  executor/explain_test.cpp)
krql_program(krql_executor_tests)
target_include_directories(krql_executor_tests PRIVATE .)
target_link_libraries(krql_executor_tests PRIVATE krql_executor krql_warnings GTest::gtest_main)
target_compile_definitions(krql_executor_tests PRIVATE
  KRQL_PAGE_EXAMPLES="${CMAKE_CURRENT_SOURCE_DIR}/data/page_examples.txt"
  KRQL_PARSER_EXAMPLES="${CMAKE_CURRENT_SOURCE_DIR}/data/parser_examples.txt"
  KRQL_ROW_EXAMPLES="${CMAKE_CURRENT_SOURCE_DIR}/data/row_examples.txt")
gtest_discover_tests(krql_executor_tests)

add_executable(krql_admin_tests
  admin/backup_test.cpp
  admin/check_test.cpp
  admin/log_test.cpp
  admin/shell_test.cpp
  admin/startup_test.cpp
  admin/status_test.cpp)
krql_program(krql_admin_tests)
target_include_directories(krql_admin_tests PRIVATE .)
target_link_libraries(krql_admin_tests PRIVATE krql_admin krql_warnings GTest::gtest_main)
target_compile_definitions(krql_admin_tests PRIVATE
  KRQL_PAGE_EXAMPLES="${CMAKE_CURRENT_SOURCE_DIR}/data/page_examples.txt")
gtest_discover_tests(krql_admin_tests)

add_test(NAME Krql.CommandLine
  COMMAND ${KRQL_SH} ${CMAKE_CURRENT_SOURCE_DIR}/admin/krql_test.sh
          $<TARGET_FILE:krql> $<TARGET_FILE:krql-wal> $<TARGET_FILE:krql-check>)

# 실제 콘솔에서 입력과 화면을 확인한다. Linux에서는 krql_test.sh가 script로 한다.
if(WIN32)
  add_executable(krql_console_tests windows/console_test.cpp)
  target_include_directories(krql_console_tests PRIVATE .)
  krql_program(krql_console_tests)
  target_link_libraries(krql_console_tests PRIVATE krql_storage krql_warnings GTest::gtest_main)
  target_compile_definitions(krql_console_tests PRIVATE
    KRQL_PROGRAM="$<TARGET_FILE:krql>"
    KRQL_PAGE_EXAMPLES="${CMAKE_CURRENT_SOURCE_DIR}/data/page_examples.txt")
  add_dependencies(krql_console_tests krql)
  gtest_discover_tests(krql_console_tests)
endif()
