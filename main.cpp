#include <iostream>
#include <coroutine>
#include <any>
#include <queue>
#include <chrono>
#include <thread>
#include <functional>
#include <utility>

#define WIN32_LEAN_AND_MEAN

#include <winsock2.h> // Должен быть до windows.h
#include <winsock.h> // Должен быть до windows.h
#include <ws2tcpip.h> // Для WSAIoctl и других функций
#include <windows.h>
#include <unistd.h>
#include <mswsock.h>

#pragma comment(lib, "Ws2_32.lib")
#pragma comment(lib, "Ws_32.lib")

#include "wepoll.h"
#include "llhttp.h"

using namespace std::chrono_literals;
using namespace std::string_view_literals;
using namespace std::string_literals;

namespace io {

    struct intrusive_callable {
        void (*invoke)(intrusive_callable *) noexcept;
    };

    struct intrusive_coroutine_callback : intrusive_callable {
        std::coroutine_handle<> callback_handle = nullptr;

        intrusive_coroutine_callback() : intrusive_callable{resume} {}

        static void resume(intrusive_callable *base) noexcept {
            const auto *self = static_cast<intrusive_coroutine_callback *>(base);
            self->callback_handle.resume();
        }
    };

    using EventLoopCallback = intrusive_callable *;

    struct IOCPIntrusiveCallable : intrusive_callable {
        DWORD bytes;
    };

    using IOCPEventLoopCallback = IOCPIntrusiveCallable *;

    struct TimerEvent {
        std::chrono::steady_clock::time_point when;
        intrusive_callable* ic;

        bool operator>(const TimerEvent &other) const { return when > other.when; }
    };

    struct Executor {
        void post_task(EventLoopCallback callback);

        void post_microtask(EventLoopCallback callback);

        void post_timer(std::chrono::milliseconds delay, EventLoopCallback callback);
    };

    class EventLoop {
    private:
        std::priority_queue<TimerEvent, std::deque<TimerEvent>, std::greater<>> timers;
        std::queue<EventLoopCallback> tasks;
        std::queue<EventLoopCallback> microtasks;
    };

    std::priority_queue<TimerEvent, std::deque<TimerEvent>, std::greater<>> timers;
    std::queue<EventLoopCallback> tasks;
    std::queue<EventLoopCallback> microtasks;

    struct AbortError : std::exception {
    };

    struct AbortSignal {
        bool aborted = false;

        void throw_if_aborted() {
            if (aborted) {
                throw AbortError{};
            }
        }
    };

    struct AbortController {
        AbortSignal signal;

        void abort() {
            signal.aborted = true;
        }
    };

    HANDLE g_iocp = nullptr;
    SOCKET g_listen_socket = INVALID_SOCKET;
    WSADATA wsaData;

    struct Operation {
        OVERLAPPED overlapped;
        IOCPEventLoopCallback callback;
    };

    using Headers = std::unordered_map<std::string, std::string>;

    using Buffer = std::span<char>;
    using ReadonlyBuffer = std::span<const char>;

    template<typename Result = void>
    struct Task {
        struct FinalAwaiter;

        struct promise_type {
            // хэндл вызвавшей корутины
            std::coroutine_handle<> continuation = nullptr;
            std::exception_ptr eptr = nullptr;
            Result result;
            bool detached = false;

            void unhandled_exception() noexcept { this->eptr = std::current_exception(); }

            void return_value(Result &&res) noexcept { result = std::move(res); }

            Task get_return_object() {
                return Task{std::coroutine_handle<promise_type>::from_promise(*this)};
            }

            static std::suspend_never initial_suspend() noexcept { return {}; }

            FinalAwaiter final_suspend() noexcept { return {continuation}; }
        };

        struct FinalAwaiter: intrusive_coroutine_callback {
            static bool await_ready() noexcept { return false; }

            void await_suspend(std::coroutine_handle<promise_type> handle) noexcept {
                if (handle.promise().continuation) {
                    this->callback_handle = handle.promise().continuation;
                    microtasks.emplace(this);
                }
                if (handle.promise().detached) {
                    handle.destroy();
                }
            }

            void await_resume() const noexcept {}
        };

