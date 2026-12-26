/*
  variable_manager.cpp

  This file is part of cjsh, CJ's Shell

  MIT License

  Copyright (c) 2026 Caden Finley

  Permission is hereby granted, free of charge, to any person obtaining a copy
  of this software and associated documentation files (the "Software"), to deal
  in the Software without restriction, including without limitation the rights
  to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
  copies of the Software, and to permit persons to whom the Software is
  furnished to do so, subject to the following conditions:

  The above copyright notice and this permission notice shall be included in all
  copies or substantial portions of the Software.

  THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
  IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
  FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
  AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
  LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
  OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
  SOFTWARE.
*/

#include "variable_manager.h"

#include <unistd.h>
#include <algorithm>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <optional>
#include <random>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_set>
#include <utility>
#include <vector>

#include "arithmetic_evaluator.h"
#include "builtin.h"
#include "cjsh_filesystem.h"
#include "error_out.h"
#include "flags.h"
#include "interpreter.h"
#include "numeric_utils.h"
#include "parameter_utils.h"
#include "parser_utils.h"
#include "readonly_command.h"
#include "shell.h"
#include "shell_dialect.h"
#include "shell_env.h"
#include "string_utils.h"

namespace {

bool is_array_join_index(std::string_view index) {
    return index == "@" || index == "*";
}

bool is_ascii_space_char(char ch) {
    return ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r' || ch == '\f' || ch == '\v';
}

std::string_view trim_ascii_view(std::string_view text) {
    size_t begin = 0;
    size_t end = text.size();
    while (begin < end && is_ascii_space_char(text[begin])) {
        ++begin;
    }
    while (end > begin && is_ascii_space_char(text[end - 1])) {
        --end;
    }
    return text.substr(begin, end - begin);
}

}  // namespace

void VariableManager::push_scope() {
    local_variable_stack.push_back(std::move(recycled_local_scalars_));
    recycled_local_scalars_.clear();
    (void)local_array_stack.emplace_back();
    (void)local_associative_array_stack.emplace_back();
    (void)local_nameref_stack.emplace_back();
    (void)local_attribute_stack.emplace_back();
    (void)local_readonly_stack.emplace_back();
    (void)exported_locals_stack.emplace_back();
    (void)saved_env_stack.emplace_back();
}

void VariableManager::pop_scope() {
    if (!saved_env_stack.empty()) {
        for (const auto& [var_name, old_value] : saved_env_stack.back()) {
            if (old_value) {
                (void)cjsh_env::set_process_env(var_name.c_str(), old_value->c_str(), 1);
            } else {
                (void)unsetenv(var_name.c_str());
            }
        }
        saved_env_stack.pop_back();
    }

    if (!exported_locals_stack.empty()) {
        exported_locals_stack.pop_back();
    }

    if (!local_variable_stack.empty()) {
        local_variable_stack.back().clear();
        if (local_variable_stack.back().bucket_count() > recycled_local_scalars_.bucket_count()) {
            recycled_local_scalars_ = std::move(local_variable_stack.back());
        }
        local_variable_stack.pop_back();
    }
    if (!local_array_stack.empty()) {
        local_array_stack.pop_back();
    }
    if (!local_associative_array_stack.empty()) {
        local_associative_array_stack.pop_back();
    }
    if (!local_nameref_stack.empty()) {
        local_nameref_stack.pop_back();
    }
    if (!local_attribute_stack.empty()) {
        local_attribute_stack.pop_back();
    }
    if (!local_readonly_stack.empty()) {
        for (const auto& name : local_readonly_stack.back()) {
            readonly_manager_clear(name);
        }
        local_readonly_stack.pop_back();
    }
    while (!saved_getopts_pos_stack_.empty() &&
           saved_getopts_pos_stack_.back().first > local_variable_stack.size()) {
        const std::string pos = std::move(saved_getopts_pos_stack_.back().second);
        saved_getopts_pos_stack_.pop_back();
        (void)cjsh_env::set_shell_variable_value("GETOPTS_POS", pos);
    }
    while (!effective_locals_.empty() &&
           effective_locals_.back().first > local_variable_stack.size()) {
        const std::string name = std::move(effective_locals_.back().second);
        effective_locals_.pop_back();
        cjsh_env::variable_changed(name);
    }
}

void VariableManager::apply_local_effect(const std::string& name) {
    if (cjsh_env::variable_has_effect(name)) {
        effective_locals_.emplace_back(local_variable_stack.size(), name);
        cjsh_env::variable_changed(name);
    }
}

void VariableManager::mark_local_readonly(const std::string& name) {
    readonly_manager_set(name);
    if (!local_readonly_stack.empty()) {
        local_readonly_stack.back().push_back(name);
    }
}

std::string VariableManager::write_target_name(const std::string& target) const {
    ParsedArrayReference parsed;
    const std::string resolved = resolve_nameref_reference(target);
    return parse_array_reference(resolved, parsed) ? parsed.name : resolved;
}

// readonly covers every write path (namerefs, declare, loops, arithmetic, builtins),
// so check it where values are stored.
bool VariableManager::writable(const std::string& name, const char* command_name) const {
    const bool builtin_ro =
        !config::is_posix_mode() &&
        (name == "UID" || name == "EUID" || name == "SHELLOPTS" || name == "BASHOPTS" ||
         name == "BASH_VERSINFO" || (config::is_bash_mode() && name == "PPID"));
    if (!readonly_manager_is_declared(name) && !builtin_ro) {
        return true;
    }
    print_error({ErrorType::INVALID_ARGUMENT, command_name, name + ": readonly variable", {}});
    return false;
}

void VariableManager::set_local_variable(const std::string& name, const std::string& value) {
    if (local_variable_stack.empty()) {
        (void)assign_variable(name, value, false);
        return;
    }

    if (is_valid_identifier(name)) {
        const size_t top = local_variable_stack.size() - 1;
        if (!local_nameref_stack[top].empty() && local_nameref_stack[top].count(name) != 0) {
            (void)assign_variable(name, value);
            return;
        }
        if ((local_array_stack[top].empty() || local_array_stack[top].count(name) == 0) &&
            (local_associative_array_stack[top].empty() ||
             local_associative_array_stack[top].count(name) == 0)) {
            if (!writable(name)) {
                return;
            }
            const auto [local, created] = local_variable_stack[top].try_emplace(name);
            if (created) {
                inherit_export(name);
                save_local_getopts_pos(name);
            }
            auto& slot = local->second;
            const std::string current = slot ? *slot : std::string{};
            slot = transform_assigned_value(name, top, current, value, false);
            if (name == "OPTIND") {
                int parsed_optind = 0;
                if (!numeric_utils::parse_int_strict(*slot, parsed_optind) || parsed_optind <= 1) {
                    (void)cjsh_env::set_shell_variable_value("GETOPTS_POS", "1");
                }
            }
            if (shell && shell->get_shell_option(ShellOption::Allexport)) {
                mark_local_as_exported(name);
            }
            const auto& exported = exported_locals_stack[top];
            if (!exported.empty() &&
                std::find(exported.begin(), exported.end(), name) != exported.end()) {
                (void)cjsh_env::set_process_env(name.c_str(), slot->c_str(), 1);
            }
            return;
        }
        (void)assign_scalar_in_frame(name, value, false, top);
        return;
    }

    ParsedArrayReference parsed;
    if (!parse_array_reference(name, parsed)) {
        return;
    }
    const bool created = !is_current_local_variable(parsed.name);
    if (created) {
        local_variable_stack.back().try_emplace(parsed.name);
        inherit_export(parsed.name);
    }
    if (!local_nameref_stack.back().empty() && local_nameref_stack.back().count(parsed.name) != 0) {
        (void)assign_variable(name, value);
    } else if (parsed.has_index) {
        // A new local array has no element 0: local arr[1]=x has one element (bash 5.3).
        if (created) {
            (void)prepare_indexed_array(parsed.name, true, false);
        }
        (void)assign_array_element_value(parsed.name, parsed.index, value, false, true);
    } else {
        (void)assign_scalar_value(parsed.name, value, false, true);
    }
}

void VariableManager::declare_local_unset(const std::string& name) {
    if (local_variable_stack.empty() || !is_valid_identifier(name)) {
        return;
    }
    if (is_current_local_variable(name)) {
        return;
    }
    local_variable_stack.back().emplace(name, std::nullopt);
    inherit_export(name);
    save_local_getopts_pos(name);
}

void VariableManager::save_local_getopts_pos(const std::string& name) {
    if (name != "OPTIND" || local_variable_stack.empty()) {
        return;
    }
    const size_t depth = local_variable_stack.size();
    if (!saved_getopts_pos_stack_.empty() && saved_getopts_pos_stack_.back().first == depth) {
        return;
    }
    const std::string current_pos = cjsh_env::shell_variable_is_set("GETOPTS_POS")
                                        ? cjsh_env::get_shell_variable_value("GETOPTS_POS")
                                        : std::string("1");
    saved_getopts_pos_stack_.emplace_back(depth, current_pos);
}

// A new local has the export attribute of the variable that it hides, as in Bash. The
// environment has no entry for a hidden array.
void VariableManager::inherit_export(const std::string& name) {
    const size_t frame = local_variable_stack.size() - 1;
    const size_t outer = find_local_frame(name, frame);
    if (outer < local_variable_stack.size()
            ? is_exported_local(name, outer)
            : cjsh_env::process_env_may_have(name) && getenv(name.c_str()) != nullptr) {
        mark_local_as_exported(name, frame);
    }
}

bool VariableManager::is_exported_local(const std::string& name, size_t frame) const {
    const auto& exported = exported_locals_stack[frame];
    return std::find(exported.begin(), exported.end(), name) != exported.end();
}

// Child processes get no value for a local array, also when it hides an exported variable.
// Until the first assignment, they get the value of the hidden variable, as in Bash.
void VariableManager::hide_exported_array(const std::string& name, size_t frame) const {
    if (frame < local_variable_stack.size() && is_exported_local(name, frame)) {
        (void)unsetenv(name.c_str());
    }
}

// Remove the export attribute of a local and restore the environment that it hides.
void VariableManager::unexport_local(const std::string& name, size_t frame) {
    auto& saved = saved_env_stack[frame];
    const auto binding = std::find_if(saved.begin(), saved.end(),
                                      [&](const auto& entry) { return entry.first == name; });
    if (binding == saved.end()) {
        return;
    }
    if (binding->second) {
        (void)cjsh_env::set_process_env(name.c_str(), binding->second->c_str(), 1);
    } else {
        (void)unsetenv(name.c_str());
    }
    saved.erase(binding);
    auto& exported = exported_locals_stack[frame];
    exported.erase(std::remove(exported.begin(), exported.end(), name), exported.end());
}

void VariableManager::declare_global_unset(const std::string& name) {
    if (!is_valid_identifier(name)) {
        return;
    }
    if (!has_global_value(name) && get_global_array(name) == nullptr &&
        get_global_associative_array(name) == nullptr &&
        global_nameref_variables.count(name) == 0) {
        (void)global_declared_unset.insert(name);
    }
}

bool VariableManager::is_declared_unset(const std::string& name, bool force_global) const {
    if (!force_global) {
        const size_t frame = find_local_frame(name);
        if (frame < local_variable_stack.size()) {
            const auto& scalars = local_variable_stack[frame];
            const auto it = scalars.find(name);
            return it != scalars.end() && !it->second.has_value();
        }
    }
    return global_declared_unset.count(name) != 0;
}

void VariableManager::set_variable_attribute(const std::string& name, std::uint8_t mask,
                                             bool enable, bool local_scope, bool force_global) {
    if (!is_valid_identifier(name) || mask == AttrNone) {
        return;
    }
    AttributeMap* attrs_map = nullptr;
    if (local_scope && !force_global && !local_attribute_stack.empty()) {
        const size_t frame = find_local_frame(name);
        attrs_map = frame < local_attribute_stack.size() ? &local_attribute_stack[frame]
                                                         : &local_attribute_stack.back();
    } else {
        attrs_map = &global_variable_attributes;
    }
    std::uint8_t& bits = (*attrs_map)[name];
    if (enable) {
        if ((mask & AttrLowercase) != 0) {
            bits = static_cast<std::uint8_t>(bits & ~(AttrUppercase | AttrCapitalize));
        }
        if ((mask & AttrUppercase) != 0) {
            bits = static_cast<std::uint8_t>(bits & ~(AttrLowercase | AttrCapitalize));
        }
        if ((mask & AttrCapitalize) != 0) {
            bits = static_cast<std::uint8_t>(bits & ~(AttrLowercase | AttrUppercase));
        }
        bits = static_cast<std::uint8_t>(bits | mask);
    } else {
        bits = static_cast<std::uint8_t>(bits & ~mask);
        if (bits == AttrNone) {
            (void)attrs_map->erase(name);
        }
    }
}

