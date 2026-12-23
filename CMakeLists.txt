cmake_minimum_required(VERSION 3.25)
project(krql VERSION 1.0.0 LANGUAGES CXX)

option(KRQL_SANITIZE "ASan과 UBSan을 켠다" OFF)
option(KRQL_BUILD_TESTS "테스트를 빌드한다" ON)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# GoogleTest도 같은 옵션으로 빌드되도록 전체에 적용한다.
# Windows의 MinGW에는 ASan이 없고 UBSan은 멈춤 방식만 있다.
if(KRQL_SANITIZE AND WIN32)
  add_compile_options(-fsanitize=undefined -fsanitize-trap=undefined)
elseif(KRQL_SANITIZE)
  add_compile_options(-fsanitize=address,undefined -fno-sanitize-recover=all
                      -fno-omit-frame-pointer)
  add_link_options(-fsanitize=address,undefined)
endif()

if(WIN32)
  enable_language(RC)
  set(platform windows)
  # 2GB를 넘는 파일 위치
  add_compile_definitions(_FILE_OFFSET_BITS=64)
  # 설치할 DLL이 없게 한다.
  add_link_options(-static)
  # MinGW가 넣는 기본 매니페스트는 우리 것과 충돌하므로 빈 파일로 바꾼다.
  file(WRITE ${CMAKE_BINARY_DIR}/manifest/empty.cpp "")
  execute_process(
    COMMAND ${CMAKE_CXX_COMPILER} -c empty.cpp -o default-manifest.o
    WORKING_DIRECTORY ${CMAKE_BINARY_DIR}/manifest
    COMMAND_ERROR_IS_FATAL ANY)
  add_link_options(-B${CMAKE_BINARY_DIR}/manifest)
else()
  set(platform posix)
endif()

# Windows에서 실행 파일에 아이콘, 버전, UTF-8 설정을 넣는다. 다른 곳에서는 아무것도 하지 않는다.
function(krql_program target)
  if(WIN32)
    set(rc ${CMAKE_CURRENT_BINARY_DIR}/${target}.rc)
    configure_file(${PROJECT_SOURCE_DIR}/src/windows/program.rc.in ${rc} @ONLY)
    set_property(SOURCE ${rc} PROPERTY OBJECT_DEPENDS
      "${PROJECT_SOURCE_DIR}/installer/krql.ico;${PROJECT_SOURCE_DIR}/src/windows/krql.manifest")
    target_sources(${target} PRIVATE ${rc} ${PROJECT_SOURCE_DIR}/src/windows/standard_streams.cpp)
  endif()
endfunction()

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
  src/storage/platform_${platform}.cpp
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
  src/admin/startup.cpp
  src/admin/status.cpp
  src/admin/terminal_${platform}.cpp)
target_link_libraries(krql_admin PUBLIC krql_executor PRIVATE krql_warnings)

add_executable(krql src/admin/krql.cpp)
krql_program(krql)
target_link_libraries(krql PRIVATE krql_admin krql_warnings)

add_executable(krql-check src/admin/krql_check.cpp)
krql_program(krql-check)
target_link_libraries(krql-check PRIVATE krql_admin krql_warnings)

add_executable(krql-wal src/recovery/krql_wal.cpp)
krql_program(krql-wal)
target_link_libraries(krql-wal PRIVATE krql_recovery krql_warnings)

add_executable(krql-parse src/parser/krql_parse.cpp)
krql_program(krql-parse)
target_link_libraries(krql-parse PRIVATE krql_parser krql_warnings)

# 설치 프로그램과 해시를 만든다: cmake --build --preset windows-release --target installer
if(WIN32 AND CMAKE_BUILD_TYPE STREQUAL "Release")
  find_program(KRQL_ISCC ISCC
    HINTS "$ENV{LOCALAPPDATA}/Programs/Inno Setup 6" "C:/Program Files (x86)/Inno Setup 6")
  if(KRQL_ISCC)
    add_custom_target(installer
      COMMAND ${KRQL_ISCC} /Qp /DAppVersion=${PROJECT_VERSION} /DBinDir=${CMAKE_BINARY_DIR}
              /O${CMAKE_BINARY_DIR}/installer ${PROJECT_SOURCE_DIR}/installer/krql.iss
      COMMAND ${CMAKE_COMMAND} -E chdir ${CMAKE_BINARY_DIR}/installer
              ${CMAKE_COMMAND} -E sha256sum KRQL-${PROJECT_VERSION}-setup.exe
              > ${CMAKE_BINARY_DIR}/installer/SHA256SUMS.txt
      DEPENDS krql krql-check krql-wal
      VERBATIM)
  endif()
endif()

if(KRQL_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()
