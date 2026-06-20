#pragma once

#include <algorithm>
#include <cctype>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <functional>
#include <iostream>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <winsock2.h>
#include <ws2tcpip.h>

#pragma comment(lib, "Ws2_32.lib")

namespace uWS {

enum class OpCode : uint8_t { TEXT = 1 };
static constexpr int SHARED_COMPRESSOR = 0;

class Loop {
public:
    static Loop* get() {
        static Loop loop;
        return &loop;
    }

    void defer(std::function<void()> fn) {
        fn();
    }
};

struct HttpRequest {
    std::string method;
    std::string url;
};

class HttpResponse {
public:
    explicit HttpResponse(SOCKET socket) : socket_(socket) {}

    HttpResponse* writeHeader(std::string_view key, std::string_view value) {
        headers_.emplace_back(key, value);
        return this;
    }

    void end(std::string_view body) {
        std::string response = "HTTP/1.1 200 OK\r\n";
        for (const auto& [key, value] : headers_) {
            response.append(key);
            response.append(": ");
            response.append(value);
            response.append("\r\n");
        }
        response.append("Content-Length: ");
        response.append(std::to_string(body.size()));
        response.append("\r\nConnection: close\r\n\r\n");
        response.append(body);
        send_all(socket_, response.data(), response.size());
        shutdown(socket_, SD_BOTH);
        closesocket(socket_);
    }

private:
    static bool send_all(SOCKET socket, const char* data, size_t size) {
        size_t sent = 0;
        while (sent < size) {
            int result = ::send(socket, data + sent, static_cast<int>(size - sent), 0);
            if (result <= 0) return false;
            sent += static_cast<size_t>(result);
        }
        return true;
    }

    SOCKET socket_;
    std::vector<std::pair<std::string, std::string>> headers_;
};

namespace detail {

inline uint32_t rol(uint32_t value, uint32_t bits) {
    return (value << bits) | (value >> (32U - bits));
}

inline std::string sha1(const std::string& data) {
    std::vector<uint8_t> message(data.begin(), data.end());
    const uint64_t bit_length = static_cast<uint64_t>(message.size()) * 8U;
    message.push_back(0x80);
    while ((message.size() % 64U) != 56U) {
        message.push_back(0x00);
    }
    for (int shift = 7; shift >= 0; --shift) {
        message.push_back(static_cast<uint8_t>((bit_length >> (shift * 8)) & 0xffU));
    }

    uint32_t h0 = 0x67452301U;
    uint32_t h1 = 0xEFCDAB89U;
    uint32_t h2 = 0x98BADCFEU;
    uint32_t h3 = 0x10325476U;
    uint32_t h4 = 0xC3D2E1F0U;

    for (size_t offset = 0; offset < message.size(); offset += 64U) {
        uint32_t w[80];
        for (int i = 0; i < 16; ++i) {
            const size_t index = offset + static_cast<size_t>(i) * 4U;
            w[i] = (static_cast<uint32_t>(message[index + 0]) << 24U) |
                   (static_cast<uint32_t>(message[index + 1]) << 16U) |
                   (static_cast<uint32_t>(message[index + 2]) << 8U) |
                   (static_cast<uint32_t>(message[index + 3]));
        }
        for (int i = 16; i < 80; ++i) {
            w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1U);
        }

        uint32_t a = h0;
        uint32_t b = h1;
        uint32_t c = h2;
        uint32_t d = h3;
        uint32_t e = h4;

        for (int i = 0; i < 80; ++i) {
            uint32_t f = 0;
            uint32_t k = 0;
            if (i < 20) {
                f = (b & c) | ((~b) & d);
                k = 0x5A827999U;
            } else if (i < 40) {
                f = b ^ c ^ d;
                k = 0x6ED9EBA1U;
            } else if (i < 60) {
                f = (b & c) | (b & d) | (c & d);
                k = 0x8F1BBCDCU;
            } else {
                f = b ^ c ^ d;
                k = 0xCA62C1D6U;
            }
            const uint32_t temp = rol(a, 5U) + f + e + k + w[i];
            e = d;
            d = c;
            c = rol(b, 30U);
            b = a;
            a = temp;
        }

        h0 += a;
        h1 += b;
        h2 += c;
        h3 += d;
        h4 += e;
    }