        struct awaiter {
            // хэндл вызываемой корутины
            std::coroutine_handle<promise_type> handle;

            [[nodiscard]] bool await_ready() const noexcept {
                return !handle || handle.done();
            }

            void await_suspend(std::coroutine_handle<> caller) noexcept {
                // caller - хэндл вызывающей/вызвавшей корутины
                handle.promise().continuation = caller;
            }

            template<typename T = Result>
            requires(std::is_same_v<T, void>)
            void await_resume() noexcept {
                if (handle.promise().eptr)
                    rethrow_exception(handle.promise().eptr);
            }

            template<typename T = Result>
            requires(!std::is_same_v<T, void>)
            T await_resume() noexcept {
                if (handle.promise().eptr)
                    rethrow_exception(handle.promise().eptr);
                return std::move(handle.promise().result);
            }
        };

        awaiter operator
        co_await() {
            return awaiter{handle};
        }

        Result extract() {
            if (handle.promise().eptr)
                rethrow_exception(handle.promise().eptr);
            return std::move(handle.promise().result);
        }

        Task() = default;

        ~Task() {
            if (handle && !handle.promise().detached) {
                std::cout << "destroy stored " << handle.address() << std::endl;
                handle.destroy();
            }
        }

        void detach() {
            if (handle) {
                handle.promise().detached = true;
            }
        }

    private:
        explicit Task(std::coroutine_handle<promise_type> handle) : handle(handle) {}

        std::coroutine_handle<promise_type> handle = nullptr;
    };

    template<>
    struct Task<void>::promise_type {
        std::coroutine_handle<> continuation;
        std::exception_ptr eptr = nullptr;
        bool detached = false;

        Task get_return_object() {
            return Task{std::coroutine_handle<promise_type>::from_promise(*this)};
        }

        void unhandled_exception() noexcept { this->eptr = std::current_exception(); }

        static void return_void() noexcept {}

        static std::suspend_never initial_suspend() noexcept { return {}; }

        static FinalAwaiter final_suspend() noexcept { return {}; }
    };

    template<typename Item>
    struct AsyncIterable {
        struct FinalAwaiter;
        struct YieldAwaiter;

        struct promise_type {
            // хэндл вызвавшей корутины
            std::coroutine_handle<> continuation = nullptr;
            std::exception_ptr eptr = nullptr;
            Item item;

            void unhandled_exception() noexcept { this->eptr = std::current_exception(); }

            template<std::convertible_to<Item> T>
            YieldAwaiter yield_value(T &&_item) noexcept {
                item = std::forward<T>(_item);
                return {};
            }

            static void return_void() noexcept {}

            AsyncIterable get_return_object() {
                return AsyncIterable{std::coroutine_handle<promise_type>::from_promise(*this)};
            }

            static std::suspend_always initial_suspend() noexcept { return {}; }

            static FinalAwaiter final_suspend() noexcept { return {}; }
        };

        struct FinalAwaiter: intrusive_coroutine_callback {
            static bool await_ready() noexcept { return false; }

            void await_suspend(std::coroutine_handle<promise_type> handle) noexcept {
                this->callback_handle = handle.promise().continuation;
                microtasks.push(this);
            }

            void await_resume() const noexcept {}
        };

        struct YieldAwaiter: intrusive_coroutine_callback {
            static bool await_ready() noexcept { return false; }

            void await_suspend(std::coroutine_handle<promise_type> handle) noexcept {
                this->callback_handle = handle.promise().continuation;
                microtasks.push(this);
            }

            void await_resume() const noexcept {}
        };

        struct NextAwaiter: intrusive_coroutine_callback {
            // хэндл вызываемой корутины
            std::coroutine_handle<promise_type> callee_handle;
            explicit NextAwaiter(std::coroutine_handle<promise_type> callee_handle) : callee_handle(callee_handle) {}

            bool await_ready() noexcept {
                const auto ready = !callee_handle || callee_handle.done();
                return ready;
            }

            void await_suspend(std::coroutine_handle<> caller) noexcept {
                // caller - хэндл вызывающей/вызвавшей корутины
                callee_handle.promise().continuation = caller;
                this->callback_handle = callee_handle;
                microtasks.emplace(this);
            }

