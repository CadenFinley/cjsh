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

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstdlib>
#include <exception>
#include <limits>
#include <optional>
#include <random>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_set>
#include <utility>
#include <vector>

#include "arithmetic_evaluator.h"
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

void assign_string_value(std::string& target, const std::string& value, bool append) {
    if (append) {
        target += value;
    } else {
        target = value;
    }
}

}  // namespace

void VariableManager::push_scope() {
    local_variable_stack.push_back(std::move(recycled_local_scalars_));
    recycled_local_scalars_.clear();
    (void)local_array_stack.emplace_back();
    (void)local_associative_array_stack.emplace_back();
    (void)local_nameref_stack.emplace_back();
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
    if (!local_readonly_stack.empty()) {
        for (const auto& name : local_readonly_stack.back()) {
            readonly_manager_clear(name);
        }
        local_readonly_stack.pop_back();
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
    if (!readonly_manager_is_declared(name)) {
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
            auto& slot = local_variable_stack[top][name];
            slot = value;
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
    if (shell) {
        auto& env_vars = cjsh_env::env_vars();
        env_vars[name] = value;
        if (name == "PIPESTATUS" || name == "_") {
            cjsh_env::invalidate_special_var_cache();
        }
        cjsh_env::mirror_set_to_process_env(name, value);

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
    std::string resolved_target = resolve_nameref_reference(target);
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
        global_array_variables.empty()) {
        auto& env_vars = cjsh_env::env_vars();
        const auto it = env_vars.find(target);
        if (it != env_vars.end()) {
            it->second.append(suffix);
            cjsh_env::mirror_set_to_process_env(target, it->second);
            return true;
        }
    }
    std::string resolved_target = resolve_nameref_reference(target);
    ParsedArrayReference parsed;
    if (!parse_array_reference(resolved_target, parsed) || parsed.has_index || !shell ||
        is_local_variable(parsed.name) || get_global_associative_array(parsed.name) != nullptr ||
        get_global_array(parsed.name) != nullptr || !has_global_scalar_binding(parsed.name)) {
        return assign_variable(target, std::string(suffix), true);
    }
    auto& value = cjsh_env::env_vars()[parsed.name];
    value.append(suffix);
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
    std::string resolved_target = resolve_nameref_reference(target);
    ParsedArrayReference parsed;
    if (!parse_array_reference(resolved_target, parsed)) {
        return false;
    }

    if (parsed.has_index) {
        return assign_array_element_value(parsed.name, parsed.index, value, append, false);
    }

    return assign_scalar_value(parsed.name, value, append, false);
}

bool VariableManager::assign_array_literal(const std::string& name,
                                           const std::vector<std::string>& words, bool append) {
    return assign_array_literal_impl(name, words, append, false);
}

bool VariableManager::assign_global_array_literal(const std::string& name,
                                                  const std::vector<std::string>& words,
                                                  bool append) {
    return assign_array_literal_impl(name, words, append, true);
}

bool VariableManager::assign_array_literal_impl(const std::string& name,
                                                const std::vector<std::string>& words, bool append,
                                                bool force_global) {
    std::string resolved_name = resolve_nameref_reference(name);
    if (resolved_name != name) {
        return assign_array_literal_impl(resolved_name, words, append, force_global);
    }
    if (!writable(name)) {
        return false;
    }
    if (!is_valid_identifier(name)) {
        return false;
    }
    if (force_global ? get_global_associative_array(name) != nullptr : is_associative_array(name)) {
        return assign_associative_literal_impl(name, words, append, force_global);
    }

    const bool local_scope = !force_global && is_local_variable(name);
    return assign_array_words(prepare_indexed_array(name, local_scope, append), words, append);
}

bool VariableManager::assign_associative_literal(const std::string& name,
                                                 const std::vector<std::string>& words,
                                                 bool append) {
    return assign_associative_literal_impl(name, words, append, false);
}

bool VariableManager::assign_global_associative_literal(const std::string& name,
                                                        const std::vector<std::string>& words,
                                                        bool append) {
    return assign_associative_literal_impl(name, words, append, true);
}

bool VariableManager::assign_associative_literal_impl(const std::string& name,
                                                      const std::vector<std::string>& words,
                                                      bool append, bool force_global) {
    std::string resolved_name = resolve_nameref_reference(name);
    if (resolved_name != name) {
        return assign_associative_literal_impl(resolved_name, words, append, force_global);
    }
    if (!writable(name)) {
        return false;
    }
    if (!is_valid_identifier(name)) {
        return false;
    }

    const size_t frame = force_global ? local_variable_stack.size() : find_local_frame(name);
    AssociativeArray* target_array = nullptr;
    if (frame < local_variable_stack.size()) {
        auto& arrays = local_associative_array_stack[frame];
        auto [array_it, inserted] = arrays.emplace(name, AssociativeArray{});
        target_array = &array_it->second;
        auto& scalars = local_variable_stack[frame];
        auto scalar_it = scalars.find(name);
        if (append && inserted && scalar_it != scalars.end() && scalar_it->second) {
            (*target_array)["0"] = *scalar_it->second;
        }
        if (!append) {
            target_array->clear();
        }
        (void)scalars.erase(name);
        (void)local_array_stack[frame].erase(name);
        (void)local_nameref_stack[frame].erase(name);
    } else {
        auto [array_it, inserted] =
            global_associative_array_variables.emplace(name, AssociativeArray{});
        target_array = &array_it->second;
        if (append && inserted && has_global_scalar_binding(name)) {
            (*target_array)["0"] = get_global_scalar_value(name);
        }
        if (!append) {
            target_array->clear();
        }
        remove_global_scalar_binding(name);
        (void)global_array_variables.erase(name);
        (void)global_nameref_variables.erase(name);
    }
    return target_array != nullptr && assign_associative_words(*target_array, words);
}

bool VariableManager::assign_associative_words(AssociativeArray& target_array,
                                               const std::vector<std::string>& words) {
    for (size_t idx = 0; idx < words.size(); ++idx) {
        const std::string& word = words[idx];
        bool element_append = false;
        std::string key;
        std::string value;
        bool has_keyed_syntax = false;

        if (!word.empty() && word.front() == '[') {
            size_t close_bracket = word.find(']');
            if (close_bracket != std::string::npos && close_bracket > 1) {
                if (close_bracket + 1 < word.size() && word[close_bracket + 1] == '=') {
                    key = word.substr(1, close_bracket - 1);
                    value = word.substr(close_bracket + 2);
                    has_keyed_syntax = true;
                } else if (close_bracket + 2 < word.size() && word[close_bracket + 1] == '+' &&
                           word[close_bracket + 2] == '=') {
                    element_append = true;
                    key = word.substr(1, close_bracket - 1);
                    value = word.substr(close_bracket + 3);
                    has_keyed_syntax = true;
                }
            }
        }

        if (!has_keyed_syntax) {
            // Bash 5.1+: unkeyed associative literals pair consecutive (key, value) tokens.
            key = word;
            if (idx + 1 < words.size()) {
                value = words[++idx];
            } else {
                value.clear();
            }
        }
        if (key.empty()) {
            return false;
        }
        assign_string_value(target_array[key], value, element_append);
    }
    return true;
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

    IndexedArray& target = prepare_indexed_array(name, local_scope, false);
    for (size_t i = 0; i < elements.size(); ++i) {
        target[static_cast<long long>(i)] = elements[i];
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
            }
            (void)local_nameref_stack[frame].erase(name);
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
        }
        (void)local_nameref_stack[frame].erase(name);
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
            remove_global_scalar_binding(name);
        }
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
        remove_global_scalar_binding(name);
    }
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
        local_nameref_stack.back()[name] = normalized_target;
        (void)local_variable_stack.back().erase(name);
        (void)local_array_stack.back().erase(name);
        (void)local_associative_array_stack.back().erase(name);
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
        return local_nameref_stack[frame].erase(name) > 0;
    }
    return global_nameref_variables.erase(name) > 0;
}

