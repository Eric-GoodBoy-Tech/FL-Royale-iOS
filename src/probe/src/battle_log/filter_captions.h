#pragma once

#include <string_view>

namespace battle_log {

struct FilterCaptions {
  std::string_view locale;
  const char *trigger;
  const char *recent;
  const char *oldest;
};

inline constexpr FilterCaptions kFilterCaptions[] = {
    {"EN", "Filter & Sort", "Newest first", "Oldest first"},
    {"FR", "Filtrer et trier", "Plus récents d’abord", "Plus anciens d’abord"},
    {"DE", "Filtern & sortieren", "Neueste zuerst", "Älteste zuerst"},
    {"ES", "Filtrar y ordenar", "Más recientes primero", "Más antiguos primero"},
    {"IT", "Filtra e ordina", "Prima i più recenti", "Prima i meno recenti"},
    {"NL", "Filteren en sorteren", "Nieuwste eerst", "Oudste eerst"},
    {"NO", "Filtrer og sorter", "Nyeste først", "Eldste først"},
    {"TR", "Filtrele ve sırala", "En yeni önce", "En eski önce"},
    {"JP", "絞り込み・並べ替え", "新しい順", "古い順"},
    {"KR", "필터 및 정렬", "최신순", "오래된 순"},
    {"RU", "Фильтр и сортировка", "Сначала новые", "Сначала старые"},
    {"AR", "تصفية وفرز", "الأحدث أولًا", "الأقدم أولًا"},
    {"PT", "Filtrar e ordenar", "Mais recentes primeiro", "Mais antigos primeiro"},
    {"CN", "筛选与排序", "最新优先", "最早优先"},
    {"CNT", "篩選與排序", "最新優先", "最早優先"},
    {"FA", "فیلتر و مرتب‌سازی", "جدیدترین‌ها اول", "قدیمی‌ترین‌ها اول"},
    {"ID", "Filter dan urutkan", "Terbaru dahulu", "Terlama dahulu"},
    {"MS", "Tapis dan isih", "Terbaharu dahulu", "Paling lama dahulu"},
    {"TH", "กรองและจัดเรียง", "ใหม่สุดก่อน", "เก่าสุดก่อน"},
    {"FI", "Suodata ja lajittele", "Uusimmat ensin", "Vanhimmat ensin"},
    {"VI", "Lọc và sắp xếp", "Mới nhất trước", "Cũ nhất trước"},
};

inline const FilterCaptions &filter_captions(std::string_view locale) {
  const auto ascii_upper = [](char value) {
    return value >= 'a' && value <= 'z' ? value - 'a' + 'A' : value;
  };
  for (const auto &entry : kFilterCaptions) {
    if (locale.size() != entry.locale.size()) continue;
    std::size_t i = 0;
    while (i < locale.size() && ascii_upper(locale[i]) == entry.locale[i]) ++i;
    if (i == locale.size()) return entry;
  }
  return kFilterCaptions[0];
}

}  // namespace battle_log