            [[nodiscard]] bool await_resume() const noexcept {
                if (callee_handle.promise().eptr)
                    std::rethrow_exception(callee_handle.promise().eptr);
                return !callee_handle.done();
            }
        };

        NextAwaiter next() { return NextAwaiter{handle}; }

        Item extract() { return std::move(handle.promise().item); }

        [[nodiscard]] bool done() const { return handle.done(); }

        AsyncIterable() = default;

        AsyncIterable(const AsyncIterable &) = delete;

        AsyncIterable(AsyncIterable &&other) noexcept: handle(other.handle) { other.handle = nullptr; }

        AsyncIterable &operator=(AsyncIterable &&other) noexcept {
            if (this != &other) {
                if (handle) handle.destroy();
                handle = other.handle;
                other.handle = nullptr;
            }
            return *this;
        }

        ~AsyncIterable() {
            if (handle) {
                std::cout << "destroy asynciter " << handle.address() << std::endl;
                handle.destroy();
            }
        }

    private:
        explicit AsyncIterable(std::coroutine_handle<promise_type> handle) : handle(handle) {}

        std::coroutine_handle<promise_type> handle = nullptr;
    };

    struct sleep : intrusive_coroutine_callback {
        std::chrono::milliseconds delay_ms;
        explicit sleep(std::chrono::milliseconds delay_ms) : delay_ms(delay_ms) {}

        static bool await_ready() { return false; }

        static void await_resume() {}

        void await_suspend(std::coroutine_handle<> _handle) {
            this->callback_handle = _handle;
            timers.emplace(std::chrono::steady_clock::now() + delay_ms, this);
        }
    };

//    struct next_tick {
//        static bool await_ready() { return false; }
//
//        static void await_resume() {}
//
//        static void await_suspend(std::coroutine_handle<> callee_handle) { microtasks.emplace(callee_handle); }
//    };
//
//    struct set_immediate {
//        static bool await_ready() { return false; }
//
//        static void await_resume() {}
//
//        static void await_suspend(std::coroutine_handle<> callee_handle) { tasks.emplace(callee_handle); }
//    };

//    template<typename T>
//    using ResolveCallback = std::function<void(T)>;
//    using RejectCallback = std::function<void(std::exception_ptr)>;
//
//    template<typename T>
//    struct new_promise {
//        std::function<void(ResolveCallback<T>, RejectCallback)> callback;
//        std::exception_ptr eptr = nullptr;
//        T value;
//
//        static bool await_ready() { return false; }
//
//        void await_resume() const {
//            if (eptr) {
//                std::rethrow_exception(eptr);
//            }
//        }
//
//        void await_suspend(std::coroutine_handle<> callee_handle) {
//            const auto reject = [this, callee_handle](std::exception_ptr rejected_eptr) {
//                eptr = std::move(rejected_eptr);
//                microtasks.emplace(callee_handle);
//            };
//            try {
//                callback([callee_handle, this](auto &&resolved_value) {
//                    value = std::forward<decltype(resolved_value)>(resolved_value);
//                    microtasks.emplace(callee_handle);
//                }, reject);
//            } catch (...) {
//                reject(std::current_exception());
//            }
//        }
//    };

//    CreateFile(
//    path,
//    GENERIC_READ | GENERIC_WRITE,
//    FILE_SHARE_READ,
//    nullptr,
//    OPEN_EXISTING,
//    FILE_FLAG_OVERLAPPED | FILE_FLAG_SEQUENTIAL_SCAN,
//    nullptr
//    );

//
//    auto async_write_socket(int socket, ReadonlyBuffer buffer) {
//        struct awaiter {
//            int socket;
//            ReadonlyBuffer buffer;
//            Operation op;
//            DWORD written;
//
//            static bool await_ready() { return false; }
//
//            [[nodiscard]] int await_resume() const {
//                return written;
//            }
//
//            void await_suspend(std::coroutine_handle<> callee_handle) {
//                this->op = {
//                        {},
//                        [this, callee_handle](DWORD bytes_transferred) {
//                            this->written = bytes_transferred;
//                            callee_handle();
//                        }
//                };
//                WSABUF wsabuf = {
//                        .len = static_cast<u_long>(buffer.size()),
//                        .buf = const_cast<char *>(buffer.data())
//                };
//                std::cout << "sending: " << wsabuf.len << std::endl;
//                auto status = WSASend(socket, &wsabuf, 1, &written,
//                                      0, &this->op.overlapped, nullptr);
//                if (status == ERROR_SUCCESS) {
//                    std::cout << "fast write" << std::endl;
//                    microtasks.emplace(callee_handle);
//                } else if (WSAGetLastError() == ERROR_IO_PENDING) {
//                    std::cout << "awaiting write" << std::endl;
//                } else {
//                    std::cout << "WSASend error: " << status << " " << WSAGetLastError() << std::endl;
//                }
//            }
//        };
//        return awaiter{socket, buffer};
//    }
//
//    auto async_read_socket(int socket, Buffer buffer) {
//        struct awaiter {
//            int socket;
//            Buffer buffer;
//            Operation op;
//            DWORD read;
//
//            static bool await_ready() { return false; }
//
//            [[nodiscard]] unsigned int await_resume() const {
//                return read;
//            }
//
//            void await_suspend(std::coroutine_handle<> callee_handle) {
//                op = {
//                        {},
//                        [this, callee_handle](DWORD bytes_transferred) {
//                            read = bytes_transferred;
//                            callee_handle();
//                        }
//                };
//                WSABUF wsabuf = {
//                        .len = static_cast<u_long>(buffer.size()),
//                        .buf = buffer.data()
//                };
//                DWORD flags = 0;
//                int status = WSARecv(socket, &wsabuf, 1, &this->read,
//                                     &flags, &this->op.overlapped, nullptr);
//                if (status == ERROR_SUCCESS) {
//                    std::cout << "fast read" << std::endl;
//                    microtasks.emplace(callee_handle);
//                } else if (WSAGetLastError() == ERROR_IO_PENDING) {
//                    std::cout << "awaiting read" << std::endl;
//                } else {
//                    std::cout << "WSARecv error: " << status << " " << WSAGetLastError() << std::endl;
//                }
//            }
//        };
//        return awaiter{socket, buffer};
//    }

