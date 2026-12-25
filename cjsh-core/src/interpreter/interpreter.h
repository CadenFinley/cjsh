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
#include <functional>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "control_flow.h"
#include "error_out.h"
#include "function_evaluator.h"
#include "function_ref.h"
#include "parser.h"
#include "pattern_matcher.h"
#include "syntax_tree.h"
#include "variable_manager.h"

class ParameterExpansionEvaluator;

class ShellScriptInterpreter {
   public:
    static constexpr int exit_command_not_found = 127;

    // A forked stage child calls this just before it runs a ( ... ) stage, so the
    // child itself becomes the subshell instead of forking again.
    void run_next_subshell_in_place() {
        run_next_subshell_in_place_ = true;
    }

    ShellScriptInterpreter();
    ~ShellScriptInterpreter();

    ShellScriptInterpreter(const ShellScriptInterpreter&) = delete;
    ShellScriptInterpreter& operator=(const ShellScriptInterpreter&) = delete;
    ShellScriptInterpreter(ShellScriptInterpreter&&) = delete;
    ShellScriptInterpreter& operator=(ShellScriptInterpreter&&) = delete;

    void set_parser(Parser* parser);
    void set_error_source(const std::string& source);
    const std::string& get_error_source() const;

    // Run each complete command of the source in turn. The syntax tree decides
    // where each one ends and which branches to execute.
    // FIRST_LINE counts the lines before source, for error line numbers. With
    // ALIASES_EXPANDED, the text of its complete commands has its aliases expanded.
    int execute_source(const std::string& source, size_t first_line = 0,
                       bool aliases_expanded = false, bool skip_validation = false,
                       bool sourced_file = false);
    int execute_eval(const std::string& source);
    // Expand shell substitutions without word splitting or pathname expansion.
    std::string expand_substitutions(std::string text);

    // Split TEXT at IFS characters and expand each word, except for pathname expansion.
    // Quotes in TEXT keep their meaning. An open quote ends with the text.
    std::vector<std::string> expand_word_list(std::string text);

    struct PromptExpansion {
        syntax::Span span;
        std::string value;
    };
    std::vector<PromptExpansion> expand_prompt(std::string_view text);

    struct ErrorPosition {
        size_t line_number;
        size_t column_start;
        size_t column_end;
    };

    struct SyntaxError {
        ErrorPosition position;
        ErrorSeverity severity;
        std::string error_code;
        std::string message;
        std::string suggestion;

        SyntaxError(size_t line_num, const std::string& msg);
        SyntaxError(ErrorPosition pos, ErrorSeverity sev, const std::string& code,
                    const std::string& msg, const std::string& suggestion = "");
    };

    std::vector<SyntaxError> validate_input(const std::string& source);
    std::vector<SyntaxError> validate_script_syntax(const std::vector<std::string>& lines);

    std::vector<SyntaxError> validate_comprehensive_syntax(const std::vector<std::string>& lines);

    std::vector<SyntaxError> validate_variable_usage(const std::vector<std::string>& lines,
                                                     bool include_usage = true);

    std::vector<SyntaxError> validate_redirection_syntax(const std::vector<std::string>& lines);

    std::vector<SyntaxError> validate_arithmetic_expressions(const std::vector<std::string>& lines);

    std::vector<SyntaxError> validate_parameter_expansions(const std::vector<std::string>& lines);

    std::vector<SyntaxError> validate_pipeline_syntax(const std::vector<std::string>& lines);

    std::vector<SyntaxError> validate_function_syntax(const std::vector<std::string>& lines);

    std::vector<SyntaxError> validate_loop_syntax(const std::vector<std::string>& lines);

    std::vector<SyntaxError> validate_conditional_syntax(const std::vector<std::string>& lines);

    std::vector<SyntaxError> validate_array_syntax(const std::vector<std::string>& lines);

    std::vector<SyntaxError> validate_heredoc_syntax(const std::vector<std::string>& lines);

    bool has_function(const std::string& name) const;
    bool resolves_to_function(const std::string& name) const;
    bool unset_function(const std::string& name);
    std::vector<std::string> get_function_names() const;
    std::optional<std::string> get_function_definition_text(const std::string& name) const;
    int invoke_function(const std::vector<std::string>& args);

