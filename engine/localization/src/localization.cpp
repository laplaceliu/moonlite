#include "moonlite/localization/localization.hpp"

#include <algorithm>
#include <cctype>

namespace moonlite::localization {

namespace {

bool is_ascii_alnum(unsigned char c) noexcept {
    return std::isalnum(c) != 0;
}

std::string ascii_lower(std::string_view s) {
    std::string out(s);
    for (char& c : out) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return out;
}

std::string ascii_upper(std::string_view s) {
    std::string out(s);
    for (char& c : out) {
        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    }
    return out;
}

} // namespace

std::string Localization::normalize_locale(std::string_view raw) {
    size_t begin = 0;
    size_t end = raw.size();
    while (begin < end && std::isspace(static_cast<unsigned char>(raw[begin])) != 0) ++begin;
    while (end > begin && std::isspace(static_cast<unsigned char>(raw[end - 1])) != 0) --end;
    if (begin >= end) return {};

    // Reject anything longer than a sane BCP-47 tag.
    if (end - begin > 48) return {};

    std::string joined;
    auto flush_subtag = [&](std::string_view part, size_t index) {
        if (part.empty()) return;
        // Validate allowed characters for every subtag.
        for (char c : part) {
            const unsigned char u = static_cast<unsigned char>(c);
            if (!is_ascii_alnum(u)) {
                joined.clear();
                return;
            }
        }
        std::string token(part);
        if (index == 0) {
            token = ascii_lower(token);
        } else if (token.size() == 2 && std::all_of(token.begin(), token.end(), [](char c) {
                       return std::isalpha(static_cast<unsigned char>(c)) != 0;
                   })) {
            token = ascii_upper(token);
        } else if (token.size() == 4 && std::all_of(token.begin(), token.end(), [](char c) {
                       return std::isalpha(static_cast<unsigned char>(c)) != 0;
                   })) {
            token = ascii_lower(token);
            token[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(token[0])));
        }
        if (!joined.empty()) joined.push_back('-');
        joined += token;
    };

    size_t pos = begin;
    size_t index = 0;
    while (pos <= end) {
        size_t next = pos;
        while (next < end && raw[next] != '-' && raw[next] != '_') ++next;
        flush_subtag(raw.substr(pos, next - pos), index);
        if (joined.empty() && next - pos > 0) return {};
        ++index;
        if (next >= end) break;
        pos = next + 1;
    }
    return joined;
}

std::string Localization::base_language(std::string_view normalized) {
    const size_t dash = normalized.find('-');
    return std::string(dash == std::string_view::npos ? normalized : normalized.substr(0, dash));
}

Localization::Localization(std::string_view default_locale) {
    locale_ = normalize_locale(default_locale);
    if (locale_.empty()) locale_ = "en-US";
    fallback_locale_ = "en-US";
}

std::string Localization::canonicalize(std::string_view raw_locale) const {
    const std::string normalized = normalize_locale(raw_locale);
    if (normalized.empty()) return {};

    // Exact match against registered locales or existing catalogs wins.
    if (has_locale(normalized) || catalogs_.find(normalized) != catalogs_.end()) {
        return normalized;
    }
    const std::string base = base_language(normalized);
    // Prefer an exact base-language locale (e.g. "zh" when "zh" is registered).
    if (base != normalized && (has_locale(base) || catalogs_.find(base) != catalogs_.end())) {
        return base;
    }
    // Otherwise pick the first registered/catalog locale sharing the base language so base tags
    // and unsupported regions gracefully land on a supported variant (zh -> zh-CN, zh-TW -> zh-CN).
    for (const auto& entry : locales_) {
        if (base_language(entry.code) == base) return entry.code;
    }
    for (const auto& [code, _] : catalogs_) {
        if (base_language(code) == base) return code;
    }
    // Keep the full canonical tag even when no catalog has been registered yet; a later
    // register_locale/catalog for a matching base language is resolved on the next set_locale.
    return normalized;
}

bool Localization::set_locale(std::string_view raw_locale) {
    const std::string next = canonicalize(raw_locale);
    if (next.empty()) return false;
    if (next != locale_) {
        locale_ = next;
        ++revision_;
    }
    return true;
}

void Localization::set_fallback_locale(std::string_view raw_locale) {
    const std::string next = normalize_locale(raw_locale);
    if (next.empty()) return;
    if (next != fallback_locale_) {
        fallback_locale_ = next;
        ++revision_;
    }
}