    LPFN_ACCEPTEX findAcceptEx(int listen_socket) {
        LPFN_ACCEPTEX AcceptExPtr = nullptr;

        GUID guid = WSAID_ACCEPTEX;
        DWORD bytes = 0;

        auto iResult = WSAIoctl(listen_socket, SIO_GET_EXTENSION_FUNCTION_POINTER, &guid,
                                sizeof(guid), &AcceptExPtr, sizeof(AcceptExPtr), &bytes,
                                nullptr, nullptr
        );
        if (iResult == SOCKET_ERROR) {
            std::cerr << "WSAIoctl failed with error: " << WSAGetLastError() << std::endl;
            std::terminate();
        }
        return AcceptExPtr;
    }

//    auto async_accept_socket(int listen_socket, LPFN_ACCEPTEX AcceptExPtr) {
//        struct awaiter {
//            LPFN_ACCEPTEX AcceptExPtr;
//            int listen_socket;
//            int accept_socket;
//            Operation op;
//            char acceptBuffer[(sizeof(SOCKADDR_IN) + 16) * 2]{};
//
//            static bool await_ready() { return false; }
//
//            [[nodiscard]] int await_resume() const {
////                setsockopt(
////                        accept_socket,
////                        SOL_SOCKET,
////                        SO_UPDATE_ACCEPT_CONTEXT,
////                        (char*)&listen_socket,
////                        sizeof(listen_socket)
////                );
//                auto socket_iocp = CreateIoCompletionPort(reinterpret_cast<HANDLE>(accept_socket), g_iocp, 0, 0);
//                if (socket_iocp == nullptr) {
//                    std::cerr << "CreateIoCompletionPort failed: " << GetLastError() << std::endl;
//                    std::terminate();
//                }
//                return accept_socket;
//            }
//
//            void await_suspend(std::coroutine_handle<> callee_handle) {
//                accept_socket = WSASocket(AF_INET, SOCK_STREAM, IPPROTO_TCP, nullptr, 0, WSA_FLAG_OVERLAPPED);
//                this->op = {
//                        {},
//                        [callee_handle](DWORD) {
//                            callee_handle();
//                        }
//                };
//                BOOL ok = AcceptExPtr(listen_socket, accept_socket, acceptBuffer,
//                                      0, sizeof(sockaddr_in) + 16,
//                                      sizeof(sockaddr_in) + 16,
//                                      nullptr, &this->op.overlapped
//                );
//                if (!ok) {
//                    DWORD err = WSAGetLastError();
//                    if (err != ERROR_IO_PENDING) {
//                        wprintf(L"AcceptEx failed with error: %u\n", err);
//                        std::terminate();
//                    }
//                    // else: всё нормально, ждём completion
//                }
//            }
//        };
//        return awaiter{AcceptExPtr, listen_socket};
//    }


//    const auto lines = std::vector<std::string>{
//            "POST /aboba",
//            "/kers HTTP/1.1\r\n",
//            "Host: localhost:8080\r\n",
//            "Content",
//            "-Length: 1",
//            "3\r\n",
//            "\r\n",
//            "Hello,",
//            " world!",
//    };
//    auto lineId = 0;

