// CsvFile: csv://<file> is a file of numbers, one a line (chapter 06). Read, it is one series; written, each value is
// a line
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

    // fw gives the file its name once it is complete: until then the last run's is there
    void on_value(fw::PluginContext& ctx, const std_msgs::msg::Float64& value) {
        ctx.output() << std::setprecision(std::numeric_limits<double>::max_digits10)  // read back, it is the same value
                     << value.data << std::endl;  // at once, so that a full disk shows now
    }

private:
    static void read(fw::PluginContext& ctx) {
        demo::Series series;
        if (!ctx.source(0).port)  // nothing is connected to "value": the graph reads this file
            for (const auto& row : demo::read_csv(ctx.path())) series.values.push_back(row.back());
        ctx.emit("series", std::move(series));
    }
};
}  // namespace

FW_REGISTER_FS_PLUGIN(CsvFile, PREFIX("csv"), OUTPUTS(("series", demo::Series, GUARANTEED)),
                      ON(("value", std_msgs::msg::Float64, trigger, QUEUE(1024, drop_newest)), &CsvFile::on_value),
                      ON_CONFIGURE(&CsvFile::on_configure), ON_FILE_CHANGED(&CsvFile::on_file_changed));
