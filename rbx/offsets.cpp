#include "rbx/offsets.hpp"

#include <cctype>
#include <cerrno>
#include <cstdlib>
#include <fstream>
#include <sstream>

namespace Rbx {

namespace {

class JsonReader {
public:
    explicit JsonReader(const std::string& text) : text_(text) {}

    bool ReadDocument(std::map<std::string, std::map<std::string, uint64_t>>& out) {
        SkipSpace();
        if (!Consume('{')) return Fail("expected '{'");
        if (!ReadObjectBody(out, 0)) return false;
        SkipSpace();
        if (pos_ != text_.size()) return Fail("trailing data");
        return true;
    }

    const std::string& Error() const { return error_; }

private:
    const std::string& text_;
    size_t             pos_ = 0;
    std::string        error_;

    bool Fail(const std::string& message) {
        std::ostringstream stream;
        stream << message << " at byte " << pos_;
        error_ = stream.str();
        return false;
    }

    void SkipSpace() {
        while (pos_ < text_.size() &&
               std::isspace(static_cast<unsigned char>(text_[pos_]))) {
            ++pos_;
        }
    }

    bool Consume(char expected) {
        SkipSpace();
        if (pos_ >= text_.size() || text_[pos_] != expected) return false;
        ++pos_;
        return true;
    }

    bool Peek(char expected) {
        SkipSpace();
        return pos_ < text_.size() && text_[pos_] == expected;
    }

    bool ReadString(std::string& out) {
        if (!Consume('"')) return false;
        out.clear();
        while (pos_ < text_.size()) {
            char c = text_[pos_++];
            if (c == '"') return true;
            if (c == '\\') {
                if (pos_ >= text_.size()) return false;
                char escaped = text_[pos_++];
                switch (escaped) {
                    case 'n':  out += '\n'; break;
                    case 'r':  out += '\r'; break;
                    case 't':  out += '\t'; break;
                    case 'b':  out += '\b'; break;
                    case 'f':  out += '\f'; break;
                    default:   out += escaped; break;
                }
                continue;
            }
            out += c;
        }
        return false;
    }

