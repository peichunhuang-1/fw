// Decimal numbers in text. The decimal point is '.' whatever the process's locale is: a library in a block may call
// setlocale (Qt and GTK do), and strtod and printf then use the decimal comma of the user's language
#pragma once

#include <locale.h>
#if defined(__APPLE__)
#include <xlocale.h>
#endif

#include <charconv>
#include <cmath>
#include <cstdlib>
#include <optional>
#include <string>

namespace fw::detail {

// The whole text is one number, like 5, -0.25, 1e-3 (no hex, inf or nan)
inline std::optional<double> decimal(const std::string& s) {
    static const locale_t c = ::newlocale(LC_ALL_MASK, "C", nullptr);
    if (s.empty() || s.find_first_not_of("0123456789+-.eE") != std::string::npos) return std::nullopt;
    char* end = nullptr;
    const double v = ::strtod_l(s.c_str(), &end, c);
    if (end != s.c_str() + s.size()) return std::nullopt;
    return v;
}

// The shortest text of a finite float or double that reads back as the same value, in the form of printf's %g: 0.1,
// 1234.5, 1e-07; a whole number below 1e15 as written: 5000, not 5e+03
template <class F>
std::string decimal_text(F v) {
    char buf[40];
    auto text = [&](std::chars_format format) {
        return std::string(buf, std::to_chars(buf, buf + sizeof buf, v, format).ptr);
    };
    if (v == std::trunc(v) && std::fabs(v) < F(1e15)) return text(std::chars_format::fixed);
    const std::string e = text(std::chars_format::scientific);  // -d.ddde-dd
    const auto at = e.find('e');
    const int exponent = std::atoi(e.c_str() + at + 1);
    const int digits = static_cast<int>(at) - (e[0] == '-') - (e.find('.') != std::string::npos);
    return exponent < -4 || exponent >= digits ? e : text(std::chars_format::fixed);
}

}  // namespace fw::detail
