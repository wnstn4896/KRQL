#pragma once

#include <fstream>
#include <string>
#include <vector>

namespace krql {

// 명세에서 ```이름 블록의 줄을 모두 모은다.
inline std::vector<std::string> spec_lines(const std::string& block) {
    std::ifstream file(KRQL_PARSER_SPEC);
    std::vector<std::string> lines;
    std::string line;
    bool inside = false;
    while (std::getline(file, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        if (line.starts_with("```")) {
            inside = line == "```" + block;
        } else if (inside && !line.empty()) {
            lines.push_back(line);
        }
    }
    return lines;
}

}  // namespace krql
