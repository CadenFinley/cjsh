/*
  associative_array.h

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

#ifndef CJSH_CORE_SRC_INTERPRETER_ASSOCIATIVE_ARRAY_H
#define CJSH_CORE_SRC_INTERPRETER_ASSOCIATIVE_ARRAY_H

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <utility>
#include <vector>

// The storage of a declare -A variable.
class AssociativeArray {
   public:
    // Return the value of KEY. Insert an empty value if there is none.
    std::string& operator[](const std::string& key);
    const std::string* find(const std::string& key) const;
    std::string* find(const std::string& key);
    bool erase(const std::string& key);
    void clear() {
        items_.clear();
    }
    bool empty() const {
        return items_.empty();
    }
    size_t size() const {
        return items_.size();
    }
    // The keys and values in the order of the dialect: the hash table order of Bash in the Bash
    // dialect, and sorted keys in the other dialects.
    std::vector<std::pair<std::string, std::string>> entries() const;

   private:
    struct Item {
        std::string value;
        std::uint64_t insertion = 0;
    };
    std::map<std::string, Item> items_;
    std::uint64_t insertions_ = 0;
};

#endif  // CJSH_CORE_SRC_INTERPRETER_ASSOCIATIVE_ARRAY_H