    auto append_u32 = [](std::string& out, uint32_t value) {
        out.push_back(static_cast<char>((value >> 24U) & 0xffU));
        out.push_back(static_cast<char>((value >> 16U) & 0xffU));
        out.push_back(static_cast<char>((value >> 8U) & 0xffU));
        out.push_back(static_cast<char>(value & 0xffU));
    };

    std::string digest;
    digest.reserve(20);
    append_u32(digest, h0);
    append_u32(digest, h1);
    append_u32(digest, h2);
    append_u32(digest, h3);
    append_u32(digest, h4);
    return digest;
}

inline std::string base64_encode(const std::string& input) {
    static constexpr char table[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string output;
    output.reserve(((input.size() + 2U) / 3U) * 4U);

    size_t i = 0;
    while (i < input.size()) {
        const size_t remaining = input.size() - i;
        const uint32_t octet_a = static_cast<uint8_t>(input[i++]);
        const uint32_t octet_b = remaining > 1U ? static_cast<uint8_t>(input[i++]) : 0U;
        const uint32_t octet_c = remaining > 2U ? static_cast<uint8_t>(input[i++]) : 0U;
        const uint32_t triple = (octet_a << 16U) | (octet_b << 8U) | octet_c;

        output.push_back(table[(triple >> 18U) & 0x3fU]);
        output.push_back(table[(triple >> 12U) & 0x3fU]);
        output.push_back(remaining > 1U ? table[(triple >> 6U) & 0x3fU] : '=');
        output.push_back(remaining > 2U ? table[triple & 0x3fU] : '=');
    }

    return output;
}

inline std::string websocket_accept(std::string_view key) {
    std::string magic_key(key);
    magic_key.append("258EAFA5-E914-47DA-95CA-C5AB0DC85B11");
    return base64_encode(sha1(magic_key));
}

inline bool send_all(SOCKET socket, const char* data, size_t size) {
    size_t sent = 0;
    while (sent < size) {
        const int result = ::send(socket, data + sent, static_cast<int>(size - sent), 0);
        if (result <= 0) {
            return false;
        }
        sent += static_cast<size_t>(result);
    }
    return true;
}

inline bool recv_all(SOCKET socket, char* data, size_t size) {
    size_t received = 0;
    while (received < size) {
        const int result = ::recv(socket, data + received, static_cast<int>(size - received), 0);
        if (result <= 0) {
            return false;
        }
        received += static_cast<size_t>(result);
    }
    return true;
}

inline std::string lower_copy(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char ch) {
        return static_cast<char>(std::tolower(ch));
    });
    return value;
}

} // namespace detail

class ConnectionBase {
public:
    explicit ConnectionBase(SOCKET socket) : socket_(socket) {}
    virtual ~ConnectionBase() = default;

    SOCKET socket() const { return socket_; }

    void close_socket() {
        if (!closed_.exchange(true)) {
            shutdown(socket_, SD_BOTH);
            closesocket(socket_);
        }
    }

protected:
    SOCKET socket_;
    std::atomic<bool> closed_{false};
};

template <bool SSL, bool isServer, typename UserData>
class WebSocket : public ConnectionBase {
public:
    explicit WebSocket(SOCKET socket) : ConnectionBase(socket) {}

    UserData* getUserData() {
        return &user_data_;
    }

    bool send(std::string_view message, OpCode) {
        std::lock_guard<std::mutex> guard(send_mutex_);
        if (closed_.load()) {
            return false;
        }

        std::string frame;
        frame.push_back(static_cast<char>(0x80 | 0x1));
        if (message.size() <= 125U) {
            frame.push_back(static_cast<char>(message.size()));
        } else if (message.size() <= 0xffffU) {
            frame.push_back(static_cast<char>(126));
            frame.push_back(static_cast<char>((message.size() >> 8U) & 0xffU));
            frame.push_back(static_cast<char>(message.size() & 0xffU));
        } else {
            frame.push_back(static_cast<char>(127));
            for (int shift = 7; shift >= 0; --shift) {
                frame.push_back(static_cast<char>((static_cast<uint64_t>(message.size()) >> (shift * 8)) & 0xffU));
            }
        }
        frame.append(message.data(), message.size());
        return detail::send_all(socket_, frame.data(), frame.size());
    }

private:
    UserData user_data_{};
    std::mutex send_mutex_;
};

class App {
public:
    App() = default;

