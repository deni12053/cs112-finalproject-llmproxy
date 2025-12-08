(function () {
  window.addEventListener("DOMContentLoaded", function () {
    const data = window.CS112_SUMMARY_DATA || null;
    if (!data || !data.summary) return;

    const summaryEl = document.getElementById("cs112-summary-text");
    const factEl = document.getElementById("cs112-factcheck-text");

    if (!summaryEl || !factEl) return;

    function parseLLMSummary(markdown) {
      let summaryItems = [];
      let factItems = [];
      let mode = null;

      markdown.split("\n").forEach(line => {
        const l = line.trim();

        if (l.startsWith("### Summary")) {
          mode = "summary";
          return;
        }
        if (l.startsWith("### Fact-check")) {
          mode = "fact";
          return;
        }
        if (l.startsWith("- ")) {
          if (mode === "summary") summaryItems.push(l.slice(2));
          if (mode === "fact") factItems.push(l.slice(2));
        }
      });

      return { summaryItems, factItems };
    }

    function renderList(items) {
      if (!items.length) return "<em>No information available.</em>";
      return (
        "<ul>" +
        items.map(i => `<li>${i}</li>`).join("") +
        "</ul>"
      );
    }

    const parsed = parseLLMSummary(data.summary);

    summaryEl.innerHTML = renderList(parsed.summaryItems);
    factEl.innerHTML = renderList(parsed.factItems);
  });
})();
