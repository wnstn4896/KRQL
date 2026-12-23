cmake_minimum_required(VERSION 3.25)
project(krql LANGUAGES CXX)

option(KRQL_SANITIZE "ASan과 UBSan을 켠다" OFF)
option(KRQL_BUILD_TESTS "테스트를 빌드한다" ON)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# GoogleTest도 같은 옵션으로 빌드되도록 전체에 적용한다.
if(KRQL_SANITIZE)
  add_compile_options(-fsanitize=address,undefined -fno-sanitize-recover=all
                      -fno-omit-frame-pointer)
  add_link_options(-fsanitize=address,undefined)
endif()

# 경고 옵션은 우리 코드에만 적용한다.
add_library(krql_warnings INTERFACE)
target_compile_options(krql_warnings INTERFACE -Wall -Wextra -Wpedantic -Werror)

add_library(krql_parser STATIC
  src/parser/ast_json.cpp
  src/parser/error.cpp
  src/parser/lexer.cpp
  src/parser/parser.cpp)
target_include_directories(krql_parser PUBLIC src)
target_link_libraries(krql_parser PRIVATE krql_warnings)

add_library(krql_storage STATIC
  src/storage/btree.cpp
  src/storage/buffer_pool.cpp
  src/storage/crc32c.cpp
  src/storage/directory_page.cpp
  src/storage/file.cpp
  src/storage/file_view.cpp
  src/storage/node_page.cpp
  src/storage/page.cpp
  src/storage/page_file.cpp
  src/storage/slotted_page.cpp
  src/storage/storage_error.cpp
  src/storage/table.cpp)
target_include_directories(krql_storage PUBLIC src)
target_link_libraries(krql_storage PRIVATE krql_warnings)

add_library(krql_recovery STATIC
  src/recovery/storage_engine.cpp
  src/recovery/wal.cpp
  src/recovery/wal_dump.cpp
  src/recovery/wal_record.cpp)
target_link_libraries(krql_recovery PUBLIC krql_storage PRIVATE krql_warnings)

add_library(krql_executor STATIC
  src/executor/access_path.cpp
  src/executor/catalog.cpp
  src/executor/execute_error.cpp
  src/executor/executor.cpp
  src/executor/row_codec.cpp)
target_link_libraries(krql_executor PUBLIC krql_parser krql_recovery PRIVATE krql_warnings)

add_library(krql_admin STATIC
  src/admin/backup.cpp
  src/admin/check.cpp
  src/admin/format.cpp
  src/admin/log.cpp
  src/admin/offline_check.cpp
  src/admin/session.cpp
  src/admin/shell.cpp
  src/admin/status.cpp)
target_link_libraries(krql_admin PUBLIC krql_executor PRIVATE krql_warnings)

add_executable(krql src/admin/krql.cpp)
target_link_libraries(krql PRIVATE krql_admin krql_warnings)

add_executable(krql-check src/admin/krql_check.cpp)
target_link_libraries(krql-check PRIVATE krql_admin krql_warnings)

add_executable(krql-wal src/recovery/krql_wal.cpp)
target_link_libraries(krql-wal PRIVATE krql_recovery krql_warnings)

add_executable(krql-parse src/parser/krql_parse.cpp)
target_link_libraries(krql-parse PRIVATE krql_parser krql_warnings)

if(KRQL_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()