std::uint8_t VariableManager::get_variable_attributes(const std::string& name,
                                                      bool force_global) const {
    if (!force_global && !local_attribute_stack.empty()) {
        const size_t frame = find_local_frame(name);
        if (frame < local_attribute_stack.size()) {
            const auto it = local_attribute_stack[frame].find(name);
            return it == local_attribute_stack[frame].end() ? AttrNone : it->second;
        }
    }
    const auto it = global_variable_attributes.find(name);
    return it == global_variable_attributes.end() ? AttrNone : it->second;
}

std::uint8_t VariableManager::attributes_for_frame(const std::string& name, size_t frame) const {
    if (frame < local_attribute_stack.size()) {
        const auto& map = local_attribute_stack[frame];
        if (!map.empty()) {
            const auto it = map.find(name);
            if (it != map.end()) {
                return it->second;
            }
        }
        return AttrNone;
    }
    if (global_variable_attributes.empty()) {
        return AttrNone;
    }
    const auto it = global_variable_attributes.find(name);
    return it == global_variable_attributes.end() ? AttrNone : it->second;
}

std::string VariableManager::transform_assigned_value(const std::string& name, size_t frame,
                                                      const std::string& current,
                                                      const std::string& value, bool append) const {
    const std::uint8_t attrs = attributes_for_frame(name, frame);
    if (attrs == AttrNone) {
        return append ? (current + value) : value;
    }
    std::string out;
    if ((attrs & AttrInteger) != 0 && shell != nullptr && shell->get_interpreter() != nullptr) {
        const auto evaluate = [](const std::string& text) -> long long {
            if (text.empty()) {
                return 0;
            }
            try {
                return shell->get_interpreter()->evaluate_arithmetic_expression(text);
            } catch (const std::runtime_error& error) {
                // The type tells the interpreter to drop the rest of the line, as in Bash.
                throw ArithmeticError(std::string(error.what()) + " while evaluating $((" + text +
                                      "))");
            }
        };
        const long long rhs = evaluate(value);
        // Arithmetic wraps on overflow, as in $(( )).
        out = std::to_string(
            append ? static_cast<long long>(static_cast<unsigned long long>(evaluate(current)) +
                                            static_cast<unsigned long long>(rhs))
                   : rhs);
    } else {
        out = append ? (current + value) : value;
    }
    if ((attrs & AttrLowercase) != 0) {
        out = string_utils::to_lower_copy(out);
    } else if ((attrs & AttrUppercase) != 0) {
        out = string_utils::to_upper_copy(out);
    } else if ((attrs & AttrCapitalize) != 0) {
        out = string_utils::to_lower_copy(out);
        if (!out.empty()) {
            out.replace(0, 1, string_utils::to_upper_copy(out.substr(0, 1)));
        }
    }
    return out;
}

std::string VariableManager::appended_value(const std::string& name,
                                            const std::string& suffix) const {
    const std::string resolved = resolve_nameref_reference(name);
    return transform_assigned_value(resolved, find_local_frame(resolved),
                                    get_variable_value(resolved), suffix, true);
}

bool VariableManager::is_global_nameref(const std::string& name) const {
    return global_nameref_variables.count(name) != 0;
}

std::string VariableManager::get_global_nameref_target(const std::string& name) const {
    const auto it = global_nameref_variables.find(name);
    return it == global_nameref_variables.end() ? std::string{} : it->second;
}

bool VariableManager::is_global_indexed_array(const std::string& name) const {
    return global_array_variables.count(name) != 0 || is_dynamic_bash_array(name);
}

bool VariableManager::is_global_associative_array(const std::string& name) const {
    return global_associative_array_variables.count(name) != 0;
}

std::vector<std::pair<std::string, std::string>> VariableManager::get_global_array_entries(
    const std::string& name) const {
    std::vector<std::pair<std::string, std::string>> entries;
    if (is_dynamic_bash_array(name)) {
        const auto dyn = read_dynamic_bash_array(name);
        entries.reserve(dyn.size());
        for (size_t i = 0; i < dyn.size(); ++i) {
            entries.emplace_back(std::to_string(i), dyn[i]);
        }
        return entries;
    }
    if (const IndexedArray* indexed = get_global_array(name); indexed != nullptr) {
        entries.reserve(indexed->size());
        for (const auto& [idx, val] : *indexed) {
            entries.emplace_back(std::to_string(idx), val);
        }
        return entries;
    }
    if (const AssociativeArray* assoc = get_global_associative_array(name); assoc != nullptr) {
        entries = assoc->entries();
    }
    return entries;
}

bool VariableManager::has_global_value(const std::string& name) const {
    return is_dynamic_bash_scalar(name) || lookup_global_scalar(name, false).is_set;
}

std::string VariableManager::get_global_value(const std::string& name) const {
    if (auto dyn = read_dynamic_bash_scalar(name)) {
        return *dyn;
    }
    return lookup_global_scalar(name, true).value;
}

std::vector<std::string> VariableManager::get_global_variable_names() const {
    std::unordered_set<std::string> name_set;
    for (const auto& entry : global_array_variables) {
        (void)name_set.insert(entry.first);
    }
    for (const auto& entry : global_associative_array_variables) {
        (void)name_set.insert(entry.first);
    }
    for (const auto& entry : global_nameref_variables) {
        (void)name_set.insert(entry.first);
    }
    for (const auto& entry : global_declared_unset) {
        (void)name_set.insert(entry);
    }
    if (shell) {
        const auto& env_vars = cjsh_env::env_vars();
        for (const auto& entry : env_vars) {
            (void)name_set.insert(entry.first);
        }
    }
    std::vector<std::string> names(name_set.begin(), name_set.end());
    return names;
}

bool VariableManager::is_assignable_dynamic_scalar(std::string_view name) const {
    if (config::is_posix_mode()) {
        return false;
    }
    return (name == "SECONDS" || name == "BASH_SUBSHELL" || name == "SRANDOM" ||
            name == "BASH_COMMAND" || (name == "RANDOM" && config::is_bash_mode())) &&
           unset_dynamic_scalars_.count(name) == 0;
}

// unset removes the special meaning of LINENO, as in dash, Bash, ksh, and yash.
bool VariableManager::is_line_number(std::string_view name) const {
    return name == "LINENO" && unset_dynamic_scalars_.count(name) == 0;
}

void VariableManager::enter_subshell() {
    ++subshell_level_;
    random_state_.reset();
}

std::uint32_t VariableManager::next_random() const {
    if (!random_state_) {
        random_state_ = std::random_device{}();
    }
    // Bash gives a new value on each read. Its seed sets the full sequence.
    std::uint32_t result = last_random_;
    while (result == last_random_) {
        const std::int64_t state = *random_state_ == 0 ? 123459876 : *random_state_;
        std::int64_t next = (16807 * (state % 127773)) - (2836 * (state / 127773));
        next += next < 0 ? 0x7fffffff : 0;
        random_state_ = static_cast<std::uint32_t>(next);
        result = ((*random_state_ >> 16) ^ (*random_state_ & 0xffffU)) & 0x7fffU;
    }
    last_random_ = result;
    return result;
}

const std::vector<std::string_view>& VariableManager::dynamic_names() {
    static const std::vector<std::string_view> names = {
        "BASHOPTS", "BASHPID",       "BASH_COMMAND", "BASH_LINENO", "BASH_SOURCE", "BASH_SUBSHELL",
        "DIRSTACK", "EPOCHREALTIME", "EPOCHSECONDS", "FUNCNAME",    "HISTCMD",     "LINENO",
        "RANDOM",   "SECONDS",       "SHELLOPTS",    "SRANDOM"};
    return names;
}

bool VariableManager::is_dynamic_bash_scalar(std::string_view name) const {
    if (config::is_posix_mode()) {
        return false;
    }
    if (is_assignable_dynamic_scalar(name)) {
        // A local variable hides the dynamic value, as in Bash.
        return find_local_frame(std::string(name)) >= local_variable_stack.size();
    }
    return name == "BASHPID" || name == "EPOCHSECONDS" || name == "EPOCHREALTIME" ||
           name == "SHELLOPTS" || name == "BASHOPTS" || name == "HISTCMD";
}

bool VariableManager::is_dynamic_bash_array(std::string_view name) const {
    if (config::is_posix_mode()) {
        return false;
    }
    return name == "FUNCNAME" || name == "BASH_SOURCE" || name == "BASH_LINENO" ||
           name == "DIRSTACK" || name == "BASH_VERSINFO";
}

std::optional<std::string> VariableManager::read_dynamic_bash_scalar(std::string_view name) const {
    if (!is_dynamic_bash_scalar(name)) {
        return std::nullopt;
    }
    if (name == "BASHPID") {
        return std::to_string(getpid());
    }
    if (name == "SECONDS") {
        const auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(
                                 std::chrono::steady_clock::now() - seconds_origin_)
                                 .count();
        return std::to_string(seconds_offset_ + elapsed);
    }
    if (name == "BASH_SUBSHELL") {
        return std::to_string(subshell_level_);
    }
    if (name == "BASH_COMMAND") {
        return bash_command_;
    }
    if (name == "RANDOM") {
        return std::to_string(next_random());
    }
    if (name == "SRANDOM") {
        return std::to_string(std::random_device{}());
    }
    if (name == "EPOCHSECONDS") {
        const auto secs = std::chrono::duration_cast<std::chrono::seconds>(
                              std::chrono::system_clock::now().time_since_epoch())
                              .count();
        return std::to_string(secs);
    }
    if (name == "EPOCHREALTIME") {
        const auto usecs = std::chrono::duration_cast<std::chrono::microseconds>(
                               std::chrono::system_clock::now().time_since_epoch())
                               .count();
        const long long secs = usecs / 1'000'000LL;
        const long long rem = std::abs(usecs % 1'000'000LL);
        char buf[64];
        (void)std::snprintf(buf, sizeof(buf), "%lld.%06lld", secs, rem);
        return std::string(buf);
    }
    if (name == "HISTCMD") {
        return std::to_string(cjsh_env::command_sequence() + 1);
    }
    if (name == "SHELLOPTS" || name == "BASHOPTS") {
        const bool want_shopt = (name == "BASHOPTS");
        std::vector<std::string> enabled;
        if (shell != nullptr) {
            for (const auto& desc : get_shell_option_descriptors()) {
                if (desc.shopt != want_shopt) {
                    continue;
                }
                if (shell->get_shell_option(desc.option)) {
                    enabled.emplace_back(desc.name);
                }
            }
            if (!want_shopt && config::is_posix_mode()) {
                enabled.emplace_back("posix");
            }
        }
        std::sort(enabled.begin(), enabled.end());
        std::string joined;
        for (size_t i = 0; i < enabled.size(); ++i) {
            if (i > 0) {
                joined.push_back(':');
            }
            joined += enabled[i];
        }
        return joined;
    }
    return std::nullopt;
}

std::vector<std::string> VariableManager::read_dynamic_bash_array(std::string_view name) const {
    if (!is_dynamic_bash_array(name)) {
        return {};
    }
    if (name == "BASH_VERSINFO") {
        std::string machtype = lookup_global_scalar("MACHTYPE", true).value;
        if (machtype.empty()) {
            machtype = "unknown";
        }
        return {"5", "3", "0", "1", "release", std::move(machtype)};
    }
    if (name == "DIRSTACK") {
        std::vector<std::string> result;
        if (shell != nullptr && shell->get_builtins() != nullptr) {
            result.push_back(shell->get_builtins()->get_current_directory());
            const auto& stack = shell->get_directory_stack();
            result.insert(result.end(), stack.rbegin(), stack.rend());
        }
        return result;
    }
    if (shell != nullptr && shell->get_interpreter() != nullptr) {
        const auto& stack = shell->get_interpreter()->get_call_stack();
        std::vector<std::string> result;
        result.reserve(stack.size());
        for (size_t i = stack.size(); i > 0; --i) {
            const auto& frame = stack[i - 1];
            if (name == "FUNCNAME") {
                result.push_back(frame.funcname);
            } else if (name == "BASH_SOURCE") {
                result.push_back(frame.source);
            } else if (name == "BASH_LINENO") {
                result.push_back(std::to_string(frame.call_line));
            }
        }
        return result;
    }
    return {};
}

