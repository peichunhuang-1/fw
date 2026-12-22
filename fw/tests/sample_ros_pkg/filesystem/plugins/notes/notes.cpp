// A filesystem plugin for the manifest test: COALESCE on a write port, and ON_FILE_CHANGED.
// notes://<file> is a text file; a line written is appended, and count is how many lines it has.
#include <cstdint>
#include <fstream>
#include <string>

#include "fw/fw.hpp"

namespace {
class Notes {
public:
    // The latest line only: one still queued is superseded by a newer one (COALESCE)
    void on_line(fw::PluginContext& ctx, const std::string& line) { append(ctx, line); }
    void on_mark(fw::PluginContext& ctx, const std::int32_t& mark) { append(ctx, "# mark " + std::to_string(mark)); }
    void on_configure(fw::PluginContext& ctx) { ctx.emit("count", lines(ctx)); }
    // Edited outside: count it again
    void on_changed(fw::PluginContext& ctx) { ctx.emit("count", lines(ctx)); }

private:
    static std::int32_t lines(fw::PluginContext& ctx) {
        std::ifstream in(ctx.path());
        std::int32_t n = 0;
        for (std::string s; std::getline(in, s);) ++n;
        return n;
    }
    static void append(fw::PluginContext& ctx, const std::string& text) {
        std::ofstream out(ctx.path(), std::ios::app);
        out << text << '\n';
        if (!out) {
            ctx.report(fw::Health::degraded, "cannot write " + ctx.path());
            return;
        }
        ctx.wrote(text.size() + 1);
        ctx.emit("count", lines(ctx));
    }
};
}  // namespace

FW_REGISTER_FS_PLUGIN(Notes, PREFIX("notes"), OUTPUTS(("count", std::int32_t, GUARANTEED)),
                      ON(("line", std::string, trigger, QUEUE(1, drop_oldest), COALESCE), &Notes::on_line),
                      ON(("mark", std::int32_t, trigger, QUEUE(8, drop_newest)), &Notes::on_mark),
                      ON_CONFIGURE(&Notes::on_configure), ON_FILE_CHANGED(&Notes::on_changed));
