#include <gtest/gtest.h>
#include <src/platform/windows/atomic_file.h>

#include <fstream>
#include <future>
#include <thread>

namespace {
  struct AtomicFile: testing::Test {
    const std::filesystem::path dir = std::filesystem::temp_directory_path() /
      (L"apollo-file-test-" + std::to_wstring(GetCurrentProcessId()));
    const std::filesystem::path target = dir / "state.json";

    void SetUp() override {
      ASSERT_TRUE(std::filesystem::create_directory(dir));
      ASSERT_TRUE(file_handler::replace_contents(target, "old"));
    }

    void TearDown() override {
      std::filesystem::remove_all(dir);
    }
  };
}

TEST_F(AtomicFile, FailedReplacePreservesPreviousDocument) {
  auto reader = CreateFileW(target.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
  ASSERT_NE(reader, INVALID_HANDLE_VALUE);
  EXPECT_FALSE(file_handler::replace_contents(target, "new"));
  CloseHandle(reader);
  std::string value;
  std::ifstream(target) >> value;
  EXPECT_EQ(value, "old");
  EXPECT_EQ(std::distance(std::filesystem::directory_iterator(dir), std::filesystem::directory_iterator()), 1);
}

TEST_F(AtomicFile, DocumentLockSerializesReadModifyReplaceAcrossRenames) {
  const auto append = [this](char suffix) {
    file_handler::document_lock lock(target);
    std::string value;
    std::ifstream(target) >> value;
    std::this_thread::yield();
    return file_handler::replace_contents(target, value + suffix);
  };
  auto a = std::async(std::launch::async, append, 'a');
  auto b = std::async(std::launch::async, append, 'b');
  EXPECT_TRUE(a.get());
  EXPECT_TRUE(b.get());
  std::string value;
  std::ifstream(target) >> value;
  EXPECT_TRUE(value == "oldab" || value == "oldba");
}
