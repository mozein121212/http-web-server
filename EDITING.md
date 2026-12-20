# How to change the project

Make one change at a time. Start with the file that owns the behavior you want to change, then check that one change before moving on.

## Which file should I edit?

| What you want to do | Where to edit | What to do next |
| --- | --- | --- |
| Change the home page text | `public/index.html` | Save it and refresh `http://localhost:8080/`. |
| Change the explanation page | `public/architecture.html` | Save it and refresh `/architecture.html` in the browser. |
| Change colors, spacing, or font sizes | `public/style.css` | Refresh either page. Both pages use this stylesheet. |
| Change what happens when the demo button is clicked | `public/app.js` | Refresh the home page and click **Request the stylesheet** again. The button fetches `/style.css` and shows the status and byte count. |
| Change the missing-page message | `public/404.html` | Visit `/missing.html`. The server should still return HTTP 404. |
| Add a page or image | Add the file under `public/` and put a link or `img` in an HTML page | Open the new URL and check that the file loads. |
| Use another port for one session | Run `make run PORT=8081` | Stop the existing server if you want to replace it, then open `http://localhost:8081/`. |
| Change the project's default port | Change `8080` in `src/main.c` and `PORT ?= 8080` in `Makefile` | Update the README examples to match. Rebuild, restart, and check the new port. |
| Change the page served at `/` | Find the `index.html` assignment in `decode_path()` in `src/http.c` | Keep the new file under `public/`. Update the home-page expectation in `functional()` in `tests/test_server.py`. Rebuild and test. |
| Add support for a new file extension | Add an extension and MIME type to the `types` table in `content_type()` in `src/http.c` | Put a sample file under `public/`. Rebuild and check its `Content-Type` with `curl -i`. |
| Change how many clients can connect at once | Change `MAX_CLIENTS` in `include/server.h` | Update the matching cap in `overload()` in `tests/test_server.py`. Keep the regular load tests within the new cap. Rebuild and run `make test`. |
| Change how long the server waits for a client | Find `READ_TIMEOUT_MS` and `WRITE_TIMEOUT_MS` in `src/http.c` | The values are in milliseconds. Review timing checks in `slow_and_closed_clients()` in `tests/test_server.py`. Rebuild and run `make test`. |
| Change what the server prints in the terminal | Edit `log_client()` in `src/server.c` | Rebuild, restart, and make a browser request to see the new log line. |

## Example 1. Add a page

Create `public/about.html`. A minimal page can use the existing stylesheet.

```html
<!doctype html>
<html lang="en">
<head>
  <meta charset="utf-8">
  <title>About</title>
  <link rel="stylesheet" href="/style.css">
</head>
<body>
  <main>
    <h1>About this project</h1>
    <p>This page is served by the C program.</p>
    <p><a href="/">Back to the home page</a></p>
  </main>
</body>
</html>
```

Add `<a href="/about.html">About</a>` inside the navigation in `public/index.html`. Save both files, refresh the home page, and click **About**. The URL starts with `/about.html` because `public/` is already the starting folder for web requests.

## Example 2. Run a different port

If 8080 is occupied, try another port from the Ubuntu terminal.

```bash
make run PORT=8081
```

Then open [localhost:8081](http://localhost:8081/). Changing the port this way is useful when you only need a different port for the current run.

## When to rebuild

For HTML, CSS, JavaScript, or images, save the file and refresh the browser. The server opens those files when each request arrives.

For changes to `src/` or `include/`, stop the running server with Ctrl+C, then run the following commands.

```bash
make test
make run
```

`make test` rebuilds the program if needed and starts a separate test server. After it passes, `make run` starts the copy you open in the browser. Keep test expectations in sync when you intentionally change behavior. When fixing a bug, keep the original expected behavior and rerun the test that caught the problem.

## When a task needs more than a static site

A project page, image gallery, or reference site can live entirely in `public/`. A page that displays information in the browser can use `public/app.js` or another JavaScript file it loads.

A task that needs the server to save a form, accept uploads, or manage user accounts changes the server's job. This project implements static GET requests. Start by specifying what the browser sends, what the server should store or return, and how to test that behavior.
