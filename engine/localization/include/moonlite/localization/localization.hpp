#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace moonlite::localization {

struct LocaleInfo {
    std::string code;
    std::string name;
};

// Engine-wide localization registry.
//
// Stores per-locale string catalogs keyed by stable identifiers, tracks the active locale and
// resolves translations with a deterministic fallback chain:
//   active locale -> its base language -> fallback locale -> fallback base language -> key.
//
// Locale codes follow BCP-47 style canonical casing (language lowercase, region uppercase,
// script Titlecase), e.g. "zh-CN", "en-US". Hyphens and underscores are accepted on input.
class Localization {
public:
    explicit Localization(std::string_view default_locale = "en-US");

    // Canonicalizes "zh_cn" -> "zh-CN", trims whitespace and drops empty subtags.
    // Returns an empty string when the input is blank or contains invalid characters.
    static std::string normalize_locale(std::string_view raw);
    // Language subtag of a canonical locale, e.g. "zh-CN" -> "zh".
    static std::string base_language(std::string_view normalized);

    // Switches the active locale. When the exact locale has not been registered yet, the first
    // registered or catalog locale sharing the same base language wins (e.g. "zh" -> "zh-CN").
    bool set_locale(std::string_view raw_locale);
    const std::string& locale() const noexcept { return locale_; }

    void set_fallback_locale(std::string_view raw_locale);
    const std::string& fallback_locale() const noexcept { return fallback_locale_; }

    // Registers (or renames) a locale so UIs can list available languages.
    void register_locale(std::string_view code, std::string_view display_name);
    bool has_locale(std::string_view code) const;
    std::vector<LocaleInfo> locales() const;

    // Adds one translated string. Key names are opaque and case-sensitive.
    void add_catalog_entry(std::string_view locale, std::string_view key, std::string_view text);
    size_t add_catalog(std::string_view locale,
                       const std::vector<std::pair<std::string, std::string>>& entries);
    void clear_catalogs();
    size_t catalog_size(std::string_view locale) const;

    // Resolves `key` through the fallback chain; returns false when no catalog has an entry.
    bool lookup(std::string_view key, std::string& out) const;
    // Returns the translation or `key` itself when missing.
    std::string translate(std::string_view key) const;
    bool has_key(std::string_view key) const;

    // Incremented whenever the active locale or catalogs change; lets hosts poll for updates.
    uint64_t revision() const noexcept { return revision_; }

private:
    std::string canonicalize(std::string_view raw_locale) const;
    bool probe_catalog(std::string_view locale, std::string_view key, std::string& out) const;
    bool probe_language(std::string_view base, std::string_view key, std::string& out) const;

    std::string locale_;
    std::string fallback_locale_{"en-US"};
    std::vector<LocaleInfo> locales_;
    std::unordered_map<std::string, std::unordered_map<std::string, std::string>> catalogs_;
    uint64_t revision_{1};
};

} // namespace moonlite::localization