    // TODO: async_transmit_file
//    struct async_transmit_file {
//        HANDLE file;
//        OVERLAPPED *ov;
//
//        static bool await_ready() { return false; }
//
//        [[nodiscard]] unsigned int await_resume() const {
//            return 0;
//        }
//
//        void await_suspend(std::coroutine_handle<> callee_handle) {
//        }
//    };

    // TODO: async_transmit_packets
//    struct async_transmit_packets {
//        int socket;
//        OVERLAPPED *ov;
//
//        static bool await_ready() { return false; }
//
//        [[nodiscard]] unsigned int await_resume() const {
//            return 0;
//        }
//
//        void await_suspend(std::coroutine_handle<> callee_handle) {
//        }
//    };

//    struct async_read_file {
//        HANDLE file;
//        Buffer buffer;
//        OVERLAPPED *ov;
//        DWORD received = 0;
//        OVERLAPPED *overlapped;
//
//        static bool await_ready() { return false; }
//
//        [[nodiscard]] unsigned int await_resume() const {
//            return received;
//        }
//
//        void await_suspend(std::coroutine_handle<> callee_handle) {
//            // TODO: add 'read' event to epoll
//            DWORD flags = 0;
//            auto status = ReadFile(
//                    file,
//                    buffer.data(),
//                    buffer.size(),
//                    &received,
//                    overlapped
//            );
//            std::cout << "File read status: " << status << std::endl;
//        }
//    };

    struct Request {
        std::string method;
        std::string path;
        Headers headers;
        AsyncIterable<ReadonlyBuffer> body;
    };
    struct Response {
        int status_code = 200;
        Headers headers = {};
        AsyncIterable<ReadonlyBuffer> body;
        Request request;
    };
//
//    Task<Response> handler(Request req) {
//        std::cout << "request method: " << req.method << std::endl;
//        std::cout << "request path: " << req.path << std::endl;
//
//        for (const auto &[key, value]: req.headers) {
//            std::cout << "request header: " << key << ": " << value << std::endl;
//        }
//
//        co_await sleep{1000ms};
//
//        while (co_await req.body.next()) {
//            auto value = req.body.extract();
//            std::cout << "request body chunk: " << std::string_view(value) << std::endl;
//        }
//
//        co_return Response{200, Headers{
//                {"Content-Type",   "text/plain"},
//                {"Content-Length", "11"},
//        }, []() -> AsyncIterable<ReadonlyBuffer> {
//            std::cout << "stream body start" << std::endl;
////            co_await sleep{1000ms};
//            co_yield std::span<const char>(std::string_view("hello "));
////            co_await sleep{1000ms};
//            co_yield std::span<const char>(std::string_view("Danil"));
//            std::cout << "stream body end" << std::endl;
////            co_await sleep{1000ms};
//        }(), std::move(req)};
//    }

    struct ParserData {
        std::string method;
        std::string url;
        Headers headers;
        std::string current_header_field;
        std::string current_header_value;
        bool headers_complete = false;
        ReadonlyBuffer body_buffer = {(const char *) nullptr, 0};
        bool message_complete = false;
    };

