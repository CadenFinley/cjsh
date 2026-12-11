/*
  external_sub_completions.h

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

#ifndef CJSH_CORE_SRC_INTERACTIVE_COMPLETION_EXTERNAL_SUB_COMPLETIONS_H
#define CJSH_CORE_SRC_INTERACTIVE_COMPLETION_EXTERNAL_SUB_COMPLETIONS_H

#include <string>
#include <vector>

#include "completion_context.h"
#include "completion_spec.h"
#include "isocline.h"

// The file candidates that the slot under the cursor accepts.
enum class ArgumentFileCompletion : unsigned char {
    Files,
    Directories,
    None
};

ArgumentFileCompletion handle_external_sub_completions(
    ic_completion_env_t* cenv, const completion_context::CommandLineContext& command_context);
completion_specs::CommandDoc parse_man_page_completion_spec(const std::string& command,
                                                            const std::string& man_text);
std::string get_command_summary(const std::string& command, bool allow_fetch = true,
                                ic_completion_env_t* cenv = nullptr);
void reap_cancelled_completion_reader();

class ScopedCompletionDocumentationLookup {
   public:
    ScopedCompletionDocumentationLookup();
    ~ScopedCompletionDocumentationLookup();
    ScopedCompletionDocumentationLookup(const ScopedCompletionDocumentationLookup&) = delete;
    ScopedCompletionDocumentationLookup& operator=(const ScopedCompletionDocumentationLookup&) =
        delete;
};
// Read the man page settings and the environment once, on the main thread. While this
// object exists, man page lookups on worker threads use them instead of shell state.
class ScopedManLookupSnapshot {
   public:
    ScopedManLookupSnapshot();
    ~ScopedManLookupSnapshot();
    ScopedManLookupSnapshot(const ScopedManLookupSnapshot&) = delete;
    ScopedManLookupSnapshot& operator=(const ScopedManLookupSnapshot&) = delete;
};
// Limit how many manual-page readers may start while this object exists.
// A lookup that would exceed the limit counts as not cached yet.
class ScopedDocumentationFetchBudget {
   public:
    explicit ScopedDocumentationFetchBudget(long fetches);
    ~ScopedDocumentationFetchBudget();
    ScopedDocumentationFetchBudget(const ScopedDocumentationFetchBudget&) = delete;
    ScopedDocumentationFetchBudget& operator=(const ScopedDocumentationFetchBudget&) = delete;
    long remaining() const;

   private:
    long previous_;
};
struct CompletionCacheTargetResult {
    bool generated{false};
    std::vector<std::string> discovered_targets;
};

CompletionCacheTargetResult regenerate_external_completion_cache_target(
    const std::string& target, bool force_refresh = true, bool discover_subcommands = false);

#endif  // CJSH_CORE_SRC_INTERACTIVE_COMPLETION_EXTERNAL_SUB_COMPLETIONS_H
