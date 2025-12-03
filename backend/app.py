import os
import sys
import json
import time
import threading
import webbrowser
import sqlite3
from datetime import datetime, timezone
from urllib.parse import urlparse

import requests
from flask import Flask, request, jsonify
from dotenv import load_dotenv
from llmproxy import LLMProxy

# ----------------- basic setup -----------------

BASE_DIR = os.path.dirname(os.path.abspath(__file__))
DB_PATH = os.path.join(BASE_DIR, "summaries.db")

load_dotenv()  # loads .env in this folder

app = Flask(__name__)

# --- CORS so feedback works from file:// and https:// sites ---

@app.after_request
def add_cors_headers(response):
    """
    Allow JS running on arbitrary pages / file:// snapshots to
    talk to this backend via fetch().
    """
    # Allow any origin (file:// becomes Origin: null)
    response.headers.setdefault("Access-Control-Allow-Origin", "*")
    # Allow the headers our fetch uses
    response.headers.setdefault("Access-Control-Allow-Headers", "Content-Type")
    # Allow the methods our JS uses
    response.headers.setdefault("Access-Control-Allow-Methods", "GET,POST,OPTIONS")
    return response

# one global LLMProxy client
llm_client = LLMProxy()


# ----------------- database helpers -----------------


def init_db():
    """Create summaries.db and table if they don't exist."""
    conn = sqlite3.connect(DB_PATH)
    cur = conn.cursor()
    cur.execute(
        """
        CREATE TABLE IF NOT EXISTS summaries (
            url TEXT PRIMARY KEY,
            summary TEXT NOT NULL,
            up_votes INTEGER NOT NULL DEFAULT 0,
            down_votes INTEGER NOT NULL DEFAULT 0,
            created_at TEXT DEFAULT CURRENT_TIMESTAMP,
            updated_at TEXT DEFAULT CURRENT_TIMESTAMP
        );
        """
    )
    conn.commit()
    conn.close()


def get_summary_row(url: str):
    conn = sqlite3.connect(DB_PATH)
    cur = conn.cursor()
    cur.execute(
        "SELECT summary, up_votes, down_votes, created_at, updated_at "
        "FROM summaries WHERE url = ?",
        (url,),
    )
    row = cur.fetchone()
    conn.close()
    return row


def save_new_summary(url: str, summary: str):
    # timezone-aware utc to avoid deprecation warning
    now = datetime.now(timezone.utc).isoformat()
    conn = sqlite3.connect(DB_PATH)
    cur = conn.cursor()
    cur.execute(
        """
        INSERT OR REPLACE INTO summaries
            (url, summary, up_votes, down_votes, created_at, updated_at)
        VALUES (
            ?,
            ?,
            COALESCE((SELECT up_votes   FROM summaries WHERE url = ?), 0),
            COALESCE((SELECT down_votes FROM summaries WHERE url = ?), 0),
            COALESCE((SELECT created_at FROM summaries WHERE url = ?), ?),
            ?
        )
        """,
        (url, summary, url, url, url, now, now),
    )
    conn.commit()
    conn.close()


def update_votes(url: str, vote: str):
    conn = sqlite3.connect(DB_PATH)
    cur = conn.cursor()

    if vote == "up":
        cur.execute(
            """
            UPDATE summaries
               SET up_votes = up_votes + 1,
                   updated_at = CURRENT_TIMESTAMP
             WHERE url = ?
            """,
            (url,),
        )
    elif vote == "down":
        cur.execute(
            """
            UPDATE summaries
               SET down_votes = down_votes + 1,
                   updated_at = CURRENT_TIMESTAMP
             WHERE url = ?
            """,
            (url,),
        )

    conn.commit()
    cur.execute(
        "SELECT up_votes, down_votes FROM summaries WHERE url = ?", (url,)
    )
    row = cur.fetchone()
    conn.close()
    if row is None:
        return {"up_votes": 0, "down_votes": 0}
    return {"up_votes": row[0], "down_votes": row[1]}


# ----------------- LLM summarization / fact-check logic -----------------


