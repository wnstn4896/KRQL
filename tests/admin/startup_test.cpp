#include "admin/startup.h"

#include <gtest/gtest.h>

#include <cstdlib>
#include <fstream>
#include <sstream>

#include "storage/platform_test_util.h"
#include "storage/storage_test_util.h"

namespace krql {
namespace {

TEST(Startup, OnlyFolderWithoutBothFilesIsNew) {
    const TempDirectory temp;
    EXPECT_TRUE(has_no_database(temp.path()));
    EXPECT_TRUE(has_no_database(temp.path() / "없음"));
    std::ofstream(temp.path() / "메모") << "x";
    EXPECT_TRUE(has_no_database(temp.path()));
    for (const char* name : {"krql.db", "krql.wal"}) {
        std::ofstream(temp.path() / name) << "x";
        EXPECT_FALSE(has_no_database(temp.path())) << name;
        std::filesystem::remove(temp.path() / name);
    }
}

TEST(Startup, OnlyYesCreates) {
    const auto ask = [](const std::string& answer) {
        std::istringstream in(answer);
        std::ostringstream out;
        const bool result = ask_to_create("자료", in, out);
        EXPECT_EQ(out.str(), "자료에 데이터베이스가 없습니다. 만들까요? (예/아니오) ");
        return result;
    };
    for (const char* yes : {"예\n", "예", "  예 \t\r\n"}) {
        EXPECT_TRUE(ask(yes)) << yes;
    }
    for (const char* no : {"아니오\n", "", "\n", "  \n", "y\n", "예아니오\n", "예 예\n", "\n예\n"}) {
        EXPECT_FALSE(ask(no)) << no;
    }
}

// 답 다음 줄부터는 문장으로 읽을 수 있어야 한다.
TEST(Startup, ReadsOnlyOneLine) {
    std::istringstream in("예\n시작;\n");
    std::ostringstream out;
    EXPECT_TRUE(ask_to_create("자료", in, out));
    std::string next;
    std::getline(in, next);
    EXPECT_EQ(next, "시작;");
}

TEST(Startup, FindsOneDrive) {
    const std::vector<std::string> names = {"OneDrive", "OneDriveConsumer", "OneDriveCommercial"};
    std::vector<std::string> saved;
    for (const auto& name : names) {
        const char* value = std::getenv(name.c_str());
        saved.emplace_back(value != nullptr ? value : "");
        set_environment(name, "");
    }
    const TempDirectory temp;
    const auto root = temp.path() / "원드라이브";
    const auto inside = root / "문서" / "data";
    const auto outside = temp.path() / "원드라이브 아님";
    std::filesystem::create_directories(inside);
    std::filesystem::create_directory(outside);
    EXPECT_FALSE(is_inside_onedrive(inside));
    for (const auto& name : names) {
        set_environment(name, (root / "").string());
        EXPECT_TRUE(is_inside_onedrive(inside)) << name;
        EXPECT_TRUE(is_inside_onedrive(root));
        EXPECT_TRUE(is_inside_onedrive(outside / ".." / "원드라이브"));
        EXPECT_FALSE(is_inside_onedrive(outside));
        EXPECT_FALSE(is_inside_onedrive(temp.path()));
        EXPECT_FALSE(is_inside_onedrive(root / "없음"));
        set_environment(name, (temp.path() / "없음").string());
        EXPECT_FALSE(is_inside_onedrive(inside));
        set_environment(name, "");
    }
    for (std::size_t i = 0; i < names.size(); ++i) {
        set_environment(names[i], saved[i]);
    }
}

}  // namespace
}  // namespace krql
