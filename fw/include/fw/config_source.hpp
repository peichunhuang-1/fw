#pragma once

// config:// and the pending layer (§4.8), inside a process that runs boxes: fw_container's link to fw_agent uses
// these. The effective value of a config:// instance is its YAML file with this process's pending overlay set on top.

#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "fw/descriptor.hpp"

namespace fw {

// What a config:// instance of this process says to setting `key` (file-level JSON Pointer) of `path` (absolute)
// to `value` (YAML flow text): decoded with the block's own FW_PARAMS structure on the effective value
struct ConfigSetCheck {
    bool held = false;                // some instance here reads that key
    std::vector<std::string> errors;  // empty: every instance reading it accepts
    std::string scope, group;         // the instance's fragment and the key's FW_PARAMS group
    bool persist = true;              // false: PERSIST(never)
    std::string base;                 // the key's value in the YAML file now (flow text); empty: not there
    bool has_base = false;
};
ConfigSetCheck config_check_set(const std::string& path, const std::string& key, const std::string& value);

// Replaces this process's pending overlay of one file (key -> YAML flow text); the containers reading it then
// reload it (Container::reload_file)
void config_set_overlay(const std::string& path, const std::vector<std::pair<std::string, std::string>>& entries);

// This process's pending overlay of one file (key -> YAML flow text): what fw_agent applied here
std::vector<std::pair<std::string, std::string>> config_overlay(const std::string& path);

// The files the config:// instances of this process read (absolute), and their project roots
std::vector<std::pair<std::string, std::string>> config_held_files();

// The config overrides of the sub-graph instances this process reads (plan 2026-12-07 §1.3 B): fw params names a
// parameter by instance and inner URI, and fw_agent finds its key in the overrides file here
std::vector<ConfigOverrides> config_held_overrides();

// An algorithm's proposal (§4.8): the keys whose value differs from the effective one
struct ProposalEntry {
    std::string key;    // file-level JSON Pointer
    std::string value;  // YAML flow text
    std::string base;   // the YAML file's value now; has_base false: the key is not in the file
    bool has_base = false;
    std::string scope, group;
    bool persist = true;  // false: PERSIST(never)
    bool apply = false;   // takes effect now (APPLY(immediate) or PERSIST(never)); otherwise once committed
};
// Hands a proposal of `path` (absolute, in project `root`) to fw_agent and waits until it is in the pending layer;
// returns why it was not, or empty. fw_container's link to fw_agent sets it; unset: there is no fw_agent.
using Proposer = std::function<std::string(const std::string& root, const std::string& path,
                                           const std::vector<ProposalEntry>& entries)>;
void config_set_proposer(Proposer p);

}  // namespace fw