bool VariableManager::is_indexed_array(const std::string& name) const {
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
        entries.assign(associative->begin(), associative->end());
    }
    return entries;
}

std::vector<std::string> VariableManager::get_indexed_array_slice(const std::string& name,
                                                                  long long start,
                                                                  long long count) const {
    std::string resolved = resolve_nameref_reference(name);
    const std::string& array_name = resolved.empty() ? name : resolved;
    std::vector<std::string> values;

    const IndexedArray* indexed =
        is_local_variable(array_name) ? get_local_array(array_name) : get_global_array(array_name);
    if (indexed == nullptr || indexed->empty()) {
        return values;
    }
    if (start < 0) {
        start += indexed->rbegin()->first + 1;
        if (start < 0) {
            return values;
        }
    }
    for (auto it = indexed->lower_bound(start); it != indexed->end() && count > 0; ++it, --count) {
        values.push_back(it->second);
    }
    return values;
}

bool VariableManager::assign_array_words(IndexedArray& target_array,
                                         const std::vector<std::string>& words, bool append) {
    // the next implicit index. after the maximum index there is none, as in bash.
    long long cursor = 0;
    bool cursor_exhausted = false;
    const auto advance_after = [&](long long index) {
        cursor_exhausted = index == std::numeric_limits<long long>::max();
        cursor = cursor_exhausted ? index : index + 1;
    };
    if (append && !target_array.empty()) {
        advance_after(target_array.rbegin()->first);
    }

    for (const std::string& word : words) {
        bool explicit_element = false;
        bool element_append = false;
        std::string index_expr;
        std::string element_value;

        if (word.size() >= 4 && word.front() == '[') {
            size_t close_bracket = word.find(']');
            if (close_bracket != std::string::npos && close_bracket > 1) {
                if (close_bracket + 1 < word.size() && word[close_bracket + 1] == '=') {
                    explicit_element = true;
                    index_expr = word.substr(1, close_bracket - 1);
                    element_value = word.substr(close_bracket + 2);
                } else if (close_bracket + 2 < word.size() && word[close_bracket + 1] == '+' &&
                           word[close_bracket + 2] == '=') {
                    explicit_element = true;
                    element_append = true;
                    index_expr = word.substr(1, close_bracket - 1);
                    element_value = word.substr(close_bracket + 3);
                }
            }
        }

        if (explicit_element) {
            if (is_array_join_index(index_expr)) {
                return false;
            }

            auto index = evaluate_array_index_expression(index_expr, &target_array);
            if (!index.has_value()) {
                return false;
            }

            if (element_append) {
                target_array[*index] += element_value;
            } else {
                target_array[*index] = element_value;
            }
            advance_after(*index);
            continue;
        }

        if (cursor_exhausted) {
            return false;
        }
        target_array[cursor] = word;
        advance_after(cursor);
    }

    return true;
}

