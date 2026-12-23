include(FetchContent)

FetchContent_Declare(
  googletest
  URL https://github.com/google/googletest/releases/download/v1.17.0/googletest-1.17.0.tar.gz
  URL_HASH SHA256=65fab701d9829d38cb77c14acdc431d2108bfdbf8979e40eb8ae567edf10b27c
  SYSTEM)
set(INSTALL_GTEST OFF)
FetchContent_MakeAvailable(googletest)
include(GoogleTest)

add_executable(krql_tests
  parser/lexer_test.cpp
  parser/parser_test.cpp)
target_include_directories(krql_tests PRIVATE .)
target_link_libraries(krql_tests PRIVATE krql_parser krql_warnings GTest::gtest_main)
# 명세의 예시 문장을 테스트가 직접 읽는다.
target_compile_definitions(krql_tests PRIVATE
  KRQL_PARSER_SPEC="${PROJECT_SOURCE_DIR}/docs/01_parser_spec.md")
gtest_discover_tests(krql_tests)

add_test(NAME KrqlParse.CommandLine
  COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/parser/krql_parse_test.sh $<TARGET_FILE:krql-parse>)