    std::string expand_parameter_expression(
        const std::string& param_expr,
        const std::function<std::string(const std::string&)>& operand_expander = {},
        size_t name_end = 1,
        const std::function<std::string(const std::string&)>& pattern_expander = {},
        std::vector<std::string>* elements = nullptr);

    std::string get_variable_value(const std::string& var_name);

    long long evaluate_arithmetic_expression(std::string_view expr);

    void set_local_variable(const std::string& name, const std::string& value);
    bool is_local_variable(const std::string& name) const;
    bool unset_local_variable(const std::string& name);
    void mark_local_as_exported(const std::string& name);
    bool in_function_scope() const;
    size_t function_scope_depth() const {
        return variable_manager.function_scope_depth();
    }
    void push_source_scope();
    void pop_source_scope();
    bool in_source_scope() const;
    size_t source_scope_depth() const {
        return source_depth;
    }

    struct CallFrame {
        std::string funcname;
        std::string source;
        size_t call_line = 0;
    };
    void push_call_frame(std::string funcname, std::string source, size_t call_line) {
        call_stack_.push_back({std::move(funcname), std::move(source), call_line});
    }
    void pop_call_frame() {
        if (!call_stack_.empty()) {
            call_stack_.pop_back();
        }
    }
    const std::vector<CallFrame>& get_call_stack() const {
        return call_stack_;
    }

    ControlFlowState& control_flow_state() {
        return control_flow;
    }
    int enclosing_loop_count() const {
        return loop_depth;
    }

    VariableManager& get_variable_manager();

   private:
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

    struct ParamExpandContext {
        const std::string* element = nullptr;
        const std::function<std::string(const std::string&)>* operand_expander = nullptr;
        const std::function<std::string(const std::string&)>* pattern_expander = nullptr;
        std::optional<std::string>* operand_cache = nullptr;
        std::optional<std::string>* pattern_cache = nullptr;
        bool cache_operands = false;
    };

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

    struct TreeNode {
        const syntax::Command* command = nullptr;
        std::string_view source;
        size_t line = 0;
        size_t pipeline_stage = 0;
        size_t pipeline_size = 0;
        std::string assignment_command;
        int empty_command_status = 0;
    };

    void expand_here_document(std::string& body);
    bool variable_is_set(const std::string& var_name);
    int set_last_status(int code);
    int run_pipeline(const std::vector<Command>& cmds);

    function_evaluator::FunctionMap::const_iterator resolve_function(const std::string& name) const;
    int execute_function_call(function_evaluator::FunctionMap::const_iterator function,
                              std::vector<std::string> parameters);
    int assign_array_values(const std::string& name, const std::vector<std::string>& elements,
                            bool append);
    int handle_env_assignment(const std::vector<std::string>& expanded_args,
                              int default_status = 0);
    int dispatch_arguments(Command command);
    int execute_nofork_substitution(const syntax::WordPart::Substitution& substitution,
                                    std::string_view source, size_t begin, size_t line,
                                    std::string& value);
    int with_tree_command(size_t line, cjsh::FunctionRef<int()> action);
    std::optional<int> try_alias_pipeline(const syntax::Pipeline& pipeline, std::string_view source,
                                          std::string_view terminator, size_t line);
    int execute_expanded_pipeline(const syntax::Pipeline& pipeline, std::string_view source,
                                  std::string_view terminator, size_t pipeline_line);
    void expand_arguments(const syntax::Command& command, std::string_view source,
                          Command& prepared);
    ProcessSubstitution prepare_process_substitution(const syntax::WordPart& part,
                                                     std::string_view source);

