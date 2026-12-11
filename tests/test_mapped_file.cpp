#include "itch/mapped_file.h"

#include <gtest/gtest.h>

#include <cstdio>
#include <fstream>
#include <string>

namespace {

// Writes `bytes` to a fresh file in GoogleTest's temp directory, returns its path.
std::string write_temp_file(const std::string& name, const std::string& bytes) {
    const std::string path = testing::TempDir() + name;
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    return path;
}

}  // namespace

TEST(MappedFile, MapsFileContents) {
    const std::string bytes("\x00\x03" "abc", 5);  // a tiny length-prefixed "message"
    const std::string path = write_temp_file("itch_mapped_file_test.bin", bytes);

    itch::MappedFile file;
    std::string error;
    ASSERT_TRUE(file.open(path.c_str(), error)) << error;
    ASSERT_EQ(file.size(), bytes.size());
    EXPECT_EQ(std::string(reinterpret_cast<const char*>(file.data()), file.size()), bytes);

    std::remove(path.c_str());
}

TEST(MappedFile, EmptyFileIsValidAndEmpty) {
    const std::string path = write_temp_file("itch_mapped_file_empty.bin", "");

    itch::MappedFile file;
    std::string error;
    ASSERT_TRUE(file.open(path.c_str(), error)) << error;
    EXPECT_EQ(file.size(), 0u);
    EXPECT_EQ(file.data(), nullptr);

    std::remove(path.c_str());
}

TEST(MappedFile, MissingFileReportsError) {
    itch::MappedFile file;
    std::string error;
    EXPECT_FALSE(file.open("/nonexistent/definitely_not_here.itch", error));
    EXPECT_NE(error.find("No such file"), std::string::npos) << error;
    EXPECT_EQ(file.size(), 0u);
}

TEST(MappedFile, ReopenReplacesPreviousMapping) {
    const std::string a = write_temp_file("itch_mapped_a.bin", "first");
    const std::string b = write_temp_file("itch_mapped_b.bin", "second!");

    itch::MappedFile file;
    std::string error;
    ASSERT_TRUE(file.open(a.c_str(), error)) << error;
    ASSERT_TRUE(file.open(b.c_str(), error)) << error;  // open() unmaps the old file first
    EXPECT_EQ(std::string(reinterpret_cast<const char*>(file.data()), file.size()), "second!");

    std::remove(a.c_str());
    std::remove(b.c_str());
}