    int on_method(llhttp_t *parser, const char *at, size_t length) {
        auto *data = reinterpret_cast<ParserData *>(parser->data);
        data->method += std::string_view(at, length);
        return 0;
    }

    int on_url(llhttp_t *parser, const char *at, size_t length) {
        auto *data = reinterpret_cast<ParserData *>(parser->data);
        data->url += std::string_view(at, length);
        return 0;
    }

    int on_header_field(llhttp_t *parser, const char *at, size_t length) {
        auto *data = reinterpret_cast<ParserData *>(parser->data);
        data->current_header_field += std::string_view(at, length);
        return 0;
    }

    int on_header_value(llhttp_t *parser, const char *at, size_t length) {
        auto *data = reinterpret_cast<ParserData *>(parser->data);
        data->current_header_value += std::string_view(at, length);
        return 0;
    }

    int on_header_value_complete(llhttp_t *parser) {
        auto *data = reinterpret_cast<ParserData *>(parser->data);
        data->headers[data->current_header_field] = data->current_header_value;
        data->current_header_field.clear();
        data->current_header_value.clear();
        return 0;
    }

    int on_headers_complete(llhttp_t *parser) {
        auto *data = reinterpret_cast<ParserData *>(parser->data);
        data->headers_complete = true;
        return 0;
    }

    int on_body(llhttp_t *parser, const char *at, size_t length) {
        auto *data = reinterpret_cast<ParserData *>(parser->data);
        data->body_buffer = std::span<const char>(at, length);
        return 0;
    }

    int on_message_complete(llhttp_t *parser) {
        auto *data = reinterpret_cast<ParserData *>(parser->data);
        data->message_complete = true;
        return 0;
    }

    void throw_http_error(llhttp_errno err, llhttp_t &parser) {
        throw std::runtime_error(
                "Parse error: "s + llhttp_errno_name(err) + " " + llhttp_get_error_reason(&parser)
        );
    }
//
//    AsyncIterable<ReadonlyBuffer>
//    stream_body(llhttp_t &parser, ParserData &data, int socket, Buffer buffer) {
//        // кусок тела мог быть вычитан вместе с заголовками
//        if (data.body_buffer.data() != nullptr) {
//            co_yield std::move(data.body_buffer);
//        }
//        // пока сообщение полностью не вычитано
//        while (data.message_complete == false) {
//            const auto read_n = co_await async_read_socket(socket, buffer);
//            if (read_n == 0) {
//                co_return;
//            }
//            llhttp_errno err = llhttp_execute(&parser, buffer.data(), read_n);
//            if (err != HPE_OK) throw_http_error(err, parser);
//            co_yield std::move(data.body_buffer);
//        }
//    }
//
//    Task<void> handleAccepted(int socket) {
//        try {
//            llhttp_t parser;
//            llhttp_settings_t settings;
//            llhttp_settings_init(&settings);
//
//            settings.on_method = on_method;
//            settings.on_url = on_url;
//            settings.on_header_field = on_header_field;
//            settings.on_header_value = on_header_value;
//            settings.on_header_value_complete = on_header_value_complete;
//            settings.on_headers_complete = on_headers_complete;
//            settings.on_body = on_body;
//            settings.on_message_complete = on_message_complete;
//            llhttp_init(&parser, HTTP_REQUEST, &settings);
//            ParserData data;
//            parser.data = &data;
//
//            char buf[1024];
//            std::span<char> buffer(buf, sizeof(buf));
//
//            // вычитываем заголовок eagerly, пока не будет вычитан
//            while (data.headers_complete == false) {
//                const auto read_n = co_await async_read_socket(socket, buffer);
//                if (read_n == 0) {
//                    co_return;
//                }
//                std::cout << "read_n: " << read_n << std::endl;
//                llhttp_errno err = llhttp_execute(&parser, buf, read_n);
//                if (err != HPE_OK)
//                    throw_http_error(err, parser);
//            }
//            auto response = co_await handler(Request{
//                    data.method, data.url, data.headers, stream_body(parser, data, socket, buffer)
//            });
//            while (!response.request.body.done()) {
//                response.request.body.extract();
//            }
//            // пишем заголовок eagerly
//            const auto sep = "\r\n";
//            auto header = "HTTP/1.1 " + std::to_string(response.status_code) + " OK" + sep;
//            for (const auto &[key, value]: response.headers) {
//                header += key;
//                header += ": ";
//                header += value;
//                header += sep;
//            }
//            header += sep;
//            co_await async_write_socket(socket, std::span(header.c_str(), header.length()));
//            // отсылаем тело lazy
//            while (true) {
//                const auto canNext = co_await response.body.next();
//                if (!canNext) {
//                    co_return;
//                }
//                auto value = response.body.extract();
//                auto write_n = co_await async_write_socket(socket, std::span(value.data(), value.size()));
//                std::cout << "write_n: " << write_n << std::endl;
//            }
//            std::cout << "response done" << std::endl;
//        } catch (std::exception &e) {
//            std::cerr << "exception: " << e.what() << std::endl;
//            closesocket(socket);
//        }
//    }
//
//    Task<void> handleAccept(int listen_socket) {
//        const auto AcceptExPtr = findAcceptEx(listen_socket);
//        for (int i = 0;; i++) {
//            std::cout << "accepting: " << i << std::endl;
//            const auto accepted_socket = co_await async_accept_socket(listen_socket, AcceptExPtr);
//            std::cout << "accepted: " << i << std::endl;
//            handleAccepted(accepted_socket).detach();
//        }
//    }

