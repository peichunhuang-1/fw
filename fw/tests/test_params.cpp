// FW_PARAMS: decoding YAML into a structure, every error with its position, the schema the manifest shows,
// URI fragments (JSON Pointer) and the canonical text that tells a change
#include <array>
#include <cmath>
#include <stdexcept>
#include <string>
#include <vector>

#include "check.hpp"
#include "fw/param_file.hpp"
#include "fw/params.hpp"

namespace test {
struct Lens {
    double k1 = 0, k2 = 0;
};
struct Camera {
    double fx = 0, fy = 0;
    std::int32_t width = 0;
    std::uint8_t binning = 1;
    float gain = 0;
    std::array<double, 3> t{};
    std::vector<std::string> topics;
    std::string frame;
    bool draw = false;
    Lens lens;
    std::vector<Lens> extra;
};
}  // namespace test

FW_PARAMS(test::Lens, FIELD(k1), FIELD(k2, DEFAULT(0.0)))
FW_PARAMS(test::Camera,
          GROUP("intrinsic", PERSIST(ask), FIELD(fx, RANGE(0, 5000), DESC("focal length x")), FIELD(fy, RANGE(0, 5000)),
                FIELD(lens)),
          GROUP("debug", PERSIST(never), APPLY(immediate), FIELD(draw, DEFAULT(false))),
          FIELD(width, KEY("image_width")), FIELD(binning, DEFAULT(2)), FIELD(gain, DEFAULT(1.5)),
          FIELD(t, DEFAULT({0, 0, 0.25}), RANGE(-10, 10)), FIELD(topics, DEFAULT({"a", "b"})),
          FIELD(frame, DEFAULT("cam")), FIELD(extra, DEFAULT({})))

namespace {

std::shared_ptr<test::Camera> decode(const std::string& yaml, std::vector<std::string>* errors = nullptr) {
    const auto n = fw::parse_param_yaml(yaml, "cam.yaml");
    fw::ParamDecoder dec("cam.yaml");
    auto v = std::static_pointer_cast<test::Camera>(fw::params_schema<test::Camera>().decode(n, dec));
    if (errors) *errors = dec.errors();
    CHECK(!v == !dec.errors().empty());  // a value exactly when there is no error
    return v;
}

bool has(const std::vector<std::string>& v, const std::string& s) {
    for (const auto& x : v)
        if (x == s) return true;
    std::printf("  missing: %s\n", s.c_str());
    for (const auto& x : v) std::printf("    have: %s\n", x.c_str());
    return false;
}

const char* kGood = R"(
fx: 612.5
fy: 610
lens: { k1: -0.1 }
image_width: 1280
t: [0.1, -0.2, 0.3]
topics: [/cam/left]
extra:
  - { k1: 1, k2: 2 }
)";

}  // namespace

TEST_CASE(decodes_with_defaults) {
    const auto v = decode(kGood);
    CHECK(v);
    if (!v) return;
    CHECK(v->fx == 612.5 && v->fy == 610 && v->width == 1280);
    CHECK(v->lens.k1 == -0.1 && v->lens.k2 == 0.0);                              // nested, its DEFAULT
    CHECK(v->binning == 2 && v->gain == 1.5f && !v->draw && v->frame == "cam");  // DEFAULTs
    CHECK((v->t == std::array<double, 3>{0.1, -0.2, 0.3}));
    CHECK((v->topics == std::vector<std::string>{"/cam/left"}));
    CHECK(v->extra.size() == 1 && v->extra[0].k2 == 2);
}

TEST_CASE(every_error_with_its_position) {
    std::vector<std::string> e;
    CHECK(!decode(R"(
fx: 6000
fy: "610"
lens: { k1: x, k3: 1 }
imagewidth: 1280
binning: 300
gain: 1e40
t: [1, 2]
topics: /a
draw: yes
fx: 1
)",
                  &e));
    CHECK(has(e, "cam.yaml:2:5: /fx: 6000 is outside RANGE(0, 5000)"));
    CHECK(has(e, "cam.yaml:3:5: /fy: expected float64, got the string \"610\" (remove the quotes)"));
    CHECK(has(e, "cam.yaml:4:13: /lens/k1: expected float64, got 'x'"));
    CHECK(has(e, "cam.yaml:4:16: /lens: unknown key 'k3' in test::Lens (did you mean 'k1'?)"));
    CHECK(has(e, "cam.yaml:5:1: unknown key 'imagewidth' in test::Camera (did you mean 'image_width'?)"));
    CHECK(has(e, "cam.yaml:6:10: /binning: expected uint8, got '300'"));
    CHECK(has(e, "cam.yaml:7:7: /gain: expected float32, got '1e40'"));
    CHECK(has(e, "cam.yaml:8:4: /t: expected 3 elements (float64[3]), got 2"));
    CHECK(has(e, "cam.yaml:9:9: /topics: expected a list (string[])"));
    CHECK(has(e, "cam.yaml:10:7: /draw: expected bool (true / false), got 'yes'"));
    CHECK(has(e, "cam.yaml:11:1: duplicate key 'fx'"));
    CHECK(has(e, "cam.yaml:2:1: missing 'image_width' (int32, no DEFAULT)"));
    CHECK(e.size() == 12);
}

TEST_CASE(ranges_apply_to_list_elements) {
    std::vector<std::string> e;
    CHECK(!decode("{fx: 1, fy: 1, lens: {k1: 0}, image_width: 1, t: [0, 11, 0]}", &e));
    CHECK(has(e, "cam.yaml:1:54: /t/1: 11 is outside RANGE(-10, 10)"));
}

