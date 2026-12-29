// SPDX-License-Identifier: AGPL-3.0-only
// lang.hpp — translation of modern src/lang.rs (commit 8cf2266).
#pragma once

#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace rustdesk::lang {

struct LangEntry {
    std::string_view key;
    std::string_view value;
};

struct LangTable {
    std::string_view module_name;
    const LangEntry* entries;
    size_t size;

    std::optional<std::string_view> get(std::string_view key) const;
};

struct LangInfo {
    std::string_view code;
    std::string_view native_name;
};

// Complete upstream LANGS table (54 languages).
std::span<const LangInfo> langs();

// Platform CJK UI capability check (matches cjk_ui_unavailable() in src/lang.rs).
bool cjk_ui_unavailable();

// Returns true for Chinese, Japanese, and Korean locale/language codes.
bool is_cjk_lang(std::string_view lang_or_locale);

// Resolves saved language option + OS locale with CLDR and legacy-code rules.
std::string resolve_lang(std::string_view saved_lang,
                         std::string_view locale,
                         bool cjk_fallback);

// Extracts the first `{value}` placeholder, returning `(template_key, value)`.
std::pair<std::string, std::optional<std::string>> extract_placeholder(std::string_view input);

// Detects the current OS locale (POSIX LC_ALL / LC_MESSAGES / LANG).
std::string get_system_locale();

// Translates using the current system locale and configured saved language.
std::string translate(std::string_view name);

// Translates using an explicit locale string (and configured saved language).
std::string translate_locale(std::string_view name, std::string_view locale);

// Translates with explicit saved language, locale, and custom app name override.
std::string translate_locale_with(std::string_view name,
                                  std::string_view saved_lang,
                                  std::string_view locale,
                                  bool cjk_fallback,
                                  std::string_view app_name = "RustDesk");

// Access individual compiled language tables by code ("en", "ru", "zh-cn", ...) or module name.
const LangTable& table_for_lang(std::string_view lang_code);
const LangTable* find_table_by_module(std::string_view module_name);
std::vector<const LangTable*> all_tables();

namespace detail {
const LangTable& table_ar();
const LangTable& table_az();
const LangTable& table_be();
const LangTable& table_bg();
const LangTable& table_bn();
const LangTable& table_ca();
const LangTable& table_cn();
const LangTable& table_cs();
const LangTable& table_da();
const LangTable& table_de();
const LangTable& table_el();
const LangTable& table_en();
const LangTable& table_eo();
const LangTable& table_es();
const LangTable& table_et();
const LangTable& table_eu();
const LangTable& table_fa();
const LangTable& table_fi();
const LangTable& table_fr();
const LangTable& table_ge();
const LangTable& table_gl();
const LangTable& table_gu();
const LangTable& table_he();
const LangTable& table_hi();
const LangTable& table_hr();
const LangTable& table_hu();
const LangTable& table_id();
const LangTable& table_it();
const LangTable& table_ja();
const LangTable& table_ko();
const LangTable& table_kz();
const LangTable& table_lt();
const LangTable& table_lv();
const LangTable& table_ml();
const LangTable& table_nb();
const LangTable& table_nl();
const LangTable& table_pl();
const LangTable& table_pt_BR();
const LangTable& table_pt_PT();
const LangTable& table_ro();
const LangTable& table_ru();
const LangTable& table_sc();
const LangTable& table_sk();
const LangTable& table_sl();
const LangTable& table_sq();
const LangTable& table_sr();
const LangTable& table_sv();
const LangTable& table_ta();
const LangTable& table_th();
const LangTable& table_tr();
const LangTable& table_tw();
const LangTable& table_uk();
const LangTable& table_ur();
const LangTable& table_vi();
}  // namespace detail

}  // namespace rustdesk::lang
