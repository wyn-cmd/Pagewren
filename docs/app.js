(function () {
  "use strict";

  // Site-wide light/dark theme
  const root = document.documentElement;
  const siteThemeToggle = document.getElementById("site-theme-toggle");
  const savedSiteTheme = localStorage.getItem("pagewren-site-theme");
  const prefersDark = window.matchMedia("(prefers-color-scheme: dark)").matches;

  function applySiteTheme(theme) {
    if (theme === "dark") {
      root.setAttribute("data-site-theme", "dark");
    } else {
      root.removeAttribute("data-site-theme");
    }
  }

  applySiteTheme(savedSiteTheme || (prefersDark ? "dark" : "light"));

  if (siteThemeToggle) {
    siteThemeToggle.addEventListener("click", () => {
      const next = root.getAttribute("data-site-theme") === "dark" ? "light" : "dark";
      applySiteTheme(next);
      localStorage.setItem("pagewren-site-theme", next);
    });
  }

  // Interactive reader preview
  const spreads = [
    {
      pages: [2, 3],
      left: `
        <h4>Chapter I</h4>
        <p class="first-para"><span class="hl-yellow">It is a truth universally acknowledged, that a single man in possession of a good fortune, must be in want of a wife.</span><button type="button" class="fn-ref" data-footnote="1" aria-label="Show footnote 1">[1]</button></p>
        <p>However little known the feelings or views of such a man may be on his first entering a neighbourhood, this truth is so well fixed in the minds of the surrounding families, that he is considered the rightful property of some one or other of their daughters.</p>
        <p>“My dear Mr. Bennet,” said his lady to him one day, “have you heard that <span class="hl-blue">Netherfield Park is let at last?</span>”</p>
      `,
      right: `
        <p class="first-para">Mr. Bennet replied that he had not.</p>
        <p>“But it is,” returned she; “for Mrs. Long has just been here, and she told me all about it.”</p>
        <p>Mr. Bennet made no answer.</p>
        <p>“Do you not want to know who has taken it?” cried his wife impatiently.</p>
        <p>“You want to tell me, and I have no objection to hearing it.”</p>
        <p>This was invitation enough.</p>
        <p>“Why, my dear, you must know, Mrs. Long says that Netherfield is taken by a young man of large fortune from the north of England; that he came down on Monday in a chaise and four to see the place.”</p>
      `,
    },
    {
      pages: [4, 5],
      left: `
        <h4>Chapter II</h4>
        <p class="first-para">Mr. Bennet was among the earliest of those who waited on Mr. Bingley. He had always intended to visit him, though to the last always assuring his wife that he should not go; and till the evening after the visit was paid she had no knowledge of it.</p>
        <p>It was then disclosed in the following manner. Observing his second daughter employed in trimming a hat, he suddenly addressed her with:</p>
        <p>“I hope Mr. Bingley will like it, Lizzy.”</p>
      `,
      right: `
        <p class="first-para">“We are not in a way to know what Mr. Bingley likes,” said her mother resentfully, “since we are not to visit.”</p>
        <p>“But you forget, mamma,” said Elizabeth, “that we shall meet him at the assemblies, and that Mrs. Long promised to introduce him.”</p>
        <p>“I do not believe Mrs. Long will do any such thing. She has two nieces of her own. She is a selfish, hypocritical woman, and I have no opinion of her.”</p>
        <p>“No more have I,” said Mr. Bennet; “and I am glad to find that you do not depend on her serving you.”</p>
      `,
    },
    {
      pages: [6, 7],
      left: `
        <h4>Chapter III</h4>
        <p class="first-para">Not all that Mrs. Bennet, however, with the assistance of her five daughters, could ask on the subject, was sufficient to draw from her husband any satisfactory description of Mr. Bingley.</p>
        <p>They attacked him in various ways: with barefaced questions, ingenious suppositions, and distant surmises; but he eluded the skill of them all, and they were at last obliged to accept the second-hand intelligence of their neighbour, Lady Lucas.</p>
      `,
      right: `
        <p class="first-para">Her report was highly favourable. Sir William had been delighted with him. He was quite young, wonderfully handsome, extremely agreeable, and, to crown the whole, he meant to be at the next assembly with a large party.</p>
        <p>Nothing could be more delightful! To be fond of dancing was a certain step towards falling in love; and very lively hopes of Mr. Bingley’s heart were entertained.</p>
      `,
    },
  ];

  const readerWindow = document.getElementById("reader-window");
  const viewport = document.getElementById("spread-viewport");
  const leftPage = document.getElementById("left-page");
  const rightPage = document.getElementById("right-page");
  const pageIndicator = document.getElementById("demo-page-indicator");
  const prevBtn = document.getElementById("demo-prev");
  const nextBtn = document.getElementById("demo-next");
  const sidebarBtn = document.getElementById("demo-sidebar-btn");
  const bookmarkBtn = document.getElementById("demo-bookmark-btn");
  const ribbon = document.getElementById("demo-ribbon");
  const footnotePopover = document.getElementById("footnote-popover");
  const footnoteClose = document.getElementById("footnote-close");

  let currentSpread = 0;
  const bookmarked = new Set([0]);

  function renderSpread(direction) {
    const spread = spreads[currentSpread];
    const layout = readerWindow.getAttribute("data-layout");

    if (direction) {
      viewport.classList.add(direction === "next" ? "turning-next" : "turning-prev");
      window.setTimeout(() => {
        updateSpreadContent(spread, layout);
        viewport.classList.remove("turning-next", "turning-prev");
      }, 130);
    } else {
      updateSpreadContent(spread, layout);
    }
  }

  function updateSpreadContent(spread, layout) {
    leftPage.innerHTML = spread.left;
    rightPage.innerHTML = spread.right;

    pageIndicator.textContent =
      layout === "spread"
        ? `${spread.pages[0]}–${spread.pages[1]} / 348`
        : `${spread.pages[0]} / 348`;

    prevBtn.disabled = currentSpread === 0;
    nextBtn.disabled = currentSpread === spreads.length - 1;

    const isBookmarked = bookmarked.has(currentSpread);
    bookmarkBtn.setAttribute("aria-pressed", String(isBookmarked));
    ribbon.classList.toggle("hidden", !isBookmarked);

    document.querySelectorAll(".toc-item[data-spread]").forEach((btn) => {
      btn.classList.toggle("active", Number(btn.dataset.spread) === currentSpread);
    });

    footnotePopover.hidden = true;

    leftPage.querySelectorAll(".fn-ref").forEach((btn) => {
      btn.addEventListener("click", (e) => {
        e.stopPropagation();
        footnotePopover.hidden = !footnotePopover.hidden;
      });
    });
  }

  if (prevBtn && nextBtn) {
    prevBtn.addEventListener("click", () => {
      if (currentSpread > 0) {
        currentSpread -= 1;
        renderSpread("prev");
      }
    });

    nextBtn.addEventListener("click", () => {
      if (currentSpread < spreads.length - 1) {
        currentSpread += 1;
        renderSpread("next");
      }
    });
  }

  if (sidebarBtn) {
    sidebarBtn.addEventListener("click", () => {
      const open = readerWindow.getAttribute("data-sidebar") === "open";
      readerWindow.setAttribute("data-sidebar", open ? "closed" : "open");
      sidebarBtn.setAttribute("aria-pressed", String(!open));
    });
  }

  if (bookmarkBtn) {
    bookmarkBtn.addEventListener("click", () => {
      if (bookmarked.has(currentSpread)) {
        bookmarked.delete(currentSpread);
      } else {
        bookmarked.add(currentSpread);
      }
      const isBookmarked = bookmarked.has(currentSpread);
      bookmarkBtn.setAttribute("aria-pressed", String(isBookmarked));
      ribbon.classList.toggle("hidden", !isBookmarked);
    });
  }

  if (footnoteClose) {
    footnoteClose.addEventListener("click", () => {
      footnotePopover.hidden = true;
    });
  }

  // Sidebar tabs (Contents / Notes)
  document.querySelectorAll(".sidebar-tab").forEach((tab) => {
    tab.addEventListener("click", () => {
      const target = tab.dataset.tab;
      document.querySelectorAll(".sidebar-tab").forEach((t) => {
        const active = t.dataset.tab === target;
        t.classList.toggle("active", active);
        t.setAttribute("aria-selected", String(active));
      });
      document.querySelectorAll(".sidebar-panel").forEach((p) => {
        p.classList.toggle("active", p.dataset.panel === target);
      });
    });
  });

  // TOC jump
  document.querySelectorAll(".toc-item[data-spread]").forEach((btn) => {
    btn.addEventListener("click", () => {
      const target = Number(btn.dataset.spread);
      if (target !== currentSpread) {
        const dir = target > currentSpread ? "next" : "prev";
        currentSpread = target;
        renderSpread(dir);
      }
    });
  });

  // Demo theme buttons
  document.querySelectorAll("[data-set-theme]").forEach((btn) => {
    btn.addEventListener("click", () => {
      const theme = btn.dataset.setTheme;
      readerWindow.setAttribute("data-theme", theme);
      document.querySelectorAll("[data-set-theme]").forEach((b) => {
        b.classList.toggle("active", b.dataset.setTheme === theme);
      });
    });
  });

  // Demo layout buttons
  document.querySelectorAll("[data-set-layout]").forEach((btn) => {
    btn.addEventListener("click", () => {
      const layout = btn.dataset.setLayout;
      readerWindow.setAttribute("data-layout", layout);
      document.querySelectorAll("[data-set-layout]").forEach((b) => {
        b.classList.toggle("active", b.dataset.setLayout === layout);
      });
      updateSpreadContent(spreads[currentSpread], layout);
    });
  });

  // Keyboard navigation when reader mockup is focused
  if (readerWindow) {
    readerWindow.addEventListener("keydown", (e) => {
      if (e.key === "ArrowRight" || e.key === " ") {
        if (currentSpread < spreads.length - 1) {
          e.preventDefault();
          currentSpread += 1;
          renderSpread("next");
        }
      } else if (e.key === "ArrowLeft") {
        if (currentSpread > 0) {
          e.preventDefault();
          currentSpread -= 1;
          renderSpread("prev");
        }
      } else if (e.key === "Escape" && !footnotePopover.hidden) {
        footnotePopover.hidden = true;
      }
    });
  }

  renderSpread();

  // Edition switcher (GTK4 / Cuttlefish)
  const editionGtk4 = document.getElementById("edition-gtk4");
  const editionCuttlefish = document.getElementById("edition-cuttlefish");
  document.querySelectorAll(".edition-btn").forEach((btn) => {
    btn.addEventListener("click", () => {
      const target = btn.dataset.edition;
      document.querySelectorAll(".edition-btn").forEach((b) => {
        const active = b.dataset.edition === target;
        b.classList.toggle("active", active);
        b.setAttribute("aria-pressed", String(active));
      });
      if (editionGtk4) editionGtk4.hidden = target !== "gtk4";
      if (editionCuttlefish) editionCuttlefish.hidden = target !== "cuttlefish";
    });
  });

  // Install tabs
  document.querySelectorAll(".install-tab").forEach((tab) => {
    tab.addEventListener("click", () => {
      const target = tab.dataset.install;
      document.querySelectorAll(".install-tab").forEach((t) => {
        const active = t.dataset.install === target;
        t.classList.toggle("active", active);
        t.setAttribute("aria-selected", String(active));
      });
      document.querySelectorAll(".install-panel").forEach((p) => {
        p.classList.toggle("active", p.dataset.installPanel === target);
      });
    });
  });

  // Dynamically populate latest release version and edition download links
  function setCodeBlock(elId, cmd) {
    const code = document.getElementById(elId);
    if (!code) return;
    code.textContent = cmd;
    const btn = code.closest(".code-block")?.querySelector(".copy-btn");
    if (btn) btn.dataset.copy = cmd;
  }

  fetch("https://api.github.com/repos/wyn-cmd/Pagewren/releases/latest", {
    headers: { Accept: "application/vnd.github+json" },
  })
    .then((r) => (r.ok ? r.json() : null))
    .then((rel) => {
      if (!rel || !rel.tag_name) return;
      const tag = rel.tag_name;
      const ver = tag.replace(/^v/, "");
      const assets = Array.isArray(rel.assets) ? rel.assets : [];
      const find = (prefix, suffix) =>
        assets.find((a) => a.name.startsWith(prefix) && a.name.endsWith(suffix));

      document.querySelectorAll(".version-badge").forEach((el) => {
        el.textContent = tag;
      });
      const dlBtn = document.getElementById("hero-download-btn");
      if (dlBtn) dlBtn.textContent = "Download " + tag;
      const footVer = document.getElementById("footer-version");
      if (footVer) footVer.textContent = "Pagewren " + tag;

      const gtkRpm = find("pagewren-" + ver + "-", ".x86_64.rpm");
      const gtkDeb = find("pagewren_" + ver + "-", "_amd64.deb");
      const gtkApp = find("Pagewren-" + ver + "-", "-x86_64.AppImage");
      if (gtkRpm) setCodeBlock("cmd-gtk-rpm", `curl -fLO ${gtkRpm.browser_download_url}\nsudo dnf install ./${gtkRpm.name}`);
      if (gtkDeb) setCodeBlock("cmd-gtk-deb", `curl -fLO ${gtkDeb.browser_download_url}\nsudo apt install ./${gtkDeb.name}`);
      if (gtkApp) setCodeBlock("cmd-gtk-appimage", `curl -fLO ${gtkApp.browser_download_url}\nchmod +x ${gtkApp.name}\n./${gtkApp.name}`);

      const cfRpm = find("pagewren-cuttlefish-" + ver + "-", ".x86_64.rpm");
      const cfDeb = find("pagewren-cuttlefish_" + ver + "-", "_amd64.deb");
      const cfApp = find("Pagewren-Cuttlefish-" + ver + "-", "-x86_64.AppImage");
      const cfStatus = document.getElementById("cuttlefish-pkg-status");
      const cfDownloads = document.getElementById("cuttlefish-downloads");
      if (cfRpm || cfDeb || cfApp) {
        if (cfStatus) cfStatus.textContent = "Prebuilt packages for " + tag + " are available below.";
        if (cfDownloads) cfDownloads.hidden = false;
        const lines = [];
        if (cfRpm) lines.push(`curl -fLO ${cfRpm.browser_download_url}\nsudo dnf install ./${cfRpm.name}`);
        if (cfDeb) lines.push(`curl -fLO ${cfDeb.browser_download_url}\nsudo apt install ./${cfDeb.name}`);
        if (cfApp) lines.push(`curl -fLO ${cfApp.browser_download_url}\nchmod +x ${cfApp.name}\n./${cfApp.name}`);
        setCodeBlock("cmd-cf-pkg", lines.join("\n\n"));
      }
    })
    .catch(() => {});

  // Copy buttons
  document.querySelectorAll(".copy-btn").forEach((btn) => {
    btn.addEventListener("click", async () => {
      const text = btn.dataset.copy;
      try {
        await navigator.clipboard.writeText(text);
        const orig = btn.textContent;
        btn.textContent = "Copied";
        window.setTimeout(() => {
          btn.textContent = orig;
        }, 1600);
      } catch {
        btn.textContent = "Failed";
      }
    });
  });
})();
