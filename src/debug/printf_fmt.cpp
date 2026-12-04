#include "debug/printf_fmt.h"

#include <cstdio>
#include <cstring>

namespace taurus {
namespace dbg {

namespace {
std::string pad(std::string body, int width, bool left, char padc, bool numeric_zero) {
  if (width <= static_cast<int>(body.size())) return body;
  size_t n = static_cast<size_t>(width) - body.size();
  if (left) return body + std::string(n, ' ');
  if (numeric_zero && padc == '0') {
    size_t signlen = 0;
    if (!body.empty() && (body[0] == '-' || body[0] == '+' || body[0] == ' ')) signlen = 1;
    if (body.size() >= signlen + 2 && body[signlen] == '0' && (body[signlen + 1] == 'x' || body[signlen + 1] == 'X'))
      signlen += 2;
    return body.substr(0, signlen) + std::string(n, '0') + body.substr(signlen);
  }
  return std::string(n, ' ') + body;
}

std::string to_base(u64 v, unsigned base, bool upper) {
  if (v == 0) return "0";
  const char* digits = upper ? "0123456789ABCDEF" : "0123456789abcdef";
  std::string s;
  while (v) { s.insert(s.begin(), digits[v % base]); v /= base; }
  return s;
}
}  // namespace

std::string format_printf(const std::string& fmt, ArgStream& args, const std::function<std::string(u32)>& read_str) {
  std::string out;
  for (size_t i = 0; i < fmt.size(); ++i) {
    char c = fmt[i];
    if (c != '%') { out.push_back(c); continue; }
    ++i;
    if (i >= fmt.size()) { out.push_back('%'); break; }
    bool left = false, plus = false, space = false, alt = false, zero = false;
    for (; i < fmt.size(); ++i) {
      char f = fmt[i];
      if (f == '-') left = true;
      else if (f == '+') plus = true;
      else if (f == ' ') space = true;
      else if (f == '#') alt = true;
      else if (f == '0') zero = true;
      else break;
    }
    int width = 0, prec = -1;
    if (i < fmt.size() && fmt[i] == '*') {
      int w = static_cast<int>(args.next32());
      if (w < 0) { left = true; w = -w; }
      width = w;
      ++i;
    } else {
      while (i < fmt.size() && fmt[i] >= '0' && fmt[i] <= '9') width = width * 10 + (fmt[i++] - '0');
    }
    if (i < fmt.size() && fmt[i] == '.') {
      ++i;
      prec = 0;
      if (i < fmt.size() && fmt[i] == '*') { prec = static_cast<int>(args.next32()); ++i; }
      else while (i < fmt.size() && fmt[i] >= '0' && fmt[i] <= '9') prec = prec * 10 + (fmt[i++] - '0');
    }
    int lng = 0;  // 0 int, 1 l, 2 ll, -1 h, -2 hh
    for (; i < fmt.size(); ++i) {
      char l = fmt[i];
      if (l == 'l') ++lng;
      else if (l == 'h') --lng;
      else if (l == 'z' || l == 't' || l == 'j') lng = 1;
      else if (l == 'L') lng = 2;
      else break;
    }
    if (i >= fmt.size()) break;
    char conv = fmt[i];
    switch (conv) {
      case '%': out.push_back('%'); break;
      case 'c': out += pad(std::string(1, static_cast<char>(args.next32())), width, left, ' ', false); break;
      case 's': {
        u32 p = args.next32();
        std::string s = p ? read_str(p) : "(null)";
        if (prec >= 0 && static_cast<size_t>(prec) < s.size()) s.resize(static_cast<size_t>(prec));
        out += pad(s, width, left, ' ', false);
        break;
      }
      case 'd': case 'i': {
        s64 v;
        if (lng >= 2) v = static_cast<s64>(args.next64());
        else {
          s32 w = static_cast<s32>(args.next32());
          if (lng == -1) w = static_cast<s16>(w);
          else if (lng <= -2) w = static_cast<s8>(w);
          v = w;
        }
        std::string digits = to_base(v < 0 ? 0 - static_cast<u64>(v) : static_cast<u64>(v), 10, false);
        if (prec >= 0 && digits.size() < static_cast<size_t>(prec)) digits.insert(0, static_cast<size_t>(prec) - digits.size(), '0');
        std::string sign = v < 0 ? "-" : plus ? "+" : space ? " " : "";
        out += pad(sign + digits, width, left, (zero && prec < 0) ? '0' : ' ', true);
        break;
      }
      case 'u': case 'x': case 'X': case 'o': case 'p': {
        u64 v;
        if (conv == 'p') { v = args.next32(); alt = true; lng = 0; }
        else if (lng >= 2) v = args.next64();
        else {
          u32 w = args.next32();
          if (lng == -1) w &= 0xFFFF;
          else if (lng <= -2) w &= 0xFF;
          v = w;
        }
        unsigned base = conv == 'u' ? 10 : conv == 'o' ? 8 : 16;
        std::string digits = to_base(v, base, conv == 'X');
        if (prec >= 0 && digits.size() < static_cast<size_t>(prec)) digits.insert(0, static_cast<size_t>(prec) - digits.size(), '0');
        std::string prefix;
        if (alt && base == 16 && (v != 0 || conv == 'p')) prefix = conv == 'X' ? "0X" : "0x";
        else if (alt && base == 8 && digits[0] != '0') prefix = "0";
        out += pad(prefix + digits, width, left, (zero && prec < 0) ? '0' : ' ', true);
        break;
      }
      case 'f': case 'F': case 'e': case 'E': case 'g': case 'G': {
        u64 bitsv = args.next64();
        double d;
        std::memcpy(&d, &bitsv, sizeof d);
        char spec[16];
        std::snprintf(spec, sizeof spec, "%%%s%s%s%s%s.*%c", left ? "-" : "", plus ? "+" : "", space ? " " : "",
                      alt ? "#" : "", zero ? "0" : "", conv);
        char buf[512];
        std::snprintf(buf, sizeof buf, spec, prec < 0 ? 6 : prec, d);
        out += pad(buf, width, left, ' ', false);
        break;
      }
      default:
        out.push_back('%');
        out.push_back(conv);
        break;
    }
  }
  return out;
}

}  // namespace dbg
}  // namespace taurus