void Localization::register_locale(std::string_view code, std::string_view display_name) {
    const std::string normalized = normalize_locale(code);
    if (normalized.empty()) return;
    const std::string name(display_name);
    for (auto& entry : locales_) {
        if (entry.code == normalized) {
            if (!name.empty() && entry.name != name) {
                entry.name = name;
                ++revision_;
            }
            return;
        }
    }
    locales_.push_back(LocaleInfo{normalized, name.empty() ? normalized : name});
    ++revision_;
    // If the active locale is just a base language now covered by this registration, upgrade it.
    if (base_language(locale_) == locale_ && base_language(normalized) == locale_) {
        locale_ = normalized;
    }
}

bool Localization::has_locale(std::string_view code) const {
    for (const auto& entry : locales_) {
        if (entry.code == code) return true;
    }
    return false;
}

std::vector<LocaleInfo> Localization::locales() const {
    return locales_;
}

void Localization::add_catalog_entry(std::string_view locale, std::string_view key,
                                     std::string_view text) {
    const std::string loc = normalize_locale(locale);
    if (loc.empty() || key.empty()) return;
    catalogs_[loc][std::string(key)] = std::string(text);
    // A catalog implicitly introduces its locale, so list it for language pickers.
    bool known = false;
    for (const auto& entry : locales_) {
        if (entry.code == loc) {
            known = true;
            break;
        }
    }
    if (!known) {
        locales_.push_back(LocaleInfo{loc, loc});
    }
    ++revision_;
}

size_t Localization::add_catalog(std::string_view locale,
                                 const std::vector<std::pair<std::string, std::string>>& entries) {
    const std::string loc = normalize_locale(locale);
    if (loc.empty()) return 0;
    auto& catalog = catalogs_[loc];
    size_t added = 0;
    for (const auto& [key, text] : entries) {
        if (key.empty()) continue;
        catalog[key] = text;
        ++added;
    }
    if (added > 0) {
        bool known = false;
        for (const auto& entry : locales_) {
            if (entry.code == loc) {
                known = true;
                break;
            }
        }
        if (!known) locales_.push_back(LocaleInfo{loc, loc});
        ++revision_;
    }
    return added;
}

void Localization::clear_catalogs() {
    if (!catalogs_.empty()) {
        catalogs_.clear();
        ++revision_;
    }
}

size_t Localization::catalog_size(std::string_view locale) const {
    const std::string loc = normalize_locale(locale);
    if (loc.empty()) return 0;
    const auto it = catalogs_.find(loc);
    return it == catalogs_.end() ? 0 : it->second.size();
}

bool Localization::probe_catalog(std::string_view locale, std::string_view key,
                                 std::string& out) const {
    const auto cat = catalogs_.find(std::string(locale));
    if (cat == catalogs_.end()) return false;
    const auto it = cat->second.find(std::string(key));
    if (it == cat->second.end()) return false;
    out = it->second;
    return true;
}

bool Localization::probe_language(std::string_view base, std::string_view key,
                                  std::string& out) const {
    for (const auto& entry : locales_) {
        if (base_language(entry.code) == base && probe_catalog(entry.code, key, out)) return true;
    }
    for (const auto& [code, _] : catalogs_) {
        if (base_language(code) == base && probe_catalog(code, key, out)) return true;
    }
    return false;
}

bool Localization::lookup(std::string_view key, std::string& out) const {
    if (key.empty()) return false;
    const std::string active_base = base_language(locale_);
    if (probe_catalog(locale_, key, out)) return true;
    if (active_base != locale_ && (probe_catalog(active_base, key, out) ||
                                   probe_language(active_base, key, out))) {
        return true;
    }
    if (fallback_locale_ != locale_ && probe_catalog(fallback_locale_, key, out)) return true;
    const std::string fallback_base = base_language(fallback_locale_);
    if (fallback_base != fallback_locale_ && fallback_base != active_base &&
        (probe_catalog(fallback_base, key, out) || probe_language(fallback_base, key, out))) {
        return true;
    }
    return false;
}

std::string Localization::translate(std::string_view key) const {
    std::string out;
    if (lookup(key, out)) return out;
    return std::string(key);
}

bool Localization::has_key(std::string_view key) const {
    std::string ignored;
    return lookup(key, ignored);
}

} // namespace moonlite::localization
