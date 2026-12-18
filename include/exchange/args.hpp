#pragma once
// Tiny "--name value" / "--flag" command-line parser shared by the apps.
#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>

namespace exch {

class Args {
public:
    Args(int argc, char** argv) {
        for (int i = 1; i < argc; ++i) {
            std::string a = argv[i];
            if (a.rfind("--", 0) != 0) {
                std::fprintf(stderr, "error: unexpected argument '%s'\n", argv[i]);
                std::exit(2);
            }
            a = a.substr(2);
            if (i + 1 < argc && std::string(argv[i + 1]).rfind("--", 0) != 0) {
                values_[a] = argv[++i];
            } else {
                values_[a] = "1";  // a flag
            }
        }
    }

    std::string str(const std::string& k, const std::string& def) const {
        auto it = values_.find(k);
        return it == values_.end() ? def : it->second;
    }
    long num(const std::string& k, long def) const {
        auto it = values_.find(k);
        return it == values_.end() ? def : std::strtol(it->second.c_str(), nullptr, 10);
    }
    bool flag(const std::string& k) const { return values_.count(k) != 0; }

private:
    std::map<std::string, std::string> values_;
};

}  // namespace exch
