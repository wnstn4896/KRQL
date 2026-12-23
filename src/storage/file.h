#pragma once

#include <sys/types.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string>

namespace krql {

// 데이터 파일과 WAL에 필요한 호출만 모은 인터페이스.
// 반환값의 의미는 같은 이름의 POSIX 함수와 같다. errno는 platform.h의 error_message로 읽는다. 테스트에서는 실패를 흉내 내는 데 쓴다.
class File {
public:
    File() = default;
    File(const File&) = delete;
    File& operator=(const File&) = delete;
    virtual ~File() = default;

    virtual ssize_t pread(void* buffer, std::size_t size, off_t offset) = 0;
    virtual ssize_t pwrite(const void* buffer, std::size_t size, off_t offset) = 0;
    virtual int fsync() = 0;
    virtual int ftruncate(off_t size) = 0;
    virtual off_t size() = 0;
};

// 데이터 폴더의 krql.db를 열고 다른 프로세스가 쓰지 못하게 잠근다.
// 다른 프로세스가 쓰고 있으면 S009, 그 밖의 실패는 S006을 던진다.
//
// 주의: Linux의 fcntl 잠금은 프로세스 단위다. 같은 프로세스가 이 파일을 따로 열었다가 닫으면
// 잠금이 풀리므로, 데이터 파일은 반드시 이 객체로만 다룬다.
//
// read_only면 읽기 잠금을 건다. 여러 프로세스가 함께 읽을 수 있지만 쓰는 프로세스와는 함께
// 열 수 없다.
std::unique_ptr<File> open_data_file(const std::filesystem::path& directory,
                                     bool read_only = false);

// 데이터 폴더가 없으면 만들고, 빈 krql.db를 새로 만든다. 이미 있으면 S006을 던진다.
std::unique_ptr<File> create_data_file(const std::filesystem::path& directory);

// 폴더에 새로 만든 파일 이름이 디스크에 남도록 한다.
void sync_directory(const std::filesystem::path& directory);

// 데이터 폴더의 krql.wal을 연다. 없으면 nullptr를 돌려준다.
std::unique_ptr<File> open_wal_file(const std::filesystem::path& directory, bool read_only);

// 빈 krql.wal.new를 만든다. 이미 있으면 비운다.
std::unique_ptr<File> create_new_wal_file(const std::filesystem::path& directory);

// krql.wal.new의 이름을 krql.wal로 바꾸고, 바뀐 이름이 디스크에 남도록 한다.
void publish_new_wal_file(const std::filesystem::path& directory);

// 남아 있는 krql.wal.new를 지운다. 없으면 아무것도 하지 않는다.
void remove_new_wal_file(const std::filesystem::path& directory);

// 신호로 중단되거나 일부만 처리되면 이어서 한다. 실패하면 target을 적은 S006을 던진다.
// read_up_to는 파일 끝을 만나면 그때까지 읽은 바이트 수를 돌려준다.
std::size_t read_up_to(File& file, std::span<std::uint8_t> out, off_t offset,
                       const std::string& target);
void write_all(File& file, std::span<const std::uint8_t> data, off_t offset,
               const std::string& target);
void sync_file(File& file, const std::string& target);
off_t file_size(File& file, const std::string& target);

}  // namespace krql
