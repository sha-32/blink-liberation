// Copyright 2026 The Project Liberation Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.
//
// Phase 4.12 capstone verification driver. Proves the whole DevTools server —
// transport, discovery, CDP session layer, and Blink-agent bridge — is wired
// end-to-end against a real in-process socket client. Accumulates the checks
// of every 4.12 sub-phase; exit 0 is the signal that the CDP endpoint works.
//
//   4.12a — RuntimeInit() starts a net::HttpServer on an ephemeral loopback
//           port; an HTTP GET /json/version returns the CDP discovery JSON.
//   4.12b — a WebSocket connect to /devtools/browser + a Browser.getVersion
//           CDP command returns a response carrying the product string.
//   4.12c — a booted service worker appears in /json/list; attaching to it and
//           sending Runtime.enable round-trips a result through the worker's
//           Blink DevToolsAgent (JSON→CBOR command, JSON response back).
//   4.12d — Runtime.evaluate {1+1} returns result.value == 2 from the worker's
//           V8, proving the fall-through bridge yields a real evaluated value.
//
// The exit code is the signal: 0 == all checks passed. Everything runs
// single-threaded on the host main thread (MessagePumpType::IO loop);
// net::TestCompletionCallback pumps a nested RunLoop, so the server's
// accept/read/write tasks and the client's socket ops interleave on the one
// thread.

#include <cstdint>
#include <iostream>
#include <memory>
#include <string>

#include "base/command_line.h"
#include "base/functional/bind.h"
#include "base/memory/scoped_refptr.h"
#include "base/run_loop.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_util.h"
#include "base/task/single_thread_task_runner.h"
#include "base/time/time.h"
#include "liberation/host/devtools/devtools_server.h"
#include "liberation/host/interface_broker.h"
#include "liberation/host/runtime_init.h"
#include "mojo/public/cpp/bindings/generic_pending_receiver.h"
#include "mojo/public/cpp/bindings/remote.h"
#include "net/base/address_list.h"
#include "net/base/io_buffer.h"
#include "net/base/ip_address.h"
#include "net/base/ip_endpoint.h"
#include "net/base/net_errors.h"
#include "net/base/test_completion_callback.h"
#include "net/log/net_log_source.h"
#include "net/server/web_socket_encoder.h"
#include "net/server/web_socket_parse_result.h"
#include "net/socket/tcp_client_socket.h"
#include "net/test/embedded_test_server/embedded_test_server.h"
#include "net/test/embedded_test_server/http_request.h"
#include "net/test/embedded_test_server/http_response.h"
#include "net/traffic_annotation/network_traffic_annotation_test_helper.h"
#include "services/network/public/mojom/referrer_policy.mojom.h"
#include "third_party/blink/public/mojom/loader/fetch_client_settings_object.mojom.h"
#include "third_party/blink/public/mojom/service_worker/service_worker_container.mojom.h"
#include "third_party/blink/public/mojom/service_worker/service_worker_registration.mojom.h"
#include "third_party/blink/public/mojom/service_worker/service_worker_registration_options.mojom.h"
#include "url/gurl.h"

