// CsvLog: adds each sample to a file that stays from run to run (chapter 09). fw gives the file, keeps backups of it,
// and after a crash goes on with the last good one
#include <fstream>
#include <iomanip>
#include <limits>
#include <stdexcept>

#include "fw/fw.hpp"
#include <demo/msg/sample.hpp>

namespace {
class CsvLog {
public:
    void on_configure(fw::File& file) {
        out_.open(file.path(), std::ios::app);
        if (!out_) throw std::runtime_error("cannot open " + file.path());
        out_ << std::setprecision(std::numeric_limits<double>::max_digits10) << std::setfill('0');
    }
    void on_sample(const demo::msg::Sample& sample) {
        out_ << sample.header.stamp.sec << "." << std::setw(9) << sample.header.stamp.nanosec << "," << sample.value
             << std::endl;  // at once: a crash then loses no more than this line
    }
    void on_cleanup() { out_.close(); }

private:
    std::ofstream out_;
};
}  // namespace

FW_REGISTER_ALGORITHM_CLASS(CsvLog, RESOURCES(("file", fw::File, read_write)),
                            ON(("sample", demo::msg::Sample, trigger), &CsvLog::on_sample),
                            ON_CONFIGURE(&CsvLog::on_configure, USES("file")), ON_CLEANUP(&CsvLog::on_cleanup));
