// CsvFile: csv://<file> is a file of numbers, one a line (chapter 06). Read, it is one series; written, each value is
// a line
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <limits>

#include "fw/fw.hpp"
#include <std_msgs/msg/float64.hpp>
#include "types/csv.hpp"
#include "types/series.hpp"

namespace {
class CsvFile {
public:
    void on_configure(fw::PluginContext& ctx) { read(ctx); }
    void on_file_changed(fw::PluginContext& ctx) { read(ctx); }  // saved by someone while the graph runs

    // A file beside the real one, which gets its name once it is complete: until then the last run's is there
    void on_value(fw::PluginContext& ctx, const std_msgs::msg::Float64& value) {
        if (!out_.is_open()) {
            partial_ = ctx.path() + ".partial";
            std::filesystem::create_directories(std::filesystem::path(partial_).parent_path());
            out_.open(partial_);
            out_ << std::setprecision(std::numeric_limits<double>::max_digits10);  // read back, it is the same value
        }
        out_ << value.data << std::endl;  // at once, so that a full disk shows now
        if (!out_) return ctx.report(fw::Health::error, "cannot write " + partial_);
        ctx.wrote(sizeof value.data);
    }
    void on_cleanup(fw::PluginContext& ctx) {
        if (!out_.is_open()) return;  // nothing was written
        out_.close();
        if (!out_) return ctx.report(fw::Health::error, partial_ + " is incomplete");
        std::filesystem::rename(partial_, ctx.path());
    }

private:
    static void read(fw::PluginContext& ctx) {
        demo::Series series;
        if (!ctx.source(0).port)  // nothing is connected to "value": the graph reads this file
            for (const auto& row : demo::read_csv(ctx.path())) series.values.push_back(row.back());
        ctx.emit("series", std::move(series));
    }
    std::ofstream out_;
    std::string partial_;
};
}  // namespace

FW_REGISTER_FS_PLUGIN(CsvFile, PREFIX("csv"), OUTPUTS(("series", demo::Series, GUARANTEED)),
                      ON(("value", std_msgs::msg::Float64, trigger, QUEUE(1024, drop_newest)), &CsvFile::on_value),
                      ON_CONFIGURE(&CsvFile::on_configure), ON_FILE_CHANGED(&CsvFile::on_file_changed),
                      ON_CLEANUP(&CsvFile::on_cleanup));