    bool should_interpret_as_cjsh_script(const std::string& path) const;
    static void check_expansion_signals();
    // True after a fatal parameter expansion error. The script stops then.
    static bool parameter_expansion_failed();
    int execute_tree_list(const syntax::List& list, std::string_view source, size_t begin,
                          size_t line, bool source_command = false);
    // Run a compound command without its redirections. LINE counts the source
    // lines before the command.
    int handle_runtime_exception(const std::runtime_error& error);
    int execute_conditional(const std::vector<syntax::Word>& words, std::string_view source);
    int execute_compound(const syntax::Command& command, std::string_view source, size_t line);
    int execute_subshell_body(cjsh::FunctionRef<int()> body, bool job_child);
    // Read $(< file) or $(< <(cmd)) directly in non-POSIX modes without an external cat.
    bool try_input_redirection_substitution(const syntax::List& body, std::string_view source,
                                            std::string& output, int& status);
    // Run a tiny $(echo ...) or $(printf ...) in this process instead of a forked child.
    // Returns false, having run nothing, unless the body is provably free of side effects.
    bool try_inline_substitution(const syntax::List& body, std::string_view source,
                                 std::string& output, int& status);
    // Spawn a simple external $(cmd ...) directly with posix_spawn and stdout capture.
    // Returns false without running the command when the forked shell path is required.
    bool try_spawn_substitution(const syntax::List& body, std::string_view source,
                                std::string& output, int& status);
    // Expand word parts after begin without field splitting or pathname expansion.
    // Return false when the tree does not support a part.
    std::string expand_match_word(const syntax::Word& word, std::string_view source, bool pattern,
                                  bool expand_tilde = false);
    std::string expand_tree_parameter(
        const syntax::WordPart& part, std::string_view source, bool quoted,
        const std::function<void(const syntax::Word&, const std::optional<std::string>&)>&
            emit_default = {},
        std::vector<std::string>* elements = nullptr);
    void transform_array_fields(const syntax::WordPart& part, std::string_view source, bool quoted,
                                const std::string& name, std::string_view operation,
                                std::vector<std::string>& values);
    std::string expand_parameter_operand(
        const syntax::WordPart& part, std::string_view source, bool quoted, syntax::Span span,
        const std::function<void(const syntax::Word&, const std::optional<std::string>&)>&
            emit_default,
        bool pattern = false, bool unescape_all_backslashes = false);
    bool expand_word_value(const syntax::Word& word, std::string_view source, size_t begin,
                           std::string& out);
    bool evaluate_arithmetic_part(const syntax::WordPart& part, std::string_view source,
                                  long long& out);
    bool expand_value_part(const syntax::WordPart& part, std::string_view source, bool quoted,
                           std::string& out);
    std::optional<int> try_tree_assignments(const syntax::Command& command, std::string_view source,
                                            bool redirections_applied = false,
                                            int default_status = 0);
    void expand_word_fields(const syntax::Word& word, std::string_view source,
                            std::vector<std::string>& out,
                            std::vector<ProcessSubstitution>* substitutions = nullptr,
                            bool pathname_expansion = true);
    void expand_array_element_fields(const syntax::Word& element, std::string_view source,
                                     std::vector<std::string>& out,
                                     std::vector<ProcessSubstitution>* substitutions = nullptr);
    int run_tree_node(const TreeNode& node);
    int stop_input(int status);

    Parser* parser = nullptr;
    std::unique_ptr<ParameterExpansionEvaluator> param_evaluator_;
    ParamExpandContext* active_param_context_ = nullptr;
    size_t source_depth = 0;
    // expand_value_part writes nothing for this part, which an append already holds.
    const syntax::WordPart* skipped_part_ = nullptr;
    const char* expanded_alias_source = nullptr;
    size_t eval_execution_depth = 0;
    size_t sourced_file_depth = 0;
    std::string error_source;
    std::vector<CallFrame> call_stack_;
    function_evaluator::FunctionMap functions;
    VariableManager variable_manager;
    int loop_depth = 0;
    // The depth of the last block that errexit or a syntax error ended. The tree
    // path stops the rest of its input only after a block that it called itself.
    int input_stop_depth = 0;
    int arithmetic_recursion_depth_ = 0;
    std::optional<int> pending_assignment_exit_status;
    ControlFlowState control_flow;
    PatternMatcher pattern_matcher;
    bool skip_validation_mode = false;
    bool run_next_subshell_in_place_ = false;
    bool subshell_tail_exec_allowed_ = false;
    // True after run_tree_node ran a compound command other than a subshell. Its
    // commands applied errexit and the ERR trap, so the status does not again.
    bool tree_status_exempt = false;
    bool compound_header_failed_ = false;
    bool list_abort_ = false;
    // True while a POSIX command runs whose alias the text expansion did not expand.
    bool runtime_aliases = false;
    // True while a pipeline that set -v printed runs on another path.
    bool verbose_printed = false;
    static int block_depth();
};

#endif  // CJSH_CORE_SRC_INTERPRETER_INTERPRETER_H
