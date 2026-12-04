// UI translations. One table per language, indexed by `T`. `{}` marks a
// value filled in by `fill`, e.g. `fill(tr(T::StageOf), {"2", "6"})`.
// A missing or mis-sized table is a compile error.
#include "i18n.hpp"

#include <atomic>

#include "platform/platform.hpp"
#include "util.hpp"

namespace i18n {

namespace {

constexpr size_t COUNT = static_cast<size_t>(T::AppPickEmpty) + 1;
using Table = std::array<std::string_view, COUNT>;

// ---- tables ----------------------------------------------------------------
// Order must follow `T`. Keep strings short: they sit in fixed-width cards.
#include "i18n_tables.inc"

const Table& table(Lang self) {
    switch (self) {
    case Lang::En:
        return EN;
    case Lang::Sk:
        return SK;
    case Lang::Cs:
        return CS;
    case Lang::Pl:
        return PL;
    case Lang::De:
        return DE;
    case Lang::Fr:
        return FR;
    case Lang::Es:
        return ES;
    case Lang::Pt:
        return PT;
    case Lang::It:
        return IT;
    case Lang::Ja:
        return JA;
    case Lang::Ko:
        return KO;
    case Lang::ZhHans:
        return ZH_HANS;
    case Lang::ZhHant:
        return ZH_HANT;
    }
    util::unreachable();
}

#ifndef WHISKER_TESTS
std::atomic<size_t> CURRENT{0};
#else
// Tests run in parallel: each test thread keeps its own language.
thread_local std::atomic<size_t> CURRENT{0};
#endif

// Index of the UI language in `Lang::ALL` (Rust runs `f` on it).
std::atomic<size_t>& current() {
    return CURRENT;
}

// Locale name to language, e.g. `"sk-SK"` -> Sk, `"zh_TW"` -> ZhHant.
Lang lang_of(std::string_view locale) {
    std::string lower = util::ascii_lower(locale);
    std::replace(lower.begin(), lower.end(), '_', '-');
    std::replace(lower.begin(), lower.end(), '.', '-');
    const std::vector<std::string_view> parts = util::split(lower, '-');
    const std::string_view primary = parts.front();

    // Chinese: Traditional script, or Taiwan, Hong Kong, Macau.
    if (primary == "zh") {
        const bool traditional = std::any_of(parts.begin() + 1, parts.end(), [](std::string_view p) {
            return p == "hant" || p == "tw" || p == "hk" || p == "mo";
        });
        return traditional ? Lang::ZhHant : Lang::ZhHans;
    }

    constexpr std::pair<std::string_view, Lang> PRIMARY[] = {
        {"sk", Lang::Sk}, {"cs", Lang::Cs}, {"pl", Lang::Pl}, {"de", Lang::De}, {"fr", Lang::Fr},
        {"es", Lang::Es}, {"pt", Lang::Pt}, {"it", Lang::It}, {"ja", Lang::Ja}, {"ko", Lang::Ko},
    };
    for (const auto& [code, l] : PRIMARY) {
        if (primary == code) {
            return l;
        }
    }
    return Lang::En;
}

} // namespace

// Stable id used in the config file.
std::string_view code(Lang l) {
    switch (l) {
    case Lang::En:
        return "en";
    case Lang::Sk:
        return "sk";
    case Lang::Cs:
        return "cs";
    case Lang::Pl:
        return "pl";
    case Lang::De:
        return "de";
    case Lang::Fr:
        return "fr";
    case Lang::Es:
        return "es";
    case Lang::Pt:
        return "pt";
    case Lang::It:
        return "it";
    case Lang::Ja:
        return "ja";
    case Lang::Ko:
        return "ko";
    case Lang::ZhHans:
        return "zh-Hans";
    case Lang::ZhHant:
        return "zh-Hant";
    }
    util::unreachable();
}

// Name in the language itself, shown in the picker.
std::string_view native(Lang l) {
    switch (l) {
    case Lang::En:
        return "English";
    case Lang::Sk:
        return "Slovenčina";
    case Lang::Cs:
        return "Čeština";
    case Lang::Pl:
        return "Polski";
    case Lang::De:
        return "Deutsch";
    case Lang::Fr:
        return "Français";
    case Lang::Es:
        return "Español";
    case Lang::Pt:
        return "Português";
    case Lang::It:
        return "Italiano";
    case Lang::Ja:
        return "日本語";
    case Lang::Ko:
        return "한국어";
    case Lang::ZhHans:
        return "简体中文";
    case Lang::ZhHant:
        return "繁體中文";
    }
    util::unreachable();
}

std::optional<Lang> from_code(std::string_view c) {
    for (Lang l : LANG_ALL) {
        if (code(l) == c) {
            return l;
        }
    }
    return std::nullopt;
}

void set_lang(Lang l) {
    const auto it = std::find(LANG_ALL.begin(), LANG_ALL.end(), l);
    const size_t i = it == LANG_ALL.end() ? 0 : static_cast<size_t>(it - LANG_ALL.begin());
    current().store(i, std::memory_order_relaxed);
}

Lang lang() {
    return LANG_ALL[current().load(std::memory_order_relaxed)];
}

std::string_view tr(T k) {
    return table(lang())[static_cast<size_t>(k)];
}

// Replaces each `{}` with the next argument: `fill("{} of {}", {"2", "6"})`.
std::string fill(std::string_view s, std::span<const std::string_view> args) {
    std::string out;
    std::string_view rest = s;
    for (std::string_view a : args) {
        const size_t i = rest.find("{}");
        if (i == std::string_view::npos) {
            break;
        }
        out += rest.substr(0, i);
        out += a;
        rest = rest.substr(i + 2);
    }
    out += rest;
    return out;
}

// OS UI language mapped to a supported one, English otherwise.
Lang system_lang() {
    return platform::user_locale().transform([](const std::string& t) { return lang_of(t); }).value_or(Lang::En);
}

} // namespace i18n

#ifdef WHISKER_TESTS
#include "test.hpp"

using namespace i18n;

TEST_CASE("fill_replaces_in_order") {
    CHECK_EQ(fill("Stage {} of {}", {"2", "6"}), "Stage 2 of 6");
    CHECK_EQ(fill("no args", {"x"}), "no args");
}

TEST_CASE("locale_names_map_to_languages") {
    CHECK_EQ(lang_of("sk-SK"), Lang::Sk);
    CHECK_EQ(lang_of("de_AT.UTF-8"), Lang::De);
    CHECK_EQ(lang_of("zh-CN"), Lang::ZhHans);
    CHECK_EQ(lang_of("zh-HK"), Lang::ZhHant);
    CHECK_EQ(lang_of("zh-Hant-TW"), Lang::ZhHant);
    CHECK_EQ(lang_of("nl-NL"), Lang::En);
}

TEST_CASE("placeholders_match_english") {
    const auto count = [](std::string_view s) {
        size_t n = 0;
        for (size_t i = s.find("{}"); i != std::string_view::npos; i = s.find("{}", i + 2)) {
            n += 1;
        }
        return n;
    };
    for (Lang l : LANG_ALL) {
        const Table& t = table(l);
        for (size_t i = 0; i < t.size(); i++) {
            CHECK_EQ(count(t[i]), count(EN[i]));
        }
    }
}
#endif
