/*
  associative_array.cpp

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

#include "associative_array.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "shell_dialect.h"

namespace {

// Bash uses this hash, table size, and growth rule in hashlib.c.
std::uint32_t bash_hash(const std::string& key) {
    std::uint32_t hash = 2166136261U;
    for (const char ch : key) {
        hash *= 16777619U;
        hash ^= static_cast<std::uint32_t>(ch);
    }
    return hash;
}

using Buckets = std::vector<std::vector<size_t>>;

// Return the indexes of HASHES, which are in insertion order, in the order of the Bash table.
// Each bucket holds its newest item last. Bash walks a bucket from the newest item.
std::vector<size_t> bash_table_order(const std::vector<std::uint32_t>& hashes) {
    Buckets buckets(1024);
    for (size_t i = 0; i < hashes.size(); ++i) {
        if (i >= buckets.size() * 2) {
            Buckets larger(buckets.size() * 4);
            for (const auto& bucket : buckets) {
                for (auto it = bucket.rbegin(); it != bucket.rend(); ++it) {
                    larger[hashes[*it] % larger.size()].push_back(*it);
                }
            }
            buckets = std::move(larger);
        }
        buckets[hashes[i] % buckets.size()].push_back(i);
    }
    std::vector<size_t> order;
    order.reserve(hashes.size());
    for (const auto& bucket : buckets) {
        order.insert(order.end(), bucket.rbegin(), bucket.rend());
    }
    return order;
}

}  // namespace

std::string& AssociativeArray::operator[](const std::string& key) {
    const auto [item, inserted] = items_.try_emplace(key);
    if (inserted) {
        item->second.insertion = insertions_++;
    }
    return item->second.value;
}

const std::string* AssociativeArray::find(const std::string& key) const {
    const auto item = items_.find(key);
    return item == items_.end() ? nullptr : &item->second.value;
}

std::string* AssociativeArray::find(const std::string& key) {
    const auto item = items_.find(key);
    return item == items_.end() ? nullptr : &item->second.value;
}

bool AssociativeArray::erase(const std::string& key) {
    return items_.erase(key) > 0;
}

std::vector<std::pair<std::string, std::string>> AssociativeArray::entries() const {
    std::vector<std::pair<std::string, std::string>> result;
    result.reserve(items_.size());
    if (!config::is_bash_mode() || items_.size() < 2) {
        for (const auto& [key, item] : items_) {
            result.emplace_back(key, item.value);
        }
        return result;
    }
    using Position = std::map<std::string, Item>::const_iterator;
    std::vector<Position> items;
    items.reserve(items_.size());
    for (auto it = items_.begin(); it != items_.end(); ++it) {
        items.push_back(it);
    }
    std::sort(items.begin(), items.end(), [](const Position& a, const Position& b) {
        return a->second.insertion < b->second.insertion;
    });
    std::vector<std::uint32_t> hashes;
    hashes.reserve(items.size());
    for (const auto& item : items) {
        hashes.push_back(bash_hash(item->first));
    }
    for (const size_t i : bash_table_order(hashes)) {
        result.emplace_back(items[i]->first, items[i]->second.value);
    }
    return result;
}