// The frame of a global binding. More functions can be active when it returns.
static constexpr size_t kGlobalFrame = static_cast<size_t>(-1);

std::vector<VariableManager::HidingBinding> VariableManager::take_hiding_bindings(
    const std::string& name) {
    std::vector<HidingBinding> bindings;
    const auto take = [&](auto& map, auto& slot) {
        if (const auto it = map.find(name); it != map.end()) {
            slot = std::move(it->second);
            (void)map.erase(it);
        }
    };
    const size_t scopes = local_variable_stack.size();
    for (size_t frame = 0; frame <= scopes; ++frame) {
        HidingBinding binding;
        binding.frame = frame < scopes ? frame : kGlobalFrame;
        if (frame < scopes) {
            take(local_variable_stack[frame], binding.scalar);
        }
        take(frame < scopes ? local_array_stack[frame] : global_array_variables, binding.indexed);
        take(frame < scopes ? local_associative_array_stack[frame]
                            : global_associative_array_variables,
             binding.associative);
        if (binding.scalar || binding.indexed || binding.associative) {
            bindings.push_back(std::move(binding));
        }
    }
    return bindings;
}

void VariableManager::restore_hiding_bindings(const std::string& name,
                                              std::vector<HidingBinding> bindings) {
    for (auto& binding : bindings) {
        const size_t frame = binding.frame;
        if (binding.scalar) {
            local_variable_stack[frame].insert_or_assign(name, std::move(*binding.scalar));
        }
        if (binding.indexed) {
            (frame != kGlobalFrame ? local_array_stack[frame] : global_array_variables)
                .insert_or_assign(name, std::move(*binding.indexed));
        }
        if (binding.associative) {
            (frame != kGlobalFrame ? local_associative_array_stack[frame]
                                   : global_associative_array_variables)
                .insert_or_assign(name, std::move(*binding.associative));
        }
    }
}

VariableManager::TempScalarSnapshot VariableManager::bind_temporary_scalar(
    const std::string& name, const std::string& value) {
    TempScalarSnapshot snapshot;
    snapshot.name = name;
    const size_t frame =
        local_variable_stack.empty() ? static_cast<size_t>(-1) : find_local_frame(name);
    if (frame < local_variable_stack.size()) {
        snapshot.local_frame = frame;
        auto& scalars = local_variable_stack[frame];
        const auto it = scalars.find(name);
        if (it != scalars.end() && it->second.has_value()) {
            snapshot.had_value = true;
            snapshot.old_value = *it->second;
        }
        scalars[name] = value;
        const auto& exported = exported_locals_stack[frame];
        if (!exported.empty() &&
            std::find(exported.begin(), exported.end(), name) != exported.end()) {
            const char* old_env = getenv(name.c_str());
            if (old_env != nullptr) {
                snapshot.had_process_env = true;
                snapshot.old_process_env = old_env;
            }
            (void)cjsh_env::set_process_env(name.c_str(), value.c_str(), 1);
        }
        return snapshot;
    }
    if (shell) {
        auto& env_vars = cjsh_env::env_vars();
        const auto it = env_vars.find(name);
        if (it != env_vars.end()) {
            snapshot.had_value = true;
            snapshot.old_value = it->second;
        }
        const char* old_env = getenv(name.c_str());
        if (old_env != nullptr) {
            snapshot.had_process_env = true;
            snapshot.old_process_env = old_env;
        }
        env_vars[name] = value;
        if (snapshot.had_process_env) {
            (void)cjsh_env::set_process_env(name.c_str(), value.c_str(), 1);
        }
    }
    return snapshot;
}

void VariableManager::restore_temporary_scalar(const TempScalarSnapshot& snapshot) {
    if (snapshot.local_frame < local_variable_stack.size()) {
        auto& scalars = local_variable_stack[snapshot.local_frame];
        if (snapshot.had_value) {
            scalars[snapshot.name] = snapshot.old_value;
        } else {
            scalars[snapshot.name] = std::nullopt;
        }
        const auto& exported = exported_locals_stack[snapshot.local_frame];
        if (!exported.empty() &&
            std::find(exported.begin(), exported.end(), snapshot.name) != exported.end()) {
            if (snapshot.had_process_env) {
                (void)cjsh_env::set_process_env(snapshot.name.c_str(),
                                                snapshot.old_process_env.c_str(), 1);
            } else {
                (void)unsetenv(snapshot.name.c_str());
            }
        }
        return;
    }
    if (shell) {
        auto& env_vars = cjsh_env::env_vars();
        if (snapshot.had_value) {
            env_vars[snapshot.name] = snapshot.old_value;
        } else {
            (void)env_vars.erase(snapshot.name);
        }
        if (snapshot.had_process_env) {
            (void)cjsh_env::set_process_env(snapshot.name.c_str(), snapshot.old_process_env.c_str(),
                                            1);
        }
    }
}

void VariableManager::set_environment_variable(const std::string& name, const std::string& value) {
    if (is_assignable_dynamic_scalar(name)) {
        long long parsed = 0;
        if (!value.empty() && shell != nullptr && shell->get_interpreter() != nullptr) {
            try {
                parsed = shell->get_interpreter()->evaluate_arithmetic_expression(value);
            } catch (...) {
                parsed = 0;
            }
        }
        if (name == "SECONDS") {
            seconds_origin_ = std::chrono::steady_clock::now();
            seconds_offset_ = parsed;
        } else if (name == "BASH_SUBSHELL") {
            subshell_level_ = parsed;
        } else if (name == "RANDOM") {
            random_state_ = static_cast<std::uint32_t>(parsed);
            last_random_ = 0;
        }
        return;
    }
    if (shell) {
        (void)global_declared_unset.erase(name);
        std::string transformed;
        // read, printf -v, and loops write here without a transformation of the value.
        const std::string& stored =
            global_variable_attributes.empty()
                ? value
                : (transformed = transform_assigned_value(name, local_variable_stack.size(), {},
                                                          value, false));
        auto& env_vars = cjsh_env::env_vars();
        env_vars[name] = stored;
        if (name == "PATH") {
            cjsh_filesystem::reset_path_hash();
        }
        if (name == "OPTIND") {
            int parsed_optind = 0;
            if (!numeric_utils::parse_int_strict(stored, parsed_optind) || parsed_optind <= 1) {
                (void)cjsh_env::set_shell_variable_value("GETOPTS_POS", "1");
            }
        }
        if (name == "PIPESTATUS" || name == "_") {
            cjsh_env::invalidate_special_var_cache();
        }
        cjsh_env::mirror_set_to_process_env(name, stored);

        // A scalar replaces any array or nameref of the same name. Most scripts have none.
        if (!global_array_variables.empty()) {
            (void)global_array_variables.erase(name);
        }
        if (!global_associative_array_variables.empty()) {
            (void)global_associative_array_variables.erase(name);
        }
        if (!global_nameref_variables.empty()) {
            (void)global_nameref_variables.erase(name);
        }
    }
}

void VariableManager::set_pipeline_status_array(const std::vector<int>& statuses) {
    // Internal status updates must never follow a user nameref.
    static const std::string name = "PIPESTATUS";
    global_nameref_variables.erase(name);
    global_associative_array_variables.erase(name);
    if (statuses.empty()) {
        global_array_variables.erase(name);
        remove_global_scalar_binding(name);
        return;
    }
    auto& array = prepare_indexed_array(name, false, false);
    long long index = 0;
    for (int status : statuses) {
        array.emplace(index++, std::to_string(status));
    }
}

bool VariableManager::assign_variable(const std::string& target, const std::string& value,
                                      bool append) {
    if (is_valid_identifier(target)) {
        if (!has_any_nameref()) {
            const size_t frame = local_variable_stack.empty() ? 0 : find_local_frame(target);
            return assign_scalar_in_frame(target, value, append, frame);
        }
        if (!is_nameref(target)) {
            const size_t frame = local_variable_stack.empty() ? 0 : find_local_frame(target);
            return assign_scalar_in_frame(target, value, append, frame);
        }
        if (get_nameref_target(target).empty()) {
            if (append) {
                return false;
            }
            const size_t frame = local_variable_stack.empty() ? local_variable_stack.size()
                                                              : find_local_frame(target);
            return set_nameref(target, value, frame >= local_variable_stack.size());
        }
    }
    bool circular = false;
    std::string resolved_target = resolve_nameref_reference(target, &circular);
    if (circular) {
        return false;
    }
    ParsedArrayReference parsed;
    if (!parse_array_reference(resolved_target, parsed)) {
        return false;
    }

    const size_t frame = local_variable_stack.empty() ? 0 : find_local_frame(parsed.name);
    const bool local_scope = frame < local_variable_stack.size();
    if (parsed.has_index) {
        return assign_array_element_value(parsed.name, parsed.index, value, append, local_scope);
    }

    return assign_scalar_in_frame(parsed.name, value, append, frame);
}

bool VariableManager::append_to_variable(const std::string& target, std::string_view suffix) {
    if (!has_any_nameref() && is_valid_identifier(target) && shell &&
        local_variable_stack.empty() && global_associative_array_variables.empty() &&
        global_array_variables.empty() && global_variable_attributes.empty() &&
        !is_assignable_dynamic_scalar(target)) {
        auto& env_vars = cjsh_env::env_vars();
        const auto it = env_vars.find(target);
        if (it != env_vars.end()) {
            it->second.append(suffix);
            if (target == "PATH") {
                cjsh_filesystem::reset_path_hash();
            }
            cjsh_env::mirror_set_to_process_env(target, it->second);
            return true;
        }
    }
    std::string resolved_target = resolve_nameref_reference(target);
    ParsedArrayReference parsed;
    if (!parse_array_reference(resolved_target, parsed) || parsed.has_index || !shell ||
        is_local_variable(parsed.name) || get_global_associative_array(parsed.name) != nullptr ||
        get_global_array(parsed.name) != nullptr || !has_global_scalar_binding(parsed.name) ||
        attributes_for_frame(parsed.name, local_variable_stack.size()) != AttrNone ||
        is_assignable_dynamic_scalar(parsed.name)) {
        return assign_variable(target, std::string(suffix), true);
    }
    auto& value = cjsh_env::env_vars()[parsed.name];
    value.append(suffix);
    if (parsed.name == "PATH") {
        cjsh_filesystem::reset_path_hash();
    }
    cjsh_env::mirror_set_to_process_env(parsed.name, value);
    if (!global_nameref_variables.empty()) {
        (void)global_nameref_variables.erase(parsed.name);
    }
    return true;
}

bool VariableManager::assign_global_variable(const std::string& target, const std::string& value,
                                             bool append) {
    if (is_valid_identifier(target) && is_nameref(target) && get_nameref_target(target).empty()) {
        if (append) {
            return false;
        }
        return set_nameref(target, value, true);
    }
    bool circular = false;
    std::string resolved_target = resolve_nameref_reference(target, &circular);
    if (circular) {
        return false;
    }
    ParsedArrayReference parsed;
    if (!parse_array_reference(resolved_target, parsed)) {
        return false;
    }

    if (parsed.has_index) {
        return assign_array_element_value(parsed.name, parsed.index, value, append, false);
    }

    return assign_scalar_value(parsed.name, value, append, false);
}

void VariableManager::set_unassigned_attribute(const std::string& name, size_t frame, bool enable) {
    auto& attributes = frame < local_attribute_stack.size() ? local_attribute_stack[frame]
                                                            : global_variable_attributes;
    if (enable) {
        attributes[name] |= AttrUnassigned;
    } else if (const auto it = attributes.find(name); it != attributes.end()) {
        it->second = static_cast<std::uint8_t>(it->second & ~AttrUnassigned);
    }
}

bool VariableManager::assign_array_literal(const std::string& name,
                                           const std::vector<ArrayElement>& elements, bool append,
                                           bool force_global) {
    const std::string resolved_name = resolve_nameref_reference(name);
    if (resolved_name != name) {
        return assign_array_literal(resolved_name, elements, append, force_global);
    }
    if (!writable(name) || !is_valid_identifier(name)) {
        return false;
    }
    const bool local_scope = !force_global && is_local_variable(name);
    const size_t frame = local_scope ? find_local_frame(name) : local_variable_stack.size();
    set_unassigned_attribute(name, frame, false);
    if (auto* array =
            local_scope ? get_local_associative_array(name) : get_global_associative_array(name)) {
        if (!append) {
            array->clear();
        }
        assign_associative_elements(name, frame, *array, elements);
        hide_exported_array(name, frame);
        return true;
    }
    assign_indexed_elements(name, frame, prepare_indexed_array(name, local_scope, append),
                            elements);
    hide_exported_array(name, frame);
    return true;
}

