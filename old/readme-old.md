
# event loop

- отправка данных
- чтение данных
- setTimeout

# http

- клиент
- сервер
- sse

из node.js

# endpoint api

```c++
AsyncHandler handler (Request req) {
    req.headers();
    auto reader = req.body();
    while (true) {
        const auto done = await reader.next();
        if (done) break;
        const auto value = reader.value();
    }
    for ( auto l = co_await reader; ) {
        std::cout << l;
    }
    co_return Response(200, Headers{}, [] -> AsyncIterable {
        for (int i = 0; i < 5; ++i) {
            co_await setTimeout(1000);
            co_yield "data: " + std::to_string(i) + "\n\n";
        }
    })
}
```

# а ваще чота лень

у корутин слишком жёсткий api. 
с ними тяжело дружить.

мне нужно всего лишь:

1. создать сервер, который принимает соединения
2. в ответ шлёт буковку каждую секунду всем клиентам
3. ведёт счетчик соединений

На клиенте

1. Создавать сокеты с соединениями с сервером
2. Вычитывать данные из сокетов
3. Логировать ошибки открытия сокетов


# nginx 

1. Запущено 4 golang контейнера с http клиентами
2. Все запросы направляются в локальный nginx на host.docker.internal:8080
3. запущено 4 golang сервера
4. nginx реверс-проксирует на эти 4 сервера

