// diagnostics.hpp - error/warning collection and pretty printing
#pragma once
#include <string>
#include <vector>
#include <print>
#include <string_view>
#include <algorithm>

namespace max {

enum class Severity { Error, Warning };

struct Diagnostic {
    Severity severity;
    std::string message;
    int line = 0;
    int col = 0;
};

class DiagnosticEngine {
public:
    DiagnosticEngine(std::string filename, std::string source)
        : filename_(std::move(filename)), source_(std::move(source)) {}

    void error(int line, int col, std::string message) {
        diags_.push_back({Severity::Error, std::move(message), line, col});
        hadError_ = true;
    }
    void warn(int line, int col, std::string message) {
        diags_.push_back({Severity::Warning, std::move(message), line, col});
    }

    [[nodiscard]] bool hasErrors() const { return hadError_; }
    [[nodiscard]] std::size_t errorCount() const {
        return static_cast<std::size_t>(std::count_if(diags_.begin(), diags_.end(),
            [](auto const& d) { return d.severity == Severity::Error; }));
    }
    // Added for `pytocppiler check` / `pytocppiler inspect`'s summary output - counts
    // warnings separately from errors so those two commands can report
    // "N error(s), M warning(s)" without the caller re-walking diags_
    // itself (it's private).
    [[nodiscard]] std::size_t warningCount() const {
        return static_cast<std::size_t>(std::count_if(diags_.begin(), diags_.end(),
            [](auto const& d) { return d.severity == Severity::Warning; }));
    }

    void printAll() const { for (auto const& d : diags_) print(d); }

private:
    [[nodiscard]] std::string_view lineText(int line) const {
        int current = 1;
        std::size_t start = 0;
        for (std::size_t i = 0; i < source_.size(); ++i) {
            if (current == line) {
                std::size_t end = source_.find('\n', i);
                if (end == std::string::npos) end = source_.size();
                return std::string_view(source_).substr(start, end - start);
            }
            if (source_[i] == '\n') { current++; start = i + 1; }
        }
        return {};
    }

    void print(Diagnostic const& d) const {
        std::string_view kind = d.severity == Severity::Error ? "error" : "warning";
        std::println(stderr, "{}:{}:{}: {}: {}", filename_, d.line, d.col, kind, d.message);
        auto text = lineText(d.line);
        if (!text.empty()) {
            std::println(stderr, "    {}", text);
            std::string caret(static_cast<std::size_t>(std::max(0, d.col - 1)), ' ');
            std::println(stderr, "    {}^", caret);
        }
    }

    std::string filename_;
    std::string source_;
    std::vector<Diagnostic> diags_;
    bool hadError_ = false;
};

} // namespace max