bool VariableManager::is_local_variable(const std::string& name) const {
    return find_local_frame(name) < local_variable_stack.size();
}

bool VariableManager::is_current_local_variable(const std::string& name) const {
    return !local_variable_stack.empty() &&
           find_local_frame(name) == local_variable_stack.size() - 1;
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
    auto& saved = saved_env_stack[frame];
    const auto binding = std::find_if(saved.begin(), saved.end(),
                                      [&](const auto& entry) { return entry.first == name; });
    if (binding != saved.end()) {
        if (binding->second) {
            (void)cjsh_env::set_process_env(name.c_str(), binding->second->c_str(), 1);
        } else {
            (void)unsetenv(name.c_str());
        }
        saved.erase(binding);
        auto& exported = exported_locals_stack[frame];
        exported.erase(std::remove(exported.begin(), exported.end(), name), exported.end());
    }
    (void)local_array_stack[frame].erase(name);
    (void)local_associative_array_stack[frame].erase(name);
    (void)local_nameref_stack[frame].erase(name);
    return true;
}

bool VariableManager::unset_variable(const std::string& target) {
    std::string resolved_target = resolve_nameref_reference(target);
    if (resolved_target != target) {
        return unset_variable(resolved_target);
    }
    ParsedArrayReference parsed;
    if (!parse_array_reference(target, parsed) || !writable(parsed.name, "unset")) {
        return false;
    }

    const bool local_scope = is_local_variable(parsed.name);

    if (parsed.has_index) {
        if (is_array_join_index(parsed.index)) {
            if (local_scope) {
                bool removed = unset_local_variable(parsed.name);
                return removed;
            }

            bool removed = false;
            if (global_array_variables.erase(parsed.name) > 0) {
                removed = true;
            }
            if (global_associative_array_variables.erase(parsed.name) > 0) {
                removed = true;
            }
            if (has_global_scalar_binding(parsed.name)) {
                remove_global_scalar_binding(parsed.name);
                removed = true;
            }
            return removed;
        }

        AssociativeArray* associative = local_scope ? get_local_associative_array(parsed.name)
                                                    : get_global_associative_array(parsed.name);
        if (associative != nullptr) {
            return associative->erase(normalize_associative_key(parsed.index)) > 0;
        }
        IndexedArray* array =
            local_scope ? get_local_array(parsed.name) : get_global_array(parsed.name);
        const auto index = evaluate_array_index_expression(parsed.index, array);
        return array != nullptr && index && array->erase(*index) > 0;
    }

    if (local_scope) {
        return unset_local_variable(parsed.name);
    }

    bool removed = false;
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
    return removed;
}

