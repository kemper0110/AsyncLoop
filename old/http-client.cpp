#include <winsock2.h>
#include <ws2tcpip.h>
#include <iostream>
#include <string>
#include <vector>
#include <unordered_map>
#include <algorithm>
#include <chrono>

// Include llhttp
extern "C" {
#include "llhttp.h"
}

#pragma comment(lib, "ws2_32.lib")

// Response structure
struct HttpResponse {
    int status_code = 0;
    std::unordered_map<std::string, std::string> headers;
//    std::string body;
    long long body_size = 0;
    std::string current_header_field;
    std::chrono::steady_clock::time_point start;
};

int handle_on_header_field(llhttp_t *parser, const char *at, size_t length) {
//    auto *resp = static_cast<HttpResponse *>(parser->data);
//    resp->current_header_field.assign(at, length);
//    // Convert to lowercase for case-insensitive matching if needed
//    std::transform(resp->current_header_field.begin(), resp->current_header_field.end(),
//                   resp->current_header_field.begin(), ::tolower);
    return 0;
}

int handle_on_header_value(llhttp_t *parser, const char *at, size_t length) {
//    auto *resp = static_cast<HttpResponse *>(parser->data);
//    resp->headers[resp->current_header_field] = std::string(at, length);
    return 0;
}

int handle_on_headers_complete(llhttp_t *parser) {
    auto *resp = static_cast<HttpResponse *>(parser->data);
//    resp->status_code = llhttp_get_status_code(parser);
    auto start = std::chrono::steady_clock::now();
    resp->start = start;
    return 0;
}

int handle_on_body(llhttp_t *parser, const char *at, size_t length) {
    auto *resp = static_cast<HttpResponse *>(parser->data);
    resp->body_size += length;
//    resp->body.append(at, length);
    return 0;
}

bool send_http_request(SOCKET sock, const std::string &host) {
    std::string request = "GET / HTTP/1.1\r\n"
                          "Host: " + host + "\r\n"
                                            "Connection: close\r\n"
                                            "\r\n";

    int sent = send(sock, request.c_str(), static_cast<int>(request.size()), 0);
    return sent == static_cast<int>(request.size());
}

int run() {
    const char *host = "localhost";
    const char *port = "4444";

    struct addrinfo hints = {
            .ai_family = AF_INET,
            .ai_socktype = SOCK_STREAM,
            .ai_protocol = IPPROTO_TCP,
    };

    struct addrinfo *result = nullptr;
    if (getaddrinfo(host, port, &hints, &result) != 0) {
        std::cerr << "getaddrinfo failed.\n";
        WSACleanup();
        return 1;
    }

    SOCKET sock = socket(result->ai_family, result->ai_socktype, result->ai_protocol);
    if (sock == INVALID_SOCKET) {
        std::cerr << "socket failed.\n";
        freeaddrinfo(result);
        WSACleanup();
        return 1;
    }

//    int flag = 1;
//    setsockopt(sock, IPPROTO_TCP, TCP_NODELAY, (char*)&flag, sizeof(flag));
    int rcvbuf = 4 * 1024 * 1024;
    setsockopt(sock, SOL_SOCKET, SO_RCVBUF, (char*)&rcvbuf, sizeof(rcvbuf));
    {
        int actual_size = 0;
        int size_len = sizeof(actual_size);
        getsockopt(sock, SOL_SOCKET, SO_RCVBUF, (char*)&actual_size, &size_len);
        std::cout << "Actual RCVBUF: " << actual_size << "\n";
    }

    if (connect(sock, result->ai_addr, static_cast<int>(result->ai_addrlen)) == SOCKET_ERROR) {
        std::cerr << "connect failed.\n";
        closesocket(sock);
        freeaddrinfo(result);
        WSACleanup();
        return 1;
    }

    freeaddrinfo(result);

    if (!send_http_request(sock, host)) {
        std::cerr << "Failed to send HTTP request.\n";
        closesocket(sock);
        WSACleanup();
        return 1;
    }

    // Setup llhttp parser
    llhttp_t parser;
    llhttp_settings_t settings;
    llhttp_settings_init(&settings);

    settings.on_header_field = handle_on_header_field;
    settings.on_header_value = handle_on_header_value;
    settings.on_headers_complete = handle_on_headers_complete;
    settings.on_body = handle_on_body;

    HttpResponse response;
    llhttp_init(&parser, HTTP_RESPONSE, &settings);
    parser.data = &response;

    std::vector<char> buffer(2 * 1024 * 1024);
//    std::vector<char> buffer(256 * 1024);
    int bytes_received;
    bool finished = false;

    long long count = 0;
    while (!finished) {
        bytes_received = recv(sock, buffer.data(), buffer.size(), 0);
        if (bytes_received > 0) {
            count += bytes_received;
//            std::cout << "Received " << bytes_received << " bytes\n";
            llhttp_errno_t err = llhttp_execute(&parser, buffer.data(), bytes_received);
            if (err == HPE_PAUSED_UPGRADE || err == HPE_PAUSED) {
                llhttp_resume(&parser);
                continue;
            }
            if (err != HPE_OK) {
                std::cerr << "Parse error: " << llhttp_errno_name(err)
                          << " - " << llhttp_get_error_reason(&parser) << "\n";
                break;
            }
        } else if (bytes_received == 0) {
            // Connection closed
            llhttp_errno_t err = llhttp_finish(&parser);
            if (err != HPE_OK) {
                std::cerr << "Finish error: " << llhttp_errno_name(err) << "\n";
            }
            finished = true;
        } else {
            std::cerr << "recv failed.\n";
            break;
        }
    }
    auto start = response.start;
    auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
    std::cout << "Elapsed: " << elapsed << " ms\n";
    std::cout << "Speed: " << double(count) / elapsed / 1024 / 1024 << " GB/s\n";

    // Output parsed response
//    std::cout << "Status Code: " << response.status_code << "\n";
//    std::cout << "Headers:\n";
//    for (const auto &[key, value]: response.headers) {
//        std::cout << "  " << key << ": " << value << "\n";
//    }
//    std::cout << "Body length: " << response.body.size() << " bytes\n";
    // Uncomment to print body (may be large)
//    std::cout << "Body Length: " << response.body_size << ' ' << count << "\n";

    closesocket(sock);
    return 0;
}

int main() {
    WSADATA wsaData;
    if (WSAStartup(MAKEWORD(2, 2), &wsaData) != 0) {
        std::cerr << "WSAStartup failed.\n";
        return 1;
    }

    for (int i = 0; i < 4; ++i) {
        run();
    }

    WSACleanup();
    return 0;
}