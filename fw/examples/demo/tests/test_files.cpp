// What reads and writes files: the plugin csv://, the log and the validator
#include "algorithms/CsvLog/CsvLog.cpp"
#include "filesystem/plugins/CsvFile/CsvFile.cpp"
#include "types/csv_validator.cpp"

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <sstream>

#include "fw/testing.hpp"

using std_msgs::msg::Float64;

namespace {
struct Csv : testing::Test {  // a folder of its own for each test
    std::filesystem::path dir = std::filesystem::path(testing::TempDir()) /
                                (std::string("demo_") + testing::UnitTest::GetInstance()->current_test_info()->name());
    void SetUp() override {
        std::filesystem::remove_all(dir);
        std::filesystem::create_directories(dir);
    }
    std::string write(const std::string& text) const {
        std::ofstream(dir / "f.csv") << text;
        return (dir / "f.csv").string();
    }
    static std::string text(const std::filesystem::path& file) {
        std::stringstream all;
        all << std::ifstream(file).rdbuf();
        return all.str();
    }
};
Float64 number(double x) {
    Float64 m;
    m.data = x;
    return m;
}
}  // namespace

TEST_F(Csv, a_file_is_one_series_again_after_it_changed) {
    const auto file = write("1\n2.5\n-3e2\n");
    fw::testing::FakePluginContext ctx("CsvFile", file);
    CsvFile plugin;
    plugin.on_configure(ctx);
    write("4\n");
    plugin.on_file_changed(ctx);
    const auto sent = ctx.sent<demo::Series>("series");
    ASSERT_EQ(sent.size(), 2u);
    EXPECT_EQ(sent[0]->values, (std::vector<double>{1, 2.5, -300}));
    EXPECT_EQ(sent[1]->values, (std::vector<double>{4}));
}

TEST_F(Csv, a_file_that_is_not_there_or_not_numbers_stops_the_start) {
    fw::testing::FakePluginContext missing("CsvFile", (dir / "none.csv").string());
    EXPECT_THROW(CsvFile{}.on_configure(missing), std::runtime_error);
    fw::testing::FakePluginContext words("CsvFile", write("1\ntwo\n"));
    EXPECT_THROW(CsvFile{}.on_configure(words), std::runtime_error);
}

TEST_F(Csv, the_old_file_stays_until_the_new_one_is_complete) {
    const auto file = write("9\n");
    fw::testing::FakePluginContext ctx("CsvFile", file);
    CsvFile plugin;
    for (double x : {0.1, 1.0 / 3}) plugin.on_value(ctx, number(x));
    EXPECT_EQ(text(file), "9\n");
    ctx.end_output();  // as fw does when the data has ended, or the graph is stopped
    EXPECT_EQ(ctx.bytes_written(), text(file).size());
    EXPECT_FALSE(std::filesystem::exists(file + ".partial"));
    const auto rows = demo::read_csv(file);
    ASSERT_EQ(rows.size(), 2u);
    EXPECT_EQ(rows[1][0], 1.0 / 3) << "the same value, to the last bit";
}

TEST_F(Csv, a_run_without_values_leaves_the_file) {
    const auto file = write("9\n");
    fw::testing::FakePluginContext ctx("CsvFile", file);
    ctx.end_output();
    EXPECT_EQ(text(file), "9\n");
}

TEST_F(Csv, the_validator_says_what_is_wrong) {
    EXPECT_EQ(csv_ok(write("")), "");  // an empty log is a good one
    EXPECT_EQ(csv_ok(write("1,2\n3,4\n")), "");
    for (const auto& [bad, why] :
         std::vector<std::pair<std::string, std::string>>{{"1,2\n3\n", "f.csv:2: 1 number(s), the first line has 2"},
                                                          {"1,x\n", "f.csv:1: 'x' is not a number"},
                                                          {"1,2y\n", "f.csv:1: '2y' is not a number"},
                                                          {"1,2\n\n", "f.csv:2: 0 number(s)"},
                                                          {"1,2\n3,4", "its last line is cut off"}})
        EXPECT_NE(csv_ok(write(bad)).find(why), std::string::npos) << bad << ": " << csv_ok(write(bad));
    EXPECT_NE(csv_ok(dir / "none.csv").find("cannot read"), std::string::npos);
}
