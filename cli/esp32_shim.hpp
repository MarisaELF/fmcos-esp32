#pragma once

// ESP32 shim for Linux-specific features
// This allows us to use the original CLI code with minimal changes

#include <cstdio>
#include <iostream>
#include <sstream>
#include <string>
#include <memory>
#include <functional>

// Redirect std::cout and std::cerr to printf
namespace {
    class PrintfStreambuf : public std::streambuf {
    protected:
        int overflow(int c) override {
            if (c != EOF) {
                char ch = static_cast<char>(c);
                fwrite(&ch, 1, 1, stdout);
            }
            return c;
        }
        
        std::streamsize xsputn(const char* s, std::streamsize n) override {
            return fwrite(s, 1, n, stdout);
        }
    };
    
    class PrintfStream : public std::ostream {
    private:
        PrintfStreambuf buf;
    public:
        PrintfStream() : std::ostream(&buf) {}
    };
    
    static PrintfStream cout_instance;
    static PrintfStream cerr_instance;
}

#define std_cout cout_instance
#define std_cerr cerr_instance

// Mock isatty - always return true on ESP32 (we're always in a terminal)
inline int isatty(int fd) {
    (void)fd;
    return 1;
}

// Mock readline - use linenoise instead
#include "linenoise/linenoise.h"

class ReadlineCompat {
public:
    using CompletionProvider = std::function<std::vector<std::string>(
        const std::string&, int, int, const std::string&)>;
    
    bool load() { 
        linenoiseSetCompletionCallback(completion_callback);
        linenoiseSetMultiLine(1);
        linenoiseHistorySetMaxLen(100);
        return true;
    }
    
    void set_completion_provider(CompletionProvider provider) {
        provider_ = provider;
        g_instance = this;
    }
    
    std::optional<std::string> read_line(const std::string& prompt) {
        char* line = linenoise(prompt.c_str());
        if (!line) return std::nullopt;
        
        std::string result(line);
        if (!result.empty()) {
            linenoiseHistoryAdd(line);
        }
        linenoiseFree(line);
        return result;
    }
    
    void set_completion_callback(std::function<void()> cb) {
        (void)cb;  // Not used in ESP32 version
    }
    
    void on_startup(std::function<void()> cb) {
        (void)cb;  // Not used
    }
    
private:
    CompletionProvider provider_;
    static ReadlineCompat* g_instance;
    
    static void completion_callback(const char* buf, linenoiseCompletions* lc) {
        if (!g_instance || !g_instance->provider_) return;
        
        std::string line(buf);
        int cursor = static_cast<int>(line.length());
        
        // Find start of current word
        int start = cursor;
        while (start > 0 && line[start-1] != ' ') {
            start--;
        }
        
        std::string text = line.substr(start, cursor - start);
        
        // Call the provider
        auto completions = g_instance->provider_(text, start, cursor, line);
        
        // Add completions to linenoise
        for (const auto& completion : completions) {
            std::string full = line.substr(0, start) + completion;
            linenoiseAddCompletion(lc, full.c_str());
        }
    }
};

ReadlineCompat* ReadlineCompat::g_instance = nullptr;

// Disable dlopen-based features
#define DISABLE_READLINE_DLOPEN