void VariableManager::mark_local_as_exported(const std::string& name) {
    const size_t frame = find_local_frame(name);
    if (frame == local_variable_stack.size()) {
        return;
    }
    auto& exported = exported_locals_stack[frame];
    if (std::find(exported.begin(), exported.end(), name) != exported.end()) {
        return;
    }
    // Raw getenv here: variable manager mirrors process env.
    const char* old_value = getenv(name.c_str());
    (void)saved_env_stack[frame].emplace_back(
        name, old_value == nullptr ? std::nullopt : std::optional<std::string>{old_value});
    exported.push_back(name);
}

bool VariableManager::in_function_scope() const {
    return !local_variable_stack.empty();
}

VariableManager::ScalarLookupView VariableManager::find_plain_scalar_ptr(
    const std::string& name) const {
    if (name == "LINENO" || (name == "RANDOM" && config::is_bash_mode()) || has_any_nameref()) {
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
                const auto it = binding->second.find("0");
                return {it == binding->second.end() ? nullptr : &it->second, true};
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
            const auto it = array->find("0");
            if (it != array->end()) {
                return {&it->second, true};
            }
            return {};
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
    if (ec == std::errc{} && !has_any_nameref() && is_valid_identifier(name)) {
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
            auto& slot = env_vars[name];
            slot.assign(buffer, length);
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
    if (name == "LINENO") {
        return {include_value ? std::to_string(ActiveLineScope::current_line()) : std::string{},
                true};
    }
    if (!has_any_nameref() && is_valid_identifier(name) &&
        !(name == "RANDOM" && config::is_bash_mode())) {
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
                    const auto it = binding->second.find("0");
                    const std::string* val = it == binding->second.end() ? nullptr : &it->second;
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
                const auto it = array->find("0");
                const bool found = it != array->end();
                if (include_value || found) {
                    return {include_value && found ? it->second : std::string{}, found};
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
        const auto index = indexed ? evaluate_array_index_expression(parsed_index, &array)
                                   : std::optional<long long>{0};
        if (!index) {
            return {};
        }
        const auto it = array.find(*index);
        return value_result(it == array.end() ? nullptr : &it->second);
    };
    auto associative_value = [&](const AssociativeArray& array) -> VariableLookup {
        if (join) {
            return {include_value ? join_associative_values(array) : std::string{}, !array.empty()};
        }
        const auto it = array.find(indexed ? normalize_associative_key(parsed_index) : "0");
        return value_result(it == array.end() ? nullptr : &it->second);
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
        return {include_value ? get_special_variable(key) : std::string{}, true};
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
    std::string_view expr, const IndexedArray* array) const {
    const std::string_view trimmed = trim_ascii_view(expr);
    if (trimmed.empty() || is_array_join_index(trimmed)) {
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
        if (lookup.resolved) {
            if (lookup.value == nullptr || lookup.value->empty()) {
                return 0;
            }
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
                return value < 0 ? std::nullopt : std::optional<long long>(value);
            }
        }
    }

    auto read_var = [](void* context, std::string_view name_view) -> long long {
        const auto* self = static_cast<const VariableManager*>(context);
        const std::string name(name_view);
        std::string fallback_storage;
        std::string_view val_view;
        if (is_valid_identifier(name_view)) {
            const auto lookup = self->find_plain_scalar_ptr(name);
            if (lookup.resolved) {
                if (lookup.value == nullptr || lookup.value->empty()) {
                    return 0;
                }
                val_view = *lookup.value;
            } else {
                fallback_storage = self->get_variable_value(name);
                val_view = fallback_storage;
            }
        } else {
            fallback_storage = self->get_variable_value(name);
            val_view = fallback_storage;
        }
        val_view = trim_ascii_view(val_view);
        if (val_view.empty()) {
            return 0;
        }
        long long value = 0;
        const char* begin = val_view.data();
        const char* end = begin + val_view.size();
        const auto parsed = std::from_chars(begin, end, value);
        if (parsed.ec == std::errc{} && parsed.ptr == end) {
            return value;
        }
        try {
            return std::stoll(std::string(val_view));
        } catch (const std::exception&) {
            return 0;
        }
    };
    auto write_var = [](void* context, std::string_view name_view, long long value) {
        auto* self = static_cast<VariableManager*>(context);
        const std::string name(name_view);
        if (!self->writable(name, "arithmetic")) {
            throw std::runtime_error("parameter expansion error: " + name + ": readonly variable");
        }
        (void)self->assign_numeric_variable(name, value);
    };

    ArithmeticEvaluator evaluator(const_cast<VariableManager*>(this), read_var, write_var);
    try {
        long long result = evaluator.evaluate(trimmed);
        if (result < 0 && array != nullptr && !array->empty()) {
            result = array->rbegin()->first + (result + 1);
        }
        return result < 0 ? std::nullopt : std::optional<long long>(result);
    } catch (const std::exception&) {
        return std::nullopt;
    }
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
    for (const auto& [_, value] : array) {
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
    for (const auto& [key, _] : array) {
        if (!joined.empty()) {
            joined.push_back(' ');
        }
        joined += key;
    }
    return joined;
}

size_t VariableManager::find_local_frame(const std::string& name) const {
    for (size_t depth = local_variable_stack.size(); depth > 0; --depth) {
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
    if (frame < local_variable_stack.size()) {
        auto& scalars = local_variable_stack[frame];
        if (const auto it = scalars.find(name); it != scalars.end()) {
            if (!it->second) {
                it->second.emplace();
            }
            assign_string_value(*it->second, value, append);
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
            assign_string_value((*local_associative)["0"], value, append);
            return true;
        }

        auto* local_array = find_array_binding(local_array_stack[frame], name);
        if (local_array != nullptr) {
            assign_string_value((*local_array)[0], value, append);
            return true;
        }

        auto& scalar = scalars[name];
        if (!scalar) {
            scalar.emplace();
        }
        assign_string_value(*scalar, value, append);
        const auto& exported = exported_locals_stack[frame];
        if (!exported.empty() &&
            std::find(exported.begin(), exported.end(), name) != exported.end()) {
            (void)cjsh_env::set_process_env(name.c_str(), scalar->c_str(), 1);
        }
        return true;
    }

    if (shell) {
        auto& env_vars = cjsh_env::env_vars();
        if (const auto it = env_vars.find(name); it != env_vars.end()) {
            assign_string_value(it->second, value, append);
            if (name == "PIPESTATUS" || name == "_") {
                cjsh_env::invalidate_special_var_cache();
            }
            cjsh_env::mirror_set_to_process_env(name, it->second);
            return true;
        }
    }

    AssociativeArray* global_associative = get_global_associative_array(name);
    if (global_associative != nullptr) {
        assign_string_value((*global_associative)["0"], value, append);
        return true;
    }

    IndexedArray* global_array = get_global_array(name);
    if (global_array != nullptr) {
        assign_string_value((*global_array)[0], value, append);
        return true;
    }

    if (append && has_global_scalar_binding(name)) {
        std::string current_value = get_global_scalar_value(name);
        set_environment_variable(name, current_value + value);
        return true;
    }

    set_environment_variable(name, value);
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
    } else if (!keep_existing_values || has_global_scalar_binding(name)) {
        if (keep_existing_values) {
            target.emplace(0, get_global_scalar_value(name));
        }
        remove_global_scalar_binding(name);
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
    if (is_array_join_index(index_expr) || (local_scope && local_array_stack.empty())) {
        return false;
    }

    AssociativeArray* associative =
        local_scope ? get_local_associative_array(name) : get_global_associative_array(name);
    if (associative != nullptr) {
        std::string key = normalize_associative_key(index_expr);
        if (key.empty()) {
            return false;
        }
        assign_string_value((*associative)[key], value, append);
        return true;
    }

    IndexedArray* array = local_scope ? get_local_array(name) : get_global_array(name);
    auto index = evaluate_array_index_expression(index_expr, array);
    if (!index.has_value()) {
        return false;
    }

    IndexedArray& target =
        array != nullptr ? *array : prepare_indexed_array(name, local_scope, true);
    assign_string_value(target[*index], value, append);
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
    if (!value && name == "RANDOM" && config::is_bash_mode()) {
        if (!include_value) {
            return {{}, true};
        }
        static thread_local std::random_device random;
        return {std::to_string(random() & 32767U), true};
    }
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

std::string VariableManager::normalize_associative_key(std::string_view key) const {
    std::string_view normalized = trim_ascii_view(key);
    if (normalized.empty()) {
        return {};
    }
    const char first = normalized.front();
    if (first != '\'' && first != '"' && first != '$') {
        return std::string(normalized);
    }
    if (normalized.size() >= 2 && first == '\'' && normalized.back() == '\'') {
        std::string literal;
        literal.reserve(normalized.size() - 2);
        for (size_t i = 1; i + 1 < normalized.size(); ++i) {
            if (normalized.compare(i, 4, "'\\''") == 0) {
                literal += '\'';
                i += 3;
            } else {
                literal += normalized[i];
            }
        }
        return literal;
    }
    if (normalized.size() >= 2 && first == '"' && normalized.back() == '"') {
        normalized = normalized.substr(1, normalized.size() - 2);
    }
    if (normalized.size() >= 3 && normalized.front() == '$' && normalized[1] == '{' &&
        normalized.back() == '}') {
        return get_variable_value(std::string(normalized.substr(2, normalized.size() - 3)));
    }
    if (normalized.size() >= 2 && normalized.front() == '$' &&
        is_valid_identifier(normalized.substr(1))) {
        return get_variable_value(std::string(normalized.substr(1)));
    }
    return std::string(normalized);
}

std::string VariableManager::resolve_nameref_reference(const std::string& reference) const {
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
        if (parsed.has_index && target.find('[') == std::string::npos) {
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
    return original;
}

std::string VariableManager::get_special_variable(const std::string& var_name) const {
    return parameter_utils::get_special_parameter_value(var_name);
}
