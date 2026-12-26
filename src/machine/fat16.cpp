#include "machine/fat16.h"

#include <algorithm>
#include <cstring>
#include <ctime>

#include "common/bits.h"

namespace taurus {

namespace {
char16_t fold(char16_t c) { return c >= 'a' && c <= 'z' ? static_cast<char16_t>(c - 32) : c; }
bool same(const std::u16string& a, const std::u16string& b) {
  return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char16_t x, char16_t y) { return fold(x) == fold(y); });
}

// UTF-8 to UTF-16; characters a FAT name cannot hold become '_'. Trailing dots and spaces are not allowed either.
std::u16string wide(const std::string& s) {
  std::u16string o;
  for (size_t i = 0; i < s.size();) {
    const u8 c = static_cast<u8>(s[i]);
    const int n = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 0;
    if (!n || i + static_cast<size_t>(n) > s.size()) { o += u'_'; ++i; continue; }
    u32 v = n == 1 ? c : c & (0x7Fu >> n);
    for (int k = 1; k < n; ++k) v = v << 6 | (static_cast<u8>(s[i + static_cast<size_t>(k)]) & 0x3F);
    i += static_cast<size_t>(n);
    if (v < 32 || (v < 128 && std::strchr("\\/:*?\"<>|", static_cast<int>(v)))) v = '_';
    if (v >= 0x10000) { v -= 0x10000; o += static_cast<char16_t>(0xD800 + (v >> 10)); o += static_cast<char16_t>(0xDC00 + (v & 0x3FF)); }
    else o += static_cast<char16_t>(v);
  }
  while (!o.empty() && (o.back() == u'.' || o.back() == u' ')) o.pop_back();
  return o;
}
constexpr int kLfnPos[13] = {1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30};
}  // namespace

Fat16::Fat16(std::vector<u8>& img, std::function<void(size_t, size_t)> written) : img_(img), written_(std::move(written)) {
  if (img.size() < 512 || img[510] != 0x55 || img[511] != 0xAA) return;
  const u32 bps = load_le16(&img[11]), spc = img[13], res = load_le16(&img[14]), spf = load_le16(&img[22]);
  nfats_ = img[16];
  root_entries_ = load_le16(&img[17]);
  if (bps != 512 || !spc || !res || !spf || !nfats_ || !root_entries_) return;
  csize_ = spc * bps;
  fat_ = res * bps;
  fat_len_ = spf * bps;
  root_ = fat_ + nfats_ * fat_len_;
  data_ = root_ + ((root_entries_ * 32 + bps - 1) / bps) * bps;
  size_t total = load_le16(&img[19]) ? load_le16(&img[19]) : load_le32(&img[32]);
  total = std::min(total * bps, img.size());
  if (total <= data_) return;
  clusters_ = static_cast<u32>(std::min((total - data_) / csize_, fat_len_ / 2 - 2));
  ok_ = clusters_ >= 4085 && clusters_ < 65525;  // that is what makes it FAT16
}

u32 Fat16::fat(u32 c) const { return load_le16(&img_[fat_ + c * 2]); }

void Fat16::set_fat(u32 c, u32 v) {
  u8 b[2];
  store_le16(b, static_cast<u16>(v));
  for (u32 k = 0; k < nfats_; ++k) put(fat_ + k * fat_len_ + c * 2, b, 2);
}

void Fat16::put(size_t off, const u8* p, size_t n) {
  if (!n) return;
  std::memcpy(&img_[off], p, n);
  if (written_) written_(off, n);
}

u64 Fat16::free_bytes() const {
  u64 n = 0;
  for (u32 c = 2; ok_ && c < clusters_ + 2; ++c) n += fat(c) == 0;
  return n * csize_;
}

std::vector<size_t> Fat16::slots(u32 cluster) const {
  std::vector<size_t> v;
  if (!cluster) {
    for (u32 i = 0; i < root_entries_; ++i) v.push_back(root_ + i * 32);
    return v;
  }
  for (u32 n = 0; cluster >= 2 && cluster < clusters_ + 2 && n < clusters_; cluster = fat(cluster), ++n)
    for (size_t o = 0; o < csize_; o += 32) v.push_back(cluster_off(cluster) + o);
  return v;
}

