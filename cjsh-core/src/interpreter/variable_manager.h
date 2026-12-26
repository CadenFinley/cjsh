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
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "associative_array.h"

class VariableManager {
   public:
    using VariableMap = std::unordered_map<std::string, std::optional<std::string>>;
    using VariableStack = std::vector<VariableMap>;
    using IndexedArray = std::map<long long, std::string>;
    using ArrayMap = std::unordered_map<std::string, IndexedArray>;
    using ArrayStack = std::vector<ArrayMap>;
    using AssociativeArray = ::AssociativeArray;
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
        AttrUnassigned = 1U << 3U,  // an array that a declaration made and nothing assigned
        AttrCapitalize = 1U << 4U,
    };

    // One element of an array literal. The key is the expanded text of [key]= or [key]+=.
    struct ArrayElement {
        std::string value;
        std::optional<std::string> key;
        bool append = false;
    };

    VariableManager() = default;

    VariableManager(const VariableManager&) = delete;
    VariableManager& operator=(const VariableManager&) = delete;
    VariableManager(VariableManager&&) = default;
    VariableManager& operator=(VariableManager&&) = default;

    // Record that the current process is a new subshell.
    void enter_subshell();
    void push_scope();
    void pop_scope();
    // Apply the effect of the local variable NAME now, and the outer one at the end of the scope.
    void apply_local_effect(const std::string& name);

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
    // The bindings that hide the global scalar of a name: locals and arrays.
    struct HidingBinding {
        size_t frame = 0;  // the number of scopes means the global scope
        std::optional<std::optional<std::string>> scalar;
        std::optional<IndexedArray> indexed;
        std::optional<AssociativeArray> associative;
    };
    // Take the hiding bindings out, so that a command can see its prefix assignment.
    std::vector<HidingBinding> take_hiding_bindings(const std::string& name);
    void restore_hiding_bindings(const std::string& name, std::vector<HidingBinding> bindings);
    TempScalarSnapshot bind_temporary_scalar(const std::string& name, const std::string& value);
    void restore_temporary_scalar(const TempScalarSnapshot& snapshot);
    void set_environment_variable(const std::string& name, const std::string& value);
    void set_pipeline_status_array(const std::vector<int>& statuses);
    bool assign_variable(const std::string& target, const std::string& value, bool append = false);
    // Append suffix to the scalar value of target, as assign_variable with append.
    // A global scalar grows in place, so the time does not depend on its length.
    bool append_to_variable(const std::string& target, std::string_view suffix);
    // The value that the variable would have after name+=suffix.
    std::string appended_value(const std::string& name, const std::string& suffix) const;
    bool assign_global_variable(const std::string& target, const std::string& value,
                                bool append = false);
    // Assign the elements of name=( ... ). An associative array keeps its type.
    bool assign_array_literal(const std::string& name, const std::vector<ArrayElement>& elements,
                              bool append, bool force_global = false);
    // Assign elements 0..N-1 as an indexed array.
    bool set_indexed_array_elements(const std::string& name,
                                    const std::vector<std::string>& elements,
                                    bool force_global = false);
    // Declare an indexed or associative array attribute without erasing matching existing elements.
    bool declare_array_attribute(const std::string& name, bool associative, bool local_scope,
                                 bool force_global);
    bool set_nameref(const std::string& name, const std::string& target, bool force_global = false);
    // Remove the nameref attribute while keeping its target string as a plain scalar value.
    bool clear_nameref_attribute(const std::string& name, bool force_global = false);
    // Mark a variable readonly. A local variable stays readonly until its function scope ends.
    void mark_readonly(const std::string& name);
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
    bool has_any_nameref() const;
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
    // The sorted names of all variables of the current function scope.
    std::vector<std::string> get_current_local_names() const;
    // Make a variable in the current function scope. With INHERIT, it gets the value and
    // attributes that the name has in the previous scope.
    void declare_local(const std::string& name, bool inherit);
    bool unset_local_variable(const std::string& name);
    bool unset_variable(const std::string& target, bool* invalid_subscript = nullptr);
    void mark_local_as_exported(const std::string& name);
    // The number of environment values that the current function scope restores at its end.
    size_t saved_export_count() const;
    // A local that an exporting builtin made from its own prefix saved the prefix value.
    // Replace that saved value with PREVIOUS and export the local.
    void correct_saved_export(const std::string& name, size_t first,
                              const std::optional<std::string>& previous);
    bool is_exported(const std::string& name) const;
    void clear_export(const std::string& name, bool force_global = false);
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

    // The variables that the shell computes for each read.
    static const std::vector<std::string_view>& dynamic_names();
    const std::string& bash_command() const {
        return bash_command_;
    }
    void set_bash_command(std::string text) {
        bash_command_ = std::move(text);
    }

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

    struct ParsedArrayReference {
        std::string name;
        std::string index;
        bool has_index = false;
    };

    VariableStack local_variable_stack;
    VariableMap recycled_local_scalars_;
    // The scope depth and name of each local variable that has an effect on the shell.
    std::vector<std::pair<size_t, std::string>> effective_locals_;
    std::vector<std::pair<size_t, std::string>> saved_getopts_pos_stack_;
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
    // The namerefs whose subscript the shell expands now.
    mutable std::unordered_set<std::string> expanding_namerefs_;
    NamerefMap global_nameref_variables;
    ExportedLocalsStack exported_locals_stack;
    std::chrono::steady_clock::time_point seconds_origin_ = std::chrono::steady_clock::now();
    long long seconds_offset_ = 0;
    // The dynamic variables that lost their special meaning because of unset.
    std::set<std::string, std::less<>> unset_dynamic_scalars_;
    long long subshell_level_ = 0;
    // State of the RANDOM generator. It has no value before the first use in each shell process.
    mutable std::optional<std::uint32_t> random_state_;
    std::string bash_command_;
    mutable std::uint32_t last_random_ = 0;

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
    size_t find_local_frame(const std::string& name, size_t limit) const;
    std::uint8_t attributes_for_frame(const std::string& name, size_t frame) const;
    std::string transform_assigned_value(const std::string& name, size_t frame,
                                         const std::string& current, const std::string& value,
                                         bool append) const;
    bool is_dynamic_bash_scalar(std::string_view name) const;
    // True for a dynamic scalar that an assignment changes and that unset removes.
    bool is_assignable_dynamic_scalar(std::string_view name) const;
    // True for LINENO while the name has its special meaning.
    bool is_line_number(std::string_view name) const;
    std::uint32_t next_random() const;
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
    void assign_indexed_elements(const std::string& name, size_t frame, IndexedArray& array,
                                 const std::vector<ArrayElement>& elements);
    void assign_associative_elements(const std::string& name, size_t frame, AssociativeArray& array,
                                     const std::vector<ArrayElement>& elements);
    void set_unassigned_attribute(const std::string& name, size_t frame, bool enable);
    std::string normalize_associative_key(std::string_view key) const;
    bool has_global_scalar_binding(const std::string& name) const;
    std::string get_global_scalar_value(const std::string& name) const;
    // A new local variable is exported when the variable that it hides is exported.
    void inherit_export(const std::string& name);
    void save_local_getopts_pos(const std::string& name);
    void mark_local_as_exported(const std::string& name, size_t frame);
    bool is_exported_local(const std::string& name, size_t frame) const;
    void hide_exported_array(const std::string& name, size_t frame) const;
    void unexport_local(const std::string& name, size_t frame);
    void remove_global_scalar_binding(const std::string& name);
    // An array keeps the export mark of the scalar that it replaces.
    void replace_global_scalar_with_array(const std::string& name);

    std::string get_special_variable(const std::string& var_name) const;
};

#endif  // CJSH_CORE_SRC_INTERPRETER_VARIABLE_MANAGER_H
