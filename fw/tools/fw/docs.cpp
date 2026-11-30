// fw docs.
//
//   fw docs [--path]
//       The folder of the user documentation of this fw version (en/ in English, the rest in Chinese): $FW_DOCS_DIR,
//       else share/fw/docs next to this executable's bin/, else the source tree's docs/ (a build tree's fw).
#include "cli.hpp"

namespace fw_cli {
namespace {
// The user documentation of this fw version (fw docs): the first folder with a README.md of FW_DOCS_DIR, the
// installed share/fw/docs beside this executable's bin/, and the source tree's docs/ for a build tree's fw.
std::optional<std::filesystem::path> docs_dir() {
    namespace fs = std::filesystem;
    std::vector<fs::path> candidates;
    if (const char* env = std::getenv("FW_DOCS_DIR"); env && *env) candidates.emplace_back(env);
    std::error_code ec;
    if (const fs::path exe = fs::read_symlink("/proc/self/exe", ec); !ec)
        candidates.push_back(exe.parent_path().parent_path() / "share" / "fw" / "docs");
#ifdef FW_DOCS_SOURCE_DIR
    candidates.emplace_back(FW_DOCS_SOURCE_DIR);
#endif
    for (const auto& c : candidates)
        if (fs::is_regular_file(c / "README.md", ec)) return fs::weakly_canonical(c, ec);
    return std::nullopt;
}
}  // namespace

int docs(int argc, char** argv) {
    if (argc > 1 || (argc == 1 && std::strcmp(argv[0], "--path") != 0)) return usage();
    const auto dir = docs_dir();
    if (!dir) {
        std::fprintf(stderr, "fw docs: the documentation is not installed with this fw (looked for share/fw/docs beside "
                             "the fw executable; FW_DOCS_DIR sets the folder)\n");
        return 1;
    }
    std::printf("%s\n", dir->string().c_str());
    return 0;
}

// fw skill: the Claude Code skill of this fw version; --update writes it to the project's .claude/skills/fw/SKILL.md,
// as fw new did, so a project made with an older fw gets this version's. The file belongs to fw: what a project adds
// for Claude goes in its CLAUDE.md.
}  // namespace fw_cli