namespace {

std::string array_element_text(const VariableManager::ArrayElement& element) {
    return element.key ? "[" + *element.key + (element.append ? "]+=" : "]=") + element.value
                       : element.value;
}

}  // namespace

void VariableManager::assign_associative_elements(const std::string& name, size_t frame,
                                                  AssociativeArray& array,
                                                  const std::vector<ArrayElement>& elements) {
    // Without a subscript in the first element, the elements are keys and values in turn.
    const bool pairs = !elements.empty() && !elements.front().key;
    for (size_t i = 0; i < elements.size(); ++i) {
        const ArrayElement& element = elements[i];
        if (!pairs && !element.key) {
            throw std::runtime_error(name + ": " + element.value +
                                     ": must use subscript when assigning associative array");
        }
        const std::string& key = pairs ? element.value : *element.key;
        const std::string value = !pairs                    ? element.value
                                  : i + 1 < elements.size() ? elements[++i].value
                                                            : std::string();
        if (key.empty()) {
            if (!pairs) {
                throw std::runtime_error(array_element_text(element) + ": bad array subscript");
            }
            print_error({ErrorType::INVALID_ARGUMENT, name, "\"\": bad array subscript", {}});
            continue;
        }
        std::string& slot = array[key];
        slot = transform_assigned_value(name, frame, slot, value, element.append);
    }
}

bool VariableManager::set_indexed_array_elements(const std::string& name,
                                                 const std::vector<std::string>& elements,
                                                 bool force_global) {
    std::string resolved_name = resolve_nameref_reference(name);
    if (resolved_name != name) {
        return set_indexed_array_elements(resolved_name, elements, force_global);
    }
    if (!writable(name) || !is_valid_identifier(name)) {
        return false;
    }

    const bool local_scope = !force_global && is_local_variable(name);
    const size_t frame = local_scope ? find_local_frame(name) : local_variable_stack.size();
    if (local_scope) {
        (void)local_associative_array_stack[frame].erase(name);
        (void)local_nameref_stack[frame].erase(name);
    } else {
        (void)global_associative_array_variables.erase(name);
        (void)global_nameref_variables.erase(name);
    }

    set_unassigned_attribute(name, frame, false);
    IndexedArray& target = prepare_indexed_array(name, local_scope, false);
    for (size_t i = 0; i < elements.size(); ++i) {
        target[static_cast<long long>(i)] =
            transform_assigned_value(name, frame, {}, elements[i], false);
    }
    return true;
}

bool VariableManager::declare_array_attribute(const std::string& name, bool associative,
                                              bool local_scope, bool force_global) {
    std::string resolved_name = resolve_nameref_reference(name);
    if (resolved_name != name) {
        return declare_array_attribute(resolved_name, associative, local_scope, force_global);
    }
    if (!writable(name) || !is_valid_identifier(name)) {
        return false;
    }

    const bool use_local = local_scope && !force_global && !local_variable_stack.empty();
    if (use_local) {
        const size_t frame = local_variable_stack.size() - 1;
        if (associative) {
            if (local_array_stack[frame].count(name) != 0) {
                return false;
            }
            if (local_associative_array_stack[frame].count(name) != 0) {
                return true;
            }
            auto& target = local_associative_array_stack[frame][name];
            auto& scalars = local_variable_stack[frame];
            if (const auto scalar = scalars.find(name); scalar != scalars.end()) {
                if (scalar->second.has_value()) {
                    target["0"] = *scalar->second;
                }
                scalars.erase(scalar);
            } else {
                inherit_export(name);
            }
            if (!target.empty()) {
                hide_exported_array(name, frame);
            }
            (void)local_nameref_stack[frame].erase(name);
            set_unassigned_attribute(name, frame, target.empty());
            return true;
        }
        if (local_associative_array_stack[frame].count(name) != 0) {
            return false;
        }
        if (local_array_stack[frame].count(name) != 0) {
            return true;
        }
        auto& target = local_array_stack[frame][name];
        auto& scalars = local_variable_stack[frame];
        if (const auto scalar = scalars.find(name); scalar != scalars.end()) {
            if (scalar->second.has_value()) {
                target[0] = *scalar->second;
            }
            scalars.erase(scalar);
        } else {
            inherit_export(name);
        }
        if (!target.empty()) {
            hide_exported_array(name, frame);
        }
        (void)local_nameref_stack[frame].erase(name);
        set_unassigned_attribute(name, frame, target.empty());
        return true;
    }

    if (associative) {
        if (global_array_variables.count(name) != 0) {
            return false;
        }
        if (global_associative_array_variables.count(name) != 0) {
            return true;
        }
        auto& target = global_associative_array_variables[name];
        if (has_global_scalar_binding(name)) {
            target["0"] = get_global_scalar_value(name);
            replace_global_scalar_with_array(name);
        }
        set_unassigned_attribute(name, local_variable_stack.size(), target.empty());
        (void)global_nameref_variables.erase(name);
        return true;
    }
    if (global_associative_array_variables.count(name) != 0) {
        return false;
    }
    if (global_array_variables.count(name) != 0) {
        return true;
    }
    auto& target = global_array_variables[name];
    if (has_global_scalar_binding(name)) {
        target[0] = get_global_scalar_value(name);
        replace_global_scalar_with_array(name);
    }
    set_unassigned_attribute(name, local_variable_stack.size(), target.empty());
    (void)global_nameref_variables.erase(name);
    return true;
}

bool VariableManager::set_nameref(const std::string& name, const std::string& target,
                                  bool force_global) {
    if (!is_valid_identifier(name) || name == target || !writable(name)) {
        return false;
    }
    std::string normalized_target = trim_whitespace(target);
    if (normalized_target.size() >= 2 &&
        ((normalized_target.front() == '\'' && normalized_target.back() == '\'') ||
         (normalized_target.front() == '"' && normalized_target.back() == '"'))) {
        normalized_target = normalized_target.substr(1, normalized_target.size() - 2);
    }
    ParsedArrayReference parsed;
    if (!normalized_target.empty() && !parse_array_reference(normalized_target, parsed)) {
        return false;
    }

    const bool local_scope = !force_global && !local_nameref_stack.empty();
    if (local_scope) {
        if (!is_current_local_variable(name)) {
            inherit_export(name);
        }
        local_nameref_stack.back()[name] = normalized_target;
        (void)local_variable_stack.back().erase(name);
        (void)local_array_stack.back().erase(name);
        (void)local_associative_array_stack.back().erase(name);
        // The environment gets the name that a reference holds, as in Bash.
        if (!normalized_target.empty() &&
            is_exported_local(name, local_variable_stack.size() - 1)) {
            (void)cjsh_env::set_process_env(name.c_str(), normalized_target.c_str(), 1);
        }
    } else {
        global_nameref_variables[name] = normalized_target;
        remove_global_scalar_binding(name);
        (void)global_array_variables.erase(name);
        (void)global_associative_array_variables.erase(name);
    }
    return true;
}

bool VariableManager::clear_nameref_attribute(const std::string& name, bool force_global) {
    if (!is_valid_identifier(name) || !writable(name)) {
        return false;
    }
    if (!force_global && !local_nameref_stack.empty()) {
        const size_t frame = find_local_frame(name);
        if (frame < local_nameref_stack.size()) {
            auto& refs = local_nameref_stack[frame];
            const auto it = refs.find(name);
            if (it != refs.end()) {
                std::string saved_target = std::move(it->second);
                refs.erase(it);
                if (!saved_target.empty()) {
                    local_variable_stack[frame][name] = std::move(saved_target);
                }
            }
            return true;
        }
    }
    const auto it = global_nameref_variables.find(name);
    if (it != global_nameref_variables.end()) {
        std::string saved_target = std::move(it->second);
        global_nameref_variables.erase(it);
        if (!saved_target.empty()) {
            set_environment_variable(name, saved_target);
        }
    }
    return true;
}

bool VariableManager::has_any_nameref() const {
    if (config::is_posix_mode()) {
        return false;
    }
    return !global_nameref_variables.empty() ||
           std::any_of(local_nameref_stack.begin(), local_nameref_stack.end(),
                       [](const NamerefMap& refs) { return !refs.empty(); });
}

bool VariableManager::is_nameref(const std::string& name) const {
    if (!has_any_nameref()) {
        return false;
    }
    const size_t frame = find_local_frame(name);
    const auto& refs =
        frame < local_variable_stack.size() ? local_nameref_stack[frame] : global_nameref_variables;
    return !refs.empty() && refs.count(name) != 0;
}

std::string VariableManager::get_nameref_target(const std::string& name) const {
    const size_t frame = find_local_frame(name);
    const auto& refs =
        frame < local_variable_stack.size() ? local_nameref_stack[frame] : global_nameref_variables;
    const auto binding = refs.find(name);
    return binding == refs.end() ? std::string{} : binding->second;
}

bool VariableManager::unset_nameref(const std::string& name) {
    const size_t frame = find_local_frame(name);
    if (frame < local_variable_stack.size()) {
        unexport_local(name, frame);
        return local_nameref_stack[frame].erase(name) > 0;
    }
    return global_nameref_variables.erase(name) > 0;
}

bool VariableManager::is_indexed_array(const std::string& name) const {
    if (is_dynamic_bash_array(name)) {
        if (name == "BASH_VERSINFO" || name == "DIRSTACK") {
            return true;
        }
        return !read_dynamic_bash_array(name).empty();
    }
    const std::string resolved = resolve_nameref_reference(name);
    const size_t frame = find_local_frame(resolved);
    const auto& arrays =
        frame < local_variable_stack.size() ? local_array_stack[frame] : global_array_variables;
    return arrays.count(resolved) != 0;
}

bool VariableManager::is_associative_array(const std::string& name) const {
    const std::string resolved = resolve_nameref_reference(name);
    const size_t frame = find_local_frame(resolved);
    const auto& arrays = frame < local_variable_stack.size() ? local_associative_array_stack[frame]
                                                             : global_associative_array_variables;
    return arrays.count(resolved) != 0;
}

std::string VariableManager::quote_associative_subscript(std::string reference) const {
    ParsedArrayReference parsed;
    if (parse_array_reference(reference, parsed) && parsed.has_index &&
        is_associative_array(parsed.name)) {
        return parsed.name + '[' + cjsh_env::quote_shell_value(parsed.index) + ']';
    }
    return reference;
}

std::vector<std::pair<std::string, std::string>> VariableManager::get_array_entries(
    const std::string& name) const {
    std::string resolved = resolve_nameref_reference(name);
    const std::string& array_name = resolved.empty() ? name : resolved;

    if (is_dynamic_bash_array(array_name)) {
        const auto dyn = read_dynamic_bash_array(array_name);
        std::vector<std::pair<std::string, std::string>> entries;
        entries.reserve(dyn.size());
        for (size_t i = 0; i < dyn.size(); ++i) {
            entries.emplace_back(std::to_string(i), dyn[i]);
        }
        return entries;
    }

    std::vector<std::pair<std::string, std::string>> entries;
    const bool local_scope = is_local_variable(array_name);
    const IndexedArray* indexed =
        local_scope ? get_local_array(array_name) : get_global_array(array_name);
    if (indexed != nullptr) {
        entries.reserve(indexed->size());
        for (const auto& [index, value] : *indexed) {
            entries.emplace_back(std::to_string(index), value);
        }
        return entries;
    }
    if (const AssociativeArray* associative = local_scope
                                                  ? get_local_associative_array(array_name)
                                                  : get_global_associative_array(array_name);
        associative != nullptr) {
        entries = associative->entries();
    }
    return entries;
}

