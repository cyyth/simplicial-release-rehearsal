// What both servers' HTTP answers share: replies, refusals, the query, and the checks that a request is this
// computer's own (serve.cpp's station server, page_server.cpp's page server).

#pragma once

#include <exception>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

#include <ixwebsocket/IXHttpServer.h>

#include "paperboat/core/said.hpp"
#include "paperboat/core/server.hpp"

namespace paperboat::core::web {

namespace fs = std::filesystem;

std::string content_type(const fs::path& file);
ix::HttpResponsePtr respond(int status, const std::string& type, std::string body);
ix::HttpResponsePtr refuse(int status, const Said& said);
std::string decode(const std::string& uri);
// `text` percent-encoded but for what a path keeps (letters, digits, - . _ ~ /): a path in a URL.
std::string percent_encoded(const std::string& text);
std::string query(const std::string& uri, const std::string& name);
std::string header_value(const ix::WebSocketHttpHeaders& headers, std::string_view name);
bool constant_time_eq(std::string_view a, std::string_view b);
std::string escape_html_attr(std::string_view value);
bool from_here(const std::string& remote);
bool local_name(std::string_view host);
bool local_host(const ix::WebSocketHttpHeaders& headers);
bool local_origin(const ix::WebSocketHttpHeaders& headers);
bool this_computer(const ix::WebSocketHttpHeaders& headers);
bool from_page(const ix::HttpRequestPtr& request);

// Trusted loopback gateway context (paperboat#724): populated only when the remote peer is loopback and
// X-Paperboat-Gateway matches PAPERBOAT_GATEWAY_TOKEN in constant time. Never set in normal local sessions.
struct GatewayContext {
  bool active = false;
  bool rejected = false;
  std::string hub_id;
  std::string hub_name;
  std::string session_id;
  std::string person_id;
  std::string person_name;
  int person_color = 1;
  std::string base_path;
  std::string hub_base;
};

GatewayContext gateway_context(const ix::HttpRequestPtr& request, const std::string& remote);

// An exception that leaves an IXWebSocket callback ends the process (its threads catch nothing): a request
// the server can't handle is refused, and a message it can't take is dropped.
template <class F>
auto guarded_http(F f) {
  return [f = std::move(f)](const ix::HttpRequestPtr& request, const std::shared_ptr<ix::ConnectionState>& conn) {
    // who answers (server_id): a page that names another server was opened from one that stopped, and this one
    // takes nothing from it (simplicial#395)
    const auto asked = request->headers.find(kServerHeader);
    ix::HttpResponsePtr response;
    if (asked != request->headers.end() && !asked->second.empty() && asked->second != server_id()) {
      response = refuse(409, say("simplicial.msg.another-server"));
    } else {
      try {
        response = f(request, conn);
      } catch (const std::exception& err) {
        response = refuse(400, say("simplicial.msg.bad-request", {{"why", err.what()}}));
      }
    }
    if (response) response->headers[kServerHeader] = server_id();
    return response;
  };
}

template <class F>
auto guarded_ws(F f) {
  return [f = std::move(f)](std::shared_ptr<ix::ConnectionState> conn, ix::WebSocket& ws,
                            const ix::WebSocketMessagePtr& msg) {
    try {
      f(std::move(conn), ws, msg);
    } catch (const std::exception& err) {
      std::cerr << "dropped a message: " << err.what() << std::endl;
    }
  };
}

}  // namespace paperboat::core::web
