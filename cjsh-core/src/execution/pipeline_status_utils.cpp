/*
  pipeline_status_utils.cpp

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

#include "pipeline_status_utils.h"

#include <charconv>
#include <cstddef>
#include <cstdint>
#include <string>
#include <system_error>
#include <vector>

#include "exec.h"
#include "interpreter.h"
#include "shell.h"
#include "shell_dialect.h"
#include "shell_env.h"

namespace {

int current_status = 0;

std::string build_status_string(const std::vector<int>& statuses) {
    if (statuses.size() == 1) {
        char buf[16];
        const auto [ptr, ec] = std::to_chars(buf, buf + sizeof(buf), statuses[0]);
        return ec == std::errc{} ? std::string(buf, static_cast<size_t>(ptr - buf))
                                 : std::to_string(statuses[0]);
    }
    std::string out;
    out.reserve(statuses.size() * 4);
    char buf[16];
    for (size_t i = 0; i < statuses.size(); ++i) {
        if (i != 0) {
            out.push_back(' ');
        }
        const auto [ptr, ec] = std::to_chars(buf, buf + sizeof(buf), statuses[i]);
        if (ec == std::errc{}) {
            out.append(buf, static_cast<size_t>(ptr - buf));
        } else {
            out += std::to_string(statuses[i]);
        }
    }
    return out;
}

}  // namespace

namespace pipeline_status_utils {

int last_status() {
    return current_status;
}

void set_last_status_env(int status_code) {
    current_status = status_code;
}

ScopedStatus::ScopedStatus() {
    if (!cjsh_env::shell_variable_is_set("PIPESTATUS")) {
        return;
    }
    if (shell && shell->executor) {
        pipeline = shell->executor->get_last_pipeline_statuses();
    }
    scalar = config::is_bash_mode() ? build_status_string(pipeline)
                                    : cjsh_env::get_shell_variable_value("PIPESTATUS");
}

ScopedStatus::~ScopedStatus() {
    restore();
}

void ScopedStatus::restore() const {
    set_last_status_env(code);
    if (shell && shell->executor && !pipeline.empty()) {
        shell->executor->set_last_pipeline_statuses(pipeline);
    }
    if (config::is_bash_mode() && shell && shell->get_interpreter()) {
        shell->get_interpreter()->get_variable_manager().set_pipeline_status_array(pipeline);
    } else if (scalar) {
        (void)cjsh_env::set_shell_variable_value("PIPESTATUS", *scalar);
    } else {
        (void)cjsh_env::unset_shell_variable_value("PIPESTATUS");
    }
}

void apply_execution_status_env(int status_code, Exec* executor) {
    set_last_status_env(status_code);
    static const std::string pipestatus_name = "PIPESTATUS";
    static const Exec* cached_executor = nullptr;
    static std::uint64_t cached_seq = 0;
    static std::uint64_t cached_epoch = 0;
    static std::string* cached_slot = nullptr;

    if (config::is_bash_mode() && shell && shell->get_interpreter()) {
        cached_slot = nullptr;
        auto& variables = shell->get_interpreter()->get_variable_manager();
        if (executor) {
            variables.set_pipeline_status_array(executor->get_last_pipeline_statuses());
        } else {
            variables.set_pipeline_status_array({});
        }
        return;
    }

    if (!executor || executor->get_last_pipeline_statuses().empty()) {
        cached_executor = nullptr;
        cached_slot = nullptr;
        auto& variables = cjsh_env::env_vars();
        if (variables.find(pipestatus_name) != variables.end() ||
            cjsh_env::process_env_may_have(pipestatus_name)) {
            (void)cjsh_env::unset_shell_variable_value(pipestatus_name);
        }
        return;
    }

    const std::uint64_t epoch = cjsh_env::special_var_epoch();
    const std::uint64_t seq = executor->get_pipeline_status_seq();
    if (cached_slot != nullptr && cached_epoch == epoch && cached_executor == executor &&
        cached_seq == seq && !cjsh_env::env_vars().empty()) {
        return;
    }

    const auto& pipeline_statuses = executor->get_last_pipeline_statuses();

    // Only the main thread runs commands, so plain statics are enough here.
    static const std::string kZero = "0";
    static const std::string kOne = "1";
    static std::vector<int> cached_statuses;
    static std::string pipe_status_str;

    const std::string* desired = nullptr;
    if (pipeline_statuses.size() == 1 && pipeline_statuses[0] == 0) {
        desired = &kZero;
    } else if (pipeline_statuses.size() == 1 && pipeline_statuses[0] == 1) {
        desired = &kOne;
    } else {
        if (cached_statuses != pipeline_statuses) {
            pipe_status_str = build_status_string(pipeline_statuses);
            cached_statuses = pipeline_statuses;
        }
        desired = &pipe_status_str;
    }

    // Reuse the stable map node pointer while no external write or erase touched PIPESTATUS.
    if (cached_slot != nullptr && cached_epoch == epoch && !cjsh_env::env_vars().empty()) {
        if (*cached_slot != *desired) {
            *cached_slot = *desired;
            cjsh_env::mirror_set_to_process_env(pipestatus_name, *desired);
        }
        cached_executor = executor;
        cached_seq = seq;
        return;
    }

    auto& variables = cjsh_env::env_vars();
    const auto current = variables.find(pipestatus_name);
    if (current == variables.end()) {
        if (cjsh_env::set_shell_variable_value(pipestatus_name, *desired)) {
            const auto inserted = variables.find(pipestatus_name);
            cached_slot = inserted == variables.end() ? nullptr : &inserted->second;
        } else {
            cached_slot = nullptr;
        }
    } else {
        if (current->second != *desired) {
            current->second = *desired;
            cjsh_env::mirror_set_to_process_env(pipestatus_name, *desired);
        }
        cached_slot = &current->second;
    }
    cached_executor = executor;
    cached_seq = seq;
    cached_epoch = cjsh_env::special_var_epoch();
}

}  // namespace pipeline_status_utils
