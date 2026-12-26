/*
  pipeline_timer.h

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

#ifndef CJSH_CORE_SRC_INTERPRETER_PIPELINE_TIMER_H
#define CJSH_CORE_SRC_INTERPRETER_PIPELINE_TIMER_H

#include <sys/types.h>

#include <chrono>
#include <cstdint>

// Measure a pipeline after the keyword time. The destructor writes the times to standard error in
// the format of TIMEFORMAT, or in the POSIX format after time -p.
class PipelineTimer {
   public:
    explicit PipelineTimer(bool posix_format);
    ~PipelineTimer();

    PipelineTimer(const PipelineTimer&) = delete;
    PipelineTimer& operator=(const PipelineTimer&) = delete;

   private:
    struct CpuTime {
        std::int64_t user;
        std::int64_t system;
    };
    static CpuTime cpu_time();
    void print() const;

    bool posix_format_;
    pid_t owner_;
    CpuTime cpu_start_;
    std::chrono::steady_clock::time_point start_;
};

#endif  // CJSH_CORE_SRC_INTERPRETER_PIPELINE_TIMER_H
