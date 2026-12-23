#include "storage/file_view.h"

#include <gtest/gtest.h>

#include <random>

#include "storage/storage_test_util.h"

namespace krql {
namespace {

std::vector<std::uint8_t> read_all(File& file) {
    std::vector<std::uint8_t> out(static_cast<std::size_t>(file_size(file, "파일")) + 10);
    out.resize(read_up_to(file, out, 0, "파일"));
    return out;
}

TEST(ReadOnlyFile, ReadsButNeverWrites) {
    auto disk = std::make_shared<Disk>();
    disk->content = {1, 2, 3};
    FakeFile base(disk);
    ReadOnlyFile file(base);
    EXPECT_EQ(read_all(file), disk->content);
    expect_storage_error(StorageErrorCode::S006,
                         [&] { write_all(file, std::vector<std::uint8_t>{9}, 0, "파일"); });
    expect_storage_error(StorageErrorCode::S006, [&] { sync_file(file, "파일"); });
    EXPECT_EQ(file.ftruncate(0), -1);
    EXPECT_EQ(disk->content, (std::vector<std::uint8_t>{1, 2, 3}));
}

// 무작위 읽기, 쓰기, 자르기를 단순한 배열과 비교한다. 바탕은 그대로여야 한다.
TEST(OverlayFile, RandomOperationsMatchModelAndKeepBase) {
    for (unsigned seed = 0; seed < 20; ++seed) {
        std::mt19937 random(seed);
        const auto below = [&random](std::size_t n) { return random() % n; };
        auto disk = std::make_shared<Disk>();
        disk->max_transfer = 3000;  // 바탕을 나누어 읽게 한다.
        for (std::size_t i = below(40'000); i > 0; --i) {
            disk->content.push_back(static_cast<std::uint8_t>(random()));
        }
        const auto original = disk->content;
        auto model = original;
        FakeFile base(disk);
        OverlayFile file(base);
        for (int step = 0; step < 60; ++step) {
            if (below(5) == 0) {
                const std::size_t size = below(50'000);
                ASSERT_EQ(file.ftruncate(static_cast<off_t>(size)), 0);
                model.resize(size);
            } else {
                std::vector<std::uint8_t> data(1 + below(20'000),
                                               static_cast<std::uint8_t>(random()));
                const std::size_t at = below(50'000);
                disk->interrupts = static_cast<int>(below(2));
                write_all(file, data, static_cast<off_t>(at), "파일");
                model.resize(std::max(model.size(), at + data.size()));
                std::copy(data.begin(), data.end(),
                          model.begin() + static_cast<std::ptrdiff_t>(at));
            }
            sync_file(file, "파일");
            ASSERT_TRUE(read_all(file) == model) << seed << ", " << step;
        }
        EXPECT_TRUE(disk->content == original);
    }
}

TEST(OverlayFile, StartsEmptyWithoutBase) {
    OverlayFile file;
    EXPECT_EQ(file.size(), 0);
    write_all(file, std::vector<std::uint8_t>{7}, 2, "파일");
    EXPECT_EQ(read_all(file), (std::vector<std::uint8_t>{0, 0, 7}));
}

TEST(ReadOnlyDataFile, CannotBeWritten) {
    TempDirectory directory;
    create_data_file(directory.path()).reset();
    const auto file = open_data_file(directory.path(), true);
    expect_storage_error(StorageErrorCode::S006,
                         [&] { write_all(*file, std::vector<std::uint8_t>{1}, 0, "파일"); });
}

}  // namespace
}  // namespace krql