    template <typename UserData>
    struct WsBehavior {
        int compression{};
        size_t maxPayloadLength{};
        std::function<void(WebSocket<false, true, UserData>*)> open;
        std::function<void(WebSocket<false, true, UserData>*, std::string_view, OpCode)> message;
        std::function<void(WebSocket<false, true, UserData>*, int, std::string_view)> close;
    };

    template <typename UserData>
    App& ws(std::string pattern, WsBehavior<UserData> behavior) {
        ws_pattern_ = std::move(pattern);
        websocket_handler_ = [behavior = std::move(behavior), this](SOCKET client, const ParsedRequest& request) mutable {
            auto connection_behavior = behavior;
            const std::string accept_key = detail::websocket_accept(request.websocket_key);
            std::string response =
                "HTTP/1.1 101 Switching Protocols\r\n"
                "Upgrade: websocket\r\n"
                "Connection: Upgrade\r\n"
                "Sec-WebSocket-Accept: " + accept_key + "\r\n\r\n";
            if (!detail::send_all(client, response.data(), response.size())) {
                closesocket(client);
                return;
            }

            auto socket_object = std::make_shared<WebSocket<false, true, UserData>>(client);
            {
                std::lock_guard<std::mutex> lock(connection_mutex_);
                connections_.push_back(socket_object);
            }

            if (connection_behavior.open) {
                connection_behavior.open(socket_object.get());
            }

            std::thread([this, socket_object, connection_behavior = std::move(connection_behavior)]() mutable {
                for (;;) {
                    std::string payload;
                    int opcode = 0;
                    if (!read_ws_frame(socket_object->socket(), payload, opcode)) {
                        break;
                    }
                    if (opcode == 0x8) {
                        break;
                    }
                    if (opcode == 0x1 && connection_behavior.message) {
                        connection_behavior.message(socket_object.get(), payload, OpCode::TEXT);
                    }
                }

                socket_object->close_socket();
                if (connection_behavior.close) {
                    connection_behavior.close(socket_object.get(), 1000, {});
                }
                remove_connection(socket_object.get());
            }).detach();
        };
        return *this;
    }

    App& get(std::string pattern, std::function<void(HttpResponse*, HttpRequest*)> handler) {
        get_pattern_ = std::move(pattern);
        get_handler_ = std::move(handler);
        return *this;
    }

    App& listen(int port, std::function<void(void*)> callback) {
        port_ = port;
        listen_callback_ = std::move(callback);
        return *this;
    }

    void run() {
        WSADATA data{};
        if (WSAStartup(MAKEWORD(2, 2), &data) != 0) {
            if (listen_callback_) listen_callback_(nullptr);
            return;
        }

        listen_socket_ = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (listen_socket_ == INVALID_SOCKET) {
            if (listen_callback_) listen_callback_(nullptr);
            WSACleanup();
            return;
        }

        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_ANY);
        addr.sin_port = htons(static_cast<u_short>(port_));

        const int reuse = 1;
        setsockopt(listen_socket_, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&reuse), sizeof(reuse));

        if (::bind(listen_socket_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 ||
            ::listen(listen_socket_, SOMAXCONN) != 0) {
            if (listen_callback_) listen_callback_(nullptr);
            closesocket(listen_socket_);
            WSACleanup();
            return;
        }

        if (listen_callback_) listen_callback_(this);

        while (true) {
            sockaddr_in client_addr{};
            int client_len = sizeof(client_addr);
            SOCKET client = ::accept(listen_socket_, reinterpret_cast<sockaddr*>(&client_addr), &client_len);
            if (client == INVALID_SOCKET) {
                break;
            }
            std::thread(&App::handle_client, this, client).detach();
        }

        closesocket(listen_socket_);
        WSACleanup();
    }

