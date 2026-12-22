#include "http.hpp"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <cstdlib>
#include <map>
#include <sstream>

namespace paperboat::core::web {

std::string content_type(const fs::path& file) {
  static const std::map<std::string, std::string> types = {{".html", "text/html; charset=utf-8"},
                                                           {".js", "text/javascript; charset=utf-8"},
                                                           {".mjs", "text/javascript; charset=utf-8"},
                                                           {".css", "text/css; charset=utf-8"},
                                                           {".json", "application/json"},
                                                           {".svg", "image/svg+xml"},
                                                           {".png", "image/png"},
                                                           {".jpg", "image/jpeg"},
                                                           {".jpeg", "image/jpeg"},
                                                           {".gif", "image/gif"},
                                                           {".webp", "image/webp"},
                                                           {".woff2", "font/woff2"},
                                                           {".wasm", "application/wasm"},
                                                           {".txt", "text/plain; charset=utf-8"}};
  auto it = types.find(file.extension().string());
  return it == types.end() ? "application/octet-stream" : it->second;
}

ix::HttpResponsePtr respond(int status, const std::string& type, std::string body);

// A refusal of the catalogue's (web/src/messages.ts): its words as the body, its id in X-Paperboat-Msg, which the
// page reads for the toast's Learn more.
ix::HttpResponsePtr refuse(int status, const Said& said) {
  auto r = respond(status, "text/plain", std::string(said.what()) + "\n");
  r->headers["X-Paperboat-Msg"] = said.id;
  return r;
}

ix::HttpResponsePtr respond(int status, const std::string& type, std::string body) {
  ix::WebSocketHttpHeaders headers;
  headers["Content-Type"] = type;
  headers["Cache-Control"] = "no-cache";
  static const std::map<int, std::string> reasons = {{200, "OK"},
                                                     {202, "Accepted"},
                                                     {302, "Found"},
                                                     {400, "Bad Request"},
                                                     {403, "Forbidden"},
                                                     {404, "Not Found"},
                                                     {405, "Method Not Allowed"},
                                                     {409, "Conflict"},
                                                     {500, "Internal Server Error"},
                                                     {502, "Bad Gateway"},
                                                     {503, "Service Unavailable"}};
  const auto reason = reasons.find(status);
  return std::make_shared<ix::HttpResponse>(status, reason == reasons.end() ? "Error" : reason->second,
                                            ix::HttpErrorCode::Ok, headers, std::move(body));
}

std::string decode(const std::string& uri) {
  std::string out;
  for (std::size_t i = 0; i < uri.size(); ++i) {
    if (uri[i] == '%' && i + 2 < uri.size() && std::isxdigit(static_cast<unsigned char>(uri[i + 1])) &&
        std::isxdigit(static_cast<unsigned char>(uri[i + 2]))) {
      out += static_cast<char>(std::stoi(uri.substr(i + 1, 2), nullptr, 16));
      i += 2;
    } else {
      out += uri[i];
    }
  }
  return out;
}

std::string percent_encoded(const std::string& text) {
  std::string out;
  for (const char ch : text) {
    const auto c = static_cast<unsigned char>(ch);
    if (std::isalnum(c) || std::strchr("-._~/", c)) out += static_cast<char>(c);
    else out += "%" + std::string(1, "0123456789ABCDEF"[c >> 4]) + "0123456789ABCDEF"[c & 15];
  }
  return out;
}

// One query parameter, decoded (`?hub=…&path=…`); "" when it isn't there.
std::string query(const std::string& uri, const std::string& name) {
  const auto q = uri.find('?');
  if (q == std::string::npos) return "";
  std::stringstream in(uri.substr(q + 1));
  for (std::string pair; std::getline(in, pair, '&');) {
    if (!pair.starts_with(name + "=")) continue;
    std::string v = pair.substr(name.size() + 1);
    std::replace(v.begin(), v.end(), '+', ' ');  // the page's URLSearchParams: a space is '+', a '+' is %2B
    return decode(v);
  }
  return "";
}

bool from_here(const std::string& remote) {
  return remote == "127.0.0.1" || remote == "::1" || remote == "::ffff:127.0.0.1";
}

// This computer's name in a Host header or an Origin's host: localhost, 127.0.0.1 or [::1], with any port or none.
bool local_name(std::string_view host) {
  bool known = false;
  for (const std::string_view name : {"localhost", "127.0.0.1", "[::1]"})
    if (host.starts_with(name)) {
      host.remove_prefix(name.size());
      known = true;
      break;
    }
  return known && (host.empty() || (host.size() > 1 && host.front() == ':' &&
                                    host.find_first_not_of("0123456789", 1) == std::string_view::npos));
}

// Asked by its name on this computer: not by another site's name that its DNS rebinds to 127.0.0.1, which a
// browser takes for that site's own origin and lets it read and send anything (#136).
bool local_host(const ix::WebSocketHttpHeaders& headers) {
  const auto host = headers.find("Host");
  return host != headers.end() && local_name(host->second);
}

// A WebSocket a page on this computer opens, or a program: Julix and the SDKs send no Origin, IXWebSocket sends
// its own address (ws://127.0.0.1:<port>). Never another site's page, which a browser lets open ws://localhost as
// freely as its own (#173).
bool local_origin(const ix::WebSocketHttpHeaders& headers) {
  const auto origin = headers.find("Origin");
  if (origin == headers.end()) return true;
  std::string_view o = origin->second;
  for (const std::string_view scheme : {"http://", "ws://"})
    if (o.starts_with(scheme)) return local_name(o.substr(scheme.size()));
  return false;
}

// The one check every request and WebSocket of both servers passes first: asked by this computer's name, and
// not from another site's page (#136, #173, #175). A server here is for this computer only: a station listens on
// 127.0.0.1, the page server there by default.
bool this_computer(const ix::WebSocketHttpHeaders& headers) { return local_host(headers) && local_origin(headers); }

bool from_page(const ix::HttpRequestPtr& request) {
  return request->headers.find("X-Paperboat-Page") != request->headers.end();
}

std::string header_value(const ix::WebSocketHttpHeaders& headers, std::string_view name) {
  for (const auto& [k, v] : headers) {
    if (k.size() != name.size()) continue;
    bool eq = true;
    for (std::size_t i = 0; i < k.size(); ++i) {
      if (std::tolower(static_cast<unsigned char>(k[i])) != std::tolower(static_cast<unsigned char>(name[i]))) {
        eq = false;
        break;
      }
    }
    if (eq) return v;
  }
  return "";
}

bool constant_time_eq(std::string_view a, std::string_view b) {
  const std::size_t max_len = std::max(a.size(), b.size());
  volatile unsigned int diff = a.size() == b.size() ? 0U : 1U;
  for (std::size_t i = 0; i < max_len; ++i) {
    const unsigned char ca = i < a.size() ? static_cast<unsigned char>(a[i]) : 0U;
    const unsigned char cb = i < b.size() ? static_cast<unsigned char>(b[i]) : 0U;
    diff = diff | static_cast<unsigned int>(ca ^ cb);
  }
  return diff == 0U;
}

std::string escape_html_attr(std::string_view value) {
  std::string out;
  out.reserve(value.size());
  for (const char ch : value) {
    switch (ch) {
      case '&': out += "&amp;"; break;
      case '"': out += "&quot;"; break;
      case '\'': out += "&#39;"; break;
      case '<': out += "&lt;"; break;
      case '>': out += "&gt;"; break;
      default: out += ch; break;
    }
  }
  return out;
}

namespace {

std::string safe_base_path(std::string_view raw) {
  while (raw.size() > 1 && raw.back() == '/') raw.remove_suffix(1);
  if (raw.empty() || raw == "/") return "";
  if (raw.front() != '/' || raw.starts_with("//")) return "";
  for (const unsigned char c : raw) {
    if (c <= 0x20 || c >= 0x7f || c == '\\' || c == '"' || c == '\'' || c == '<' || c == '>') return "";
  }
  // Reject ".." segments so the base path stays clean and normalized.
  std::size_t pos = 1;
  while (pos <= raw.size()) {
    const auto slash = raw.find('/', pos);
    const auto seg = raw.substr(pos, slash == std::string_view::npos ? raw.size() - pos : slash - pos);
    if (seg.empty() || seg == "." || seg == "..") return "";
    if (slash == std::string_view::npos) break;
    pos = slash + 1;
  }
  return std::string(raw);
}

int parse_person_color(const std::string& raw) {
  if (raw.empty() || raw.size() > 2 || raw.find_first_not_of("0123456789") != std::string::npos) return 1;
  const int v = std::stoi(raw);
  return (v >= 1 && v <= 5) ? v : 1;
}

}  // namespace

GatewayContext gateway_context(const ix::HttpRequestPtr& request, const std::string& remote) {
  const std::string token = header_value(request->headers, "X-Paperboat-Gateway");
  const char* expected = std::getenv("PAPERBOAT_GATEWAY_TOKEN");
  if (token.empty() && !expected) return {};
  if (!from_here(remote) || !expected || !*expected || !constant_time_eq(token, expected)) {
    GatewayContext ctx;
    ctx.rejected = true;
    return ctx;
  }
  GatewayContext ctx;
  ctx.active = true;
  ctx.hub_id = header_value(request->headers, "X-Paperboat-Hub-Id");
  ctx.hub_name = decode(header_value(request->headers, "X-Paperboat-Hub-Name"));
  ctx.session_id = header_value(request->headers, "X-Paperboat-Session-Id");
  ctx.person_id = header_value(request->headers, "X-Paperboat-Person-Id");
  ctx.person_name = decode(header_value(request->headers, "X-Paperboat-Person-Name"));
  ctx.person_color = parse_person_color(header_value(request->headers, "X-Paperboat-Person-Color"));
  ctx.base_path = safe_base_path(header_value(request->headers, "X-Paperboat-Base"));
  ctx.hub_base = safe_base_path(header_value(request->headers, "X-Paperboat-Hub-Base"));
  return ctx;
}

}  // namespace paperboat::core::web