std::optional<std::vector<std::string>> VariableManager::get_indexed_array_slice(
    const std::string& name, long long start, long long count) const {
    std::string resolved = resolve_nameref_reference(name);
    const std::string& array_name = resolved.empty() ? name : resolved;
    if (is_dynamic_bash_array(array_name)) {
        return std::nullopt;
    }
    const IndexedArray* indexed =
        is_local_variable(array_name) ? get_local_array(array_name) : get_global_array(array_name);
    if (indexed == nullptr) {
        return std::nullopt;
    }
    std::vector<std::string> values;
    if (start < 0 && !indexed->empty()) {
        start += indexed->rbegin()->first + 1;
    }
    if (start < 0) {
        return values;
    }
    for (auto it = indexed->lower_bound(start); it != indexed->end() && count > 0; ++it, --count) {
        values.push_back(it->second);
    }
    return values;
}

void VariableManager::assign_indexed_elements(const std::string& name, size_t frame,
                                              IndexedArray& array,
                                              const std::vector<ArrayElement>& elements) {
    // The next index without a subscript. There is none after the maximum index, as in Bash.
    std::optional<long long> next = 0;
    const auto advance_after = [&](long long index) {
        next = index == std::numeric_limits<long long>::max() ? std::nullopt
                                                              : std::optional<long long>(index + 1);
    };
    if (!array.empty()) {
        advance_after(array.rbegin()->first);
    }
    for (const ArrayElement& element : elements) {
        std::optional<long long> index = next;
        if (element.key) {
            if (is_array_join_index(*element.key)) {
                throw std::runtime_error(array_element_text(element) +
                                         ": cannot assign to non-numeric index");
            }
            index = trim_ascii_view(*element.key).empty()
                        ? std::nullopt
                        : evaluate_array_index_expression(*element.key, &array);
        }
        if (!index) {
            throw std::runtime_error(array_element_text(element) + ": bad array subscript");
        }
        std::string& slot = array[*index];
        slot = transform_assigned_value(name, frame, slot, element.value, element.append);
        advance_after(*index);
    }
}

bool VariableManager::is_local_variable(const std::string& name) const {
    return find_local_frame(name) < local_variable_stack.size();
}

bool VariableManager::is_current_local_variable(const std::string& name) const {
    return !local_variable_stack.empty() &&
           find_local_frame(name) == local_variable_stack.size() - 1;
}

std::vector<std::string> VariableManager::get_current_local_names() const {
    std::set<std::string> names;
    const auto add = [&](const auto& scopes) {
        for (const auto& entry : scopes.back()) {
            (void)names.insert(entry.first);
        }
    };
    if (!local_variable_stack.empty()) {
        add(local_variable_stack);
        add(local_array_stack);
        add(local_associative_array_stack);
        add(local_nameref_stack);
    }
    return {names.begin(), names.end()};
}

void VariableManager::declare_local(const std::string& name, bool inherit) {
    if (!inherit || local_variable_stack.empty()) {
        declare_local_unset(name);
        return;
    }
    const std::uint8_t attributes = get_variable_attributes(name);
    const size_t frame = find_local_frame(name);
    const bool local = frame < local_variable_stack.size();
    const auto* associative =
        local ? get_local_associative_array(name) : get_global_associative_array(name);
    const auto* indexed = local ? get_local_array(name) : get_global_array(name);
    const auto value = get_variable_if_set(name);
    if (associative != nullptr) {
        AssociativeArray copy = *associative;
        local_associative_array_stack.back().insert_or_assign(name, std::move(copy));
        inherit_export(name);
        hide_exported_array(name, local_variable_stack.size() - 1);
    } else if (indexed != nullptr) {
        IndexedArray copy = *indexed;
        local_array_stack.back().insert_or_assign(name, std::move(copy));
        inherit_export(name);
        hide_exported_array(name, local_variable_stack.size() - 1);
    } else {
        declare_local_unset(name);
        if (value) {
            set_local_variable(name, *value);
        }
    }
    if (attributes != AttrNone) {
        local_attribute_stack.back()[name] = attributes;
    }
}

bool VariableManager::unset_local_variable(const std::string& name) {
    const size_t frame = find_local_frame(name);
    if (frame == local_variable_stack.size()) {
        return false;
    }

    if (frame == local_variable_stack.size() - 1) {
        local_variable_stack[frame][name] = std::nullopt;
    } else {
        (void)local_variable_stack[frame].erase(name);
    }
    unexport_local(name, frame);
    (void)local_array_stack[frame].erase(name);
    (void)local_associative_array_stack[frame].erase(name);
    (void)local_nameref_stack[frame].erase(name);
    (void)local_attribute_stack[frame].erase(name);
    if (name == "OPTIND") {
        (void)cjsh_env::set_shell_variable_value("GETOPTS_POS", "1");
    }
    return true;
}

bool VariableManager::unset_variable(const std::string& target, bool* invalid_subscript) {
    bool circular = false;
    std::string resolved_target = resolve_nameref_reference(target, &circular);
    if (circular) {
        return false;
    }
    if (resolved_target != target) {
        return unset_variable(resolved_target, invalid_subscript);
    }
    ParsedArrayReference parsed;
    if (!parse_array_reference(target, parsed) || !writable(parsed.name, "unset")) {
        return false;
    }

    const bool local_scope = is_local_variable(parsed.name);

    if (parsed.has_index) {
        const bool declared_unset = is_declared_unset(parsed.name, false);
        set_unassigned_attribute(
            parsed.name, local_scope ? find_local_frame(parsed.name) : local_variable_stack.size(),
            false);
        // An associative array can have the keys @ and *.
        AssociativeArray* associative = local_scope ? get_local_associative_array(parsed.name)
                                                    : get_global_associative_array(parsed.name);
        if (associative != nullptr) {
            return associative->erase(normalize_associative_key(parsed.index));
        }
        IndexedArray* array =
            local_scope ? get_local_array(parsed.name) : get_global_array(parsed.name);
        const bool join = is_array_join_index(parsed.index);
        if (array != nullptr && join) {
            array->clear();
            return true;
        }
        if (array == nullptr && config::is_bash_mode() &&
            (variable_is_set(parsed.name) || declared_unset)) {
            // Element 0 of a scalar is the scalar.
            if (!join && evaluate_array_index_expression(parsed.index) == 0) {
                return unset_variable(parsed.name, invalid_subscript);
            }
            print_error({ErrorType::INVALID_ARGUMENT,
                         "unset",
                         parsed.name + ": not an array variable",
                         {}});
            if (invalid_subscript != nullptr) {
                *invalid_subscript = true;
            }
            return false;
        }
        if (join) {
            return unset_variable(parsed.name, invalid_subscript);
        }
        bool out_of_bounds = false;
        const auto index = evaluate_array_index_expression(parsed.index, array, &out_of_bounds);
        if (out_of_bounds && !config::is_posix_mode()) {
            print_error({ErrorType::INVALID_ARGUMENT,
                         "unset",
                         "[" + parsed.index + "]: bad array subscript",
                         {}});
            if (invalid_subscript != nullptr) {
                *invalid_subscript = true;
            }
            return false;
        }
        return array != nullptr && index && array->erase(*index) > 0;
    }

    if (local_scope) {
        return unset_local_variable(parsed.name);
    }

    bool removed = false;
    if (is_assignable_dynamic_scalar(parsed.name) || is_line_number(parsed.name)) {
        (void)unset_dynamic_scalars_.insert(parsed.name);
        removed = true;
    }
    if (global_declared_unset.erase(parsed.name) > 0) {
        removed = true;
    }
    (void)global_variable_attributes.erase(parsed.name);
    if (global_array_variables.erase(parsed.name) > 0) {
        removed = true;
    }
    if (global_associative_array_variables.erase(parsed.name) > 0) {
        removed = true;
    }
    if (global_nameref_variables.erase(parsed.name) > 0) {
        removed = true;
    }
    removed = has_global_scalar_binding(parsed.name) || removed;
    remove_global_scalar_binding(parsed.name);
    if (parsed.name == "OPTIND") {
        (void)cjsh_env::set_shell_variable_value("GETOPTS_POS", "1");
    }
    return removed;
}

void VariableManager::mark_local_as_exported(const std::string& name) {
    const size_t frame = find_local_frame(name);
    if (frame < local_variable_stack.size()) {
        mark_local_as_exported(name, frame);
    }
}

void VariableManager::mark_local_as_exported(const std::string& name, size_t frame) {
    if (is_exported_local(name, frame)) {
        return;
    }
    // Raw getenv here: variable manager mirrors process env.
    const char* old_value = getenv(name.c_str());
    (void)saved_env_stack[frame].emplace_back(
        name, old_value == nullptr ? std::nullopt : std::optional<std::string>{old_value});
    exported_locals_stack[frame].push_back(name);
}

size_t VariableManager::saved_export_count() const {
    return saved_env_stack.empty() ? 0 : saved_env_stack.back().size();
}

void VariableManager::correct_saved_export(const std::string& name, size_t first,
                                           const std::optional<std::string>& previous) {
    for (size_t i = first; i < saved_export_count(); ++i) {
        auto& [saved_name, saved_value] = saved_env_stack.back()[i];
        if (saved_name == name) {
            saved_value = previous;
            if (const auto value = get_variable_if_set(name)) {
                (void)cjsh_env::set_process_env(name.c_str(), value->c_str(), 1);
            }
        }
    }
}

bool VariableManager::is_exported(const std::string& name) const {
    const size_t frame = find_local_frame(name);
    if (frame < local_variable_stack.size()) {
        return is_exported_local(name, frame);
    }
    // Raw getenv here: variable manager mirrors process env.
    return cjsh_env::is_marked_exported(name) ||
           (cjsh_env::process_env_may_have(name) && getenv(name.c_str()) != nullptr);
}

void VariableManager::clear_export(const std::string& name, bool force_global) {
    const size_t frame = force_global ? local_variable_stack.size() : find_local_frame(name);
    if (frame < local_variable_stack.size()) {
        unexport_local(name, frame);
        return;
    }
    // The first exported local that hides the global saved the environment value of the global.
    for (auto& saved : saved_env_stack) {
        const auto binding = std::find_if(saved.begin(), saved.end(),
                                          [&](const auto& entry) { return entry.first == name; });
        if (binding != saved.end()) {
            binding->second = std::nullopt;
            cjsh_env::forget_exported(name);
            return;
        }
    }
    cjsh_env::unmark_exported(name);
}

bool VariableManager::in_function_scope() const {
    return !local_variable_stack.empty();
}

VariableManager::ScalarLookupView VariableManager::find_plain_scalar_ptr(
    const std::string& name) const {
    if (is_line_number(name) || is_dynamic_bash_scalar(name) || is_dynamic_bash_array(name) ||
        has_any_nameref()) {
        return {};
    }
    for (size_t depth = local_variable_stack.size(); depth > 0; --depth) {
        const size_t frame = depth - 1;
        const auto& scalars = local_variable_stack[frame];
        if (!scalars.empty()) {
            if (const auto binding = scalars.find(name); binding != scalars.end()) {
                return {binding->second ? &*binding->second : nullptr, true};
            }
        }
        const auto& associative = local_associative_array_stack[frame];
        if (!associative.empty()) {
            if (const auto binding = associative.find(name); binding != associative.end()) {
                return {binding->second.find("0"), true};
            }
        }
        const auto& arrays = local_array_stack[frame];
        if (!arrays.empty()) {
            if (const auto binding = arrays.find(name); binding != arrays.end()) {
                const auto it = binding->second.find(0);
                return {it == binding->second.end() ? nullptr : &it->second, true};
            }
        }
    }
    if (shell) {
        const auto& variables = cjsh_env::env_vars();
        if (const auto it = variables.find(name); it != variables.end()) {
            return {&it->second, true};
        }
    }
    if (!global_array_variables.empty()) {
        if (const auto* array = get_global_array(name)) {
            const auto it = array->find(0);
            if (it != array->end()) {
                return {&it->second, true};
            }
            return {};
        }
    }
    if (!global_associative_array_variables.empty()) {
        if (const auto* array = get_global_associative_array(name)) {
            const std::string* value = array->find("0");
            return {value, value != nullptr};
        }
    }
    if (!cjsh_env::process_env_may_have(name)) {
        return {nullptr, true};
    }
    return {};
}

