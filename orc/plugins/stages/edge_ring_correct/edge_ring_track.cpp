/*
 * File:        edge_ring_track.cpp
 * Module:      orc-stage-plugin-edge-ring-correct
 * Purpose:     The certified windows of an edge-ring correction along a
 *              source, and their text form
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 decode-orc contributors
 */

#include "edge_ring_track.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <sstream>

namespace orc::edge_ring {

namespace {

constexpr double kTableUnit = 1e-5;

std::vector<std::string> split(const std::string& s, char sep) {
  std::vector<std::string> out;
  std::string cur;
  for (char c : s) {
    if (c == sep) {
      out.push_back(cur);
      cur.clear();
    } else {
      cur += c;
    }
  }
  out.push_back(cur);
  return out;
}

bool parse_int(const std::string& s, int64_t& v) {
  if (s.empty()) return false;
  char* end = nullptr;
  v = static_cast<int64_t>(std::strtoll(s.c_str(), &end, 10));
  return end && *end == '\0';
}

bool parse_double(const std::string& s, double& v) {
  if (s.empty()) return false;
  char* end = nullptr;
  v = std::strtod(s.c_str(), &end);
  return end && *end == '\0' && std::isfinite(v);
}

template <size_t N>
bool parse_table(const std::string& s, std::array<double, N>& t) {
  const auto parts = split(s, ',');
  if (parts.size() != N) return false;
  for (size_t j = 0; j < N; ++j) {
    int64_t v = 0;
    if (!parse_int(parts[j], v)) return false;
    t[j] = static_cast<double>(v) * kTableUnit;
  }
  return true;
}

template <size_t N>
void write_table(std::ostringstream& o, const std::array<double, N>& t) {
  for (size_t j = 0; j < N; ++j) {
    if (j) o << ',';
    o << static_cast<int64_t>(std::llround(t[j] / kTableUnit));
  }
}

template <size_t N>
void quantise(std::array<double, N>& t) {
  for (auto& v : t) {
    v = static_cast<double>(std::llround(v / kTableUnit)) * kTableUnit;
  }
}

std::string gain_text(double g) {
  std::ostringstream o;
  o << static_cast<double>(std::llround(g * 1000.0)) / 1000.0;
  return o.str();
}

}  // namespace

std::optional<RingTrack> RingTrack::from_windows(
    std::vector<WindowCorrection> windows) {
  int64_t last_end = -1;
  // the rising level templates are the source's, shared by every window
  std::shared_ptr<const LevelTables> levels;
  for (const auto& w : windows) {
    if (w.levels) {
      levels = w.levels;
      break;
    }
  }
  if (levels) {
    auto q = std::make_shared<LevelTables>(*levels);
    for (auto& c : *q) {
      for (auto& t : c) {
        for (double v : t) {
          if (!(std::abs(v) <= 1.0)) return std::nullopt;
        }
        quantise(t);
      }
    }
    levels = q;
  }
  for (auto& w : windows) {
    if (w.end_frame <= w.first_frame || w.first_frame < last_end) {
      return std::nullopt;
    }
    last_end = w.end_frame;
    for (double g : {w.gains.rise, w.gains.fall, w.gains.line, w.gains.fill}) {
      if (!(g >= 0.0 && g <= 1.0)) return std::nullopt;
    }
    if ((w.gains.rise != 0.0 || w.gains.fill != 0.0) && !levels) {
      return std::nullopt;
    }
    for (double v : w.templates.fall) {
      if (!(std::abs(v) <= 1.0)) return std::nullopt;
    }
    for (double v : w.templates.line) {
      if (!(std::abs(v) <= 1.0)) return std::nullopt;
    }
    // as the text form holds them, so a track behaves the same written out
    // and read back
    w.templates.rise = StepTable{};
    quantise(w.templates.fall);
    quantise(w.templates.line);
    w.levels = levels;
    for (double* g :
         {&w.gains.rise, &w.gains.fall, &w.gains.line, &w.gains.fill}) {
      *g = static_cast<double>(std::llround(*g * 1000.0)) / 1000.0;
    }
    if (!(w.kappa_rise >= 0.5 && w.kappa_rise <= 2.0 && w.kappa_fall >= 0.5 &&
          w.kappa_fall <= 2.0)) {
      return std::nullopt;
    }
    w.kappa_rise =
        static_cast<double>(std::llround(w.kappa_rise * 1000.0)) / 1000.0;
    w.kappa_fall =
        static_cast<double>(std::llround(w.kappa_fall * 1000.0)) / 1000.0;
  }
  RingTrack t;
  t.windows_ = std::move(windows);
  t.levels_ = levels;
  return t;
}

std::optional<RingTrack> RingTrack::parse(const std::string& raw) {
  // surrounding white space (a trailing newline from a file) is ignored
  const auto first = raw.find_first_not_of(" \t\r\n");
  const auto last = raw.find_last_not_of(" \t\r\n");
  const std::string text = first == std::string::npos
                               ? std::string()
                               : raw.substr(first, last - first + 1);
  if (text.empty()) return RingTrack{};
  std::vector<WindowCorrection> windows;
  std::shared_ptr<LevelTables> levels;
  for (const auto& item : split(text, ';')) {
    const auto f = split(item, ':');
    if (f.size() == 2 && f[0] == "levels") {
      // the rising templates: class 0 bins then class 1 bins, "/" between
      const auto tables = split(f[1], '/');
      if (levels ||
          tables.size() != static_cast<size_t>(kRiseClasses) * kLevelBins) {
        return std::nullopt;
      }
      levels = std::make_shared<LevelTables>();
      for (int c = 0; c < kRiseClasses; ++c) {
        for (int b = 0; b < kLevelBins; ++b) {
          if (!parse_table(tables[static_cast<size_t>(c) * kLevelBins + b],
                           (*levels)[c][b])) {
            return std::nullopt;
          }
        }
      }
      continue;
    }
    if (f.size() != 6) return std::nullopt;
    WindowCorrection w;
    const auto range = split(f[0], '-');
    int64_t a = 0, b = 0;
    if (range.size() != 2 || !parse_int(range[0], a) ||
        !parse_int(range[1], b)) {
      return std::nullopt;
    }
    w.first_frame = a;
    w.end_frame = b;
    if (f[1] != "f" && f[1] != "w") return std::nullopt;
    w.adapt = f[1] == "f";
    const auto g = split(f[2], ',');
    if (g.size() != 4 || !parse_double(g[0], w.gains.rise) ||
        !parse_double(g[1], w.gains.fall) ||
        !parse_double(g[2], w.gains.line) ||
        !parse_double(g[3], w.gains.fill)) {
      return std::nullopt;
    }
    const auto k = split(f[3], ',');
    if (k.size() != 2 || !parse_double(k[0], w.kappa_rise) ||
        !parse_double(k[1], w.kappa_fall)) {
      return std::nullopt;
    }
    if (!parse_table(f[4], w.templates.fall) ||
        !parse_table(f[5], w.templates.line)) {
      return std::nullopt;
    }
    windows.push_back(w);
  }
  for (auto& w : windows) w.levels = levels;
  return from_windows(std::move(windows));
}

std::string RingTrack::to_string() const {
  std::ostringstream o;
  if (levels_) {
    o << "levels:";
    for (int c = 0; c < kRiseClasses; ++c) {
      for (int b = 0; b < kLevelBins; ++b) {
        if (c || b) o << '/';
        write_table(o, (*levels_)[c][b]);
      }
    }
  }
  for (size_t k = 0; k < windows_.size(); ++k) {
    const auto& w = windows_[k];
    if (k || levels_) o << ';';
    o << w.first_frame << '-' << w.end_frame << ':' << (w.adapt ? 'f' : 'w')
      << ':' << gain_text(w.gains.rise) << ',' << gain_text(w.gains.fall) << ','
      << gain_text(w.gains.line) << ',' << gain_text(w.gains.fill) << ':'
      << gain_text(w.kappa_rise) << ',' << gain_text(w.kappa_fall) << ':';
    write_table(o, w.templates.fall);
    o << ':';
    write_table(o, w.templates.line);
  }
  return o.str();
}

const WindowCorrection* RingTrack::at(int64_t frame) const {
  auto it = std::upper_bound(
      windows_.begin(), windows_.end(), frame,
      [](int64_t f, const WindowCorrection& w) { return f < w.first_frame; });
  if (it == windows_.begin()) return nullptr;
  --it;
  return frame < it->end_frame ? &*it : nullptr;
}

}  // namespace orc::edge_ring
