//#include <sys/epoll.h>
//#include <sys/socket.h>
//#include <netinet/in.h>
#include <unistd.h>
#include <cstring>
#include <iostream>
#include <vector>
#include <chrono>
#include <thread>

#include "wepoll.h"
#include "llhttp.h"

#include <winsock2.h> // Должен быть до windows.h
#include <ws2tcpip.h> // Для WSAIoctl и других функций
#include <windows.h>
#include <map>

#pragma comment(lib, "Ws2_32.lib")




struct Request {
    unsigned char method;
    std::string path;
    std::vector<std::string> headers;
};

int handle_on_url(llhttp_t* parser, const char* at, size_t length) {
    auto* req = (Request*)parser->data;
    req->path = std::string(at, length);
    fprintf(stdout, "URL: %.*s\n", (int) length, at);
    return 0;
}

int handle_on_headers_complete(llhttp_t* parser) {
    fprintf(stdout, "Headers completed!\n");
    return 0;
}

int handle_on_header_field(llhttp_t* parser, const char* at, size_t length) {
    fprintf(stdout, "Header field: %.*s\n", (int) length, at);
    return 0;
}

int handle_on_header_value(llhttp_t* parser, const char* at, size_t length) {
    fprintf(stdout, "Header value: %.*s\n", (int) length, at);
    return 0;
}

int handle_on_body(llhttp_t* parser, const char* at, size_t length) {
    fprintf(stdout, "Body: %.*s\n", (int) length, at);
    return 0;
}

int handle_on_message_complete(llhttp_t* parser) {
    fprintf(stdout, "Message complete!\n");
    return 0;
}

int main() {
    llhttp_t parser;
    llhttp_settings_t settings;

    llhttp_settings_init(&settings);

    settings.on_headers_complete = handle_on_headers_complete;
    settings.on_url = handle_on_url;
    settings.on_header_field = handle_on_header_field;
    settings.on_header_value = handle_on_header_value;
    settings.on_body = handle_on_body;
    settings.on_message_complete = handle_on_message_complete;
    llhttp_init(&parser, HTTP_REQUEST, &settings);
    Request req;
    parser.data = &req;
    const auto lines = std::vector<std::string>{
            "POST /aboba",
            "/kers HTTP/1.1\r\n",
            "Host: localhost:8080\r\n",
            "Content",
            "-Length: 1",
            "3\r\n",
            "\r\n",
            "Hello,",
            " world!",
            "POST /aboba",
            "/kers HTTP/1.1\r\n",
            "Host: localhost:8080\r\n",
            "Content-Length: 13\r\n",
            "\r\n",
            "Hello,",
            " world!",
    };

    for (auto line : lines) {
        llhttp_errno err = llhttp_execute(&parser, line.c_str(), line.length());
        if (err == HPE_OK) {
            fprintf(stdout, "Successfully parsed!\n");
        } else {
            fprintf(stderr, "Parse error: %s %s\n", llhttp_errno_name(err), llhttp_get_error_reason(&parser));
        }
    }


//
//
//    std::cout << "Hello, World!" << std::endl;
//
//    WSADATA wsaData;
//    int result;
//
//    result = WSAStartup(MAKEWORD(2, 2), &wsaData);
//    if (result != 0) {
//        std::cerr << "WSAStartup failed: " << result << std::endl;
//        return 1;
//    }
//
//    SOCKET srv = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
//    if (srv == INVALID_SOCKET) {
//        std::cerr << "WSASocket failed: " << WSAGetLastError() << std::endl;
//        return 1;
//    }
//
//    sockaddr_in addr{.sin_family = AF_INET, .sin_port = htons(8080)};
//    result = bind(srv, (SOCKADDR *) &addr, sizeof(addr));
//    if (result == SOCKET_ERROR) {
//        std::cerr << "bind failed: " << WSAGetLastError() << std::endl;
//        return 1;
//    }
//
//    result = listen(srv, SOMAXCONN);
//    if (result == SOCKET_ERROR) {
//        std::cerr << "listen failed: " << WSAGetLastError() << std::endl;
//        return 1;
//    }
//    std::cout << "Сервер запущен на 127.0.0.1:8080" << std::endl;
//
//    auto ep = epoll_create1(0);
//    epoll_event ev{.events = EPOLLIN};
//    ev.data.fd = srv;
//    if (epoll_ctl(ep, EPOLL_CTL_ADD, srv, &ev) != 0) {
//        std::cerr << "epoll_ctl failed: " << errno << std::endl;
//        return 1;
//    }
//
//    std::vector<epoll_event> events(10);
//    while (true) {
//        int n = epoll_wait(ep, events.data(), events.size(), -1);
//        if (n < 0) {
//            std::cerr << "epoll_wait failed: " << errno << std::endl;
//            return 1;
//        }
//        // [!] Не проверяется результат epoll_wait()
//
//        for (int i = 0; i < n; ++i) {
//            SOCKET s = (SOCKET) events[i].data.fd;
//            uint32_t evs = events[i].events;
//
//            // accept new connection
//            if (s == srv) {
//                std::cout << "Accepting connection" << std::endl;
//                SOCKET cl = accept(srv, nullptr, nullptr);
//                if (cl == INVALID_SOCKET) {
//                    std::cerr << "WSAAccept failed: " << WSAGetLastError() << std::endl;
//                    continue; // Продолжаем принимать другие соединения
//                }
//
//                ev.events = EPOLLIN; // Готов сразу читать запрос
//                ev.data.fd = cl;
//                if (epoll_ctl(ep, EPOLL_CTL_ADD, cl, &ev) != 0) {
//                    std::cerr << "epoll_ctl failed: " << errno << std::endl;
//                    return 1;
//                }
//                ev.events = EPOLLIN;
//                ev.data.fd = srv;
//                if (epoll_ctl(ep, EPOLL_CTL_MOD, srv, &ev) != 0) {
//                    std::cerr << "epoll_ctl failed: " << errno << std::endl;
//                    return 1;
//                }
//            }
//            // read request
//            if (evs & EPOLLIN) {
//                std::cout << "Reading connection" << std::endl;
//                SOCKET cl = s;
//                char req[2048];
//                recv(cl, req, sizeof(req), 0);
//
//                ev.events = EPOLLOUT; // Готов сразу писать ответ
//                ev.data.fd = cl;
//                if (epoll_ctl(ep, EPOLL_CTL_MOD, cl, &ev) != 0) {
//                    std::cerr << "epoll_ctl failed: " << errno << std::endl;
//                    return 1;
//                }
//            }
//
//            if (evs & EPOLLOUT) {
//                std::cout << "Sending connection" << std::endl;
//                SOCKET cl = s;
//                auto resp = std::string("HTTP/1.1 200 OK\r\n"
//                                        "Content-Type: text/event-stream\r\n"
//                                        "Cache-Control: no-cache\r\n"
//                                        "Connection: keep-alive\r\n\r\n");
//                send(cl, resp.c_str(), resp.length(), 0);
//
//                // Отправляем события в цикле
//                for (int j = 0; j < 5; ++j) {
//                    std::string msg = "data: hello " + std::to_string(j) + "\n\n";
//                    send(cl, msg.c_str(), msg.length(), 0);
//                    std::this_thread::sleep_for(std::chrono::seconds(1));
//                }
//                epoll_ctl(ep, EPOLL_CTL_DEL, cl, nullptr);
//                closesocket(s);
//            }
//        }
//    }

    return 0;
}