bool VariableManager::assign_numeric_variable(const std::string& name, long long value) {
    char buffer[32];
    const auto [ptr, ec] = std::to_chars(buffer, buffer + sizeof(buffer), value);
    const size_t length =
        (ec == std::errc{}) ? static_cast<size_t>(ptr - buffer) : static_cast<size_t>(0);
    if (ec == std::errc{} && !has_any_nameref() && is_valid_identifier(name) &&
        !is_dynamic_bash_scalar(name)) {
        if (!local_variable_stack.empty()) {
            const size_t frame = find_local_frame(name);
            if (frame < local_variable_stack.size()) {
                if (!writable(name)) {
                    return false;
                }
                auto& local_associative = local_associative_array_stack[frame];
                if (!local_associative.empty()) {
                    if (const auto it = local_associative.find(name);
                        it != local_associative.end()) {
                        it->second["0"].assign(buffer, length);
                        return true;
                    }
                }
                auto& local_arrays = local_array_stack[frame];
                if (!local_arrays.empty()) {
                    if (const auto it = local_arrays.find(name); it != local_arrays.end()) {
                        it->second[0].assign(buffer, length);
                        return true;
                    }
                }
                auto& scalar = local_variable_stack[frame][name];
                if (!scalar) {
                    scalar.emplace();
                }
                scalar->assign(buffer, length);
                if (name == "OPTIND" && value <= 1) {
                    (void)cjsh_env::set_shell_variable_value("GETOPTS_POS", "1");
                }
                const auto& exported = exported_locals_stack[frame];
                if (!exported.empty() &&
                    std::find(exported.begin(), exported.end(), name) != exported.end()) {
                    (void)cjsh_env::set_process_env(name.c_str(), scalar->c_str(), 1);
                }
                return true;
            }
        }
        if (!writable(name)) {
            return false;
        }
        if (shell) {
            auto& env_vars = cjsh_env::env_vars();
            if (const auto it = env_vars.find(name); it != env_vars.end()) {
                it->second.assign(buffer, length);
                if (name == "OPTIND" && value <= 1) {
                    (void)cjsh_env::set_shell_variable_value("GETOPTS_POS", "1");
                }
                if (name == "PIPESTATUS" || name == "_") {
                    cjsh_env::invalidate_special_var_cache();
                }
                cjsh_env::mirror_set_to_process_env(name, it->second);
                return true;
            }
            if (!global_associative_array_variables.empty()) {
                if (const auto it = global_associative_array_variables.find(name);
                    it != global_associative_array_variables.end()) {
                    it->second["0"].assign(buffer, length);
                    return true;
                }
            }
            if (!global_array_variables.empty()) {
                if (const auto it = global_array_variables.find(name);
                    it != global_array_variables.end()) {
                    it->second[0].assign(buffer, length);
                    return true;
                }
            }
            (void)global_declared_unset.erase(name);
            auto& slot = env_vars[name];
            slot.assign(buffer, length);
            if (name == "OPTIND" && value <= 1) {
                (void)cjsh_env::set_shell_variable_value("GETOPTS_POS", "1");
            }
            if (name == "PIPESTATUS" || name == "_") {
                cjsh_env::invalidate_special_var_cache();
            }
            cjsh_env::mirror_set_to_process_env(name, slot);
        }
        return true;
    }

    const std::string value_str =
        (ec == std::errc{}) ? std::string(buffer, length) : std::to_string(value);
    return assign_variable(name, value_str, false);
}

VariableManager::VariableLookup VariableManager::lookup_variable(const std::string& name,
                                                                 bool include_value) const {
    // a subscript such as A[$r], where r names A[$r], looks itself up again.
    struct DepthGuard {
        size_t& depth;
        explicit DepthGuard(size_t& value) : depth(++value) {
        }
        ~DepthGuard() {
            --depth;
        }
        DepthGuard(const DepthGuard&) = delete;
        DepthGuard& operator=(const DepthGuard&) = delete;
    } guard(lookup_depth_);
    if (lookup_depth_ > 64) {
        return {};
    }
    // LINENO is the line of the command that runs now, as POSIX requires.
    if (is_line_number(name)) {
        return {include_value ? std::to_string(ActiveLineScope::current_line()) : std::string{},
                true};
    }
    if (is_dynamic_bash_scalar(name)) {
        return {include_value ? *read_dynamic_bash_scalar(name) : std::string{}, true};
    }
    if (!has_any_nameref() && is_valid_identifier(name) && !is_dynamic_bash_array(name)) {
        for (size_t depth = local_variable_stack.size(); depth > 0; --depth) {
            const size_t frame = depth - 1;
            const auto& scalars = local_variable_stack[frame];
            if (!scalars.empty()) {
                if (const auto binding = scalars.find(name); binding != scalars.end()) {
                    const std::string* val = binding->second ? &*binding->second : nullptr;
                    return {include_value && val != nullptr ? *val : std::string{}, val != nullptr};
                }
            }
            const auto& associative = local_associative_array_stack[frame];
            if (!associative.empty()) {
                if (const auto binding = associative.find(name); binding != associative.end()) {
                    const std::string* val = binding->second.find("0");
                    return {include_value && val != nullptr ? *val : std::string{}, val != nullptr};
                }
            }
            const auto& arrays = local_array_stack[frame];
            if (!arrays.empty()) {
                if (const auto binding = arrays.find(name); binding != arrays.end()) {
                    const auto it = binding->second.find(0);
                    const std::string* val = it == binding->second.end() ? nullptr : &it->second;
                    return {include_value && val != nullptr ? *val : std::string{}, val != nullptr};
                }
            }
        }
        if (shell) {
            const auto& variables = cjsh_env::env_vars();
            if (const auto it = variables.find(name); it != variables.end()) {
                return {include_value ? it->second : std::string{}, true};
            }
        }
        if (!global_array_variables.empty()) {
            if (const auto* array = get_global_array(name)) {
                const auto it = array->find(0);
                const bool found = it != array->end();
                if (include_value || found) {
                    return {include_value && found ? it->second : std::string{}, found};
                }
            }
        }
        if (!global_associative_array_variables.empty()) {
            if (const auto* array = get_global_associative_array(name)) {
                const std::string* value = array->find("0");
                const bool found = value != nullptr;
                if (include_value || found) {
                    return {include_value && found ? *value : std::string{}, found};
                }
            }
        }
        const char* value = cjsh_env::process_env_may_have(name) ? getenv(name.c_str()) : nullptr;
        return {include_value && value != nullptr ? value : "", value != nullptr};
    }
    std::string resolved_storage;
    std::string_view var_view = name;
    if (has_any_nameref() || (!name.empty() && (is_ascii_space_char(name.front()) ||
                                                is_ascii_space_char(name.back())))) {
        resolved_storage = resolve_nameref_reference(name);
        var_view = resolved_storage;
    }
    std::string_view parsed_name;
    std::string_view parsed_index;
    bool has_index = false;
    const bool indexed =
        var_view.find('[') != std::string_view::npos &&
        parse_array_reference_view(var_view, parsed_name, parsed_index, has_index) && has_index;
    std::string key_storage;
    const std::string& key = [&]() -> const std::string& {
        if (indexed) {
            key_storage.assign(parsed_name);
            return key_storage;
        }
        if (var_view.data() == name.data() && var_view.size() == name.size()) {
            return name;
        }
        return resolved_storage;
    }();
    const bool join = indexed && is_array_join_index(parsed_index);

    auto value_result = [include_value](const std::string* value) -> VariableLookup {
        return {include_value && value != nullptr ? *value : std::string{}, value != nullptr};
    };
    auto indexed_value = [&](const IndexedArray& array) -> VariableLookup {
        if (join) {
            return {include_value ? join_array_values(array) : std::string{}, !array.empty()};
        }
        bool out_of_bounds = false;
        const auto index =
            indexed ? evaluate_array_index_expression(parsed_index, &array, &out_of_bounds)
                    : std::optional<long long>{0};
        if (!index) {
            if (out_of_bounds && include_value && !config::is_posix_mode()) {
                print_error({ErrorType::RUNTIME_ERROR, key, "bad array subscript", {}});
            }
            return {};
        }
        const auto it = array.find(*index);
        return value_result(it == array.end() ? nullptr : &it->second);
    };
    auto associative_value = [&](const AssociativeArray& array) -> VariableLookup {
        if (join) {
            return {include_value ? join_associative_values(array) : std::string{}, !array.empty()};
        }
        const std::string* value =
            array.find(indexed ? normalize_associative_key(parsed_index) : "0");
        if (value == nullptr && include_value && indexed && parsed_index == "''") {
            print_error({ErrorType::RUNTIME_ERROR, key, "bad array subscript", {}});
        }
        return value_result(value);
    };
    auto scalar_element = [&](VariableLookup result) -> VariableLookup {
        if (!result.is_set || join) {
            return result;
        }
        const auto index = evaluate_array_index_expression(parsed_index);
        return index && *index == 0 ? result : VariableLookup{};
    };

    const size_t frame = find_local_frame(key);
    if (frame < local_variable_stack.size()) {
        const auto& associative = local_associative_array_stack[frame];
        if (const auto binding = associative.find(key); binding != associative.end()) {
            return associative_value(binding->second);
        }
        const auto& arrays = local_array_stack[frame];
        if (const auto binding = arrays.find(key); binding != arrays.end()) {
            return indexed_value(binding->second);
        }
        const auto& scalars = local_variable_stack[frame];
        const auto binding = scalars.find(key);
        auto result = value_result(
            binding == scalars.end() || !binding->second ? nullptr : &*binding->second);
        return indexed ? scalar_element(std::move(result)) : result;
    }
    if (is_dynamic_bash_array(key)) {
        const auto dyn = read_dynamic_bash_array(key);
        IndexedArray tmp;
        for (size_t i = 0; i < dyn.size(); ++i) {
            tmp.emplace(static_cast<long long>(i), dyn[i]);
        }
        return indexed_value(tmp);
    }
    if (indexed) {
        if (const auto* array = get_global_associative_array(key)) {
            return associative_value(*array);
        }
        if (const auto* array = get_global_array(key)) {
            return indexed_value(*array);
        }
        return scalar_element(lookup_global_scalar(key, include_value));
    }

    if (parameter_utils::is_named_special_parameter_name(key)) {
        if (key != "!") {
            return {include_value ? get_special_variable(key) : std::string{}, true};
        }
        // $! has no value before the first background job.
        std::string pid = get_special_variable(key);
        const bool is_set = !pid.empty();
        return {std::move(pid), is_set};
    }

    if (!key.empty() && std::all_of(key.begin(), key.end(),
                                    [](unsigned char ch) { return std::isdigit(ch) != 0; })) {
        VariableLookup positional;
        // Parameter zero is the invocation name. Other numeric parameters have
        // one authoritative store, including after set/shift inside functions.
        if (key == "0") {
            positional = lookup_global_scalar(key, include_value);
        } else {
            int number = 0;
            if (numeric_utils::parse_int_strict(key, number) && number > 0 &&
                static_cast<size_t>(number - 1) < flags::get_positional_parameter_count()) {
                positional.is_set = true;
                if (include_value) {
                    positional.value =
                        flags::get_positional_parameter(static_cast<size_t>(number - 1));
                }
            }
        }
        if (!include_value || !positional.value.empty() || key.size() == 1) {
            return positional;
        }
    }

    // A value read of a global array without element zero stays empty; the existing
    // presence check can still fall through to an environment binding of the same name.
    if (const auto* array = get_global_array(key)) {
        auto result = indexed_value(*array);
        if (include_value || result.is_set) {
            return result;
        }
    }
    if (const auto* array = get_global_associative_array(key)) {
        auto result = associative_value(*array);
        if (include_value || result.is_set) {
            return result;
        }
    }
    return lookup_global_scalar(key, include_value);
}

std::string VariableManager::get_variable_value(const std::string& var_name) const {
    return lookup_variable(var_name, true).value;
}

std::optional<std::string> VariableManager::get_variable_if_set(const std::string& var_name) const {
    auto result = lookup_variable(var_name, true);
    if (!result.is_set) {
        return std::nullopt;
    }
    return std::move(result.value);
}

std::string VariableManager::get_indirect_value(const std::string& var_name) const {
    if (is_nameref(var_name)) {
        return get_nameref_target(var_name);
    }
    return get_variable_value(get_variable_value(var_name));
}

bool VariableManager::variable_is_set(const std::string& var_name) const {
    return lookup_variable(var_name, false).is_set;
}