private:
    struct ParsedRequest {
        std::string method;
        std::string url;
        std::string upgrade;
        std::string websocket_key;
    };

    static ParsedRequest parse_request(const std::string& request) {
        ParsedRequest parsed;
        const auto line_end = request.find("\r\n");
        const std::string request_line = request.substr(0, line_end);
        const auto first_space = request_line.find(' ');
        const auto second_space = request_line.find(' ', first_space + 1);
        parsed.method = request_line.substr(0, first_space);
        parsed.url = request_line.substr(first_space + 1, second_space - first_space - 1);

        auto find_header = [&](std::string_view name) -> std::string {
            const std::string token = std::string(name) + ":";
            auto pos = request.find(token);
            if (pos == std::string::npos) return {};
            pos += token.size();
            while (pos < request.size() && (request[pos] == ' ' || request[pos] == '\t')) {
                ++pos;
            }
            auto end = request.find("\r\n", pos);
            return request.substr(pos, end - pos);
        };

        parsed.upgrade = detail::lower_copy(find_header("Upgrade"));
        parsed.websocket_key = find_header("Sec-WebSocket-Key");
        return parsed;
    }

    bool is_websocket_upgrade(const ParsedRequest& request) const {
        const std::string upgrade = detail::lower_copy(request.upgrade);
        return upgrade.find("websocket") != std::string::npos && !request.websocket_key.empty();
    }

    void handle_http(SOCKET client, const ParsedRequest& request) {
        if (get_handler_ && (get_pattern_ == "/*" || request.url == get_pattern_)) {
            HttpResponse response(client);
            HttpRequest http_request;
            http_request.method = request.method;
            http_request.url = request.url;
            get_handler_(&response, &http_request);
            return;
        }

        const std::string body = "Not Found";
        std::string response =
            "HTTP/1.1 404 Not Found\r\nContent-Type: text/plain\r\nContent-Length: " +
            std::to_string(body.size()) + "\r\nConnection: close\r\n\r\n" + body;
        detail::send_all(client, response.data(), response.size());
        shutdown(client, SD_BOTH);
        closesocket(client);
    }

    void handle_client(SOCKET client) {
        std::string request_buffer;
        request_buffer.resize(4096);
        const int received = ::recv(client, request_buffer.data(), static_cast<int>(request_buffer.size()), 0);
        if (received <= 0) {
            closesocket(client);
            return;
        }
        request_buffer.resize(static_cast<size_t>(received));
        const ParsedRequest request = parse_request(request_buffer);

        if (is_websocket_upgrade(request) && websocket_handler_) {
            websocket_handler_(client, request);
        } else {
            handle_http(client, request);
        }
    }

    bool read_ws_frame(SOCKET socket, std::string& payload, int& opcode) {
        uint8_t header[2];
        if (!detail::recv_all(socket, reinterpret_cast<char*>(header), sizeof(header))) {
            return false;
        }

        const bool masked = (header[1] & 0x80U) != 0U;
        uint64_t length = header[1] & 0x7fU;
        if (length == 126U) {
            uint8_t ext[2];
            if (!detail::recv_all(socket, reinterpret_cast<char*>(ext), sizeof(ext))) return false;
            length = (static_cast<uint64_t>(ext[0]) << 8U) | static_cast<uint64_t>(ext[1]);
        } else if (length == 127U) {
            uint8_t ext[8];
            if (!detail::recv_all(socket, reinterpret_cast<char*>(ext), sizeof(ext))) return false;
            length = 0U;
            for (uint8_t byte : ext) {
                length = (length << 8U) | byte;
            }
        }

        uint8_t mask[4] = {0, 0, 0, 0};
        if (masked) {
            if (!detail::recv_all(socket, reinterpret_cast<char*>(mask), sizeof(mask))) return false;
        }

        payload.assign(static_cast<size_t>(length), '\0');
        if (length > 0U && !detail::recv_all(socket, payload.data(), static_cast<size_t>(length))) {
            return false;
        }
        if (masked) {
            for (size_t i = 0; i < payload.size(); ++i) {
                payload[i] = static_cast<char>(payload[i] ^ mask[i % 4U]);
            }
        }

        opcode = header[0] & 0x0fU;
        return true;
    }

    void remove_connection(ConnectionBase* connection) {
        std::lock_guard<std::mutex> lock(connection_mutex_);
        connections_.erase(
            std::remove_if(connections_.begin(), connections_.end(),
                           [connection](const std::shared_ptr<ConnectionBase>& item) {
                               return item.get() == connection;
                           }),
            connections_.end());
    }

    int port_ = 0;
    SOCKET listen_socket_ = INVALID_SOCKET;
    std::function<void(void*)> listen_callback_;
    std::string ws_pattern_;
    std::string get_pattern_;
    std::function<void(HttpResponse*, HttpRequest*)> get_handler_;
    std::function<void(SOCKET, const ParsedRequest&)> websocket_handler_;
    std::mutex connection_mutex_;
    std::vector<std::shared_ptr<ConnectionBase>> connections_;
};

} // namespace uWS