    bool ReadNumber(uint64_t& out) {
        SkipSpace();
        size_t start = pos_;
        while (pos_ < text_.size()) {
            char c = text_[pos_];
            bool part = std::isdigit(static_cast<unsigned char>(c)) ||
                        (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F') ||
                        c == 'x' || c == 'X' || c == '-' || c == '+';
            if (!part) break;
            ++pos_;
        }
        if (start == pos_) return false;

        std::string token = text_.substr(start, pos_ - start);
        if (!token.empty() && token[0] == '-') return false;   // offsets are unsigned
        errno = 0;
        char* end = nullptr;
        unsigned long long value = std::strtoull(token.c_str(), &end, 0);
        if (errno != 0 || end != token.c_str() + token.size()) return false;
        out = static_cast<uint64_t>(value);
        return true;
    }

    // Skips any JSON value. Depth guard keeps malformed input from recursing
    // forever.
    bool SkipValue(int depth) {
        if (depth > 32) return Fail("nesting too deep");
        SkipSpace();
        if (pos_ >= text_.size()) return Fail("unexpected end");

        char c = text_[pos_];
        if (c == '"') {
            std::string ignored;
            return ReadString(ignored);
        }
        if (c == '{') {
            ++pos_;
            if (Peek('}')) { ++pos_; return true; }
            while (true) {
                std::string key;
                if (!ReadString(key)) return Fail("expected object key");
                if (!Consume(':')) return Fail("expected ':'");
                if (!SkipValue(depth + 1)) return false;
                if (Peek(',')) { ++pos_; continue; }
                return Consume('}');
            }
        }
        if (c == '[') {
            ++pos_;
            if (Peek(']')) { ++pos_; return true; }
            while (true) {
                if (!SkipValue(depth + 1)) return false;
                if (Peek(',')) { ++pos_; continue; }
                return Consume(']');
            }
        }

        // number / true / false / null — anything up to a delimiter
        size_t start = pos_;
        while (pos_ < text_.size()) {
            char d = text_[pos_];
            if (d == ',' || d == '}' || d == ']' ||
                std::isspace(static_cast<unsigned char>(d))) {
                break;
            }
            ++pos_;
        }
        if (start == pos_) return Fail("unexpected character");
        return true;
    }

    bool ReadObjectBody(std::map<std::string, std::map<std::string, uint64_t>>& out,
                        int depth) {
        if (depth > 4) return Fail("nesting too deep");
        while (true) {
            SkipSpace();
            if (Peek('}')) { ++pos_; return true; }

            std::string version;
            if (!ReadString(version)) return Fail("expected version key");
            if (!Consume(':')) return Fail("expected ':'");

            SkipSpace();
            if (!Peek('{')) {
                if (!SkipValue(depth + 1)) return false;
            } else {
                ++pos_;
                auto& bucket = out[version];
                if (!ReadOffsetBody(bucket, depth + 1)) return false;
            }

            SkipSpace();
            if (Peek(',')) { ++pos_; continue; }
            if (Peek('}')) { ++pos_; return true; }
            return Fail("expected ',' or '}'");
        }
    }

    bool ReadOffsetBody(std::map<std::string, uint64_t>& bucket, int depth) {
        if (depth > 4) return Fail("nesting too deep");
        while (true) {
            SkipSpace();
            if (Peek('}')) { ++pos_; return true; }

            std::string key;
            if (!ReadString(key)) return Fail("expected offset key");
            if (!Consume(':')) return Fail("expected ':'");

            SkipSpace();
            uint64_t value = 0;
            if (!ReadNumber(value)) {
                if (!SkipValue(depth + 1)) return false;
            } else {
                bucket[key] = value;
            }

            SkipSpace();
            if (Peek(',')) { ++pos_; continue; }
            if (Peek('}')) { ++pos_; return true; }
            return Fail("expected ',' or '}'");
        }
    }
};

bool IsPrefixMatch(const std::string& prefix, const std::string& value) {
    if (prefix.empty() || prefix.size() > value.size()) return false;
    return value.compare(0, prefix.size(), prefix) == 0;
}

} // namespace

bool OffsetStore::Load(const std::filesystem::path& path) {
    std::ifstream stream(path, std::ios::binary);
    if (!stream) {
        error_ = "offsets.json tidak ditemukan di " + path.string();
        return false;
    }

    std::ostringstream buffer;
    buffer << stream.rdbuf();
    return LoadFromText(buffer.str());
}

bool OffsetStore::LoadFromText(const std::string& json) {
    data_.clear();
    error_.clear();

    JsonReader reader(json);
    if (!reader.ReadDocument(data_)) {
        error_ = reader.Error();
        data_.clear();
        return false;
    }
    return true;
}

const std::map<std::string, uint64_t>* OffsetStore::ResolveBucket(
    const std::string& version) const {
    if (version.empty()) return nullptr;

    auto exact = data_.find(version);
    if (exact != data_.end()) return &exact->second;

    // Roblox version keys sometimes carry a build suffix the property does not.
    const std::map<std::string, uint64_t>* best = nullptr;
    size_t bestLength = 0;
    for (const auto& entry : data_) {
        if (entry.first == "default") continue;
        if (IsPrefixMatch(entry.first, version) || IsPrefixMatch(version, entry.first)) {
            if (entry.first.size() > bestLength) {
                best = &entry.second;
                bestLength = entry.first.size();
            }
        }
    }
    if (best) return best;

    auto fallback = data_.find("default");
    if (fallback != data_.end()) return &fallback->second;
    return nullptr;
}

bool OffsetStore::HasVersion(const std::string& version) const {
    auto exact = data_.find(version);
    if (exact != data_.end()) return true;
    auto fallback = data_.find("default");
    return fallback != data_.end();
}

std::optional<uint64_t> OffsetStore::Get(const std::string& version,
                                         const std::string& key) const {
    const auto* bucket = ResolveBucket(version);
    if (!bucket) return std::nullopt;
    auto value = bucket->find(key);
    if (value == bucket->end()) return std::nullopt;
    return value->second;
}

std::vector<std::string> OffsetStore::Versions() const {
    std::vector<std::string> versions;
    versions.reserve(data_.size());
    for (const auto& entry : data_) versions.push_back(entry.first);
    return versions;
}

std::vector<std::string> OffsetStore::Keys(const std::string& version) const {
    std::vector<std::string> keys;
    const auto* bucket = ResolveBucket(version);
    if (!bucket) return keys;
    keys.reserve(bucket->size());
    for (const auto& entry : *bucket) keys.push_back(entry.first);
    return keys;
}

} // namespace Rbx
