/*
  test_system_paths.cpp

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

#include <pwd.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <fcntl.h>
#include <signal.h>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <ios>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "cjsh_filesystem.h"
#include "shell.h"
#include "shell_dialect.h"
#include "shell_env.h"
#include "test_support.h"

std::unique_ptr<Shell> shell;

namespace {

bool expect_path(test_support::Counts& counts, const char* expected, const char* message) {
    const char* actual = getenv("PATH");
    if (counts.check(expected == nullptr ? actual == nullptr
                                         : actual && std::string(actual) == expected)) {
        return true;
    }
    (void)std::fprintf(stderr, "[FAIL] %s\nExpected: %s\nActual: %s\n", message,
                       expected ? expected : "<unset>", actual ? actual : "<unset>");
    return false;
}

bool test_interactive_path_cache(const std::filesystem::path& root, test_support::Counts& counts) {
    namespace fs = std::filesystem;
    using namespace cjsh_filesystem;
    const auto first = root / "first";
    const auto second = root / "second";
    fs::create_directory(first);
    fs::create_directory(second);
    auto executable = [](const fs::path& path) {
        std::ofstream(path) << "#!/bin/sh\nexit 0\n";
        fs::permissions(path, fs::perms::owner_all);
    };
    executable(first / "tool");
    executable(second / "tool");
    std::ofstream(first / "plain") << "not executable\n";
    fs::create_directory(first / "directory");
    fs::create_symlink(first / "tool", first / "linked");
    fs::create_symlink(first / "absent", first / "broken");
    const std::string path = first.string() + ":" + second.string() + ":" + first.string();
    (void)setenv("PATH", path.c_str(), 1);
    reset_path_hash();
    bool ok = true;
    auto expect = [&](bool condition, const char* message) {
        if (!counts.check(condition)) {
            (void)std::fprintf(stderr, "[FAIL] %s\n", message);
            ok = false;
        }
    };
    auto interactive = [](const std::string& name) {
        const ScopedInteractivePathLookup scope;
        return find_executable_in_path(name);
    };

    const std::string indexed_path = ":" + path + ":" + (root / "missing").string();
    (void)setenv("PATH", indexed_path.c_str(), 1);
    auto executables = get_executables_in_path();
    std::sort(executables.begin(), executables.end());
    expect(executables == std::vector<std::string>({"linked", "tool"}),
           "the PATH index should deduplicate commands and omit unusable entries");
    expect(get_executables_in_path().size() == executables.size(),
           "repeated PATH scans should preserve indexed commands");
    expect(resolve_executable_for_execution("tool") == (first / "tool").string() &&
               hash_executable("tool"),
           "a manual hash should retain the path selected during execution");
    const auto entries = get_path_hash_entries();
    expect(
        entries.size() == 2 && entries[0].command == "tool" && entries[0].hits == 1 &&
            entries[0].manually_added && entries[1].command == "linked" && entries[1].hits == 0 &&
            !entries[1].manually_added,
        "the hash listing should put frequently executed commands first and retain manual marks");
    expect(find_executable_in_path("missing-command").empty(),
           "a missing command should remain missing when PATH contains empty entries");
    (void)setenv("PATH", path.c_str(), 1);

    expect(interactive("t").empty() && interactive("to").empty(),
           "incomplete PATH names should remain unknown");
    expect(interactive("tool") == (first / "tool").string(),
           "interactive lookup must preserve PATH precedence");
    expect(interactive("linked") == (first / "linked").string(),
           "interactive lookup must follow executable symlinks");
    expect(interactive("broken").empty() && interactive("plain").empty() &&
               interactive("directory").empty(),
           "interactive lookup must reject broken links, nonexecutables, and directories");

    fs::remove(first / "tool");
    expect(interactive("tool") == (first / "tool").string(),
           "redraws should reuse successful lookups during the same prompt");
    expect(find_executable_in_path("tool") == (second / "tool").string(),
           "ordinary queries must revalidate paths even after interactive lookups");
    reset_interactive_path_cache();
    expect(interactive("tool") == (second / "tool").string(),
           "the next prompt must discard cached lookup results");

    executable(first / "new-tool");
    {
        const ScopedInteractivePathLookup scope;
        expect(resolve_executable_for_execution("new-tool") == (first / "new-tool").string(),
               "execution must find new commands even while an interactive scope is active");
    }
    fs::permissions(first / "plain", fs::perms::owner_all);
    reset_interactive_path_cache();
    expect(interactive("plain") == (first / "plain").string(),
           "the next prompt must observe permission changes");
    executable(first / "new-after-prompt");
    reset_interactive_path_cache();
    expect(interactive("new-after-prompt") == (first / "new-after-prompt").string(),
           "the next prompt must discover commands created since the last listing");

    (void)setenv("PATH", second.c_str(), 1);
    expect(interactive("plain").empty(), "PATH changes must invalidate interactive results");
    if (getuid() != 0) {
        fs::permissions(second, fs::perms::owner_exec);
        reset_path_hash();
        const bool found_without_listing = interactive("tool") == (second / "tool").string();
        const auto candidates = get_path_completion_candidates();
        fs::permissions(second, fs::perms::owner_all);
        expect(found_without_listing,
               "searchable PATH directories must work even without permission to list names");
        expect(std::find(candidates.begin(), candidates.end(), "tool") != candidates.end(),
               "completion candidates must retain known commands in unlistable directories");
    } else {
        counts.skipped += 2;
    }
    const auto previous_cwd = fs::current_path();
    fs::current_path(first);
    (void)setenv("PATH", ".", 1);
    expect(interactive("tool").empty(), "relative PATH must use the current directory");
    fs::current_path(second);
    expect(interactive("tool") == "./tool", "changing cwd must invalidate relative PATH misses");
    fs::current_path(first);
    expect(interactive("tool").empty(), "changing cwd must invalidate relative PATH hits");
    fs::current_path(previous_cwd);

    // Exercise flat interactive table prefix filtering and multi-directory shadowing fallback.
    const auto bulk_a = root / "bulk_a";
    const auto bulk_b = root / "bulk_b";
    const auto bulk_c = root / "bulk_c";
    fs::create_directory(bulk_a);
    fs::create_directory(bulk_b);
    fs::create_directory(bulk_c);
    for (int i = 0; i < 64; ++i) {
        executable(bulk_a / ("rehash_cmd_" + std::to_string(i)));
    }
    executable(bulk_b / "rehash_cmd_0");
    executable(bulk_c / "rehash_cmd_0");
    executable(bulk_b / "MixedCaseCmd");
    const std::string bulk_path = bulk_a.string() + ":" + bulk_b.string() + ":" + bulk_c.string();
    (void)setenv("PATH", bulk_path.c_str(), 1);
    reset_path_hash();
    const auto cs_matches = get_path_completion_candidates_with_prefix("rehash_cmd_5", true);
    expect(cs_matches.size() == 11,
           "case-sensitive prefix query should return matching rehashed commands");
    const auto ci_matches = get_path_completion_candidates_with_prefix("mixedcase", false);
    expect(ci_matches == std::vector<std::string>({"MixedCaseCmd"}),
           "case-insensitive prefix query should match mixed-case command names");
    expect(interactive("rehash_cmd_0") == (bulk_a / "rehash_cmd_0").string(),
           "rehashed interactive lookup must keep first PATH directory precedence");
    fs::remove(bulk_a / "rehash_cmd_0");
    reset_interactive_path_cache();
    expect(interactive("rehash_cmd_0") == (bulk_b / "rehash_cmd_0").string(),
           "removing a shadowed command must fall through to extra PATH directories");
    fs::remove(bulk_b / "rehash_cmd_0");
    reset_interactive_path_cache();
    expect(interactive("rehash_cmd_0") == (bulk_c / "rehash_cmd_0").string(),
           "removing two shadowed copies must fall through to the third PATH directory");

    (void)setenv("PATH", "", 1);
    expect(interactive("tool").empty(), "empty PATH must discard previous interactive results");

    const auto previous = fs::current_path();
    fs::current_path(first);
    for (const std::string& value :
         {std::string(), ":" + bulk_b.string(), bulk_b.string() + "::" + bulk_c.string(),
          bulk_b.string() + ":"}) {
        (void)setenv("PATH", value.c_str(), 1);
        reset_interactive_path_cache();
        const auto names = get_path_completion_candidates_with_prefix("new-t", true);
        expect(interactive("new-tool") == "./new-tool" &&
                   resolve_executable_for_execution("new-tool") == "./new-tool" &&
                   names.size() == 1 && names.front() == "new-tool",
               "an empty PATH entry must name the working directory");
    }
    fs::current_path(second);
    expect(interactive("plain").empty(),
           "a new working directory must invalidate results of an empty PATH entry");
    (void)unsetenv("PATH");
    fs::current_path(first);
    reset_interactive_path_cache();
    expect(interactive("new-tool").empty() && get_path_completion_candidates().empty(),
           "an unset PATH must not name the working directory");
    fs::current_path(previous);
    reset_path_hash();
    return ok;
}

bool test_shell_path_tokens(const std::filesystem::path& root, test_support::Counts& counts) {
    namespace fs = std::filesystem;
    using namespace cjsh_filesystem;
    const auto previous = root / "previous";
    const auto child = previous / "child";
    fs::create_directories(child);
    fs::create_directory_symlink(child, root / "child-link");
    std::ofstream(root / "plain-file") << "file";
    const auto cwd = root.string();
    const auto oldpwd = previous.string();
    bool ok = true;
    auto expect = [&](bool condition, const char* message) {
        if (!counts.check(condition)) {
            (void)std::fprintf(stderr, "[FAIL] %s\n", message);
            ok = false;
        }
    };

    expect(expand_shell_path_token("-", cwd, oldpwd) == previous,
           "the previous directory shortcut should resolve to OLDPWD");
    expect(expand_shell_path_token("-/child", cwd, oldpwd) == child,
           "a path after the shortcut should resolve below OLDPWD");
    expect(expand_shell_path_token("-/", cwd, oldpwd) == previous,
           "an empty suffix should resolve to OLDPWD");
    for (const std::string token : {"", "-", "-/child"}) {
        expect(resolve_shell_token_path(token, cwd, "") == token &&
                   resolve_existing_shell_directory_token(token, cwd, "").empty() &&
                   !is_auto_cd_directory_token(token, cwd, ""),
               "an unresolved shortcut should not select the current directory");
    }
    expect(resolve_existing_shell_directory_token("child-link", cwd, "") ==
               fs::canonical(child).string(),
           "directory lookup should follow symlinks");
    expect(resolve_existing_shell_directory_token("plain-file", cwd, "").empty(),
           "directory lookup should reject regular files");
    expect(normalize_override_path("child-link").is_absolute(),
           "relative overrides should become absolute");
    expect(
        normalize_override_path("~") == g_user_home_path() && normalize_override_path("").empty(),
        "a tilde override should select home and an empty override should stay empty");
    expect(!token_has_explicit_path_hint("") && !resolves_to_executable("", cwd),
           "an empty token should not identify an executable");
    fs::permissions(root / "plain-file", fs::perms::owner_exec, fs::perm_options::add);
    expect(resolves_to_executable("./plain-file", cwd) &&
               !resolves_to_executable("./plain-file", oldpwd),
           "relative executable paths should resolve against the supplied directory");

    const auto saved_cwd = fs::current_path();
    fs::current_path("/");
    expect(formatted_current_directory(false, true) == "/", "the root should display as /");
    fs::current_path(saved_cwd);
    return ok;
}

bool test_filesystem_descriptors(const std::filesystem::path& root, test_support::Counts& counts) {
    using namespace cjsh_filesystem;
    bool ok = true;
    auto expect = [&](bool condition, const char* message) {
        if (!counts.check(condition)) {
            (void)std::fprintf(stderr, "[FAIL] %s\n", message);
            ok = false;
        }
    };
    expect(move_fd(-1, -1).is_error(), "reusing a closed descriptor should report an error");
    expect(redirect_fd("/dev/null", -1, O_RDONLY).is_error(),
           "redirecting to an invalid descriptor should report an error");
    expect(write_all(-1, "data").is_error(), "writing to an invalid descriptor should fail");
    expect(read_file_content(root.string()).is_error(),
           "reading a directory as a file should fail");
    const auto rejects_access = [](auto access) {
        try {
            access();
        } catch (const std::runtime_error&) {
            return true;
        }
        return false;
    };
    auto missing = safe_open((root / "missing-result-file").string(), O_RDONLY);
    expect(missing.is_error() && !missing.error().empty(), "an open failure carries a diagnostic");
    expect(rejects_access([&] { (void)missing.value(); }) &&
               rejects_access([&] { (void)std::as_const(missing).value(); }),
           "an open failure rejects both mutable and read-only value access");
    expect(rejects_access([] { (void)Result<int>::ok(0).error(); }) &&
               rejects_access([] { (void)Result<void>::ok().error(); }),
           "successful results reject error access");

    int pipe_fds[2] = {-1, -1};
    const auto opened = create_pipe_cloexec(pipe_fds);
    expect(opened.is_ok(), "the pipe should open");
    if (opened.is_ok()) {
        const int saved_read = pipe_fds[0];
        const int saved_write = pipe_fds[1];
        expect(
            fcntl(saved_read, F_GETFD) == FD_CLOEXEC && fcntl(saved_write, F_GETFD) == FD_CLOEXEC,
            "both pipe ends should close on exec");
        expect(move_fd(saved_read, saved_read).is_ok() && fcntl(saved_read, F_GETFD) == 0 &&
                   fcntl(saved_write, F_GETFD) == FD_CLOEXEC,
               "moving a descriptor onto itself clears close-on-exec only on that descriptor");
        const auto previous_sigpipe = signal(SIGPIPE, SIG_IGN);
        safe_close(saved_read);
        pipe_fds[0] = -1;
        const auto failure = write_all(saved_write, "data");
        (void)signal(SIGPIPE, previous_sigpipe);
        expect(failure.is_error() && failure.error().find("EPIPE") != std::string::npos,
               "writing to a pipe without a reader should report EPIPE");
        close_pipe(pipe_fds);
        expect(pipe_fds[0] == -1 && pipe_fds[1] == -1 && fcntl(saved_write, F_GETFD) == -1,
               "closing a pipe should invalidate its descriptors");
    }
    return ok;
}

bool test_startup_file_templates(const std::filesystem::path& root, test_support::Counts& counts) {
    namespace fs = std::filesystem;
    using namespace cjsh_filesystem;
    const auto config_path = root / "templates";
    bool ok = true;
    auto expect = [&](bool condition, const char* message) {
        if (!counts.check(condition)) {
            (void)std::fprintf(stderr, "[FAIL] %s\n", message);
            ok = false;
        }
    };

    const struct {
        const char* name;
        bool (*create)(const fs::path&);
        const char* header;
    } cases[] = {
        {".cjprofile", create_profile_file, "# cjsh Configuration File"},
        {".cjshenv", create_env_file, "# cjsh Environment File"},
        {".cjshrc", create_source_file, "# cjsh Source File"},
        {".cjlogout", create_logout_file, "# cjsh Logout File"},
    };
    for (const auto& [name, create, header] : cases) {
        const auto path = config_path / name;
        expect(create(path), "the startup template should create its parent and file");
        fs::permissions(path, fs::perms::owner_all | fs::perms::group_read);
        std::ofstream(path, std::ios::app) << "old content\n";
        expect(create(path), "writing a template again should replace the previous contents");
        const auto text = read_file_content(path.string(), true);
        expect(text.is_ok() && text.value().find("#!/usr/bin/env cjsh\n") == 0 &&
                   text.value().find(header) != std::string::npos &&
                   text.value().find("old content") == std::string::npos,
               "the startup template should contain its header and fresh contents");
        expect(fs::status(path).permissions() == (fs::perms::owner_read | fs::perms::owner_write),
               "the startup template should grant access to its owner");
    }
    expect(!create_env_file(config_path / ".cjprofile" / "invalid"),
           "a regular file cannot act as a configuration directory");
    expect(!create_env_file(config_path), "a startup template cannot replace a directory");
    return ok;
}

bool test_path_display_formatting(const std::filesystem::path& root, test_support::Counts& counts) {
    namespace fs = std::filesystem;
    const fs::path parent = fs::canonical(root);
    const fs::path home = parent / "home";
    const fs::path sibling = parent / "home-sibling";
    fs::create_directories(home / "nested");
    fs::create_directory(sibling);

    const pid_t child = fork();
    if (child == 0) {
        if (setenv("HOME", home.c_str(), 1) != 0) {
            _exit(1);
        }
        const auto displays = [](const fs::path& directory, const std::string& full,
                                 const std::string& basename) {
            return chdir(directory.c_str()) == 0 &&
                   cjsh_filesystem::formatted_current_directory(true, false) == full &&
                   cjsh_filesystem::formatted_current_directory(true, true) == basename;
        };
        _exit(displays(home, "~", "~") && displays(home / "nested", "~/nested", "nested") &&
                      displays(sibling, sibling.string(), "home-sibling")
                  ? 0
                  : 1);
    }
    if (child < 0) {
        std::perror("fork");
        return counts.check(false);
    }

    int status = 0;
    pid_t waited;
    do {
        waited = waitpid(child, &status, 0);
    } while (waited < 0 && errno == EINTR);
    const bool ok = counts.check(waited == child && WIFEXITED(status) && WEXITSTATUS(status) == 0);
    if (!ok) {
        (void)std::fprintf(stderr,
                           "[FAIL] home path display should abbreviate only home descendants\n");
    }
    return ok;
}

// A missing or empty HOME uses the account home, never a shared directory.
bool test_home_lookup_without_home() {
    const char* saved = getenv("HOME");
    const std::string saved_home = saved != nullptr ? saved : "";
    const struct passwd* pw = getpwuid(getuid());
    const std::filesystem::path account = pw != nullptr ? pw->pw_dir : "";
    bool ok = true;
    auto expect_home = [&](const std::filesystem::path& actual, const char* message) {
        if (actual == account && actual != "/tmp") {
            return;
        }
        (void)std::fprintf(stderr, "[FAIL] %s\nExpected: %s\nActual: %s\n", message,
                           account.c_str(), actual.c_str());
        ok = false;
    };
    (void)unsetenv("HOME");
    expect_home(cjsh_filesystem::g_user_home_path(), "an unset HOME should use the account home");
    expect_home(cjsh_filesystem::find_user_home(), "an unset HOME should use the account home");
    (void)setenv("HOME", "", 1);
    expect_home(cjsh_filesystem::find_user_home(), "an empty HOME should use the account home");
    if (saved != nullptr) {
        (void)setenv("HOME", saved_home.c_str(), 1);
    } else {
        (void)unsetenv("HOME");
    }
    return ok;
}

}  // namespace

int main() {
    test_support::Counts counts;
    char temporary[] = "/tmp/cjsh-system-paths-XXXXXX";
    if (mkdtemp(temporary) == nullptr) {
        std::perror("mkdtemp");
        return 1;
    }
    const std::filesystem::path root(temporary);
    const std::string file = (root / "paths").string();
    const std::string directory = (root / "paths.d").string();
    auto setup = [&] { cjsh_env::setup_path_variables(file, directory); };
    bool ok = test_path_display_formatting(root, counts);
    // Run first: g_user_home_path() keeps the first value that it finds.
    ok = test_home_lookup_without_home() && ok;

    (void)unsetenv("PATH");
    setup();
    ok = expect_path(counts, "/usr/local/bin:/usr/bin:/bin:/usr/sbin:/sbin",
                     "missing system files and PATH should supply a working default") &&
         ok;
    (void)setenv("PATH", "", 1);
    setup();
    ok = expect_path(counts, "/usr/local/bin:/usr/bin:/bin:/usr/sbin:/sbin",
                     "an empty PATH should also receive defaults") &&
         ok;
    (void)setenv("PATH", "/custom/bin:/custom/bin-extra", 1);
    setup();
    ok = expect_path(counts, "/custom/bin:/custom/bin-extra",
                     "missing system files should retain a supplied PATH") &&
         ok;

    std::filesystem::create_directory(directory);
    std::ofstream(file) << "\n # comment\r\n /system/bin \r\n/system/bin\n/system/sbin\n";
    // Create files out of order; only their names determine loading order.
    std::ofstream(root / "paths.d/20-tools") << "/tools/bin\n/system/bin\n";
    std::ofstream(root / "paths.d/10-vendor")
        << "/vendor/bin:/vendor/sbin\n/path with spaces/bin\n$HOME/bin\n";
    std::ofstream(root / "paths.d/30-last") << "/last/bin";
    std::ofstream(root / "paths.d/.hidden") << "/hidden/bin\n";
    std::filesystem::create_directory(root / "paths.d/subdirectory");
    std::ofstream(root / "paths.d/subdirectory/ignored") << "/nested/bin\n";
    std::filesystem::create_symlink(root / "missing", root / "paths.d/broken-link");
    std::ofstream(root / "linked-paths") << "/linked/bin\n";
    std::filesystem::create_symlink(root / "linked-paths", root / "paths.d/40-link");
    if (mkfifo((root / "paths.d/fifo").c_str(), 0600) != 0) {
        std::perror("mkfifo");
        ok = false;
    }
    const std::string configured =
        "/system/bin:/system/sbin:/vendor/bin:/vendor/sbin:"
        "/path with spaces/bin:$HOME/bin:/tools/bin:/last/bin:/linked/bin";
    const char* inherited = ":/custom/bin:/system/bin::/custom/bin:/custom/bin-extra:";
    (void)setenv("PATH", inherited, 1);
    setup();
    ok = expect_path(counts, inherited,
                     "non-login startup must preserve supplied PATH even with system files") &&
         ok;
    config::login_mode = true;
    setup();
    const std::string merged = configured + ":/custom/bin:/custom/bin-extra";
    ok = expect_path(counts, merged.c_str(),
                     "system entries should precede unique inherited entries in file order") &&
         ok;
    setup();
    ok = expect_path(counts, merged.c_str(), "repeated startup should not grow or reorder PATH") &&
         ok;
    for (bool login : {false, true}) {
        config::login_mode = login;
        for (const char* value : {static_cast<const char*>(nullptr), ""}) {
            if (value) {
                (void)setenv("PATH", value, 1);
            } else {
                (void)unsetenv("PATH");
            }
            setup();
            ok =
                expect_path(counts, configured.c_str(),
                            "login and non-login shells must initialize an empty or absent PATH") &&
                ok;
        }
    }

    config::minimal_mode = true;
    (void)setenv("PATH", inherited, 1);
    setup();
    ok = expect_path(counts, merged.c_str(), "minimal login shells must still load system paths") &&
         ok;
    (void)unsetenv("PATH");
    cjsh_env::setup_path_variables((root / "missing-paths").string(),
                                   (root / "missing-directory").string());
    ok = expect_path(counts, "/usr/local/bin:/usr/bin:/bin:/usr/sbin:/sbin",
                     "minimal shells must still supply a working default without system files") &&
         ok;
    config::minimal_mode = false;

    for (bool* bypass : {&config::no_system_paths, &config::no_config, &config::secure_mode,
                         static_cast<bool*>(nullptr), &config::no_exec}) {
        if (bypass) {
            *bypass = true;
        } else {
            config::set_shell_dialect(config::ShellDialect::Posix);
        }
        for (const char* value : {static_cast<const char*>(nullptr), "", ":/custom::/custom:"}) {
            if (value) {
                (void)setenv("PATH", value, 1);
            } else {
                (void)unsetenv("PATH");
            }
            setup();
            ok = expect_path(counts, value, "bypass modes must preserve PATH exactly") && ok;
        }
        if (bypass) {
            *bypass = false;
        } else {
            config::set_shell_dialect(config::ShellDialect::Cjsh);
        }
    }

    // Missing or unusable inputs must not prevent loading the other source.
    std::filesystem::remove(file);
    std::filesystem::create_directory(file);
    std::ofstream(root / "only-paths") << "/file-only/bin\n";
    (void)setenv("PATH", "/inherited/bin", 1);
    cjsh_env::setup_path_variables((root / "only-paths").string(), file);
    ok = expect_path(counts, "/file-only/bin:/inherited/bin",
                     "a non-directory paths.d should be skipped") &&
         ok;
    (void)setenv("PATH", "/inherited/bin", 1);
    cjsh_env::setup_path_variables(file, (root / "missing-directory").string());
    ok = expect_path(counts, "/inherited/bin", "a non-file paths input should be skipped") && ok;
    if (getuid() != 0) {
        const auto unreadable = root / "only-paths";
        (void)chmod(unreadable.c_str(), 0000);
        cjsh_env::setup_path_variables(unreadable.string(), (root / "missing-directory").string());
        ok = expect_path(counts, "/inherited/bin", "an unreadable paths file should be skipped") &&
             ok;
        (void)chmod(unreadable.c_str(), 0600);
    } else {
        ++counts.skipped;
    }

    ok = test_interactive_path_cache(root, counts) && ok;
    ok = test_shell_path_tokens(root, counts) && ok;
    ok = test_filesystem_descriptors(root, counts) && ok;
    ok = test_startup_file_templates(root, counts) && ok;
    std::filesystem::remove_all(root);
    counts.report();
    return ok ? 0 : 1;
}