std::vector<Fat16::Entry> Fat16::entries(u32 cluster) const {
  std::vector<Entry> v;
  std::u16string lfn;
  for (size_t o : slots(cluster)) {
    const u8* e = &img_[o];
    if (!e[0]) break;
    if (e[0] == 0xE5) { lfn.clear(); continue; }
    if (e[11] == 0x0F) {
      if (e[0] & 0x40) lfn.clear();
      std::u16string part;
      for (int p : kLfnPos) { const u16 c = load_le16(e + p); if (!c || c == 0xFFFF) break; part += static_cast<char16_t>(c); }
      lfn = part + lfn;
      continue;
    }
    Entry x;
    x.short_name.assign(reinterpret_cast<const char*>(e), 11);
    if (lfn.empty()) {
      for (int i = 0; i < 8 && e[i] != ' '; ++i) x.name += static_cast<char16_t>(e[i]);
      for (int i = 8; i < 11 && e[i] != ' '; ++i) { if (i == 8) x.name += u'.'; x.name += static_cast<char16_t>(e[i]); }
    } else {
      x.name = lfn;
    }
    lfn.clear();
    x.attr = e[11];
    x.cluster = load_le16(e + 26);
    x.size = load_le32(e + 28);
    if (!(x.attr & 8)) v.push_back(x);
  }
  return v;
}

bool Fat16::list(const std::string& dir, std::vector<Entry>* out, u32* cluster) const {
  if (!ok_) return false;
  u32 at = 0;
  for (size_t i = 0; i < dir.size();) {
    if (dir[i] == '/') { ++i; continue; }
    const size_t e = std::min(dir.find('/', i), dir.size());
    const std::u16string want = wide(dir.substr(i, e - i));
    i = e;
    bool found = false;
    for (const Entry& x : entries(at))
      if ((x.attr & 0x10) && same(x.name, want)) { at = x.cluster; found = true; break; }
    if (!found || at < 2) return false;
  }
  *out = entries(at);
  *cluster = at;
  return true;
}

bool Fat16::exists(const std::string& dir, const std::string& name) const {
  std::vector<Entry> v;
  u32 c;
  if (!list(dir, &v, &c)) return false;
  const std::u16string w = wide(name);
  return std::any_of(v.begin(), v.end(), [&](const Entry& e) { return same(e.name, w); });
}

bool Fat16::read(const std::string& dir, const std::string& name, std::vector<u8>* data) const {
  std::vector<Entry> v;
  u32 c;
  if (!list(dir, &v, &c)) return false;
  const std::u16string w = wide(name);
  for (const Entry& e : v)
    if (same(e.name, w) && !(e.attr & 0x10)) {
      data->clear();
      for (u32 k = e.cluster; data->size() < e.size; k = fat(k)) {
        if (k < 2 || k >= clusters_ + 2) return false;
        const u8* p = &img_[cluster_off(k)];
        data->insert(data->end(), p, p + std::min<size_t>(csize_, e.size - data->size()));
      }
      return true;
    }
  return false;
}