VariableManager::ArrayLookup VariableManager::lookup_array_join(
    const std::string& reference) const {
    std::string resolved_name = resolve_nameref_reference(reference);
    if (resolved_name != reference) {
        return lookup_array_join(resolved_name);
    }
    ParsedArrayReference parsed;
    if (!parse_array_reference(reference, parsed) || !parsed.has_index ||
        !is_array_join_index(parsed.index)) {
        return {};
    }
    const std::string& name = parsed.name;
    if (is_local_variable(name)) {
        const auto* indexed = get_local_array(name);
        const auto* associative = get_local_associative_array(name);
        return {
            indexed, associative,
            indexed == nullptr && associative == nullptr && lookup_variable(name, false).is_set};
    }
    if (const IndexedArray* array = get_global_array(name); array != nullptr) {
        return {array, nullptr, false};
    }
    if (const AssociativeArray* array = get_global_associative_array(name); array != nullptr) {
        return {nullptr, array, false};
    }
    return {nullptr, nullptr, has_global_scalar_binding(name)};
}

std::optional<size_t> VariableManager::get_array_length(const std::string& var_name) const {
    ParsedArrayReference parsed;
    if (parse_array_reference(var_name, parsed) && parsed.has_index &&
        is_array_join_index(parsed.index) && is_dynamic_bash_array(parsed.name)) {
        return read_dynamic_bash_array(parsed.name).size();
    }
    const ArrayLookup array = lookup_array_join(var_name);
    if (array.indexed != nullptr) {
        return array.indexed->size();
    }
    if (array.associative != nullptr) {
        return array.associative->size();
    }
    if (array.has_scalar) {
        return 1;
    }
    return std::nullopt;
}

std::string VariableManager::get_array_keys(const std::string& var_name) const {
    ParsedArrayReference parsed;
    if (parse_array_reference(var_name, parsed) && parsed.has_index &&
        is_array_join_index(parsed.index) && is_dynamic_bash_array(parsed.name)) {
        const auto dyn = read_dynamic_bash_array(parsed.name);
        std::string keys;
        for (size_t i = 0; i < dyn.size(); ++i) {
            if (i > 0) {
                keys.push_back(' ');
            }
            keys += std::to_string(i);
        }
        return keys;
    }
    const ArrayLookup array = lookup_array_join(var_name);
    if (array.indexed != nullptr) {
        return join_array_keys(*array.indexed);
    }
    if (array.associative != nullptr) {
        return join_associative_keys(*array.associative);
    }
    return array.has_scalar ? "0" : "";
}

std::vector<std::string> VariableManager::get_variable_names() const {
    std::unordered_set<std::string> name_set;

    for (const auto& scope : local_variable_stack) {
        for (const auto& entry : scope) {
            (void)name_set.insert(entry.first);
        }
    }
    for (const auto& scope : local_array_stack) {
        for (const auto& entry : scope) {
            (void)name_set.insert(entry.first);
        }
    }
    for (const auto& scope : local_associative_array_stack) {
        for (const auto& entry : scope) {
            (void)name_set.insert(entry.first);
        }
    }
    for (const auto& scope : local_nameref_stack) {
        for (const auto& entry : scope) {
            (void)name_set.insert(entry.first);
        }
    }

    for (const auto& entry : global_array_variables) {
        (void)name_set.insert(entry.first);
    }
    for (const auto& entry : global_associative_array_variables) {
        (void)name_set.insert(entry.first);
    }
    for (const auto& entry : global_nameref_variables) {
        (void)name_set.insert(entry.first);
    }
    for (const auto& entry : global_declared_unset) {
        (void)name_set.insert(entry);
    }

    if (shell) {
        const auto& env_vars = cjsh_env::env_vars();
        for (const auto& entry : env_vars) {
            (void)name_set.insert(entry.first);
        }
    }

    std::vector<std::string> names;
    names.reserve(name_set.size());
    for (const auto& name : name_set) {
        names.push_back(name);
    }
    return names;
}

bool VariableManager::parse_array_reference_view(std::string_view target, std::string_view& name,
                                                 std::string_view& index, bool& has_index) {
    const std::string_view trimmed = trim_ascii_view(target);
    if (trimmed.empty()) {
        return false;
    }

    const size_t left_bracket = trimmed.find('[');
    if (left_bracket == std::string_view::npos) {
        if (!is_valid_identifier(trimmed)) {
            return false;
        }
        name = trimmed;
        index = {};
        has_index = false;
        return true;
    }

    if (trimmed.back() != ']') {
        return false;
    }

    const std::string_view candidate_name = trimmed.substr(0, left_bracket);
    if (!is_valid_identifier(candidate_name)) {
        return false;
    }

    const std::string_view candidate_index =
        trimmed.substr(left_bracket + 1, trimmed.size() - left_bracket - 2);
    if (candidate_index.empty()) {
        return false;
    }

    name = candidate_name;
    index = candidate_index;
    has_index = true;
    return true;
}

bool VariableManager::parse_array_reference(const std::string& target,
                                            ParsedArrayReference& parsed) const {
    std::string_view name;
    std::string_view index;
    bool has_index = false;
    if (!parse_array_reference_view(target, name, index, has_index)) {
        return false;
    }
    parsed.name.assign(name);
    if (has_index) {
        parsed.index.assign(index);
    } else {
        parsed.index.clear();
    }
    parsed.has_index = has_index;
    return true;
}

std::optional<long long> VariableManager::evaluate_array_index_expression(
    std::string_view expr, const IndexedArray* array, bool* out_of_bounds) const {
    const std::string_view trimmed = trim_ascii_view(expr);
    if (trimmed.empty()) {
        return 0;
    }
    if (is_array_join_index(trimmed)) {
        return std::nullopt;
    }

    if (trimmed[0] >= '0' && trimmed[0] <= '9' && (trimmed[0] != '0' || trimmed.size() == 1)) {
        long long value = 0;
        const char* begin = trimmed.data();
        const char* end = begin + trimmed.size();
        const auto parsed = std::from_chars(begin, end, value);
        if (parsed.ec == std::errc{} && parsed.ptr == end && value >= 0) {
            return value;
        }
    }

    if (is_valid_identifier(trimmed)) {
        const std::string var_name(trimmed);
        const auto lookup = find_plain_scalar_ptr(var_name);
        // The evaluator reports an unset name when set -u is on.
        if (lookup.resolved && lookup.value != nullptr) {
            const std::string_view raw = trim_ascii_view(*lookup.value);
            if (raw.empty()) {
                return 0;
            }
            long long value = 0;
            const char* begin = raw.data();
            const char* end = begin + raw.size();
            const auto parsed = std::from_chars(begin, end, value);
            if (parsed.ec == std::errc{} && parsed.ptr == end &&
                (raw[0] != '0' || raw.size() == 1)) {
                if (value < 0 && array != nullptr && !array->empty()) {
                    value = array->rbegin()->first + (value + 1);
                }
                if (value < 0) {
                    if (out_of_bounds != nullptr) {
                        *out_of_bounds = true;
                    }
                    return std::nullopt;
                }
                return value;
            }
        }
    }

    long long result = 0;
    if (auto* interpreter = shell ? shell->get_interpreter() : nullptr; interpreter != nullptr) {
        // The executor expands the subscripts of a command. A subscript that a value holds,
        // as in printf -v 'a[$((i))]', still needs its expansions.
        result =
            interpreter->evaluate_subscript(trimmed.find_first_of("$`") == std::string_view::npos
                                                ? std::string(trimmed)
                                                : interpreter->expand_subscript(trimmed, true));
    }
    if (result < 0 && array != nullptr && !array->empty()) {
        result = array->rbegin()->first + (result + 1);
    }
    if (result < 0) {
        if (out_of_bounds != nullptr) {
            *out_of_bounds = true;
        }
        return std::nullopt;
    }
    return result;
}

std::string VariableManager::join_array_values(const IndexedArray& array) const {
    if (array.empty()) {
        return "";
    }

    std::string joined;
    bool first = true;
    for (const auto& [_, value] : array) {
        if (!first) {
            joined.push_back(' ');
        }
        joined += value;
        first = false;
    }
    return joined;
}

std::string VariableManager::join_array_keys(const IndexedArray& array) const {
    if (array.empty()) {
        return "";
    }

    std::string joined;
    bool first = true;
    for (const auto& [index, _] : array) {
        if (!first) {
            joined.push_back(' ');
        }
        joined += std::to_string(index);
        first = false;
    }
    return joined;
}

std::string VariableManager::join_associative_values(const AssociativeArray& array) const {
    std::string joined;
    bool first = true;
    for (const auto& [_, value] : array.entries()) {
        if (!first) {
            joined.push_back(' ');
        }
        joined += value;
        first = false;
    }
    return joined;
}

std::string VariableManager::join_associative_keys(const AssociativeArray& array) const {
    std::string joined;
    for (const auto& [key, _] : array.entries()) {
        if (!joined.empty()) {
            joined.push_back(' ');
        }
        joined += key;
    }
    return joined;
}

size_t VariableManager::find_local_frame(const std::string& name) const {
    return find_local_frame(name, local_variable_stack.size());
}

// Search the frames below LIMIT.
size_t VariableManager::find_local_frame(const std::string& name, size_t limit) const {
    for (size_t depth = limit; depth > 0; --depth) {
        const size_t frame = depth - 1;
        if ((!local_variable_stack[frame].empty() &&
             local_variable_stack[frame].count(name) != 0) ||
            (!local_array_stack[frame].empty() && local_array_stack[frame].count(name) != 0) ||
            (!local_associative_array_stack[frame].empty() &&
             local_associative_array_stack[frame].count(name) != 0) ||
            (!local_nameref_stack[frame].empty() && local_nameref_stack[frame].count(name) != 0)) {
            return frame;
        }
    }
    return local_variable_stack.size();
}

namespace {
template <typename Map>
auto find_array_binding(Map& arrays, const std::string& name) {
    if (arrays.empty()) {
        return static_cast<decltype(&arrays.begin()->second)>(nullptr);
    }
    const auto it = arrays.find(name);
    return it == arrays.end() ? nullptr : &it->second;
}
}  // namespace

VariableManager::IndexedArray* VariableManager::get_local_array(const std::string& name) {
    const size_t frame = find_local_frame(name);
    return frame < local_array_stack.size() ? find_array_binding(local_array_stack[frame], name)
                                            : nullptr;
}

const VariableManager::IndexedArray* VariableManager::get_local_array(
    const std::string& name) const {
    const size_t frame = find_local_frame(name);
    return frame < local_array_stack.size() ? find_array_binding(local_array_stack[frame], name)
                                            : nullptr;
}

VariableManager::IndexedArray* VariableManager::get_global_array(const std::string& name) {
    return find_array_binding(global_array_variables, name);
}

const VariableManager::IndexedArray* VariableManager::get_global_array(
    const std::string& name) const {
    return find_array_binding(global_array_variables, name);
}

VariableManager::AssociativeArray* VariableManager::get_local_associative_array(
    const std::string& name) {
    const size_t frame = find_local_frame(name);
    return frame < local_associative_array_stack.size()
               ? find_array_binding(local_associative_array_stack[frame], name)
               : nullptr;
}

const VariableManager::AssociativeArray* VariableManager::get_local_associative_array(
    const std::string& name) const {
    const size_t frame = find_local_frame(name);
    return frame < local_associative_array_stack.size()
               ? find_array_binding(local_associative_array_stack[frame], name)
               : nullptr;
}

VariableManager::AssociativeArray* VariableManager::get_global_associative_array(
    const std::string& name) {
    return find_array_binding(global_associative_array_variables, name);
}

const VariableManager::AssociativeArray* VariableManager::get_global_associative_array(
    const std::string& name) const {
    return find_array_binding(global_associative_array_variables, name);
}

bool VariableManager::assign_scalar_value(const std::string& name, const std::string& value,
                                          bool append, bool local_scope) {
    const size_t frame = local_scope ? find_local_frame(name) : local_variable_stack.size();
    if (local_scope && frame == local_variable_stack.size()) {
        return false;
    }
    return assign_scalar_in_frame(name, value, append, frame);
}

