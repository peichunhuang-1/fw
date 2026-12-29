// How fw reads JSON (src/json.hpp): strict JSON only, the names in the order the text gives them, a member left out
// told from one given as null, and a number read as an integer only when it is a whole one the type holds
#include <cstdint>
#include <stdexcept>
#include <string>
#include <type_traits>

#include "../src/json.hpp"
#include "check.hpp"

using namespace fw::internal;

// No implicit conversions: `std::string s = j` and `if (j)` do not compile (nlohmann's CMake target asks for them)
static_assert(!std::is_convertible_v<Json, std::string>, "a Json is read with get<T>(), not converted");
static_assert(!std::is_convertible_v<Json, bool>, "a Json is read with get<T>(), not converted");

namespace {
bool throws(void (*f)()) {
    try {
        f();
    } catch (const std::runtime_error&) { return true; }
    return false;
}
}  // namespace

TEST_CASE(only_strict_json_is_read) {
    CHECK(parse_json(R"({"a": [1, 2.5, "x", true, null]})"));
    std::string why;
    for (const char* loose : {"{\"a\": 1,}", "[1, 2,]", "{'a': 1}", "{\"a\": 1} // note", "/* c */ {}", "{\"a\": NaN}",
                              "{a: 1}", "", "{\"a\": 1} {\"b\": 2}"}) {
        why.clear();
        CHECK(!parse_json(loose, &why) && !why.empty());
    }
}

TEST_CASE(names_keep_the_order_of_the_text) {
    const auto j = parse_json(R"({"imu": 1, "front": 2, "gps": 3})");
    std::string order;
    for (auto kv = j->begin(); kv != j->end(); ++kv) order += kv.key() + ",";
    CHECK(order == "imu,front,gps,");
}

TEST_CASE(a_member_left_out_is_not_one_given_as_null) {
    const auto j = *parse_json(R"({"n": null, "s": "x", "o": {"k": 1}})");
    CHECK(member(j, "n").is_null() && member(j, "gone").is_null());
    CHECK(has(j, "n") && !has(j, "gone"));
    CHECK(find_member(j, "n") && find_member(j, "n")->is_null() && !find_member(j, "gone"));
    CHECK(member(member(j, "s"), "k").is_null() && !find_member(member(j, "s"), "k"));  // not an object: nothing in it
    CHECK(member(member(j, "o"), "k") == Json(1));
}

TEST_CASE(list_of_gives_an_array_only) {
    const auto j = *parse_json(R"({"a": [1, 2], "o": {"x": 1, "y": 2}, "s": "ab"})");
    CHECK(list_of(j, "a").size() == 2);
    CHECK(list_of(j, "o").empty() && list_of(j, "s").empty() && list_of(j, "gone").empty());  // not its values
    CHECK(strings_of(*parse_json(R"({"a": ["x", 1, "y", null]})"), "a") == (std::vector<std::string>{"x", "y"}));
}

TEST_CASE(a_value_of_another_type_is_the_default) {
    const auto j = *parse_json(R"({"s": "5", "b": true, "n": 5})");
    CHECK(str_or(j, "s") == "5" && str_or(j, "n", "def") == "def");    // a number is not a string
    CHECK(num_or<int>(j, "s", -1) == -1 && num_or<int>(j, "n") == 5);  // nor a string a number
    CHECK(bool_or(j, "b") && !bool_or(j, "n") && bool_or(j, "n", true));
    CHECK(text_of(j, "n") == "5" && text_of(j, "s") == "5" && text_of(j, "b") == "true" && text_of(j, "gone").empty());
}

TEST_CASE(an_integer_is_a_whole_number_its_type_holds) {
    const auto j = *parse_json(
        R"({"half": 1.5, "two": 2.0, "neg": -1, "big": 4294967296, "max": 18446744073709551615})");
    CHECK(!fits<int>(member(j, "half")) && fits<double>(member(j, "half")));
    CHECK(!fits<int>(member(j, "two")));  // 2.0 is written as a fraction
    CHECK(fits<int>(member(j, "neg")) && !fits<unsigned>(member(j, "neg")) && !fits<std::uint64_t>(member(j, "neg")));
    CHECK(!fits<std::int32_t>(member(j, "big")) && fits<std::int64_t>(member(j, "big")));
    CHECK(fits<std::uint64_t>(member(j, "max")) && !fits<std::int64_t>(member(j, "max")));
    CHECK(num_or<int>(j, "half", 7) == 7 && num_or<std::uint32_t>(j, "neg", 7) == 7);
    CHECK(throws([] { need_num<std::int64_t>(*parse_json(R"({"e": 1.5})"), "e"); }));
    CHECK(throws([] { need_num<std::int64_t>(*parse_json("{}"), "e"); }));
    CHECK(need_num<std::int64_t>(*parse_json(R"({"e": -3})"), "e") == -3);
}

TEST_CASE(the_need_reads_name_the_member) {
    try {
        need_str(*parse_json(R"({"id": 3})"), "id");
        CHECK(false);
    } catch (const std::runtime_error& e) { CHECK(std::string(e.what()).find("'id'") != std::string::npos); }
    CHECK(throws([] { need_bool(*parse_json(R"({"ok": "true"})"), "ok"); }));
    CHECK(throws([] { need(*parse_json("[]"), "x"); }));
    CHECK(need(*parse_json(R"({"x": null})"), "x").is_null());
}

int main() { return fwtest::run_all(); }