    Task<void> main() {
//        co_await handleAccept(g_listen_socket);
//        auto request = Request{"GET", "/", Headers{}, []() -> AsyncIterable <Buffer> {
//            co_await sleep{1000ms};
//            co_yield std::span<const char>("hello");
//            co_await sleep{1000ms};
//            co_yield std::span<const char>("world");
//            co_await sleep{1000ms};
//        }()};
//        auto response = co_await handler(request);
//        std::cout << "response status: " << response.status_code << std::endl;
//        while (co_await response.body.next()) {
//            auto value = response.body.extract();
//            std::cout << "response body chunk: " << value.data() << std::endl;
//        }
    }

//    DetachedTask another_task() {
//        std::cout << "another_task:start\n";
//        co_await sleep{5000ms};
//        std::cout << "another_task:slept enough, resolving\n";
////    ::reject(std::make_exception_ptr(std::runtime_error("another_task:rejected")));
////    ::resolve();
//        std::cout << "another_task:resolved\n";
//    }

    void drain_timers(std::chrono::time_point<std::chrono::steady_clock> now) {
        // обрабатываем истекшие таймеры
        while (!io::timers.empty() && io::timers.top().when <= now) {
            auto* const ic = io::timers.top().ic;
            io::timers.pop();
            io::tasks.push(ic);
        }
    }

    void run_microtasks() {
        while (!io::microtasks.empty()) {
            auto* const ic = io::microtasks.front();
            io::microtasks.pop();
            ic->invoke(ic);
        }
    }

    void run_ready_tasks_limited() {
        // может ограничить по времени выполнения, а не по количеству?
        constexpr int MAX_TASKS_PER_TICK = 1024;

        int processed = 0;
        while (!io::tasks.empty() && processed < MAX_TASKS_PER_TICK) {
            auto* const ic = io::tasks.front();
            io::tasks.pop();
            ic->invoke(ic);
            processed++;
            run_microtasks();
        }
    }

    bool nothing_to_do() {
        return false;
//        return io::tasks.empty() && io::microtasks.empty() && io::timers.empty();
    }

    std::chrono::time_point<std::chrono::steady_clock> time_to_next_timer() {
        if (io::timers.empty()) {
            return std::chrono::steady_clock::time_point::max();
        }
        return io::timers.top().when;
    }

