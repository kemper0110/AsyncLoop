- добавить iocp+overlapped
  - [x] кажется eventloop нужно переделать. с корутин на колбеки.
  - затем добавлю io_uring
- [x] добавить таску в таске
  - [x] нужен ли мне symmetric transfer
  - [x] или проще пушить таску в ивентлуп? но как тогда возвращать значения? (FinalAwaiter может прочитать из промиса :D )
- cancellation
- как правильно llhttp прикрутить
- написать клиент

- [x] как сделать yield
  - [x] попробовать yield_value()
- [x] технические детали, методы, суть task, promise, awaiter
- попытаться сделать Promise.all, Promise.any


# IOCP

CreateIoCompletionPort требует хэндл и ключ-указатель.
WSARecv требует хэндл, overlapped (из объекта данных).
->
GetQueuedCompletionStatus возвращает overlapped, ключ-указатель, число байтов.
По overlapped можно получить объект с данными и вызвать callback.



# Порядок вызова `co_await`.

```c++
auto awaiter = get_awaiter(expr);

if (!awaiter.await_ready()) {
  suspend coroutine;
  awaiter.await_suspend(current_handle);
}

result = awaiter.await_resume();
```

# await_suspend — 3 варианта сигнатуры

```c++
void await_suspend(coroutine_handle<>);
bool await_suspend(coroutine_handle<>);
coroutine_handle<> await_suspend(coroutine_handle<>);
```

**void**

- всегда suspend
- resume вручную

**bool**

- true → suspend
- false → не suspend

**coroutine_handle<>**

- позволяет symmetrical transfer
- используется для chain execution

# symmetric transfer

```c++
coroutine_handle<> await_suspend(coroutine_handle<> h) {
  return other;
}
```

# co_yield

```c++
struct promise {
    auto yield_value(T value) {
        stored = value;
        return suspend_always{};
    }
};
```

# final_suspend как continuation hook

```c++
struct FinalAwaiter {
    bool await_ready() noexcept { return false; }
    coroutine_handle<> await_suspend(callee_handle h) noexcept {
        return promise.continuation;
    }
};
```

Позволяет:
- автоматически resume parent task
- как then() в JS



auto f1 = fib();
while(co_await f1.next()) {
  auto value = f1.value();
  
}