/*
  interpreter.h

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

#ifndef CJSH_CORE_SRC_INTERPRETER_INTERPRETER_H
#define CJSH_CORE_SRC_INTERPRETER_INTERPRETER_H

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "control_flow.h"
#include "error_out.h"
#include "function_evaluator.h"
#include "function_ref.h"
#include "parser.h"
#include "pattern_matcher.h"
#include "syntax_tree.h"
#include "variable_manager.h"

class ShellScriptInterpreter {
   public:
    static constexpr int exit_command_not_found = 127;

    ShellScriptInterpreter();
    ~ShellScriptInterpreter();

    ShellScriptInterpreter(const ShellScriptInterpreter&) = delete;
    ShellScriptInterpreter& operator=(const ShellScriptInterpreter&) = delete;
    ShellScriptInterpreter(ShellScriptInterpreter&&) = delete;
    ShellScriptInterpreter& operator=(ShellScriptInterpreter&&) = delete;

    void set_parser(Parser* parser);
    void set_error_source(const std::string& source);
    const std::string& get_error_source() const;

    int execute_block(const std::vector<std::string>& lines, bool skip_validation = false,
                      std::optional<bool> aliases_preexpanded = std::nullopt,
                      function_evaluator::SyntaxValidationCache* syntax_cache = nullptr);
    std::vector<std::string> parse_into_lines(const std::string& script);
    // Run each complete command of the source in turn. The syntax tree decides
    // where each one ends and which branches to execute.
    // FIRST_LINE counts the lines before source, for error line numbers. With
    // ALIASES_EXPANDED, the text of its complete commands has its aliases expanded.
    int execute_source(const std::string& source, size_t first_line = 0,
                       bool aliases_expanded = false, bool skip_validation = false);
    // Run the compound command that a pipeline stage names as __CJSH_TREE_COMMAND__ ID.
    int run_tree_node(const std::string& id);
    // The source text of that compound command, for job lists.
    std::string tree_node_text(const std::string& id) const;
    bool needs_additional_input(const std::vector<std::string>& lines);

    enum class ErrorCategory : std::uint8_t {
        SYNTAX,
        CONTROL_FLOW,
        REDIRECTION,
        VARIABLES,
        COMMANDS,
        SEMANTICS,
        STYLE,
        PERFORMANCE
    };

    struct ErrorPosition {
        size_t line_number;
        size_t column_start;
        size_t column_end;
    };

    struct SyntaxError {
        ErrorPosition position;
        ErrorSeverity severity;
        ErrorCategory category;
        std::string error_code;
        std::string message;
        std::string line_content;
        std::string suggestion;
        std::vector<std::string> related_info;
        std::string documentation_url;
        bool check_on_execution = false;

        SyntaxError(size_t line_num, const std::string& msg, const std::string& line_content);
        SyntaxError(ErrorPosition pos, ErrorSeverity sev, ErrorCategory cat,
                    const std::string& code, const std::string& msg,
                    const std::string& line_content = "", const std::string& suggestion = "");
    };

    std::vector<SyntaxError> validate_script_syntax(const std::vector<std::string>& lines,
                                                    bool in_function_body = false);
    bool has_syntax_errors(const std::vector<std::string>& lines, bool print_errors = true,
                           bool parsed_compound = false);

    std::vector<SyntaxError> validate_comprehensive_syntax(const std::vector<std::string>& lines,
                                                           bool check_semantics = true,
                                                           bool check_style = false);

    std::vector<SyntaxError> validate_variable_usage(const std::vector<std::string>& lines,
                                                     bool include_usage = true);

    std::vector<SyntaxError> validate_command_existence();

    std::vector<SyntaxError> validate_redirection_syntax(const std::vector<std::string>& lines);

    std::vector<SyntaxError> validate_arithmetic_expressions(const std::vector<std::string>& lines);

    std::vector<SyntaxError> validate_parameter_expansions(const std::vector<std::string>& lines);

    std::vector<SyntaxError> analyze_control_flow();

    std::vector<SyntaxError> check_style_guidelines(const std::vector<std::string>& lines);

    std::vector<SyntaxError> validate_pipeline_syntax(const std::vector<std::string>& lines);

    std::vector<SyntaxError> validate_function_syntax(const std::vector<std::string>& lines);

    std::vector<SyntaxError> validate_loop_syntax(const std::vector<std::string>& lines);

    std::vector<SyntaxError> validate_conditional_syntax(const std::vector<std::string>& lines);

    std::vector<SyntaxError> validate_array_syntax(const std::vector<std::string>& lines);

    std::vector<SyntaxError> validate_heredoc_syntax(const std::vector<std::string>& lines);

    bool has_function(const std::string& name) const;
    bool unset_function(const std::string& name);
    std::vector<std::string> get_function_names() const;
    int invoke_function(const std::vector<std::string>& args);

    bool try_expand_here_document(std::string& body);
    std::string expand_parameter_expression(
        const std::string& param_expr, bool quoted = false,
        const std::function<std::string(const std::string&)>& operand_expander = {},
        size_t name_end = 1,
        const std::function<std::string(const std::string&)>& pattern_expander = {});

    std::string get_variable_value(const std::string& var_name);

    long long evaluate_arithmetic_expression(const std::string& expr);

    void push_function_scope();
    void pop_function_scope();
    void set_local_variable(const std::string& name, const std::string& value);
    bool is_local_variable(const std::string& name) const;
    bool unset_local_variable(const std::string& name);
    void mark_local_as_exported(const std::string& name);
    bool in_function_scope() const;
    void push_source_scope();
    void pop_source_scope();
    bool in_source_scope() const;

    ControlFlowState& control_flow_state() {
        return control_flow;
    }
    int enclosing_loop_count() const {
        return loop_depth;
    }

    class LoopScope {
       public:
        explicit LoopScope(ShellScriptInterpreter& owner) : owner_(owner) {
            ++owner_.loop_depth;
        }
        ~LoopScope() {
            --owner_.loop_depth;
        }
        LoopScope(const LoopScope&) = delete;
        LoopScope& operator=(const LoopScope&) = delete;

       private:
        ShellScriptInterpreter& owner_;
    };

    VariableManager& get_variable_manager();

   private:
    struct StructuralSyntax {
        std::vector<std::string> lines;
        bool posix_mode;
        std::vector<SyntaxError> script_errors;
        std::optional<std::vector<SyntaxError>> loop_errors;
        std::optional<std::vector<SyntaxError>> conditional_errors;
    };
    std::optional<StructuralSyntax> structural_syntax;
    StructuralSyntax take_structural_syntax(const std::vector<std::string>& lines);

    Parser* parser = nullptr;
    function_evaluator::FunctionMap functions;

    VariableManager variable_manager;
    PatternMatcher pattern_matcher;

    bool variable_is_set(const std::string& var_name);
    int set_last_status(int code);
    int run_pipeline(const std::vector<Command>& cmds);

    int execute_subshell(const std::string& subshell_content, bool preexpanded = false);
    int execute_function_call(const std::vector<std::string>& expanded_args);
    int assign_array_values(const std::string& name, const std::vector<std::string>& elements,
                            bool append);
    int handle_env_assignment(const std::vector<std::string>& expanded_args);
    int dispatch_arguments(std::vector<std::string> args);
    int execute_text_lines(const std::vector<std::string>& lines, bool single_pipeline);
    int with_validated_input(const std::vector<std::string>& lines, bool skip_validation,
                             std::optional<bool> preexpanded,
                             function_evaluator::SyntaxValidationCache* syntax_cache,
                             cjsh::FunctionRef<int(bool)> action);
    std::optional<int> try_alias_pipeline(const syntax::Pipeline& pipeline, std::string_view source,
                                          std::string_view terminator, size_t line);
    int execute_expanded_pipeline(
        const syntax::Pipeline& pipeline, std::string_view source, std::string_view terminator,
        cjsh::FunctionRef<std::string(const syntax::Command&)> register_node);
    void expand_arguments(const syntax::Command& command, std::string_view source,
                          cjsh::FunctionRef<void(size_t, std::string, size_t)> emit);
    std::optional<int> try_execute_quick_command(const std::string& command);
    std::optional<int> try_execute_simple_block(const std::vector<std::string>& lines);

    size_t current_line_number = 1;
    std::optional<int> last_substitution_exit_status;
    std::optional<int> pending_assignment_exit_status;

    struct ValidationScope {
        bool& mode;
        bool previous;
        ValidationScope(bool& mode, bool skip) : mode(mode), previous(mode) {
            mode = mode || skip;
        }
        ~ValidationScope() {
            mode = previous;
        }
    };
    bool skip_validation_mode = false;
    bool aliases_preexpanded = false;
    std::string error_source;
    size_t source_depth = 0;
    ControlFlowState control_flow;

    bool should_interpret_as_cjsh_script(const std::string& path) const;
    int execute_cjsh_script(const std::string& path);

    int evaluate_logical_condition_internal(const std::string& condition,
                                            cjsh::FunctionRef<int(const std::string&)> executor);

    static void check_expansion_signals();
    std::string expand_all_substitutions(const std::string& input,
                                         cjsh::FunctionRef<int(const std::string&)> executor,
                                         bool command_context = false);

    struct BlockHandlerResult {
        bool handled;
        int exit_code;
        size_t next_line_index;
    };

    BlockHandlerResult try_dispatch_block_statement(
        const std::vector<std::string>& lines, size_t line_index, const std::string& line,
        cjsh::FunctionRef<int(const std::vector<std::string>&, size_t&)> handle_if_block,
        cjsh::FunctionRef<int(const std::vector<std::string>&, size_t&)> handle_for_block,
        cjsh::FunctionRef<int(const std::vector<std::string>&, size_t&)> handle_select_block,
        cjsh::FunctionRef<int(const std::vector<std::string>&, size_t&)> handle_while_block,
        cjsh::FunctionRef<int(const std::vector<std::string>&, size_t&)> handle_until_block,
        cjsh::FunctionRef<int(const std::vector<std::string>&, size_t&)> handle_case_block);

    int loop_depth = 0;
    // True after a fatal parameter expansion error. The script stops then.
    static bool parameter_expansion_failed();
    // VALIDATION is the source text of the complete command, or null for the body
    // of a compound command, which was validated with its complete command.
    int execute_tree_list(const syntax::List& list, std::string_view source, size_t begin,
                          size_t line, const std::string* validation);
    // Run a compound command without its redirections. LINE counts the source
    // lines before the command.
    static int handle_runtime_exception(const std::string& text, const std::runtime_error& error,
                                        size_t line);
    int execute_arithmetic_command(const std::string& expression, bool negate,
                                   cjsh::FunctionRef<int(const std::string&)> executor);
    int execute_compound(const syntax::Command& command, std::string_view source, size_t line);
    int execute_subshell_body(cjsh::FunctionRef<int()> body);
    // Expand the parts of word that start at or after begin, for a value that gets
    // no field splitting and no pathname expansion. False when a part needs the
    // legacy expansion.
    std::string expand_match_word(const syntax::Word& word, std::string_view source, bool pattern);
    std::optional<int> try_string_comparisons(const syntax::Command& command,
                                              std::string_view source);
    std::string expand_tree_parameter(
        const syntax::WordPart& part, std::string_view source, bool quoted,
        const std::function<void(const syntax::Word&, const std::optional<std::string>&)>&
            emit_default = {});
    std::string expand_parameter_operand(
        const syntax::WordPart& part, std::string_view source, bool quoted, syntax::Span span,
        const std::function<void(const syntax::Word&, const std::optional<std::string>&)>&
            emit_default,
        bool pattern = false);
    bool expand_word_value(const syntax::Word& word, std::string_view source, size_t begin,
                           std::string& out);
    bool expand_value_part(const syntax::WordPart& part, std::string_view source, bool quoted,
                           std::string& out);
    // Run a command that has only assignments from its word parts. No value when the
    // command needs the legacy bridge.
    std::optional<int> try_tree_assignments(const syntax::Command& command,
                                           std::string_view source,
                                           bool redirections_applied = false);
    // Expand a word into fields: field splitting of unquoted expansions and pathname
    // expansion. Call only when word_fields_supported is true for the word.
    std::vector<std::string> expand_word_fields(const syntax::Word& word, std::string_view source);
    // The text of a simple command for the legacy bridge, with each word expanded
    // from its parts and written as quoted fields. No value when a word needs the
    // legacy expansion.
    std::optional<std::string> render_expanded_command(
        const syntax::Command& command, std::string_view source,
        const std::vector<std::string>& redirections);
    // expand_value_part writes nothing for this part, which an append already holds.
    const syntax::WordPart* skipped_part_ = nullptr;
    // The compound commands that pipeline stages name, by ID. Each entry lives while
    // its pipeline runs. A forked child keeps a copy.
    struct TreeNode {
        const syntax::Command* command = nullptr;
        std::string_view source;
        size_t line = 0;
        size_t pipeline_stage = 0;
        size_t pipeline_size = 0;
        std::string assignment_command;
    };
    std::unordered_map<size_t, TreeNode> tree_nodes;
    size_t next_tree_node = 0;
    // True after run_tree_node ran a compound command other than a subshell. Its
    // commands applied errexit and the ERR trap, so the status does not again.
    bool tree_status_exempt = false;
    // True when the next execute_block call gets one pipeline of the tree. It does
    // not split its text again at ;, &&, ||, or &.
    bool next_block_single_pipeline = false;
    // True while a POSIX command runs whose alias the text expansion did not expand.
    bool runtime_aliases = false;
    const char* expanded_alias_source = nullptr;
    // True while a pipeline that set -v printed runs on another path.
    bool verbose_printed = false;
    // The number of source lines before the text of the next execute_block call.
    // The tree dispatch sets it. Error line numbers count from it.
    size_t next_block_line_base = 0;
    size_t block_line_base = 0;
    // The lines that the next execute_block call validates instead of its own.
    // The tree path validates each complete command once, as one line.
    struct BlockValidation {
        std::vector<std::string> lines;
        bool compound = false;
    };
    std::optional<BlockValidation> next_block_validation;
    // The depth of the last block that errexit or a syntax error ended. The tree
    // path stops the rest of its input only after a block that it called itself.
    int input_stop_depth = 0;
    int stop_input(int status);
    static int block_depth();
};

#endif  // CJSH_CORE_SRC_INTERPRETER_INTERPRETER_H