    void sleep_or_poll(std::chrono::time_point<std::chrono::steady_clock> timeout) {
        std::cout << "sleep for: " << std::chrono::duration_cast<std::chrono::milliseconds>(timeout - std::chrono::steady_clock::now()).count() << std::endl;
        std::this_thread::sleep_until(timeout);
//        DWORD bytes;
//        OVERLAPPED *ov;
//        const auto sleep_time = std::min(
//                static_cast<decltype(INFINITE)>(std::chrono::duration_cast<std::chrono::milliseconds>(
//                        timeout - std::chrono::steady_clock::now()).count()
//                ),
//                INFINITE
//        );
//        ULONG_PTR key;
//        BOOL ok = GetQueuedCompletionStatus(
//                g_iocp,
//                &bytes,
//                &key,
//                &ov,
//                sleep_time
//        );
//        if (!ov) {
//            // special wakeup / shutdown
//            return;
//        }
//        if (!ok && ov) {
//            std::cerr << "GetQueuedCompletionStatus error: " << GetLastError() << std::endl;
//            return;
//        }
//        std::cout << "calling io callback: " << bytes << std::endl;
//        auto *op = CONTAINING_RECORD(ov, Operation, overlapped);
//        op->callback(bytes);
    }

    void start_server() {
        int result;

        // 1. Инициализация Winsock
        result = WSAStartup(MAKEWORD(2, 2), &wsaData);
        if (result != 0) {
            std::cerr << "WSAStartup failed: " << result << std::endl;
            std::terminate();
        }

        // 2. Создание IOCP
        g_iocp = CreateIoCompletionPort(INVALID_HANDLE_VALUE, nullptr, 0, 0);
        if (g_iocp == nullptr) {
            std::cerr << "CreateIoCompletionPort failed: " << GetLastError() << std::endl;
            WSACleanup();
            std::terminate();
        }

        // 3. Создание сокета прослушивания
        g_listen_socket = WSASocketW(AF_INET, SOCK_STREAM, IPPROTO_TCP, nullptr, 0, WSA_FLAG_OVERLAPPED);
        if (g_listen_socket == INVALID_SOCKET) {
            std::cerr << "WSASocket failed: " << WSAGetLastError() << std::endl;
            CloseHandle(g_iocp);
            WSACleanup();
            std::terminate();
        }

        // 4. Привязка сокета
        sockaddr_in service = {.sin_family = AF_INET, .sin_port = htons(8080), .sin_addr = {}};
        service.sin_addr.s_addr = inet_addr("127.0.0.1");

        result = bind(g_listen_socket, (SOCKADDR *) &service, sizeof(service));
        if (result == SOCKET_ERROR) {
            std::cerr << "bind failed: " << WSAGetLastError() << std::endl;
            closesocket(g_listen_socket);
            CloseHandle(g_iocp);
            WSACleanup();
            std::terminate();
        }

        // 5. Прослушивание
        result = listen(g_listen_socket, SOMAXCONN);
        if (result == SOCKET_ERROR) {
            std::cerr << "listen failed: " << WSAGetLastError() << std::endl;
            closesocket(g_listen_socket);
            CloseHandle(g_iocp);
            WSACleanup();
            std::terminate();
        }

        auto listen_iocp = CreateIoCompletionPort(reinterpret_cast<HANDLE>(g_listen_socket), g_iocp, 0, 0);
        if (listen_iocp == nullptr) {
            std::cerr << "CreateIoCompletionPort failed: " << GetLastError() << std::endl;
            std::terminate();
        }

        std::cout << "Сервер запущен на 127.0.0.1:8080" << std::endl;
    }

    AsyncIterable<int> range(int from, int to) {
        co_yield from;
        for (int i = from + 1; i < to; i++) {
            co_yield i;
        }
    }

    Task<void> timer_main() {
        co_await sleep{1000ms};
        std::cout << "timer_main:start\n";
        auto r = range(0, 10);
        while (co_await r.next()) {
            std::cout << r.extract() << std::endl;
        }
        std::cout << "timer_main:range done\n";
        co_await sleep{5000ms};
        std::cout << "timer_main:slept enough, resolving\n";
        std::cout << "timer_main:resolved\n";
    }
}

int main() {
//    io::start_server();

//    auto m = io::main();
//    auto m = io::timer_main();
//
//    while (true) {
//        auto now = std::chrono::steady_clock::now();
//        io::drain_timers(now);
//
//        io::run_ready_tasks_limited();
//
//        // если нет таймеров и тасок, то выходим
//        if (io::nothing_to_do()) {
//            std::cout << "loop exit" << std::endl;
//            break;
//        }
//        auto timeout = io::time_to_next_timer();
//        io::sleep_or_poll(timeout);
//    }
    std::cout << "bye" << std::endl;

    return 0;
}
