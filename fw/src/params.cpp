#include "fw/params.hpp"
#include "fw/units.hpp"

#include <algorithm>
#include <charconv>
#include <cstdio>
#include <cstdlib>
#include <set>
#include <stdexcept>

#include "fw/registry.hpp"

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
    if (s.empty() || s.find_first_not_of("0123456789+-.eE") != std::string::npos)
        return false;  // no hex, inf, nan text
    char* end = nullptr;
    v = std::strtod(s.c_str(), &end);
    return end == s.c_str() + s.size();
}

std::string param_text(double v) {
    if (std::isnan(v)) return ".nan";
    if (std::isinf(v)) return v > 0 ? ".inf" : "-.inf";
    char buf[32];
    if (v == std::trunc(v) && std::fabs(v) < 1e15) {  // whole numbers as written: 5000, not 5e+03
        std::snprintf(buf, sizeof(buf), "%.0f", v);
        return buf;
    }
    for (int p = 1; p <= 17; ++p) {  // the shortest text that reads back as the same value
        std::snprintf(buf, sizeof(buf), "%.*g", p, v);
        if (std::strtod(buf, nullptr) == v) break;
    }
    return buf;
}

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