bool Fat16::add(const std::string& dir, const std::string& name, const std::vector<u8>& data, std::string* err) {
  std::vector<Entry> v;
  u32 dc = 0;
  if (!ok_) { *err = "the phone's drive is not a FAT16 volume"; return false; }
  if (!list(dir, &v, &dc)) { *err = "the phone has no folder " + dir; return false; }
  const std::u16string w = wide(name);
  if (w.empty() || w.size() > 255) { *err = "unusable file name"; return false; }
  if (exists(dir, name)) { *err = "already on the phone"; return false; }

  // Short name: up to 6 usable characters + ~N, unique in the directory.
  std::string base, ext;
  const size_t dot = w.rfind(u'.');
  auto clean = [](const std::u16string& s, size_t max) {
    std::string o;
    for (char16_t c : s) {
      if (o.size() == max) break;
      c = fold(c);
      if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_') o += static_cast<char>(c);
    }
    return o;
  };
  base = clean(w.substr(0, dot), 6);
  if (dot != std::u16string::npos) ext = clean(w.substr(dot + 1), 3);
  if (base.empty()) base = "FILE";
  ext.resize(3, ' ');
  std::string sn;
  for (u32 n = 1; sn.empty(); ++n) {
    const std::string tail = "~" + std::to_string(n);
    std::string t = base.substr(0, 8 - tail.size()) + tail;
    t.resize(8, ' ');
    t += ext;
    if (std::none_of(v.begin(), v.end(), [&](const Entry& e) { return e.short_name == t; })) sn = t;
  }

  // Room in the directory: consecutive free entries, else one more cluster for it.
  const u32 parts = static_cast<u32>((w.size() + 12) / 13), need = parts + 1;
  std::vector<size_t> sl = slots(dc);
  size_t first = 0, run = 0;
  bool end = false, grow = false;  // end: behind the end mark everything is free
  for (size_t i = 0; i < sl.size() && run < need; ++i) {
    end |= img_[sl[i]] == 0;
    if (end || img_[sl[i]] == 0xE5) { if (!run++) first = i; } else run = 0;
  }
  if (run < need) {
    if (!dc) { *err = "the folder is full"; return false; }
    if (!run) first = sl.size();
    grow = true;                   // csize_ >= 512 = 16 entries; `need` can be 21, so count the clusters
  }
  const u32 dir_new = grow ? static_cast<u32>(((need - run) * 32 + csize_ - 1) / csize_) : 0;
  const u32 file_new = static_cast<u32>((data.size() + csize_ - 1) / csize_);
  std::vector<u32> cl;
  for (u32 c = 2; c < clusters_ + 2 && cl.size() < static_cast<size_t>(dir_new) + file_new; ++c) if (!fat(c)) cl.push_back(c);
  if (cl.size() < static_cast<size_t>(dir_new) + file_new) { *err = "the phone's memory is full"; return false; }

  // From here on nothing can fail. Data first, the directory entry last.
  for (u32 i = 0; i < file_new; ++i) {
    std::vector<u8> b(csize_, 0);
    const size_t o = static_cast<size_t>(i) * csize_;
    std::memcpy(b.data(), &data[o], std::min(csize_, data.size() - o));
    put(cluster_off(cl[i]), b.data(), csize_);
    set_fat(cl[i], i + 1 < file_new ? cl[i + 1] : 0xFFFF);
  }
  if (dir_new) {
    u32 last = dc;
    while (fat(last) >= 2 && fat(last) < clusters_ + 2) last = fat(last);
    const std::vector<u8> zero(csize_, 0);
    for (u32 i = 0; i < dir_new; ++i) {
      put(cluster_off(cl[file_new + i]), zero.data(), csize_);
      set_fat(cl[file_new + i], 0xFFFF);
      set_fat(last, cl[file_new + i]);
      last = cl[file_new + i];
    }
    sl = slots(dc);
  }
  // Writing over the end mark: the entry behind ours must be the new one.
  if (end && first + need < sl.size()) { const u8 z[32] = {}; put(sl[first + need], z, 32); }
  u8 sum = 0;
  for (char c : sn) sum = static_cast<u8>(((sum & 1) << 7) + (sum >> 1) + static_cast<u8>(c));
  for (u32 i = 0; i < parts; ++i) {
    const u32 part = parts - 1 - i;
    u8 e[32] = {};
    e[0] = static_cast<u8>((part + 1) | (i ? 0 : 0x40));
    e[11] = 0x0F;
    e[13] = sum;
    for (u32 k = 0; k < 13; ++k) {
      const size_t p = part * 13 + k;
      store_le16(e + kLfnPos[k], p < w.size() ? static_cast<u16>(w[p]) : p == w.size() ? 0 : 0xFFFF);
    }
    put(sl[first + i], e, 32);
  }
  u8 e[32] = {};
  std::memcpy(e, sn.data(), 11);
  e[11] = 0x20;
  const std::time_t now = std::time(nullptr);
  if (const std::tm* t = std::localtime(&now)) {
    const u16 tm = static_cast<u16>(t->tm_hour << 11 | t->tm_min << 5 | t->tm_sec / 2);
    const u16 date = static_cast<u16>(std::max(0, t->tm_year - 80) << 9 | (t->tm_mon + 1) << 5 | t->tm_mday);
    store_le16(e + 14, tm); store_le16(e + 16, date); store_le16(e + 18, date); store_le16(e + 22, tm); store_le16(e + 24, date);
  }
  store_le16(e + 26, file_new ? static_cast<u16>(cl[0]) : 0);
  store_le32(e + 28, static_cast<u32>(data.size()));
  put(sl[first + parts], e, 32);
  return true;
}

std::string phone_folder(const std::string& file) {
  std::string e;
  const size_t dot = file.rfind('.');
  if (dot != std::string::npos) e = file.substr(dot + 1);
  for (char& c : e) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
  auto in = [&](const char* list) { return !e.empty() && (" " + std::string(list) + " ").find(" " + e + " ") != std::string::npos; };
  if (in("jar jad")) return "/predefjava/predefgames";
  if (in("mid midi mxmf xmf rng ott nrt")) return "/predefgallery/predeftones/predefringtones";
  if (in("mp3 aac m4a wma amr wav awb")) return "/predefgallery/predefmusic";
  if (in("jpg jpeg png gif bmp")) return "/predefgallery/predefgraphics/predefwallpapers";
  if (in("nth")) return "/predefgallery/predefthemes";
  if (in("3gp mp4 avi wmv")) return "/predefgallery/predefvideos";
  return "/predefgallery/predeffilereceived";
}

}  // namespace taurus
