// What a command says when its arguments are wrong: the reason, then its own lines of the usage, on stderr.
//
// A usage text has a command's lines: "fw <command> ..." starts one, and an indented line goes on with it.
#pragma once

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <sstream>
#include <string>
#include <vector>

#include "text.hpp"

namespace fw::internal {

// The lines of command ("launch", or with its subcommand, "spec show"), each as it is after "usage: "; all of the
// text when none is the subcommand's
inline std::string usage_lines(const std::string& usage, const std::string& command) {
    const auto words = split(command, ' ');
    // "fw params diff|commit|discard ..." is the line of "params commit"
    const auto of_command = [&](const std::string& line) {
        std::istringstream in(line);
        std::string word;
        in >> word;
        for (const auto& w : words) {
            in >> word;
            const auto either = split(word, '|');
            if (std::find(either.begin(), either.end(), w) == either.end()) return false;
        }
        return true;
    };
    std::string mine, all;
    bool in_mine = false;
    std::istringstream in(usage);
    for (std::string line; std::getline(in, line);) {
        if (starts_with(line, "fw ")) in_mine = of_command(line);
        const std::string text = (all.empty() ? "usage: " : "       ") + line + "\n";
        all += text;
        if (in_mine) mine += (mine.empty() ? "usage: " : "       ") + line + "\n";
    }
    return mine.empty() ? all : mine;
}

// lines (usage_lines) have option as a word of its own: "--stdin" is not in "--stdin-files"
inline bool has_option(const std::string& lines, const std::string& option) {
    for (auto at = lines.find(option); at != std::string::npos; at = lines.find(option, at + 1)) {
        const unsigned char after = at + option.size() < lines.size() ? lines[at + option.size()] : '\n';
        if (lines[at - 1] != '-' && after != '-' && !std::isalnum(after)) return true;
    }
    return false;
}

inline int bad_usage(const std::string& usage, const std::string& command, const std::string& why) {
    std::fprintf(stderr, "fw %s: %s\n%s", command.c_str(), why.c_str(), usage_lines(usage, command).c_str());
    return 2;
}

// An argument nothing reads: an option there is not, one with no value after it, or one argument too many
inline int bad_argument(const std::string& usage, const std::string& command, const std::string& arg) {
    const bool option = arg.size() > 1 && arg[0] == '-';
    return bad_usage(usage, command,
                     !option                                        ? "unexpected argument '" + arg + "'"
                     : has_option(usage_lines(usage, command), arg) ? arg + " needs a value"
                                                                    : "unknown option '" + arg + "'");
}

}  // namespace fw::internal