def should_regenerate(up: int, down: int) -> bool:
    """
    Decide whether to regenerate the summary.

    Heuristic:
      - Once we have at least 30 total votes, and
      - Down-votes dominate (>= 20 and down > up),
        we regenerate.
    """
    total = up + down
    if total >= 30 and down >= 20 and down > up:
        return True
    return False


def call_llm_summarize(url: str, page_text: str) -> str:
    """
    Use LLMProxy to create a fact-check style summary.

    The result is markdown-ish text with 2 sections:
      - Summary
      - Fact-check & Reliability
    """
    system_prompt = (
        "#### Role ####\n"
        "You are a fact-checking assistant for a university web proxy.\n"
        "The user is a smart college student skimming web pages.\n\n"
        "#### Task ####\n"
        "Given the content of a web page, you must:\n"
        "1. Summarize the main points.\n"
        "2. Comment on reliability, sourcing, and any potential bias.\n"
        "3. Flag anything that seems speculative or poorly supported.\n\n"
        "#### Output format (markdown) ####\n"
        "Return **exactly** these two sections:\n"
        "### Summary\n"
        "- 4–7 short bullet points capturing key ideas.\n\n"
        "### Fact-check & Reliability\n"
        "- 2–4 bullets on:\n"
        "  - how reliable the information seems,\n"
        "  - whether claims match typical knowledge,\n"
        "  - any warning signs (no sources, opinions, clickbait, etc.).\n"
        "Write in neutral, concise language.\n"
    )

    query_text = f"URL: {url}\n\nRAW PAGE CONTENT:\n{page_text}"

    resp = llm_client.generate(
        model="4o-mini",
        system=system_prompt,
        query=query_text,
        temperature=0.2,
        lastk=0,
        session_id="cs112_proxy_factchecker",
        rag_usage=False,
    )

    # Expect a dict with 'result'; handle errors gracefully
    if isinstance(resp, dict) and "result" in resp:
        return resp["result"]

    # Fallback
    if isinstance(resp, dict) and "error" in resp:
        return (
            "AI summary unavailable due to backend error:\n"
            f"{resp['error']}"
        )
    return "AI summary unavailable due to an unknown error."


def get_or_create_summary(url: str, raw_html: str):
    """
    Policy:
      1. If we have a summary and it is not 'overwhelmingly negative',
         reuse it.
      2. Else call LLM and store new summary.
    """
    init_db()  # safe to call repeatedly

    row = get_summary_row(url)
    if row is not None:
        summary, up, down, _, _ = row
        if not should_regenerate(up, down):
            return summary, True, {"up_votes": up, "down_votes": down}

    # Simple text cleanup: just truncate for now to keep prompt size reasonable
    text_for_llm = raw_html
    max_chars = 15000
    if len(text_for_llm) > max_chars:
        text_for_llm = text_for_llm[:max_chars]

    summary = call_llm_summarize(url, text_for_llm)
    save_new_summary(url, summary)
    row = get_summary_row(url)
    _, up, down, _, _ = row
    return summary, False, {"up_votes": up, "down_votes": down}


# ----------------- HTML helpers (banner + base href) -----------------


