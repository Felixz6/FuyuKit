// ─────────────────────────────────────────────────────────────────────────────
// i18n.rs — 16 语种单一事实源（编译期从 ui/src/i18n/locales/*.json 生成）
// ─────────────────────────────────────────────────────────────────────────────

use std::collections::HashMap;

#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
pub enum NativeLanguage {
    ZhCN,
    ZhTW,
    EnUS,
    JaJP,
    KoKR,
    RuRU,
    PtBR,
    EsES,
    DeDE,
    FrFR,
    PlPL,
    TrTR,
    ViVN,
    ItIT,
    IdID,
    ArSA,
}

include!(concat!(env!("OUT_DIR"), "/generated_i18n.rs"));

impl NativeLanguage {
    pub fn from_tag(raw: &str) -> Self {
        let norm = raw.trim().to_ascii_lowercase().replace('_', "-");
        match norm.as_str() {
            "zh-tw" | "zh-hk" | "zh-mo" | "zh-hant" | "zh-hant-tw" | "zh-hant-hk"
            | "zh-hant-mo" | "tw" | "cht" => Self::ZhTW,
            "zh" | "zh-cn" | "zh-sg" | "zh-hans" | "zh-hans-cn" | "zh-hans-sg" | "chs" => {
                Self::ZhCN
            }
            "en" | "en-us" | "en-gb" => Self::EnUS,
            "ja" | "ja-jp" | "jp" => Self::JaJP,
            "ko" | "ko-kr" | "kr" => Self::KoKR,
            "ru" | "ru-ru" => Self::RuRU,
            "pt" | "pt-br" | "pt-pt" => Self::PtBR,
            "es" | "es-es" | "es-419" | "es-mx" => Self::EsES,
            "de" | "de-de" | "de-at" | "de-ch" => Self::DeDE,
            "fr" | "fr-fr" | "fr-ca" | "fr-ch" => Self::FrFR,
            "pl" | "pl-pl" => Self::PlPL,
            "tr" | "tr-tr" => Self::TrTR,
            "vi" | "vi-vn" => Self::ViVN,
            "it" | "it-it" => Self::ItIT,
            "id" | "id-id" | "in" | "in-id" => Self::IdID,
            "ar" | "ar-sa" | "ar-eg" | "ar-ae" => Self::ArSA,
            _ => {
                if norm.starts_with("zh-hant") || norm.starts_with("zh-tw") {
                    Self::ZhTW
                } else if norm.starts_with("zh-") {
                    Self::ZhCN
                } else if norm.starts_with("ja-") {
                    Self::JaJP
                } else if norm.starts_with("ko-") {
                    Self::KoKR
                } else if norm.starts_with("ru-") {
                    Self::RuRU
                } else if norm.starts_with("pt-") {
                    Self::PtBR
                } else if norm.starts_with("es-") {
                    Self::EsES
                } else if norm.starts_with("de-") {
                    Self::DeDE
                } else if norm.starts_with("fr-") {
                    Self::FrFR
                } else if norm.starts_with("pl-") {
                    Self::PlPL
                } else if norm.starts_with("tr-") {
                    Self::TrTR
                } else if norm.starts_with("vi-") {
                    Self::ViVN
                } else if norm.starts_with("it-") {
                    Self::ItIT
                } else if norm.starts_with("id-") {
                    Self::IdID
                } else if norm.starts_with("ar-") {
                    Self::ArSA
                } else {
                    Self::EnUS
                }
            }
        }
    }

    pub fn is_rtl(self) -> bool {
        matches!(self, Self::ArSA)
    }

    pub fn primary_font_family<'a>(self, noto_sc_family: Option<&'a str>) -> &'a str {
        match self {
            Self::ZhCN => noto_sc_family.unwrap_or("Microsoft YaHei UI"),
            Self::ZhTW => "Microsoft JhengHei UI",
            Self::JaJP => "Yu Gothic UI",
            Self::KoKR => "Malgun Gothic",
            _ => "Segoe UI",
        }
    }
}

#[derive(Debug, Clone)]
pub struct LocaleBundle {
    pub lang: NativeLanguage,
    pub is_rtl: bool,
    pub overrides: HashMap<String, String>,
}

impl Default for LocaleBundle {
    fn default() -> Self {
        Self {
            lang: NativeLanguage::EnUS,
            is_rtl: false,
            overrides: HashMap::new(),
        }
    }
}

impl LocaleBundle {
    pub fn new(tag: &str, rtl_override: Option<bool>, overrides: HashMap<String, String>) -> Self {
        let lang = NativeLanguage::from_tag(tag);
        let is_rtl = rtl_override.unwrap_or_else(|| lang.is_rtl());
        Self {
            lang,
            is_rtl,
            overrides,
        }
    }

    pub fn tr(&self, key: &str, fallback: &str) -> String {
        if let Some(custom) = self.overrides.get(key) {
            if !custom.is_empty() {
                return custom.clone();
            }
        }
        let val = lookup_builtin(self.lang, key);
        if !val.is_empty() {
            return val.to_string();
        }
        let en = lookup_builtin(NativeLanguage::EnUS, key);
        if !en.is_empty() {
            return en.to_string();
        }
        fallback.to_string()
    }

    pub fn tr_fmt(&self, key: &str, fallback: &str, pairs: &[(&str, &str)]) -> String {
        let mut s = self.tr(key, fallback);
        for &(name, value) in pairs {
            let token = format!("{{{{{}}}}}", name);
            s = s.replace(&token, value);
        }
        s
    }
}