bool VariableManager::assign_scalar_in_frame(const std::string& name, const std::string& value,
                                             bool append, size_t frame) {
    if (!writable(name)) {
        return false;
    }
    if (frame >= local_variable_stack.size() && is_assignable_dynamic_scalar(name)) {
        const std::string current = append ? *read_dynamic_bash_scalar(name) : std::string{};
        const std::string final_val = transform_assigned_value(name, frame, current, value, append);
        set_environment_variable(name, final_val);
        return true;
    }
    if (frame < local_variable_stack.size()) {
        auto& scalars = local_variable_stack[frame];
        if (const auto it = scalars.find(name); it != scalars.end()) {
            const std::string current = it->second ? *it->second : std::string{};
            it->second = transform_assigned_value(name, frame, current, value, append);
            if (name == "PATH") {
                cjsh_filesystem::reset_path_hash();
            }
            if (name == "OPTIND") {
                int parsed_optind = 0;
                if (!numeric_utils::parse_int_strict(*it->second, parsed_optind) ||
                    parsed_optind <= 1) {
                    (void)cjsh_env::set_shell_variable_value("GETOPTS_POS", "1");
                }
            }
            if (shell && shell->get_shell_option(ShellOption::Allexport)) {
                mark_local_as_exported(name);
            }
            const auto& exported = exported_locals_stack[frame];
            if (!exported.empty() &&
                std::find(exported.begin(), exported.end(), name) != exported.end()) {
                (void)cjsh_env::set_process_env(name.c_str(), it->second->c_str(), 1);
            }
            return true;
        }
        auto* local_associative = find_array_binding(local_associative_array_stack[frame], name);
        if (local_associative != nullptr) {
            auto& elem = (*local_associative)["0"];
            elem = transform_assigned_value(name, frame, elem, value, append);
            hide_exported_array(name, frame);
            return true;
        }

        auto* local_array = find_array_binding(local_array_stack[frame], name);
        if (local_array != nullptr) {
            auto& elem = (*local_array)[0];
            elem = transform_assigned_value(name, frame, elem, value, append);
            hide_exported_array(name, frame);
            return true;
        }

        auto& scalar = scalars[name];
        const std::string current = scalar ? *scalar : std::string{};
        scalar = transform_assigned_value(name, frame, current, value, append);
        if (name == "PATH") {
            cjsh_filesystem::reset_path_hash();
        }
        if (name == "OPTIND") {
            int parsed_optind = 0;
            if (!numeric_utils::parse_int_strict(*scalar, parsed_optind) || parsed_optind <= 1) {
                (void)cjsh_env::set_shell_variable_value("GETOPTS_POS", "1");
            }
        }
        const auto& exported = exported_locals_stack[frame];
        if (!exported.empty() &&
            std::find(exported.begin(), exported.end(), name) != exported.end()) {
            (void)cjsh_env::set_process_env(name.c_str(), scalar->c_str(), 1);
        }
        return true;
    }

    const size_t global_frame = local_variable_stack.size();
    (void)global_declared_unset.erase(name);
    if (shell) {
        auto& env_vars = cjsh_env::env_vars();
        if (const auto it = env_vars.find(name); it != env_vars.end()) {
            it->second = transform_assigned_value(name, global_frame, it->second, value, append);
            if (name == "PATH") {
                cjsh_filesystem::reset_path_hash();
            }
            if (name == "OPTIND") {
                int parsed_optind = 0;
                if (!numeric_utils::parse_int_strict(it->second, parsed_optind) ||
                    parsed_optind <= 1) {
                    (void)cjsh_env::set_shell_variable_value("GETOPTS_POS", "1");
                }
            }
            if (name == "PIPESTATUS" || name == "_") {
                cjsh_env::invalidate_special_var_cache();
            }
            cjsh_env::mirror_set_to_process_env(name, it->second);
            return true;
        }
    }

    AssociativeArray* global_associative = get_global_associative_array(name);
    if (global_associative != nullptr) {
        auto& elem = (*global_associative)["0"];
        elem = transform_assigned_value(name, global_frame, elem, value, append);
        return true;
    }

    IndexedArray* global_array = get_global_array(name);
    if (global_array != nullptr) {
        auto& elem = (*global_array)[0];
        elem = transform_assigned_value(name, global_frame, elem, value, append);
        return true;
    }

    const std::string current =
        has_global_scalar_binding(name) ? get_global_scalar_value(name) : std::string{};
    const std::string final_value =
        transform_assigned_value(name, global_frame, current, value, append);
    set_environment_variable(name, final_value);
    return true;
}

VariableManager::IndexedArray& VariableManager::prepare_indexed_array(const std::string& name,
                                                                      bool local_scope,
                                                                      bool keep_existing_values) {
    const size_t frame = local_scope ? find_local_frame(name) : local_variable_stack.size();
    auto& arrays = local_scope ? local_array_stack[frame] : global_array_variables;
    auto [array_it, inserted] = arrays.try_emplace(name);
    auto& target = array_it->second;

    if (!keep_existing_values) {
        target.clear();
    } else if (!inserted) {
        return target;
    }

    if (local_scope) {
        auto& scalars = local_variable_stack[frame];
        const auto scalar = scalars.find(name);
        if (scalar != scalars.end()) {
            if (keep_existing_values && scalar->second) {
                target.emplace(0, *scalar->second);
            }
            scalars.erase(scalar);
        }
        hide_exported_array(name, frame);
    } else if (!keep_existing_values || has_global_scalar_binding(name)) {
        if (keep_existing_values) {
            target.emplace(0, get_global_scalar_value(name));
        }
        replace_global_scalar_with_array(name);
    }
    return target;
}

bool VariableManager::assign_array_element_value(const std::string& name,
                                                 const std::string& index_expr,
                                                 const std::string& value, bool append,
                                                 bool local_scope) {
    if (!writable(name)) {
        return false;
    }
    if (local_scope && local_array_stack.empty()) {
        return false;
    }

    const auto bad_subscript = [&] {
        return std::runtime_error(name + "[" + index_expr + "]: bad array subscript");
    };
    if (name == "DIRSTACK" && is_dynamic_bash_array(name)) {
        // An assignment changes an existing entry. Only cd changes entry 0.
        const auto entries = read_dynamic_bash_array(name);
        const auto index = evaluate_array_index_expression(index_expr);
        if (index && *index > 0 && *index < static_cast<long long>(entries.size())) {
            auto& stack = shell->get_directory_stack();
            stack[stack.size() - static_cast<size_t>(*index)] = value;
        }
        return true;
    }
    const size_t frame = local_scope ? find_local_frame(name) : local_variable_stack.size();
    AssociativeArray* associative =
        local_scope ? get_local_associative_array(name) : get_global_associative_array(name);
    if (associative != nullptr) {
        std::string key = normalize_associative_key(index_expr);
        if (key.empty()) {
            throw bad_subscript();
        }
        auto& elem = (*associative)[key];
        elem = transform_assigned_value(name, frame, elem, value, append);
        hide_exported_array(name, frame);
        return true;
    }

    IndexedArray* array = local_scope ? get_local_array(name) : get_global_array(name);
    auto index = evaluate_array_index_expression(index_expr, array);
    if (!index.has_value()) {
        throw bad_subscript();
    }

    IndexedArray& target =
        array != nullptr ? *array : prepare_indexed_array(name, local_scope, true);
    auto& elem = target[*index];
    elem = transform_assigned_value(name, frame, elem, value, append);
    hide_exported_array(name, frame);
    return true;
}

VariableManager::VariableLookup VariableManager::lookup_global_scalar(const std::string& name,
                                                                      bool include_value) const {
    if (shell) {
        const auto& variables = cjsh_env::env_vars();
        const auto it = variables.find(name);
        if (it != variables.end()) {
            return {include_value ? it->second : std::string{}, true};
        }
    }
    // Raw getenv here: variable manager mirrors process env.
    const char* value = cjsh_env::process_env_may_have(name) ? getenv(name.c_str()) : nullptr;
    return {include_value && value != nullptr ? value : "", value != nullptr};
}

bool VariableManager::has_global_scalar_binding(const std::string& name) const {
    return lookup_global_scalar(name, false).is_set;
}

std::string VariableManager::get_global_scalar_value(const std::string& name) const {
    return lookup_global_scalar(name, true).value;
}

void VariableManager::remove_global_scalar_binding(const std::string& name) {
    if (shell) {
        auto& env_vars = cjsh_env::env_vars();
        (void)env_vars.erase(name);
        if (name == "PIPESTATUS" || name == "_") {
            cjsh_env::invalidate_special_var_cache();
        }
    }

    cjsh_env::mirror_unset_from_process_env(name);
}

void VariableManager::replace_global_scalar_with_array(const std::string& name) {
    // The check of the name set comes first. PIPESTATUS takes this path after each command.
    const bool exported = cjsh_env::is_marked_exported(name) ||
                          (cjsh_env::process_env_may_have(name) && getenv(name.c_str()) != nullptr);
    remove_global_scalar_binding(name);
    if (exported) {
        cjsh_env::mark_exported(name);
    }
}

std::string VariableManager::normalize_associative_key(std::string_view key) const {
    // The executor quotes a key after it expands the key.
    if (key.size() >= 2 && key.front() == '\'' && key.back() == '\'') {
        std::string literal;
        literal.reserve(key.size() - 2);
        size_t i = 1;
        for (; i + 1 < key.size(); ++i) {
            if (key[i] != '\'') {
                literal += key[i];
            } else if (key.compare(i, 4, "'\\''") == 0) {
                literal += '\'';
                i += 3;
            } else {
                break;
            }
        }
        if (i + 1 == key.size()) {
            return literal;
        }
    }
    auto* interpreter = shell ? shell->get_interpreter() : nullptr;
    return interpreter == nullptr || key.find_first_of("$`\\\"'~") == std::string_view::npos
               ? std::string(key)
               : interpreter->expand_subscript(key, false);
}

std::string VariableManager::resolve_nameref_reference(const std::string& reference,
                                                       bool* circular) const {
    if (config::is_posix_mode()) {
        return reference;
    }
    const bool no_namerefs = global_nameref_variables.empty() &&
                             std::all_of(local_nameref_stack.begin(), local_nameref_stack.end(),
                                         [](const auto& refs) { return refs.empty(); });
    if (no_namerefs && !reference.empty() &&
        std::isspace(static_cast<unsigned char>(reference.front())) == 0 &&
        std::isspace(static_cast<unsigned char>(reference.back())) == 0) {
        return reference;
    }
    std::string current = trim_whitespace(reference);
    if (no_namerefs) {
        return current;
    }
    std::unordered_set<std::string> visited;
    std::string original = current;

    for (size_t depth = 0; depth < 64; ++depth) {
        ParsedArrayReference parsed;
        if (!parse_array_reference(current, parsed) || !is_nameref(parsed.name)) {
            return current;
        }
        if (!visited.insert(parsed.name).second) {
            break;
        }

        std::string target = get_nameref_target(parsed.name);
        if (target.empty()) {
            return current;
        }
        // only the nameref's own text is expanded here, never a subscript that an
        // earlier expansion produced from data.
        const size_t open = target.find('[');
        if (open != std::string::npos && target.find_first_of("$`", open) != std::string::npos &&
            shell && shell->get_interpreter() != nullptr) {
            // A subscript can read its own nameref.
            if (!expanding_namerefs_.insert(parsed.name).second) {
                break;
            }
            struct ExpansionScope {
                std::unordered_set<std::string>& names;
                const std::string& name;
                ~ExpansionScope() {
                    names.erase(name);
                }
            } scope{expanding_namerefs_, parsed.name};
            const std::string name = target.substr(0, open);
            const auto& arrays = is_local_variable(name) ? get_local_associative_array(name)
                                                         : get_global_associative_array(name);
            auto* interpreter = shell->get_interpreter();
            if (arrays != nullptr) {
                std::string index = target.substr(open + 1, target.size() - open - 2);
                if (index.size() >= 2 && index.front() == '"' && index.back() == '"') {
                    index = index.substr(1, index.size() - 2);
                }
                if (index.size() < 2 || index.front() != '\'' || index.back() != '\'') {
                    target = name + '[' +
                             cjsh_env::quote_shell_value(interpreter->expand_substitutions(index)) +
                             ']';
                }
            } else {
                const std::string suffix = interpreter->expand_substitutions(target.substr(open));
                target.resize(open);
                target += suffix;
            }
        }
        if (parsed.has_index && target.find('[') != std::string::npos) {
            return '[' + target;  // As in Bash, an index after array[0] is not valid.
        }
        if (parsed.has_index) {
            target += '[' + parsed.index + ']';
        }
        current = std::move(target);
    }
    // a cycle, or a chain too long to follow: use the name itself, as bash does after
    // its warning. returning a name inside the chain would make callers resolve again.
    print_error({ErrorType::RUNTIME_ERROR,
                 ErrorSeverity::WARNING,
                 "nameref",
                 original + ": circular name reference",
                 {}});
    if (circular != nullptr) {
        *circular = true;
    }
    return original;
}

std::string VariableManager::get_special_variable(const std::string& var_name) const {
    return parameter_utils::get_special_parameter_value(var_name);
}
