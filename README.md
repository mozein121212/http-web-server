# Multithreaded HTTP Server in C

A small HTTP server for Ubuntu. It uses POSIX sockets and pthreads to serve files from `public/`. Open `http://localhost:8080` to try it.

## Build and run

The project was tested on Ubuntu 22.04 under WSL 2 with GCC 11.4. On Windows, follow the [Microsoft WSL setup guide](https://learn.microsoft.com/windows/wsl/install) if you need Ubuntu. In Ubuntu, install any missing tools.

```bash
sudo apt update
sudo apt install build-essential git python3 curl unzip
```

## Get the project

Open an Ubuntu terminal. Run these commands to download the project into your Ubuntu home directory.

    cd ~
    git clone https://github.com/mozein121212/http-web-server.git
    cd http-web-server

A private repository requires a GitHub account with access. If you received the ZIP, extract it and open the folder that contains the Makefile.

## First run

Run these commands from the project directory.

```bash
make
make test
make run
```

Open [localhost:8080](http://localhost:8080/). Click **Request the stylesheet** and check for `HTTP 200`. Open **How it works** to check the second page and use **Try a missing page (404)** on the home page to see the error page. Use Ctrl+C to stop the server. To change the port, run `make run PORT=8081`.

## Make your first change

Open the [Editing guide](EDITING.md) for a map of what to edit, what needs a rebuild, and what to test after each change.

## How the code fits together

| File or folder | What it does |
| --- | --- |
| `src/main.c` | Reads the port argument and starts the server. |
| `src/server.c` | Accepts clients, starts worker threads and handles shutdown. |
| `src/http.c` | Parses requests, opens files and sends responses. |
| `include/` | Holds the interfaces for the server and HTTP code. |
| `public/` | Holds the HTML, CSS, JavaScript and two PNG diagrams. |
| `tests/test_server.py` | Runs the server in a temporary directory and checks it over TCP. |

```mermaid
flowchart LR
    B[Browser] --> S[Listening socket]
    S --> W[Worker thread]
    W --> F[File in public]
    W -->|HTTP response| B
```

1. `socket()` creates a TCP socket, `bind()` gives it the address and port, and `listen()` lets it queue connection attempts. `ppoll()` waits for activity. `accept()` returns a new socket for one client while the listening socket stays open.
2. The main thread reserves a slot and calls `pthread_create()`. The worker is detached, so its thread resources are released when it exits. A mutex protects the active client count. When all 128 slots are in use, the server attempts to send `503 Service Unavailable`.
3. The worker reads the headers with `recv()` and maps `GET /` to `public/index.html`. It opens files relative to the public directory with `openat()` and checks every component for symbolic links. It sends headers and file bytes with `send()`, keeping track of how many bytes each call writes.
4. The worker closes the client socket and releases its slot. On Ctrl+C or SIGTERM, the main thread closes the listener and waits for the workers to finish. A request read has a 3-second deadline and a response write has a 5-second deadline.

```mermaid
sequenceDiagram
    participant B as Browser
    participant M as Main thread
    participant W as Worker
    participant F as public/
    B->>M: Connect
    M->>W: Start worker with the client socket
    B->>W: GET /
    W->>F: Open and read index.html
    W-->>B: 200 OK, headers and HTML
    W-->>B: Close the client socket
```

## Example request

```http
GET / HTTP/1.1
Host: localhost:8080

```

The reply begins with `HTTP/1.1 200 OK` and includes `Content-Type`, `Content-Length` and `Connection: close`. The browser reads the body using the length in the header. The server also returns `400` for malformed requests, `403` for forbidden paths, `404` for missing files, `405` for unsupported methods, `500` for server errors and `503` when it runs out of worker slots.

## Tests and results

`make test` checks static files and their contents, error responses, a request split across several reads, path restrictions, slow clients, dropped connections, overload and shutdown. The regular build returned to five open file descriptors and one thread after 150 repeated requests. At 128 active clients, the next request received `503`. After the other clients disconnected, a new request received `200`.

| Clients | HTTP 200 | Failed | Mean response time |
| ---: | ---: | ---: | ---: |
| 10 | 10 | 0 | 3.44 ms |
| 50 | 50 | 0 | 17.30 ms |
| 100 | 100 | 0 | 34.09 ms |

These times came from one regular WSL 2 run. They include opening the connection and reading the response. Strict compilation, GCC's analyzer, Cppcheck, ASan/UBSan and ThreadSanitizer passed. Windows curl also reached WSL through `localhost`.

For additional checks, install `cppcheck` to use `make analyze`. The debug target produces `build/http-server-debug` for use with GDB if installed. Sanitizer builds can be run against the same suite.

```bash
make debug analyze
make asan
ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 UBSAN_OPTIONS=halt_on_error=1 \
  python3 tests/test_server.py ./build/http-server-asan
make tsan
TSAN_OPTIONS=halt_on_error=1 \
  setarch "$(uname -m)" -R python3 tests/test_server.py ./build/http-server-tsan
```

`setarch` was needed for ThreadSanitizer on the test machine. It applies only to that command and its child processes.

## Share the project and check the response

For a private repository, give your reviewer or friend GitHub access or send them the ZIP. They should run the server on their own computer and open `http://localhost:8080` there.

With the server running, check the home page and the missing page in another Ubuntu terminal. These two commands should print `200` and `404`.

```bash
curl -sS -o /dev/null -w '%{http_code}\n' http://localhost:8080/
curl -sS -o /dev/null -w '%{http_code}\n' http://localhost:8080/missing.html
```

From Windows PowerShell, use `curl.exe` and replace `/dev/null` with `NUL`.

## Limits

The server listens on IPv4 loopback and handles one GET per connection. Headers are limited to 8 KiB and the target to 2 KiB. It serves regular files from a project-controlled public directory. Request bodies, TLS and persistent connections are outside its scope.
