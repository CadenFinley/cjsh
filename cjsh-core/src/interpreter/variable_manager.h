/*
  variable_manager.h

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

#ifndef CJSH_CORE_SRC_INTERPRETER_VARIABLE_MANAGER_H
#define CJSH_CORE_SRC_INTERPRETER_VARIABLE_MANAGER_H

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

class VariableManager {
   public:
    using VariableMap = std::unordered_map<std::string, std::optional<std::string>>;
    using VariableStack = std::vector<VariableMap>;
    using IndexedArray = std::map<long long, std::string>;
    using ArrayMap = std::unordered_map<std::string, IndexedArray>;
    using ArrayStack = std::vector<ArrayMap>;
    using AssociativeArray = std::map<std::string, std::string>;
    using AssociativeArrayMap = std::unordered_map<std::string, AssociativeArray>;
    using AssociativeArrayStack = std::vector<AssociativeArrayMap>;
    using NamerefMap = std::unordered_map<std::string, std::string>;
    using NamerefStack = std::vector<NamerefMap>;
    using ExportedLocalsStack = std::vector<std::vector<std::string>>;
    using AttributeMap = std::unordered_map<std::string, std::uint8_t>;
    using AttributeStack = std::vector<AttributeMap>;

    enum VariableAttr : std::uint8_t {
        AttrNone = 0,
        AttrInteger = 1U << 0U,
        AttrLowercase = 1U << 1U,
        AttrUppercase = 1U << 2U,
    };

    VariableManager() = default;

    VariableManager(const VariableManager&) = delete;
    VariableManager& operator=(const VariableManager&) = delete;
    VariableManager(VariableManager&&) = default;
    VariableManager& operator=(VariableManager&&) = default;

    void push_scope();
    void pop_scope();

    void set_local_variable(const std::string& name, const std::string& value);
    // Declare a local scalar slot without assigning a value, keeping any current-frame value.
    void declare_local_unset(const std::string& name);
    // Declare a global scalar slot without assigning a value, keeping any existing value.
    void declare_global_unset(const std::string& name);
    bool is_declared_unset(const std::string& name, bool force_global = false) const;
    void set_variable_attribute(const std::string& name, std::uint8_t mask, bool enable,
                                bool local_scope, bool force_global);
    std::uint8_t get_variable_attributes(const std::string& name, bool force_global = false) const;
    bool is_global_nameref(const std::string& name) const;
    std::string get_global_nameref_target(const std::string& name) const;
    bool is_global_indexed_array(const std::string& name) const;
    bool is_global_associative_array(const std::string& name) const;
    std::vector<std::pair<std::string, std::string>> get_global_array_entries(
        const std::string& name) const;
    bool has_global_value(const std::string& name) const;
    std::string get_global_value(const std::string& name) const;
    std::vector<std::string> get_global_variable_names() const;
    struct TempScalarSnapshot {
        std::string name;
        size_t local_frame = static_cast<size_t>(-1);
        bool had_value = false;
        std::string old_value;
        bool had_process_env = false;
        std::string old_process_env;
    };
    TempScalarSnapshot bind_temporary_scalar(const std::string& name, const std::string& value);
    void restore_temporary_scalar(const TempScalarSnapshot& snapshot);
    void set_environment_variable(const std::string& name, const std::string& value);
    void set_pipeline_status_array(const std::vector<int>& statuses);
    bool assign_variable(const std::string& target, const std::string& value, bool append = false);
    // Append suffix to the scalar value of target, as assign_variable with append.
    // A global scalar grows in place, so the time does not depend on its length.
    bool append_to_variable(const std::string& target, std::string_view suffix);
    bool assign_global_variable(const std::string& target, const std::string& value,
                                bool append = false);
    bool assign_array_literal(const std::string& name, const std::vector<std::string>& words,
                              bool append = false);
    bool assign_global_array_literal(const std::string& name, const std::vector<std::string>& words,
                                     bool append = false);
    bool assign_associative_literal(const std::string& name, const std::vector<std::string>& words,
                                    bool append = false);
    bool assign_global_associative_literal(const std::string& name,
                                           const std::vector<std::string>& words,
                                           bool append = false);
    // Assign elements 0..N-1 verbatim as an indexed array without [key]=value parsing.
    bool set_indexed_array_elements(const std::string& name,
                                    const std::vector<std::string>& elements,
                                    bool force_global = false);
    // Declare an indexed or associative array attribute without erasing matching existing elements.
    bool declare_array_attribute(const std::string& name, bool associative, bool local_scope,
                                 bool force_global);
    bool set_nameref(const std::string& name, const std::string& target, bool force_global = false);
    // Remove the nameref attribute while keeping its target string as a plain scalar value.
    bool clear_nameref_attribute(const std::string& name, bool force_global = false);
    // mark a local readonly until its function scope ends.
    void mark_local_readonly(const std::string& name);
    // the variable that a write to target changes, after nameref resolution.
    std::string write_target_name(const std::string& target) const;
    bool writable(const std::string& name, const char* command_name = "assignment") const;
    bool is_nameref(const std::string& name) const;
    std::string get_nameref_target(const std::string& name) const;
    std::string resolve_nameref_reference(const std::string& reference,
                                          bool* circular = nullptr) const;
    bool unset_nameref(const std::string& name);
    bool is_indexed_array(const std::string& name) const;
    bool is_associative_array(const std::string& name) const;
    std::string quote_associative_subscript(std::string reference) const;
    std::vector<std::pair<std::string, std::string>> get_array_entries(
        const std::string& name) const;
    // Return up to count values of the stored indexed array name, from the first index at
    // or after start. A negative start counts back from the highest index plus one.
    // Return nullopt when name does not resolve to a stored indexed array.
    std::optional<std::vector<std::string>> get_indexed_array_slice(const std::string& name,
                                                                    long long start,
                                                                    long long count) const;
    bool is_local_variable(const std::string& name) const;
    bool is_current_local_variable(const std::string& name) const;
    std::vector<std::pair<std::string, std::optional<std::string>>> get_current_local_variables()
        const;
    bool unset_local_variable(const std::string& name);
    bool unset_variable(const std::string& target, bool* invalid_subscript = nullptr);
    void mark_local_as_exported(const std::string& name);
    bool in_function_scope() const;
    size_t function_scope_depth() const {
        return local_variable_stack.size();
    }

    struct ScalarLookupView {
        const std::string* value = nullptr;
        bool resolved = false;
    };

    // Return a pointer into the stored scalar when a plain identifier resolves directly.
    ScalarLookupView find_plain_scalar_ptr(const std::string& name) const;
    // Update a scalar or array element with an integer value, reusing existing storage.
    bool assign_numeric_variable(const std::string& name, long long value);

    std::string get_variable_value(const std::string& var_name) const;
    // The value, or nullopt when the variable is unset. One lookup does both checks.
    std::optional<std::string> get_variable_if_set(const std::string& var_name) const;
    std::string get_indirect_value(const std::string& var_name) const;
    bool variable_is_set(const std::string& var_name) const;
    std::optional<size_t> get_array_length(const std::string& var_name) const;
    std::string get_array_keys(const std::string& var_name) const;
    std::vector<std::string> get_variable_names() const;

   private:
    struct VariableLookup {
        std::string value;
        bool is_set = false;
    };
    struct ArrayLookup {
        const IndexedArray* indexed = nullptr;
        const AssociativeArray* associative = nullptr;
        bool has_scalar = false;
    };
    VariableLookup lookup_variable(const std::string& name, bool include_value) const;
    VariableLookup lookup_global_scalar(const std::string& name, bool include_value) const;
    ArrayLookup lookup_array_join(const std::string& reference) const;

    bool assign_array_literal_impl(const std::string& name, const std::vector<std::string>& words,
                                   bool append, bool force_global);
    bool assign_associative_literal_impl(const std::string& name,
                                         const std::vector<std::string>& words, bool append,
                                         bool force_global);
    struct ParsedArrayReference {
        std::string name;
        std::string index;
        bool has_index = false;
    };

    VariableStack local_variable_stack;
    VariableMap recycled_local_scalars_;
    ArrayStack local_array_stack;
    ArrayMap global_array_variables;
    AssociativeArrayStack local_associative_array_stack;
    AssociativeArrayMap global_associative_array_variables;
    NamerefStack local_nameref_stack;
    AttributeStack local_attribute_stack;
    AttributeMap global_variable_attributes;
    std::unordered_set<std::string> global_declared_unset;
    std::vector<std::vector<std::string>> local_readonly_stack;
    mutable size_t lookup_depth_ = 0;
    NamerefMap global_nameref_variables;
    ExportedLocalsStack exported_locals_stack;
    std::chrono::steady_clock::time_point seconds_origin_ = std::chrono::steady_clock::now();
    long long seconds_offset_ = 0;
    bool seconds_unset_ = false;

    std::vector<std::vector<std::pair<std::string, std::optional<std::string>>>> saved_env_stack;

    bool parse_array_reference(const std::string& target, ParsedArrayReference& parsed) const;
    static bool parse_array_reference_view(std::string_view target, std::string_view& name,
                                           std::string_view& index, bool& has_index);
    std::optional<long long> evaluate_array_index_expression(std::string_view expr,
                                                             const IndexedArray* array = nullptr,
                                                             bool* out_of_bounds = nullptr) const;

    std::string join_array_values(const IndexedArray& array) const;
    std::string join_array_keys(const IndexedArray& array) const;
    std::string join_associative_values(const AssociativeArray& array) const;
    std::string join_associative_keys(const AssociativeArray& array) const;

    size_t find_local_frame(const std::string& name) const;
    bool has_any_nameref() const;
    std::uint8_t attributes_for_frame(const std::string& name, size_t frame) const;
    std::string transform_assigned_value(const std::string& name, size_t frame,
                                         const std::string& current, const std::string& value,
                                         bool append) const;
    bool is_dynamic_bash_scalar(std::string_view name) const;
    bool is_dynamic_bash_array(std::string_view name) const;
    std::optional<std::string> read_dynamic_bash_scalar(std::string_view name) const;
    std::vector<std::string> read_dynamic_bash_array(std::string_view name) const;
    bool assign_scalar_in_frame(const std::string& name, const std::string& value, bool append,
                                size_t frame);

    IndexedArray* get_local_array(const std::string& name);
    const IndexedArray* get_local_array(const std::string& name) const;
    IndexedArray* get_global_array(const std::string& name);
    const IndexedArray* get_global_array(const std::string& name) const;
    AssociativeArray* get_local_associative_array(const std::string& name);
    const AssociativeArray* get_local_associative_array(const std::string& name) const;
    AssociativeArray* get_global_associative_array(const std::string& name);
    const AssociativeArray* get_global_associative_array(const std::string& name) const;

    bool assign_scalar_value(const std::string& name, const std::string& value, bool append,
                             bool local_scope);
    IndexedArray& prepare_indexed_array(const std::string& name, bool local_scope,
                                        bool keep_existing_values);
    bool assign_array_element_value(const std::string& name, const std::string& index_expr,
                                    const std::string& value, bool append, bool local_scope);
    bool assign_array_words(IndexedArray& target_array, const std::string& name, size_t frame,
                            const std::vector<std::string>& words, bool append);
    bool assign_associative_words(AssociativeArray& target_array, const std::string& name,
                                  size_t frame, const std::vector<std::string>& words);
    std::string normalize_associative_key(std::string_view key) const;
    bool has_global_scalar_binding(const std::string& name) const;
    std::string get_global_scalar_value(const std::string& name) const;
    void remove_global_scalar_binding(const std::string& name);

    std::string get_special_variable(const std::string& var_name) const;
};

#endif  // CJSH_CORE_SRC_INTERPRETER_VARIABLE_MANAGER_H
