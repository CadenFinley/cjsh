/*
  version_command.cpp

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

#include "version_command.h"

#include "builtin_help.h"
#include "builtin_option_parser.h"
#include "error_out.h"

#include <cstdio>
#include <string>
#include <vector>

#ifndef CJSH_PRE_RELEASE
#define CJSH_PRE_RELEASE 0
#endif

#ifndef CJSH_VERSION_BASE
#define CJSH_VERSION_BASE ""
#endif

#ifndef CJSH_BUILD_ARCH
#define CJSH_BUILD_ARCH "unknown"
#endif
#ifndef CJSH_BUILD_PLATFORM
#define CJSH_BUILD_PLATFORM "unknown"
#endif
#ifndef CJSH_GIT_HASH
#define CJSH_GIT_HASH "unknown"
#endif

namespace {
constexpr bool kHasVersion = CJSH_VERSION_BASE[0] != '\0';
}  // namespace

std::string get_version(bool include_prefix) {
    if (!kHasVersion) {
        return "dev (no version found)";
    }
    static const std::string cached_version =
        std::string(CJSH_VERSION_BASE) + (CJSH_PRE_RELEASE ? " (pre-release)" : "");
    return include_prefix ? "v" + cached_version : cached_version;
}

std::string get_version_message() {
    std::string build_tags;
#ifdef CJSH_ENABLE_DEBUG
    build_tags += " (debug)";
#endif
    return "cjsh " + get_version(true) + build_tags + " (git " + CJSH_GIT_HASH + ") (" +
           CJSH_BUILD_ARCH + "-" + CJSH_BUILD_PLATFORM +
           ")\nCopyright (c) 2026 Caden Finley MIT License\n";
}

int version_command(const std::vector<std::string>& args) {
    const std::vector<std::string> help_lines = {
        "Usage: version [OPTIONS]",
        "Display cjsh version and build information.",
        "",
        "  -a, --all         Show extended build details",
        "  --tag             Print the version tag (vX.Y.Z or dev)",
        "  --build-time      Print build timestamp (UTC)",
        "  --compiler        Print compiler and version",
        "  --cpp-standard    Print C++ standard level",
        "  --cxx-standard    Alias for --cpp-standard",
        "  --git-hash        Print short git hash",
        "  --git-hash-full   Print full git hash",
        "  --build-type      Print build configuration",
        "  --arch            Print target architecture",
        "  --platform        Print target platform",
        "",
        "Output format: cjsh <VERSION> [<TAGS>] (git <HASH>) (<ARCH>-<PLATFORM>)",
        "",
        "  VERSION  - vX.Y.Z or dev when no version is available",
        "  TAGS     - Build configuration flags (e.g., (debug) (pre-release))",
        "  HASH     - Git commit hash used for the build",
        "  ARCH     - Target architecture (e.g., x86_64, arm64)",
        "  PLATFORM - Target platform (e.g., darwin, linux, windows)",
        "",
        "Extended details include build time, compiler, C++ standard, build type, and full git "
        "hash.",
        "Field flags can be combined to print only selected metadata."};

    if (builtin_handle_help(args, help_lines)) {
        return 0;
    }

#ifndef CJSH_GIT_HASH_FULL
#define CJSH_GIT_HASH_FULL "unknown"
#endif

#ifndef CJSH_BUILD_TIME
#define CJSH_BUILD_TIME "unknown"
#endif

#ifndef CJSH_BUILD_COMPILER
#define CJSH_BUILD_COMPILER "unknown"
#endif

#ifndef CJSH_CXX_STANDARD
#define CJSH_CXX_STANDARD "unknown"
#endif

#ifndef CJSH_BUILD_TYPE
#define CJSH_BUILD_TYPE "unknown"
#endif

    bool show_all = false;
    bool show_fields = false;
    bool show_tag = false;
    bool show_build_time = false;
    bool show_compiler = false;
    bool show_cpp_standard = false;
    bool show_git_hash = false;
    bool show_git_hash_full = false;
    bool show_build_type = false;
    bool show_arch = false;
    bool show_platform = false;

    size_t start_index = 1;
    std::vector<BuiltinParsedShortOption> parsed_options;
    const bool options_ok = builtin_parse_short_options_ex(
        args, start_index, "version", [](char option) { return option == 'a'; },
        [](char) { return false; }, parsed_options, true, true);
    if (!options_ok) {
        return 1;
    }

    for (const auto& option : parsed_options) {
        if (option.option == 'a') {
            show_all = true;
        }
    }

    auto enable_field = [&](bool& flag) {
        flag = true;
        show_fields = true;
    };
    for (size_t i = start_index; i < args.size(); ++i) {
        const std::string& arg = args[i];
        if (arg == "--all") {
            show_all = true;
        } else if (arg == "--tag") {
            show_tag = true;
            show_fields = true;
        } else if (arg == "--build-time") {
            enable_field(show_build_time);
        } else if (arg == "--compiler") {
            enable_field(show_compiler);
        } else if (arg == "--cpp-standard" || arg == "--cxx-standard") {
            enable_field(show_cpp_standard);
        } else if (arg == "--git-hash") {
            enable_field(show_git_hash);
        } else if (arg == "--git-hash-full") {
            enable_field(show_git_hash_full);
        } else if (arg == "--build-type") {
            enable_field(show_build_type);
        } else if (arg == "--arch") {
            enable_field(show_arch);
        } else if (arg == "--platform") {
            enable_field(show_platform);
        } else if (arg == "--") {
            if (i + 1 < args.size()) {
                print_error({ErrorType::INVALID_ARGUMENT,
                             "version",
                             "unexpected argument: " + args[i + 1],
                             {"Usage: version [OPTIONS]"}});
                return 2;
            }
            break;
        } else {
            const std::string kind =
                !arg.empty() && arg[0] == '-' ? "invalid option: " : "unexpected argument: ";
            print_error({ErrorType::INVALID_ARGUMENT,
                         "version",
                         kind + arg,
                         {"Try 'version --help' for available options."}});
            return 2;
        }
    }

    if (show_fields && !show_all) {
        int field_count = 0;
        field_count += show_tag ? 1 : 0;
        field_count += show_build_time ? 1 : 0;
        field_count += show_compiler ? 1 : 0;
        field_count += show_cpp_standard ? 1 : 0;
        field_count += show_git_hash ? 1 : 0;
        field_count += show_git_hash_full ? 1 : 0;
        field_count += show_build_type ? 1 : 0;
        field_count += show_arch ? 1 : 0;
        field_count += show_platform ? 1 : 0;

        const std::string tag = kHasVersion ? "v" CJSH_VERSION_BASE : "dev";
        if (show_tag && field_count == 1) {
            (void)std::fprintf(stdout, "%s\n", tag.c_str());
            return 0;
        }

        auto print_value = [&](const std::string& value) {
            (void)std::fprintf(stdout, "%s\n", value.c_str());
        };

        if (show_tag) {
            print_value(tag);
        }
        if (show_build_time) {
            print_value(CJSH_BUILD_TIME);
        }
        if (show_compiler) {
            print_value(CJSH_BUILD_COMPILER);
        }
        if (show_cpp_standard) {
            print_value(std::string("C++") + CJSH_CXX_STANDARD);
        }
        if (show_git_hash) {
            print_value(CJSH_GIT_HASH);
        }
        if (show_git_hash_full) {
            print_value(CJSH_GIT_HASH_FULL);
        }
        if (show_build_type) {
            print_value(CJSH_BUILD_TYPE);
        }
        if (show_arch) {
            print_value(CJSH_BUILD_ARCH);
        }
        if (show_platform) {
            print_value(CJSH_BUILD_PLATFORM);
        }
        return 0;
    }

    (void)std::fputs(get_version_message().c_str(), stdout);
    if (show_all) {
        (void)std::fputs("Build details:\n", stdout);
        (void)std::fprintf(stdout, "  Build time: %s\n", CJSH_BUILD_TIME);
        (void)std::fprintf(stdout, "  Git hash: %s\n", CJSH_GIT_HASH_FULL);
        (void)std::fprintf(stdout, "  Compiler: %s\n", CJSH_BUILD_COMPILER);
        (void)std::fprintf(stdout, "  C++ standard: C++%s\n", CJSH_CXX_STANDARD);
        (void)std::fprintf(stdout, "  Build type: %s\n", CJSH_BUILD_TYPE);
    }
    return 0;
}