TEST_CASE(empty_and_wrong_documents) {
    std::vector<std::string> e;
    CHECK(!decode("", &e));  // an empty file: every required field is missing
    CHECK(has(e, "cam.yaml: missing 'fx' (float64, no DEFAULT)") && e.size() == 4);
    CHECK(!decode("[1, 2]", &e));
    CHECK(has(e, "cam.yaml:1:1: expected a map (test::Camera)"));
    bool threw = false;
    try {
        fw::parse_param_yaml("fx: [1, 2", "bad.yaml");
    } catch (const std::runtime_error& x) { threw = std::string(x.what()).rfind("bad.yaml:", 0) == 0; }
    CHECK(threw);
}

TEST_CASE(schema_for_the_manifest) {
    const auto& s = fw::params_schema<test::Camera>();
    CHECK(s.type == "test::Camera");
    // The default group first (fields outside a GROUP), then the GROUPs in order
    CHECK(s.groups.size() == 3 && s.groups[0].name.empty() && s.groups[0].persist == fw::Persist::ask);
    CHECK(s.groups[1].name == "intrinsic" && s.groups[1].persist == fw::Persist::ask && !s.groups[1].apply_immediate);
    CHECK(s.groups[2].name == "debug" && s.groups[2].persist == fw::Persist::never && s.groups[2].apply_immediate);
    auto field = [&](const std::string& key) -> const fw::ParamFieldInfo* {
        for (const auto& f : s.fields)
            if (f.key == key) return &f;
        return nullptr;
    };
    const auto* fx = field("fx");
    CHECK(fx && fx->group == "intrinsic" && fx->type == "float64" && fx->min == 0.0 && fx->max == 5000.0 &&
          fx->desc == "focal length x" && !fx->default_text);
    const auto* w = field("image_width");
    CHECK(w && w->group.empty() && w->type == "int32" && !field("width"));
    CHECK(field("binning") && field("binning")->type == "uint8" && field("binning")->default_text == std::string("2"));
    CHECK(field("t") && field("t")->type == "float64[3]" && field("t")->default_text == std::string("[0, 0, 0.25]"));
    CHECK(field("topics") && field("topics")->default_text == std::string("[\"a\", \"b\"]"));
    CHECK(field("frame") && field("frame")->default_text == std::string("\"cam\""));
    CHECK(field("draw") && field("draw")->group == "debug" && field("draw")->default_text == std::string("false"));
    CHECK(field("lens") && field("lens")->nested == &fw::params_schema<test::Lens>() &&
          field("lens")->type == "test::Lens");
    CHECK(field("extra") && field("extra")->type == "test::Lens[]" &&
          field("extra")->default_text == std::string("[]"));
    CHECK(fw::detail::to_param_text(test::Lens{1.5, -2}) == "{k1: 1.5, k2: -2}");
}

TEST_CASE(json_pointer_fragments) {
    const auto n = fw::parse_param_yaml("a: {b: [10, {c: 1}], \"x/y\": 2, \"t~\": 3}", "f.yaml");
    std::string err;
    const auto* c = fw::param_pointer(n, "/a/b/1/c", err);
    CHECK(c && c->scalar == "1");
    CHECK(fw::param_pointer(n, "", err) == &n);
    CHECK(fw::param_pointer(n, "/a/x~1y", err) && fw::param_pointer(n, "/a/x~1y", err)->scalar == "2");
    CHECK(fw::param_pointer(n, "/a/t~0", err) && fw::param_pointer(n, "/a/t~0", err)->scalar == "3");
    CHECK(!fw::param_pointer(n, "/a/b/5", err) && err == "'5' not found under '/a/b'");
    CHECK(!fw::param_pointer(n, "/z", err) && err == "'z' not found");
    CHECK(!fw::param_pointer(n, "a", err) && err == "'#a' is not a JSON Pointer (it starts with /)");
}

TEST_CASE(canonical_text_ignores_layout) {
    const auto a = fw::parse_param_yaml("# comment\nfx: 1.0\nt: [1, 2]\n", "a.yaml");
    const auto b = fw::parse_param_yaml("{fx: 1.0, t: [1,   2]}", "b.yaml");
    const auto c = fw::parse_param_yaml("{fx: 1.5, t: [1, 2]}", "c.yaml");
    CHECK(fw::param_canonical(a) == fw::param_canonical(b));
    CHECK(fw::param_canonical(a) != fw::param_canonical(c));
}

TEST_CASE(number_text) {
    CHECK(fw::detail::param_text(0.1) == "0.1" && fw::detail::param_text(5) == "5" &&
          fw::detail::param_text(-1.0 / 0.0) == "-.inf" && fw::detail::param_text(std::nan("")) == ".nan");
    double d = 0;
    CHECK(fw::detail::parse_param(".inf", d) && std::isinf(d) && !fw::detail::parse_param("0x10", d) &&
          !fw::detail::parse_param("inf", d) && fw::detail::parse_param("1e-3", d) && d == 1e-3);
    std::int64_t i = 0;
    CHECK(fw::detail::parse_param("+42", i) && i == 42 && !fw::detail::parse_param("4.0", i) &&
          !fw::detail::parse_param("", i) && !fw::detail::parse_param("99999999999999999999", i));
}

int main() { return fwtest::run_all(); }
