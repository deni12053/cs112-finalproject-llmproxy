(function () {
  window.addEventListener("DOMContentLoaded", function () {
    const data = window.CS112_SUMMARY_DATA || null;
    const backendBase = window.CS112_BACKEND_BASE || "http://127.0.0.1:5007";

    if (!data) {
      return;
    }

    const summaryEl = document.getElementById("cs112-summary-text");
    const statusEl = document.getElementById("cs112-vote-status");
    const upBtn = document.getElementById("cs112-thumb-up");
    const downBtn = document.getElementById("cs112-thumb-down");

    // Render summary text (LLM already returns markdown-ish bullet points)
    if (summaryEl) {
      summaryEl.textContent = data.summary;
    }

    function updateScoreText(up, down, extra) {
      if (!statusEl) return;
      let msg = `Score: 👍 ${up} | 👎 ${down}`;
      if (extra) {
        msg += ` • ${extra}`;
      }
      statusEl.textContent = msg;
    }

    if (statusEl) {
      updateScoreText(data.up_votes || 0, data.down_votes || 0, "initial");
    }

    function sendVote(vote) {
      if (!statusEl) return;
      statusEl.textContent = "Sending feedback…";

      fetch(`${backendBase}/feedback`, {
        method: "POST",
        headers: {
          "Content-Type": "application/json",
        },
        body: JSON.stringify({ url: data.url, vote }),
      })
        .then((r) => r.json())
        .then((j) => {
          if (j.error) {
            statusEl.textContent = "Feedback error: " + j.error;
            return;
          }
          updateScoreText(
            j.up_votes || 0,
            j.down_votes || 0,
            vote === "up" ? "marked helpful" : "marked off/misleading"
          );
        })
        .catch(() => {
          // This should now only happen if the backend is truly not running
          statusEl.textContent = "Feedback unavailable (backend not running?).";
        });
    }

    if (upBtn) {
      upBtn.addEventListener("click", function () {
        sendVote("up");
      });
    }
    if (downBtn) {
      downBtn.addEventListener("click", function () {
        sendVote("down");
      });
    }
  });
})();