def inject_banner_into_html(
    url: str,
    original_html: str,
    summary: str,
    up_votes: int,
    down_votes: int,
) -> str:
    """
    Add the AI summary banner + JS config to the top of <body>.
    Tufts-themed, with optional logo.
    """
    # JSON-safe data for embedding
    summary_json = json.dumps(summary)
    url_json = json.dumps(url)

    # Tufts blue-ish colors
    tufts_blue = "#2e6db4"
    tufts_light = "#f2f7ff"

    banner_html = f"""
<div id="cs112-ai-summary-panel"
     style="border-bottom:1px solid #d0d7e2;
            padding:16px 20px;
            background:{tufts_light};
            font-family:-apple-system,BlinkMacSystemFont,'Segoe UI',sans-serif;">
  <div style="display:flex;align-items:center;gap:12px;">
    <img src="http://127.0.0.1:5007/static/tufts_logo.png"
         alt="Tufts"
         style="height:32px;object-fit:contain;display:block;"
         onerror="this.style.display='none';">
    <div>
      <div style="font-size:14px;
                  letter-spacing:0.08em;
                  text-transform:uppercase;
                  color:{tufts_blue};
                  font-weight:600;">
        CS112 • AI Summary & Fact-Check
      </div>
      <div style="font-size:12px;color:#4b4f57;">
        This assistant summarizes the page and comments on reliability. Review
        before trusting.
      </div>
    </div>
  </div>

  <div id="cs112-summary-card"
       style="margin-top:12px;padding:12px 14px;
              border-radius:10px;
              background:white;
              box-shadow:0 4px 12px rgba(0,0,0,0.05);">
    <div id="cs112-summary-text"
         style="font-size:14px;color:#222;"></div>
    <div style="margin-top:10px;display:flex;align-items:center;gap:8px;">
      <button id="cs112-thumb-up"
              style="border:none;border-radius:999px;padding:6px 10px;
                     font-size:14px;cursor:pointer;
                     background:{tufts_blue};color:white;">
        👍 Helpful
      </button>
      <button id="cs112-thumb-down"
              style="border:none;border-radius:999px;padding:6px 10px;
                     font-size:14px;cursor:pointer;
                     background:#e0e4ec;color:#333;">
        👎 Off / misleading
      </button>
      <span id="cs112-vote-status"
            style="font-size:12px;color:#555;margin-left:4px;">
      </span>
    </div>
  </div>
</div>

<script>
  window.CS112_BACKEND_BASE = "http://127.0.0.1:5007";
  window.CS112_SUMMARY_DATA = {{
    url: {url_json},
    summary: {summary_json},
    up_votes: {up_votes},
    down_votes: {down_votes}
  }};
</script>
<script src="http://127.0.0.1:5007/static/gui.js"></script>
"""

    lower = original_html.lower()
    body_index = lower.find("<body")
    if body_index == -1:
        # no <body> tag, just prepend
        return banner_html + original_html

    # Find the end of the opening <body> tag
    body_tag_end = lower.find(">", body_index)
    if body_tag_end == -1:
        return banner_html + original_html

    insert_pos = body_tag_end + 1
    return original_html[:insert_pos] + banner_html + original_html[insert_pos:]


def inject_base_href(html: str, url: str) -> str:
    """
    For local snapshot viewing:
    Insert <base href="origin"> into <head> so root-relative CSS/JS
    still load from the original site when we open snapshot.html via file://.
    """
    parsed = urlparse(url)
    if not parsed.scheme or not parsed.netloc:
        return html

    origin = f"{parsed.scheme}://{parsed.netloc}"

    lower = html.lower()
    head_idx = lower.find("<head")
    if head_idx == -1:
        base_tag = f'<base href="{origin}">\n'
        return base_tag + html

    head_end = lower.find(">", head_idx)
    if head_end == -1:
        return html

    # avoid double inserting
    if "<base " in lower[head_idx : head_end + 500]:
        return html

    insert_pos = head_end + 1
    base_tag = f'\n<base href="{origin}">\n'
    return html[:insert_pos] + base_tag + html[insert_pos:]


# ----------------- Flask routes -----------------


@app.route("/")
def health():
    return jsonify({"status": "ok", "message": "CS112 LLM backend up"})


@app.route("/summarize", methods=["POST"])
def summarize_route():
    """
    Endpoint used by your C proxy's MITM path.

    It supports:
      - POST /summarize?url=...  with raw HTML in the body
      - or JSON: { "url": ..., "html": ... }
    Returns JSON containing the summary & vote info.
    """
    url = request.args.get("url", "unknown")

    if request.is_json:
        data = request.get_json()
        url = data.get("url", url)
        html = data.get("html", "")
    else:
        html = request.data.decode("utf-8", errors="ignore")

    if not html.strip():
        return jsonify(
            {
                "url": url,
                "summary": "No content available to summarize.",
                "cached": False,
                "up_votes": 0,
                "down_votes": 0,
            }
        )

    summary, cached, meta = get_or_create_summary(url, html)

    return jsonify(
        {
            "url": url,
            "summary": summary,
            "cached": cached,
            "up_votes": meta["up_votes"],
            "down_votes": meta["down_votes"],
        }
    )


