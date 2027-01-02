# YouTube in the inFlux browser

Use the existing inFlux browser to play one public, embeddable video in QEMU while signed out. Pick a short video you uploaded yourself and verify that it plays in a reference browser first. Use the official YouTube player on a minimal HTTPS test page. Once the embed plays with sound, use it as a baseline for the full `youtube.com/watch` page. [YouTube embedded player documentation](https://developers.google.com/youtube/player_parameters)

## Where the browser stands today

- The browser already parses HTML and CSS and runs JavaScript. It downloads page resources in a worker process. [`README.md`](README.md#desktop) · [`script.c`](user/bin/browser/script.c) · [`loader.c`](user/bin/browser/loader.c)
- JavaScript `fetch()` and `XMLHttpRequest` use the browser's HTTP/1.1 worker. It can carry methods, headers, and binary bodies and enforces an origin policy before exposing the response. [`library.js`](user/bin/browser/library.js) · [`requests.c`](user/bin/browser/requests.c) · [`script_http.c`](user/bin/browser/script_http.c)
- The default stylesheet hides iframes. The browser has no working HTML video pipeline. The standalone audio player already writes PCM through `sound_open()`, which grants one program access to the sound device at a time. [`defaults.c`](user/bin/browser/defaults.c) · [`library.js`](user/bin/browser/library.js) · [`playback.c`](user/bin/audioplayer/playback.c) · [`sound.h`](user/include/sound.h)

## 1. Capture a baseline in QEMU

Start with `make run`. From the guest terminal, launch `browser https://www.youtube.com/` and open your test video's watch URL. For each navigation, record the final URL, HTTP status, first script error, and what the window displays. Add opt-in diagnostics in the browser loader and script runner wherever the terminal output leaves a gap. Include request type, response status, and elapsed time. Keep cookies and URL query values out of the logs.

Set up two controlled test origins using different ports on the QEMU host, which the default guest network can reach at `10.0.2.2`. Use them for repeatable tests of redirects, delayed responses, and cross-origin requests. Keep the default 256 MiB QEMU configuration as the initial performance baseline. [`README.md`](README.md#network) · [`Makefile`](Makefile) · [`tests/browser`](tests/browser)

**Done when** you can distinguish a failed navigation, a failed script load, a JavaScript exception, and a missing browser API from the logs.

### QEMU baseline

Run `browser --trace https://www.youtube.com/` from the guest terminal. For a watch URL, quote the URL and use `2> /home/youtube-watch.log` if you want to keep the trace. The comparison run used the default 256 MiB guest and YouTube's public player documentation sample, `M7lc1UVf-VE`. [YouTube IFrame Player API reference](https://developers.google.com/youtube/iframe_api_reference)

- The homepage and watch page both returned HTTP 200. The watch page drew its title and loading placeholders. In the isolated 512 MiB run, the player reached “Your browser can't play this video.”
- The first JavaScript exception on both pages came from YouTube's Web Components polyfill. It reads `.prototype` while iterating over DOM constructors, and `CDATASection` is the first missing constructor in that loop. A local fixture confirmed that `ProcessingInstruction` is also absent.
- The main bundle on both pages also stopped with `ReferenceError: MessageChannel is not defined`. The watch page reproduced both JavaScript errors when it ran on its own with 256 MiB and with 512 MiB.
- When three browser windows were open in the 256 MiB guest, the watch page stopped its scripts while running the player bundle and reported a memory or setup failure. The same bundle ran when the watch page was alone at either RAM size. Start the compatibility work with small fixtures for the missing DOM constructors and `MessageChannel`, then rerun the watch-page trace.

The local HTTP fixture verified redirect logging, an unsupported response encoding, a missing external script, a skipped JavaScript module, and a deliberate script exception. Its query and cookie markers were absent from the trace.

### After the DOM and message-channel changes

- The [DOM character data fixture](tests/browser/dom-character-data.html) and [MessageChannel fixture](tests/browser/message-channel.html) both passed in QEMU. The browser exposes the `CDATASection` interface and correctly rejects CDATA creation on its HTML document. `ProcessingInstruction` nodes can be created and inserted. The message ports queue and clone messages within one page, with support for `start()`, `onmessage`, and `close()`. [DOM Standard](https://dom.spec.whatwg.org/#interface-cdatasection) · [HTML channel messaging](https://html.spec.whatwg.org/multipage/web-messaging.html#channel-messaging)
- The same watch page returned HTTP 200 in a fresh 512 MiB guest. Its main bundle executed without the previous `MessageChannel` exception. The first remaining exception was `ReferenceError: Window is not defined` in the Web Components polyfill when it accessed `Window.prototype`.

### After the Window interface change

- The [Window fixture](tests/browser/window-interface.html) passed in QEMU. The existing `window` is a `Window` and an `EventTarget`. It retains its original event target when a script wraps an inherited event method through `Window.prototype`. The DOM character data and MessageChannel fixtures also passed. [HTML Window interface](https://html.spec.whatwg.org/multipage/nav-history-apis.html#the-window-object)
- YouTube's Web Components polyfill and main bundle now run. The next observed load failure is the `late,app` JavaScript bundle. The server returns HTTP 200, but the browser rejects the decoded response once it crosses the 8 MiB resource limit. Both attempts were rejected at 8,392,704 bytes. Fetch's streaming reader has a separate path from `<script src>`. The player still displays “Your browser can't play this video.” [`loader.c`](user/bin/browser/loader.c)

### After raising the external script limit

- External scripts can now load up to 32 MiB after decompression. The runner takes ownership of the download buffer, which avoids a second source buffer while waiting for the script to run. The QEMU fixture executes gzip-compressed scripts of 12 MiB and exactly 32 MiB, rejects one byte over the limit, and loads an empty script. Run the fixture server on the host, then open `http://10.0.2.2:18767/` in the guest. [Fixture server](tests/browser/serve-large-external-script.py)
- On the same YouTube watch URL in a 512 MiB guest, `late,app` returned HTTP 200 and downloaded all 9,806,003 decoded bytes. The next failure was the JavaScript execution limit. The browser stopped the page's scripts during that bundle's run, after 7,199 ms elapsed against the configured five-second budget. The timer is started before compilation, so this trace does not distinguish compile time from time spent running the bundle. [`script.c`](user/bin/browser/script.c)

### JavaScript phase timings

With `browser --trace` in a fresh 512 MiB QEMU guest, the same watch page produced these timings. The totals include source setup, compiler cleanup, and any other work around the three phases. Downloads are measured separately.

| Bundle | Parse | Compile | Execute | Total |
| --- | ---: | ---: | ---: | ---: |
| Player `base.js` | 3,251 ms | 547 ms | 88 ms | 3,952 ms |
| Application `late,app` | 5,631 ms | 954 ms | 100 ms before timeout | 6,847 ms |

Parsing took 82% of the application bundle's total and crossed the five-second budget by itself. The watchdog fired after execution began. The execution figure measures the time up to that check. The [timing fixture](tests/browser/script-phase-timings.html) verified that successful scripts, syntax errors, runtime exceptions, and watchdog failures produce the expected phase fields.

### Operator lexer profile and follow-up

A temporary QEMU profiling build sampled the browser's user-mode instruction pointer about every 8 ms while parsing the live `late,app` bundle. Of 719 samples, 152 landed directly in `read_operator()`, the most for any routine. The parser spent 2.14 s scanning for arrow functions, 3.71 s building syntax, and 0.09 s resolving names. The operator scan was hot in both lexer passes. It now uses the first byte to select the small set of possible suffixes. [Operator lexer](user/javascript/lexer.c) · [Regression fixture](tests/browser/javascript-operators.html)

| QEMU run | Before parse | After parse | Before total | After total |
| --- | ---: | ---: | ---: | ---: |
| Byte-for-byte replay of a 9,805,979-byte bundle | 5,858 ms | 4,588 ms | 6,865 ms | 5,584 ms |
| Same live watch URL | 5,631 ms | 4,127 ms | 6,847 ms | 5,326 ms |

The fixed replay isolates the input and shows a 22% reduction in parse time. The live site served a slightly different bundle on the rerun. That bundle spent another 939 ms compiling and ran for 101 ms before the five-second watchdog stopped the page's scripts. The execution time is partial.

### ASCII lexer and parser arena follow-up

The second profile sampled the saved `late,app` bundle with the operator change in place. Of 494 parser samples, 52 landed in byte-by-byte `memset` during syntax construction. Identifier scanning, keyword recognition, and whitespace checks accounted for much of the remaining lexer work. The parser now clears aligned arena allocations a machine word at a time. The lexer handles ASCII identifiers and whitespace directly, checks comment prefixes only where they can match, and searches keywords by their first letter. [Parser](user/javascript/parser.c) · [Lexer](user/javascript/lexer.c)

The identical 9,805,979-byte replay went from 4,588 ms to 2,760 ms parsing and from 5,584 ms to 3,785 ms total. The operator and lexer regression fixtures both passed in QEMU. [Lexer fixture](tests/browser/javascript-lexer.html)

On the live watch page, `late,app` reached its next exception in **4,019 ms**, with 2,586 ms parsing, 912 ms compiling, and 417 ms executing. The previous live run hit the watchdog at 5,326 ms. The watch page now reports `ReferenceError: Range is not defined` from the application bundle within the five-second budget.

## 2. Give page scripts real networking

Extend `http_request` and the `browser --fetch` worker protocol to carry the method, request headers, body, and response metadata. Wire a minimal async `fetch()` through the browser event loop, then share the same request machinery with `XMLHttpRequest`. Start with JSON GET and POST, binary responses, timeouts, aborts, and cancellation on navigation. Apply the browser's origin, CORS, redirect, and cookie rules before exposing a response to a script. Extend the existing loader so that media can consume chunks with backpressure. Its current 8 MiB page-resource cap is a poor fit for video. [Fetch Standard](https://fetch.spec.whatwg.org/) · [`fetch.c`](user/bin/browser/fetch.c) · [`loader.c`](user/bin/browser/loader.c)

**Done when** a fixture can fetch JSON and binary data, a cross-origin response without permission is unreadable, and aborting a slow response releases the worker promptly.

The implementation covers asynchronous requests from HTTP(S) pages, same-origin cookies and redirects, and anonymous cross-origin requests with CORS preflight. It returns status and headers before the Fetch body completes. Whole-body Fetch methods and XHR buffer up to 8 MiB. A Fetch reader consumes chunks with a bounded queue, and closing the page cancels its workers. The reader supports `getReader()`, `read()`, `cancel()`, and `releaseLock()`. Full Streams APIs, cross-origin redirects and credentials, synchronous XHR, and multipart uploads are still outside this version. [Fetch Standard](https://fetch.spec.whatwg.org/) · [XMLHttpRequest Standard](https://xhr.spec.whatwg.org/) · [Networking fixture](tests/browser/script-network.html)

The two-origin QEMU fixture passed JSON and binary requests, CORS preflight and denial, header filtering, same-origin cookie handling, a 9 MiB streamed response, XHR timeout, and Fetch abort after headers. A navigation test confirmed that the browser stopped the outgoing page's slow request when the replacement document loaded. The YouTube watch page made a script request to `/api/stats/qoe` that returned HTTP 204. Its first script exception remains the missing `Window` interface.

## 3. Play a controlled video in `<video>`

Start with a short 360p VP9/Opus WebM fixture. Port a small demuxer and software decoders to the inFlux userspace build. `libvpx` and `libopus` are candidates to evaluate. Decode off the UI loop, draw frames through the existing browser window, and send PCM to `sound_open()`. Keep audio and video on one playback timeline and bound the frame and audio queues. Surface a clear message if the audio device is busy. [WebM developer overview](https://www.webmproject.org/code/) · [Opus reference implementation](https://opus-codec.org/) · [`sound.h`](user/include/sound.h)

Start with a local file, then stream a larger fixture from the host. Add play, pause, time and duration, media events, and keyframe seeking. For HTTP seeking, validate `206 Partial Content` and `Content-Range`, and handle servers that reply with the full file. [HTTP range requests](https://developer.mozilla.org/en-US/docs/Web/HTTP/Guides/Range_requests)

**Done when** the fixture starts before the full download, stays in sync, and can pause and seek while the browser remains responsive. Closing the page should release the worker and sound device.

## 4. Run the official YouTube embed

Add an iframe with its own document, script context, and origin checks. Implement the frame navigation and cross-origin messaging the official player uses. Exercise `MediaSource` and `SourceBuffer` first with a controlled page that appends separate audio and video segments. Implement the subset needed to append, buffer, seek, and evict segments reliably, and report codec support only for formats the browser can play. VP9/Opus is a starting point for the fixture. Use the live player's diagnostics to see whether the test video requires another format. [Media Source Extensions](https://www.w3.org/TR/media-source-2/) · [WebM byte stream format](https://www.w3.org/TR/mse-byte-stream-format-webm/)

Load the embed from your HTTPS test page with a click-to-play flow. Check that the request carries the correct `Referer` for the integration. YouTube's error `153` indicates missing client identification. Errors `101` and `150` indicate that the video owner disallows embeds. [YouTube player error codes](https://developers.google.com/youtube/iframe_api_reference#onError) · [YouTube client identification requirements](https://developers.google.com/youtube/terms/required-minimum-functionality)

**Done when** the signed-out embed plays your test video with synchronized sound, supports pause and seek, and recovers from a temporary stall.

## 5. Bring up the full watch page

Open the same video's watch URL and work through the first reproducible failure in order. Turn each confirmed blocker into a small fixture under `tests/browser/`. Use the failure to prioritize work across the JavaScript runtime, DOM, media APIs, and networking. JavaScript modules are a known gap in inFlux. Treat other additions as candidates until a trace shows they block playback. Once one watch URL works, test a second video and navigation between the two in the same window. Schedule search, signed-in features, live streams, and additional formats after basic playback. [`README.md`](README.md#what-it-can-do) · [`tests/browser`](tests/browser)

**Done when** a pasted watch URL opens and plays in inFlux while signed out, and moving to another watch URL releases the first player's resources.

The diagnostics, initial script networking, Window interface, and larger external script downloads are in place. The optimized parser brings the live application under its startup budget in the recorded run. The next watch-page compatibility task is the `Range` interface. Local video playback is the next media milestone.
