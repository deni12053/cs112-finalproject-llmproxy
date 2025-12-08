# CS112 Final Project: HTTPS Proxy with LLM Integration

This project implements both parts of the CS112 Final Project:
(1) an HTTPS proxy written in C, and (2) an LLM-powered enhancement
layer implemented through a Python backend. The proxy intercepts
HTTPS traffic, decrypts it, and forwards HTML content to the backend.
The backend generates summaries and fact-checking output using the
Tufts LLM API. The proxy then injects this enhanced content back into
the page before returning it to the browser.

----------------------------------------------------------------------
Project Overview (from the Specification)
----------------------------------------------------------------------

The CS112 Final Project is divided into two parts.

Part 1 (individual submission):
A C-based HTTPS proxy must be implemented. Each student must write
their own proxy and submit individually, even if design discussions
and testing were performed collaboratively. The proxy must handle
plaintext HTTP and HTTPS via CONNECT tunneling, generate on-the-fly
certificates for MITM operation, inject the required header
"X-Proxy: CS112", and maintain performance comparable to baseline
connections. The proxy must accept arguments:

    ./proxy <port> <ca_cert_path> <ca_key_path>

and must compile on the CS112 homework servers using a Makefile
that builds an executable named "proxy".

Part 2 (team submission):
Students extend their proxy with an LLM-powered enhancement module.
This extension may be implemented in any language. A common design
uses a separate backend server (this project uses Python Flask)
that receives decrypted HTML from the proxy, processes the content
with the Tufts LLM API, and returns augmented HTML. The goal is to
provide useful added functionality, such as summarization, fact
annotation, readability enhancement, or other transformations.

The final deliverables include the proxy, the backend, a short
written report, and a public artifact such as a GitHub repository
or Docker container.

----------------------------------------------------------------------
Repository Structure
----------------------------------------------------------------------

cs112_FinalProject/
    proxy/
        proxy.c
        http.c
        http.h
        https.c
        https.h
        util.c
        util.h
        Makefile
        proxy_ca.crt
        proxy_ca.key

    backend/
        app.py
        requirements.txt
        static/
            gui.js
        LLMProxy/
            py/
                llmproxy/
                    __init__.py
                    main.py
                    config.py
                (plus packaging files)

----------------------------------------------------------------------
Part 1: Building and Running the C HTTPS Proxy
----------------------------------------------------------------------

1. Navigate to the proxy directory:

       cd proxy

2. Build the proxy:

       make

This produces an executable named "proxy".

3. Run the proxy:

       ./proxy <port> proxy_ca.crt proxy_ca.key

Example:

       ./proxy 9325 proxy_ca.crt proxy_ca.key

4. Configure the browser to use:

       HTTP proxy 127.0.0.1
       Port 9325

Install proxy_ca.crt into the browser trust store to avoid TLS
warnings.

When the proxy intercepts a page, it will inject the response header:

       X-Proxy: CS112

This is required for autograder tests.

----------------------------------------------------------------------
Part 2: Running the Python LLM Backend
----------------------------------------------------------------------

The backend communicates with the Tufts LLM Proxy API to generate
summaries and fact-checking notes. It must be run as a separate
process alongside the C proxy.

1. Enter the backend directory:

       cd backend

2. Create and activate a virtual environment:

       python -m venv venv
       source venv/bin/activate           (Linux or macOS)
       .\venv\Scripts\activate            (Windows)

3. Install dependencies:

       pip install -r requirements.txt

4. Create a file named ".env" inside backend/ with:

       LLMPROXY_API_KEY=your_api_key_here
       LLMPROXY_ENDPOINT=https://a061gc186.execute-api.us-east-1.amazonaws.com/prod

These values are required. The backend will not start without them.

5. Start the backend:

       python app.py

The server will run on:

       http://127.0.0.1:5007

The proxy will POST page content to this backend, which will contact
the LLM API and return augmented HTML.

----------------------------------------------------------------------
Snapshot GUI Mode
----------------------------------------------------------------------

The backend includes a manual testing mode that fetches a URL,
applies LLM processing, and writes snapshot.html for inspection.

Run:

       python app.py gui

You will see:

       CS112 LLM backend running on http://127.0.0.1:5007
       Enter a URL to snapshot:

Example:

       URL> https://en.wikipedia.org/wiki/Paul_van_Dyk
       [ok] Wrote snapshot.html

Open backend/snapshot.html in any browser to view extracted content,
summary, and the voting interface.

----------------------------------------------------------------------
Using the Full System
----------------------------------------------------------------------

1. Start the backend:

       cd backend
       python app.py

2. Start the proxy:

       cd proxy
       ./proxy 9325 proxy_ca.crt proxy_ca.key

3. Configure the browser to use the proxy at 127.0.0.1:9325.

4. Browse any HTTPS website. Injected summaries and fact-checking
   output will appear as an overlay bar inside the page. Voting
   buttons post feedback to the backend.

----------------------------------------------------------------------
Testing on the CS112 Homework Servers
----------------------------------------------------------------------

When testing on the CS112 servers, browser access is not possible.
Test using curl:

       curl -x <private_ip>:<port> \
            --cacert proxy_ca.crt \
            https://www.example.com

Use ifconfig to find the server’s private IP.

Ensure the proxy builds cleanly on the homework servers and that the
Makefile produces an executable named "proxy".

----------------------------------------------------------------------
End of README
----------------------------------------------------------------------