@app.route("/feedback", methods=["POST", "OPTIONS"])
def feedback_route():
    """
    Receives thumbs up/down from the JS GUI.

    JSON body: { "url": "...", "vote": "up" | "down" }
    """
    # Handle CORS preflight cleanly
    if request.method == "OPTIONS":
        # after_request will add the CORS headers
        return ("", 204)

    data = request.get_json(force=True)
    url = data.get("url")
    vote = data.get("vote")

    if not url or vote not in ("up", "down"):
        return jsonify({"error": "invalid payload"}), 400

    # Ensure row exists
    row = get_summary_row(url)
    if row is None:
        # Create a minimal placeholder summary if somehow missing
        save_new_summary(url, "Summary not yet generated.")
    counts = update_votes(url, vote)
    return jsonify(
        {
            "url": url,
            "vote": vote,
            "up_votes": counts["up_votes"],
            "down_votes": counts["down_votes"],
        }
    )


@app.route("/snapshot_from_url", methods=["POST"])
def snapshot_from_url_route():
    """
    Helper endpoint used by the local CLI 'gui' mode.
    Body JSON: { "url": 'https://...' }

    It fetches the page, fixes relative asset paths for local viewing,
    summarizes + fact-checks, injects banner, and returns full HTML.
    """
    data = request.get_json(force=True)
    url = data.get("url", "").strip()
    if not url:
        return jsonify({"error": "missing url"}), 400

    headers = {
        # browser-like UA to avoid some bot-blocking
        "User-Agent": (
            "Mozilla/5.0 (Windows NT 10.0; Win64; x64) "
            "AppleWebKit(537.36) (KHTML, like Gecko) "
            "Chrome/120.0.0.0 Safari/537.36"
        )
    }

    try:
        resp = requests.get(url, headers=headers, timeout=60)
        resp.raise_for_status()
        original_html = resp.text
    except Exception as e:
        return jsonify({"error": f"Snapshot fetch failed: {e}", "url": url}), 502

    # Make snapshot.html behave like the real page w.r.t. CSS/JS
    original_html = inject_base_href(original_html, url)

    summary, cached, meta = get_or_create_summary(url, original_html)
    injected_html = inject_banner_into_html(
        url,
        original_html,
        summary,
        meta["up_votes"],
        meta["down_votes"],
    )

    return injected_html


# ----------------- CLI "one terminal" helper -----------------


def start_server_in_background():
    """
    Run Flask app on 127.0.0.1:5007 in a background thread
    so the GUI JS (/feedback, /static/gui.js) keeps working.
    """

    def run():
        app.run(host="127.0.0.1", port=5007, debug=False, use_reloader=False)

    th = threading.Thread(target=run, daemon=True)
    th.start()
    # Give it a moment to start
    time.sleep(1.0)


def run_gui_snapshot_loop():
    """
    One-terminal tool:
      - starts backend server
      - repeatedly asks for URLs
      - opens the injected snapshot in the browser
    """
    start_server_in_background()
    print("CS112 LLM backend running on http://127.0.0.1:5007")
    print("Enter a URL to snapshot (empty line to quit).")

    while True:
        try:
            url = input("\nURL> ").strip()
        except EOFError:
            break

        if not url:
            break

        try:
            resp = requests.post(
                "http://127.0.0.1:5007/snapshot_from_url",
                json={"url": url},
                timeout=60,
            )
            resp.raise_for_status()
            html = resp.text
        except Exception as e:
            print(f"[error] Failed to snapshot {url}: {e}")
            continue

        out_path = os.path.join(BASE_DIR, "snapshot.html")
        with open(out_path, "w", encoding="utf-8") as f:
            f.write(html)

        print(f"[ok] Wrote snapshot to {out_path}")
        webbrowser.open(f"file://{out_path}")


# ----------------- main entry -----------------


if __name__ == "__main__":
    init_db()

    # Two modes:
    #   python app.py        -> just run backend server (for proxy tests)
    #   python app.py gui    -> run one-terminal GUI snapshot tool
    if len(sys.argv) > 1 and sys.argv[1] == "gui":
        run_gui_snapshot_loop()
    else:
        app.run(host="127.0.0.1", port=5007, debug=False)
