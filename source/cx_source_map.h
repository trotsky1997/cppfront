// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
// Source mapping for the CX fork. No text in a C++ line directive is used.

#ifndef CPP2_CX_SOURCE_MAP_H
#define CPP2_CX_SOURCE_MAP_H

#include <fstream>
#include <string>
#include <string_view>

namespace cpp2::cx_language {

class source_map {
    std::ofstream output;
    std::string path;
    std::size_t physical = 1;
    bool mapped = false;

public:
    auto open(std::string const& filename) -> bool {
        path = filename + ".cxmap";
        output.open(path, std::ios::binary | std::ios::trunc);
        physical = 1;
        mapped = false;
        return output.is_open();
    }

    // Only the first non-whitespace token with a source location on a
    // physical line wins. Synthetic text advances the physical counter
    // without inventing locations. The offset of a multiline source token
    // comes from original input lines, never user-supplied #line data.
    auto observe(std::string_view text, lineno_t line, std::size_t limit) -> void {
        auto origin = line > 0 ? static_cast<std::size_t>(line) : std::size_t{0};
        while (!text.empty()) {
            auto end = text.find('\n');
            if (!mapped && origin && origin < limit
                && text.substr(0, end).find_first_not_of(" \t\r\f\v") != text.npos)
            {
                output << physical << '\t' << origin << '\n';
                mapped = true;
            }
            if (end == text.npos) {
                return;
            }
            ++physical;
            if (origin) {
                ++origin;
            }
            mapped = false;
            text.remove_prefix(end + 1);
        }
    }

    auto finish() -> bool {
        output.close();
        return output.good();
    }

    auto abandon() -> void {
        if (output.is_open()) {
            output.close();
        }
        if (!path.empty()) {
            std::remove(path.c_str());
        }
    }
};

} // namespace cpp2::cx_language

#endif
