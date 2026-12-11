/*
  input_analysis.cpp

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

#include "input_analysis.h"

#include <clocale>
#include <cstddef>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "grammar_rules.h"
#include "shell_dialect.h"
#include "shell_env.h"
#include "syntax_tree.h"
#include "validation/command_analysis.h"
#include "word_scanner.h"

namespace input_analysis {

namespace {

std::string mask_heredocs(const std::string& input, const std::vector<HeredocRange>& heredocs) {
    std::string masked(input);
    for (const auto& range : heredocs) {
        for (size_t i = range.start; i < range.end && i < masked.size(); ++i) {
            if (masked[i] != '\n') {
                masked[i] = ' ';
            }
        }
    }
    return masked;
}

struct Cache {
    std::shared_ptr<const InputAnalysis> editor;
    std::shared_ptr<const InputAnalysis> other;
};

thread_local Cache cache;

// Menu rows are short. An Other entry above this size holds an editor input.
constexpr size_t kMaxSmallOtherBytes = 4096;

bool matches(const std::shared_ptr<const InputAnalysis>& entry, std::string_view input,
             const char* locale, config::ShellDialect dialect, bool extglob) {
    return entry && entry->input == input && entry->locale == locale && entry->dialect == dialect &&
           entry->extglob == extglob;
}

}  // namespace

InputAnalysis::InputAnalysis(std::string text, std::string ctype_locale,
                             config::ShellDialect shell_dialect, bool extended_glob)
    : input(std::move(text)),
      locale(std::move(ctype_locale)),
      dialect(shell_dialect),
      extglob(extended_glob),
      quotes(input, syntax::grammar_rules(dialect, extglob)),
      heredocs(find_heredoc_ranges(quotes)),
      masked(mask_heredocs(input, heredocs)) {
    sanitized = command_analysis::sanitize_input_for_analysis(masked, quotes, &comments);
}

std::shared_ptr<const InputAnalysis> analyze(std::string_view input, Slot slot) {
    const char* locale = std::setlocale(LC_CTYPE, nullptr);
    const auto dialect = config::shell_dialect();
    const bool extglob = config::extglob_enabled;
    if (locale != nullptr) {
        if (matches(cache.editor, input, locale, dialect, extglob)) {
            return cache.editor;
        }
        if (matches(cache.other, input, locale, dialect, extglob)) {
            if (slot == Slot::Editor) {
                // The highlighter saw the editor input first. Move it, so the previous
                // editor input is freed and the text is kept only once.
                cache.editor = std::move(cache.other);
                cache.other.reset();
                return cache.editor;
            }
            return cache.other;
        }
    }
    auto analysis = std::make_shared<const InputAnalysis>(
        std::string(input), locale != nullptr ? locale : "", dialect, extglob);
    if (locale == nullptr) {
        return analysis;  // no key to compare later
    }
    if (slot == Slot::Editor) {
        cache.editor = analysis;
        // A large Other entry is an earlier editor input, not a menu row. Free it, so
        // at most one large analysis stays in memory.
        if (cache.other && cache.other->input.size() > kMaxSmallOtherBytes) {
            cache.other.reset();
        }
    } else {
        cache.other = analysis;
    }
    return analysis;
}

void forget_editor_input() {
    cache.editor.reset();
}

std::vector<HeredocRange> find_heredoc_ranges(const syntax::QuoteMap& quotes) {
    std::vector<HeredocRange> ranges;
    for (const syntax::Region& region : quotes.scan().regions) {
        const bool delimiter = region.kind == syntax::RegionKind::HereDocumentDelimiter;
        if ((delimiter || region.kind == syntax::RegionKind::HereDocumentBody) &&
            region.span.end > region.span.begin) {
            ranges.push_back({region.span.begin, region.span.end, delimiter});
        }
    }
    return ranges;
}

}  // namespace input_analysis