namespace {

std::unique_ptr<net::test_server::HttpResponse> ServeWorkerScript(
    const net::test_server::HttpRequest& request) {
  auto response = std::make_unique<net::test_server::BasicHttpResponse>();
  response->set_code(net::HTTP_OK);
  response->set_content_type("text/javascript");
  response->set_content("// liberation 4.12c devtools smoke worker\n");
  return response;
}

// Registers a service worker whose script is served over loopback, pumping the
// loop until it reaches an ACTIVATED state (which fires OnReadyForInspection,
// registering the CDP target). Returns false on failure.
bool BootServiceWorker(net::test_server::EmbeddedTestServer* server) {
  liberation::InterfaceBroker* broker =
      liberation::GetInterfaceBrokerForTesting();
  if (!broker) {
    return false;
  }
  const GURL script_url = server->GetURL("/sw.js");
  const GURL scope = server->GetURL("/");

  mojo::Remote<blink::mojom::ServiceWorkerContainerHost> container;
  broker->GetInterface(mojo::GenericPendingReceiver(
      blink::mojom::ServiceWorkerContainerHost::Name_,
      container.BindNewPipeAndPassReceiver().PassPipe()));
  if (!container.is_bound()) {
    return false;
  }

  auto options = blink::mojom::ServiceWorkerRegistrationOptions::New();
  options->scope = scope;
  options->type = blink::mojom::ScriptType::kClassic;
  options->update_via_cache =
      blink::mojom::ServiceWorkerUpdateViaCache::kImports;
  auto fetch_client_settings = blink::mojom::FetchClientSettingsObject::New(
      []() {
        auto policies = blink::mojom::PolicyContainerPolicies::New();
        policies->referrer_policy = network::mojom::ReferrerPolicy::kDefault;
        return policies;
      }(),
      /*outgoing_referrer=*/script_url,
      blink::mojom::InsecureRequestsPolicy::kDoNotUpgrade);

  base::RunLoop run_loop;
  bool ok = false;
  container->Register(
      script_url, std::move(options), std::move(fetch_client_settings),
      base::BindOnce(
          [](base::RunLoop* run_loop, bool* ok,
             blink::mojom::ServiceWorkerErrorType error,
             const std::optional<std::string>& /*error_msg*/,
             blink::mojom::ServiceWorkerRegistrationObjectInfoPtr reg) {
            *ok = error == blink::mojom::ServiceWorkerErrorType::kNone && reg &&
                  reg->active;
            run_loop->Quit();
          },
          &run_loop, &ok));
  // No safety-timeout task here: a delayed Quit() bound to this local RunLoop
  // would outlive it (the boot completes fast) and fire into a later nested
  // loop as a use-after-free. The outer process timeout is the backstop.
  run_loop.Run();
  return ok;
}

std::unique_ptr<net::TCPClientSocket> Connect(uint16_t port) {
  net::AddressList addr(
      net::IPEndPoint(net::IPAddress::IPv4Localhost(), port));
  auto socket = std::make_unique<net::TCPClientSocket>(
      addr, /*socket_performance_watcher=*/nullptr,
      /*network_quality_estimator=*/nullptr, /*net_log=*/nullptr,
      net::NetLogSource());
  net::TestCompletionCallback connect_cb;
  int rv = socket->Connect(connect_cb.callback());
  rv = connect_cb.GetResult(rv);
  if (rv != net::OK) {
    std::cerr << "connect failed: " << net::ErrorToString(rv) << "\n";
    return nullptr;
  }
  return socket;
}

bool WriteAll(net::TCPClientSocket* socket, const std::string& data) {
  auto buf = base::MakeRefCounted<net::DrainableIOBuffer>(
      base::MakeRefCounted<net::StringIOBuffer>(data), data.size());
  while (buf->BytesRemaining() > 0) {
    net::TestCompletionCallback cb;
    int rv = socket->Write(buf.get(), buf->BytesRemaining(), cb.callback(),
                           TRAFFIC_ANNOTATION_FOR_TESTS);
    rv = cb.GetResult(rv);
    if (rv <= 0) {
      std::cerr << "write failed: " << net::ErrorToString(rv) << "\n";
      return false;
    }
    buf->DidConsume(rv);
  }
  return true;
}

// Reads up to one buffer's worth, appending to |out|. Returns the byte count,
// 0 on EOF, or <0 on error.
int ReadSome(net::TCPClientSocket* socket, std::string* out) {
  constexpr int kReadSize = 4096;
  auto buf = base::MakeRefCounted<net::IOBufferWithSize>(kReadSize);
  net::TestCompletionCallback cb;
  int rv = socket->Read(buf.get(), kReadSize, cb.callback());
  rv = cb.GetResult(rv);
  if (rv < 0) {
    std::cerr << "read failed: " << net::ErrorToString(rv) << "\n";
  } else if (rv > 0) {
    out->append(buf->data(), rv);
  }
  return rv;
}

// Issues a one-shot HTTP GET and reads the full response. net::HttpServer
// keeps the connection alive (it does not honour "Connection: close"), so the
// read is bounded by the response's own Content-Length rather than EOF.
bool HttpGet(uint16_t port, const std::string& path, std::string* out) {
  std::unique_ptr<net::TCPClientSocket> socket = Connect(port);
  if (!socket) {
    return false;
  }
  if (!WriteAll(socket.get(),
                "GET " + path +
                    " HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n")) {
    return false;
  }

  size_t header_end = std::string::npos;
  int content_length = -1;
  for (;;) {
    if (header_end == std::string::npos) {
      header_end = out->find("\r\n\r\n");
      if (header_end != std::string::npos) {
        const std::string headers =
            base::ToLowerASCII(out->substr(0, header_end));
        size_t cl = headers.find("content-length:");
        if (cl != std::string::npos) {
          size_t v = cl + std::string("content-length:").size();
          size_t start = headers.find_first_not_of(" \t", v);
          size_t stop = headers.find_first_of("\r\n", start);
          int parsed = 0;
          if (start != std::string::npos &&
              base::StringToInt(headers.substr(start, stop - start), &parsed)) {
            content_length = parsed;
          }
        }
      }
    }
    if (header_end != std::string::npos) {
      const size_t body_have = out->size() - (header_end + 4);
      if (content_length < 0 ||
          body_have >= static_cast<size_t>(content_length)) {
        break;  // Full response received.
      }
    }
    int rv = ReadSome(socket.get(), out);
    if (rv < 0) {
      return false;
    }
    if (rv == 0) {
      break;  // EOF — also a complete response.
    }
  }
  return true;
}

// Opens a WebSocket to |path|, sends one CDP command frame, and reads complete
// text messages until one containing |wait_for| arrives (skipping unsolicited
// notifications the agent emits on attach, e.g. Inspector.workerScriptLoaded),
// returning it in |response|. Implements just enough of the client side of
// RFC 6455 (handshake + masked text frame) using net's own client-mode
// WebSocketEncoder for framing.
bool CdpRoundTrip(uint16_t port,
                  const std::string& path,
                  const std::string& request_json,
                  const std::string& wait_for,
                  std::string* response) {
  std::unique_ptr<net::TCPClientSocket> socket = Connect(port);
  if (!socket) {
    return false;
  }

  // RFC 6455 handshake. The Sec-WebSocket-Key is the RFC's sample value; the
  // server computes the matching Accept and replies 101.
  if (!WriteAll(socket.get(),
                "GET " + path +
                    " HTTP/1.1\r\n"
                    "Host: 127.0.0.1\r\n"
                    "Upgrade: websocket\r\n"
                    "Connection: Upgrade\r\n"
                    "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n"
                    "Sec-WebSocket-Version: 13\r\n\r\n")) {
    return false;
  }

  std::string buf;
  size_t header_end;
  while ((header_end = buf.find("\r\n\r\n")) == std::string::npos) {
    if (ReadSome(socket.get(), &buf) <= 0) {
      std::cerr << "websocket handshake read failed\n";
      return false;
    }
  }
  if (buf.find(" 101 ") == std::string::npos) {
    std::cerr << "websocket upgrade not accepted:\n" << buf << "\n";
    return false;
  }
  // Any bytes after the handshake terminator are the start of WS frames.
  std::string ws_buf = buf.substr(header_end + 4);

  auto encoder = net::WebSocketEncoder::CreateClient(/*response_extensions=*/"");
  std::string framed;
  encoder->EncodeTextFrame(request_json, /*masking_key=*/0x21436587, &framed);
  if (!WriteAll(socket.get(), framed)) {
    return false;
  }

  std::string message;  // The current (possibly multi-frame) text message.
  for (;;) {
    int consumed = 0;
    std::string output;
    net::WebSocketParseResult r =
        encoder->DecodeFrame(ws_buf, &consumed, &output);
    switch (r) {
      case net::WebSocketParseResult::FRAME_OK_FINAL:
        ws_buf.erase(0, consumed);
        message.append(output);
        // Match on a prefix: CDP responses begin with `{"id":N`, while
        // notifications begin with `{"method"` (and may contain "id" deeper in
        // their params, so a substring search would false-match).
        if (message.rfind(wait_for, 0) == 0) {
          *response = message;
          return true;
        }
        message.clear();  // Not the message we're waiting for; skip it.
        continue;
      case net::WebSocketParseResult::FRAME_OK_MIDDLE:
        ws_buf.erase(0, consumed);
        message.append(output);
        continue;
      case net::WebSocketParseResult::FRAME_PING:
      case net::WebSocketParseResult::FRAME_PONG:
        ws_buf.erase(0, consumed);
        continue;
      case net::WebSocketParseResult::FRAME_INCOMPLETE:
        if (ReadSome(socket.get(), &ws_buf) <= 0) {
          std::cerr << "websocket frame read failed\n";
          return false;
        }
        continue;
      case net::WebSocketParseResult::FRAME_CLOSE:
      case net::WebSocketParseResult::FRAME_ERROR:
        std::cerr << "websocket closed/errored before a full message\n";
        return false;
    }
  }
}

}  // namespace

