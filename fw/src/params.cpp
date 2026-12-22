#include "fw/params.hpp"
#include "fw/units.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <set>
#include <stdexcept>

#include "fw/registry.hpp"
#include "number_text.hpp"
#include "text.hpp"

namespace fw {

void ParamDecoder::error(const ParamNode& at, const std::string& message) { error_at(at.line, at.column, message); }

void ParamDecoder::error_at(int line, int column, const std::string& message) {
    std::string path;
    for (const auto& k : path_) path += "/" + k;
    std::string where = file_;
    if (line >= kParamSecondFileLine) {
        where = second_file_;
        line -= kParamSecondFileLine;
    }
    if (line > 0) where += ":" + std::to_string(line) + ":" + std::to_string(column);
    errors_.push_back(where + ": " + (path.empty() ? "" : path + ": ") + message);
}

namespace detail {

std::string closest_name(const std::string& key, const std::vector<std::string>& candidates) {
    auto distance = [](const std::string& a, const std::string& b) {
        std::vector<std::size_t> row(b.size() + 1);
        for (std::size_t j = 0; j <= b.size(); ++j) row[j] = j;
        for (std::size_t i = 1; i <= a.size(); ++i) {
            std::size_t diag = row[0];
            row[0] = i;
            for (std::size_t j = 1; j <= b.size(); ++j) {
                const std::size_t up = row[j];
                row[j] = std::min({row[j] + 1, row[j - 1] + 1, diag + (a[i - 1] == b[j - 1] ? 0 : 1)});
                diag = up;
            }
        }
        return row[b.size()];
    };
    std::string hint;
    std::size_t best = 3;
    for (const auto& c : candidates)
        if (auto d = distance(key, c); d < best) {
            best = d;
            hint = c;
        }
    return hint;
}

bool parse_param(const std::string& s, bool& v) {
    if (s == "true" || s == "True" || s == "TRUE") v = true;
    else if (s == "false" || s == "False" || s == "FALSE") v = false;
    else return false;
    return true;
}

namespace {
template <class I>
bool parse_int(const std::string& s, I& v) {
    const char* b = s.data();
    const char* e = b + s.size();
    if (b != e && *b == '+') ++b;
    if (b == e) return false;
    const auto r = std::from_chars(b, e, v);
    return r.ec == std::errc() && r.ptr == e;
}
}  // namespace

bool parse_param(const std::string& s, std::int64_t& v) { return parse_int(s, v); }
bool parse_param(const std::string& s, std::uint64_t& v) { return parse_int(s, v); }

bool parse_param(const std::string& s, double& v) {
    // YAML's special values, then a plain number (the whole text)
    static const std::pair<const char*, double> special[] = {
        {".inf", HUGE_VAL},  {".Inf", HUGE_VAL},   {".INF", HUGE_VAL},   {"+.inf", HUGE_VAL}, {"+.Inf", HUGE_VAL},
        {"+.INF", HUGE_VAL}, {"-.inf", -HUGE_VAL}, {"-.Inf", -HUGE_VAL}, {"-.INF", -HUGE_VAL}};
    for (const auto& [t, x] : special)
        if (s == t) {
            v = x;
            return true;
        }
    if (s == ".nan" || s == ".NaN" || s == ".NAN") {
        v = std::nan("");
        return true;
    }
    const auto x = decimal(s);
    if (x) v = *x;
    return x.has_value();
}

namespace {
template <class F>
std::string float_text(F v) {
    if (std::isnan(v)) return ".nan";
    if (std::isinf(v)) return v > 0 ? ".inf" : "-.inf";
    return decimal_text(v);
}
}  // namespace

std::string quoted_text(const std::string& s) { return internal::json_string(s); }  // also a YAML string
std::string param_text(double v) { return float_text(v); }
std::string param_text(float v) { return float_text(v); }

void check_params_def(const ParamsSchema& s) {
    std::set<std::string> keys, groups;
    for (const auto& g : s.groups)
        if (!groups.insert(g.name).second)
            Registry::instance().add_error("FW_PARAMS(" + std::string(s.type) + "): group '" + g.name +
                                           "' appears twice");
    for (const auto& f : s.fields)
        if (!keys.insert(f.key).second)
            Registry::instance().add_error("FW_PARAMS(" + std::string(s.type) + "): key '" + f.key + "' appears twice");
}

void check_hardware_def(const ParamsSchema& s) {
    for (const auto& f : s.fields)
        if (!f.unit.empty() && !find_unit(f.unit))
            Registry::instance().add_error("FW_HARDWARE(" + std::string(s.type) + "): " + f.key + ": unknown UNIT(\"" +
                                           f.unit + "\") (" + unit_names() + ")");
}

}  // namespace detail
}  // namespace fw
