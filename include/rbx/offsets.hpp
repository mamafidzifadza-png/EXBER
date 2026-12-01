#pragma once
#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace Rbx {

// Per-version offsets, loaded from offsets.json next to the executable.
//
//   {
//     "default":           { "ScriptContext": 12345 },
//     "0.703.0.7030899":   { "ScriptContext": 67890 }
//   }
//
// Roblox changes these on every build, so they are data, never constants in
// code. Missing keys are a normal condition, not an error.
class OffsetStore {
public:
    bool Load(const std::filesystem::path& path);
    bool LoadFromText(const std::string& json);

    // Exact version, then longest prefix match, then the "default" bucket.
    std::optional<uint64_t> Get(const std::string& version, const std::string& key) const;

    std::vector<std::string> Versions() const;
    std::vector<std::string> Keys(const std::string& version) const;
    bool HasVersion(const std::string& version) const;

    const std::string& Error() const { return error_; }

private:
    std::map<std::string, std::map<std::string, uint64_t>> data_;
    std::string error_;

    const std::map<std::string, uint64_t>* ResolveBucket(const std::string& version) const;
};

} // namespace Rbx