int main(int argc, char** argv) {
  std::cout << std::unitbuf;  // Flush each <<, so progress survives a crash.
  base::CommandLine::Init(argc, argv);
  base::CommandLine::ForCurrentProcess()->AppendSwitchASCII(
      "remote-debugging-port", "0");

  liberation::RuntimeInit();

  liberation::DevToolsServer* server =
      liberation::GetDevToolsServerForTesting();
  if (!server) {
    std::cerr << "devtools server not started\n";
    return 1;
  }
  const uint16_t port = server->port();
  if (port == 0) {
    std::cerr << "devtools server has no bound port\n";
    return 1;
  }
  std::cout << "devtools server listening on 127.0.0.1:" << port << "\n";

  // 4.12a: HTTP discovery.
  std::string version;
  if (!HttpGet(port, "/json/version", &version)) {
    return 1;
  }
  if (version.find(" 200 ") == std::string::npos ||
      version.find("\"Protocol-Version\"") == std::string::npos ||
      version.find("\"webSocketDebuggerUrl\"") == std::string::npos) {
    std::cerr << "unexpected /json/version response:\n" << version << "\n";
    return 1;
  }
  std::cout << "/json/version served valid CDP discovery JSON\n";

  // 4.12b: WebSocket CDP round-trip against the host-side browser target.
  std::string browser_version;
  if (!CdpRoundTrip(port, "/devtools/browser",
                    R"({"id":1,"method":"Browser.getVersion"})",
                    /*wait_for=*/"{\"id\":1", &browser_version)) {
    return 1;
  }
  if (browser_version.find("\"id\":1") == std::string::npos ||
      browser_version.find("Liberation/149.0.7827.10") == std::string::npos) {
    std::cerr << "unexpected Browser.getVersion response:\n"
              << browser_version << "\n";
    return 1;
  }
  std::cout << "Browser.getVersion round-tripped over WebSocket: "
            << browser_version << "\n";

  // 4.12c: boot a service worker, discover its CDP target, attach, and round-
  // trip a real protocol command (Runtime.enable) through the Blink agent.
  net::test_server::EmbeddedTestServer sw_server;
  sw_server.RegisterRequestHandler(base::BindRepeating(&ServeWorkerScript));
  if (!sw_server.Start()) {
    std::cerr << "embedded test server failed to start\n";
    return 1;
  }
  if (!BootServiceWorker(&sw_server)) {
    std::cerr << "service worker did not boot/activate\n";
    return 1;
  }
  std::cout << "service worker booted\n";

  std::string list;
  if (!HttpGet(port, "/json/list", &list)) {
    return 1;
  }
  const std::string body = list.substr(list.find("\r\n\r\n") + 4);
  if (body.find("\"service_worker\"") == std::string::npos) {
    std::cerr << "/json/list has no service_worker target:\n" << body << "\n";
    return 1;
  }
  const size_t path_pos = body.find("/devtools/page/");
  const std::string sw_path =
      body.substr(path_pos, body.find('"', path_pos) - path_pos);
  std::cout << "service worker target: " << sw_path << "\n";

  std::string eval;
  if (!CdpRoundTrip(port, sw_path, R"({"id":1,"method":"Runtime.enable"})",
                    /*wait_for=*/"{\"id\":1", &eval)) {
    return 1;
  }
  // The matched message is the command's response (carries our id). An error
  // response would carry "error"; a real result carries "result".
  if (eval.find("\"error\"") != std::string::npos ||
      eval.find("\"result\"") == std::string::npos) {
    std::cerr << "Runtime.enable did not return a result:\n" << eval << "\n";
    return 1;
  }
  std::cout << "Runtime.enable round-tripped through the SW agent: " << eval
            << "\n";

  // 4.12d: evaluate a real expression in the worker's V8 and read the value
  // back — the deepest proof that the fall-through bridge reaches the inspector
  // and returns a meaningful result, not just an empty ack.
  std::string evaluate;
  if (!CdpRoundTrip(
          port, sw_path,
          R"({"id":1,"method":"Runtime.evaluate","params":{"expression":"1+1","returnByValue":true}})",
          /*wait_for=*/"{\"id\":1", &evaluate)) {
    return 1;
  }
  if (evaluate.find("\"value\":2") == std::string::npos) {
    std::cerr << "Runtime.evaluate 1+1 did not return 2:\n" << evaluate << "\n";
    return 1;
  }
  std::cout << "Runtime.evaluate 1+1 => " << evaluate << "\n";

  return 0;
}
