// Loads an XML with BehaviorTree.CPP 4 itself (§4.13 Z2, M8): fw bt export's output must be a tree BT.CPP builds and
// ticks. The leaves are stand-ins, from a spec the test writes (one per line: Action|Condition <ID> [in|out|inout
// <port>]...): they return SUCCESS, with ports that take any type.
//   bt_cpp_load --builtins                  prints the node IDs BT.CPP has built in, one per line
//   bt_cpp_load <xml> <spec> [<main tree>]  builds the main tree (main_tree_to_execute when not given) and ticks it
//                                           to the end (at most 1000 ticks); FW_BT_LOG=1 prints each status change
// Exit 0 and "ok <status> after <n> tick(s)" when it built and ended, or "tick threw: <what>" when it built and a
// node threw; 1 and the reason otherwise.
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>

#include <behaviortree_cpp/bt_factory.h>
#include <behaviortree_cpp/loggers/bt_cout_logger.h>

int main(int argc, char** argv) {
    BT::BehaviorTreeFactory factory;
    if (argc == 2 && std::string(argv[1]) == "--builtins") {
        for (const auto& id : factory.builtinNodes()) std::printf("%s\n", id.c_str());
        return 0;
    }
    if (argc != 3 && argc != 4) {
        std::fprintf(stderr, "usage: bt_cpp_load <xml> <spec> [<main tree>] | --builtins\n");
        return 2;
    }
    std::ifstream xml_in(argv[1]), spec(argv[2]);
    if (!xml_in || !spec) {
        std::fprintf(stderr, "cannot read %s or %s\n", argv[1], argv[2]);
        return 1;
    }
    std::stringstream xml;
    xml << xml_in.rdbuf();
    try {
        for (std::string line; std::getline(spec, line);) {
            std::istringstream words(line);
            std::string kind, id;
            if (!(words >> kind >> id)) continue;
            BT::PortsList ports;
            for (std::string dir, name; words >> dir >> name;) {
                if (dir == "in") ports.insert(BT::InputPort(name));
                else if (dir == "out") ports.insert(BT::OutputPort(name));
                else ports.insert(BT::BidirectionalPort(name));
            }
            auto ok = [](BT::TreeNode&) { return BT::NodeStatus::SUCCESS; };
            if (kind == "Condition") factory.registerSimpleCondition(id, ok, ports);
            else factory.registerSimpleAction(id, ok, ports);
        }
        if (argc == 4) factory.registerBehaviorTreeFromText(xml.str());
        auto tree = argc == 4 ? factory.createTree(argv[3]) : factory.createTreeFromText(xml.str());
        std::unique_ptr<BT::StdCoutLogger> log;
        if (std::getenv("FW_BT_LOG")) log = std::make_unique<BT::StdCoutLogger>(tree);
        BT::NodeStatus status = BT::NodeStatus::IDLE;
        int ticks = 0;
        try {
            for (; ticks < 1000; ++ticks) {
                status = tree.tickOnce();
                if (status != BT::NodeStatus::RUNNING) break;
                tree.sleep(std::chrono::milliseconds(1));
            }
        } catch (const std::exception& e) {  // built, but a node threw: a script that needs what C++ would set
            std::printf("tick threw: %s\n", e.what());
            return 0;
        }
        ++ticks;
        if (status == BT::NodeStatus::RUNNING) {
            std::printf("still RUNNING after 1000 ticks\n");
            return 1;
        }
        std::printf("ok %s after %d tick(s)\n", BT::toStr(status).c_str(), ticks);
        return 0;
    } catch (const std::exception& e) {
        std::printf("BT.CPP refused it: %s\n", e.what());
        return 1;
    }
}
