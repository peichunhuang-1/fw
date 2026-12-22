// The fw command line tool: one executable; commands.cpp has the table of its commands, tools/fw/<command>.cpp each of
// them, cli.hpp what they share.
#ifdef FW_WITH_ROS_WRITERS
#include "fw/ros/fs_writers.hpp"
#endif

#include "cli.hpp"

using namespace fw_cli;

int main(int argc, char** argv) {
#ifdef FW_WITH_ROS_WRITERS
    fw::ros::register_fs_writers();  // out://, state://
#endif
    const auto asks_help = [](const char* a) { return std::strcmp(a, "--help") == 0 || std::strcmp(a, "-h") == 0; };
    if (argc < 2) {
        std::fprintf(stderr, "Usage: fw <command> [options]\n\n%s", command_list().c_str());
        return 2;
    }
    if (asks_help(argv[1])) return print_command_help("");
    if (std::strcmp(argv[1], "--version") == 0) {
        std::printf("fw %s\n", FW_VERSION);
        return 0;
    }
    const Command* command = find_command(argv[1]);
    if (!command) {
        std::fprintf(stderr, "fw: unknown command '%s'; these are the commands:\n\n%s", argv[1],
                     command_list().c_str());
        return 2;
    }
    if (std::any_of(argv + 2, argv + argc, asks_help)) return print_command_help(argv[1]);
    return command->run(argc - 2, argv + 2);
}
