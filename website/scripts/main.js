/*
 * Entry point: dispatch mobile menu, interactive Dot Matrix "Gửi thử" demo,
 * zero-shift screenshot switchers, motion reveals, and live release manifest.
 * Zero hardcoded color palettes: SVG artwork reads brand tokens directly from tokens.css.
 */

import { initFlowDemo } from "./flow-demo.js";
import { initManifest } from "./manifest.js";
import { initMotion } from "./motion.js";

function initFloatingHeader() {
  const header = document.querySelector("[data-site-header]");
  if (!header) return;

  // Dual-threshold hysteresis prevents jitter around the scroll boundary
  const ENTER_SCROLL_Y = 56;
  const EXIT_SCROLL_Y = 16;
  let isFloating = header.classList.contains("is-scrolled");
  let ticking = false;

  function applyState() {
    ticking = false;
    const y = window.scrollY || window.pageYOffset || 0;
    if (!isFloating && y >= ENTER_SCROLL_Y) {
      isFloating = true;
      header.classList.add("is-scrolled");
    } else if (isFloating && y <= EXIT_SCROLL_Y) {
      isFloating = false;
      header.classList.remove("is-scrolled");
    }
  }

  function onScroll() {
    if (!ticking) {
      ticking = true;
      window.requestAnimationFrame(applyState);
    }
  }

  applyState();
  window.addEventListener("scroll", onScroll, { passive: true });
  window.addEventListener("resize", onScroll, { passive: true });
}

function initMobileMenu() {
  const toggle = document.querySelector("[data-nav-toggle]");
  const links = document.querySelector("[data-nav-links]");
  if (!toggle || !links) return;

  function setOpen(open) {
    links.classList.toggle("is-open", open);
    toggle.setAttribute("aria-expanded", String(open));
  }

  toggle.addEventListener("click", () => {
    setOpen(!links.classList.contains("is-open"));
  });

  links.querySelectorAll("a").forEach((a) => {
    a.addEventListener("click", () => setOpen(false));
  });

  document.addEventListener("keydown", (ev) => {
    if (ev.key === "Escape" && links.classList.contains("is-open")) {
      setOpen(false);
      toggle.focus();
    }
  });

  document.addEventListener("click", (ev) => {
    if (
      links.classList.contains("is-open") &&
      !links.contains(ev.target) &&
      !toggle.contains(ev.target)
    ) {
      setOpen(false);
    }
  });
}

function initScreenshotSwitchers() {
  const preloadedImages = new Map();

  function preloadScreenshot(src) {
    if (!src || preloadedImages.has(src)) return;
    const pre = new Image();
    pre.decoding = "async";
    pre.src = src;
    if (typeof pre.decode === "function") {
      pre.decode().catch(() => {
        // Keep browser cache warm even if decode rejects on offline/test fixtures
      });
    }
    preloadedImages.set(src, pre);
  }

  document.querySelectorAll("[data-shot-switcher]").forEach((group) => {
    const targetId = group.getAttribute("data-shot-switcher");
    const img = document.getElementById(targetId);
    const caption = document.querySelector(`[data-shot-caption="${targetId}"]`);
    if (!img) return;

    const buttons = group.querySelectorAll("button[data-shot-src]");
    buttons.forEach((btn) => {
      preloadScreenshot(btn.getAttribute("data-shot-src"));
    });

    buttons.forEach((btn) => {
      btn.addEventListener("click", () => {
        const src = btn.getAttribute("data-shot-src");
        const alt = btn.getAttribute("data-shot-alt") || "";
        const w = btn.getAttribute("data-shot-w");
        const h = btn.getAttribute("data-shot-h");
        const cap = btn.getAttribute("data-shot-text") || "";

        if (src) {
          preloadScreenshot(src);
          img.setAttribute("src", src);
        }
        img.setAttribute("alt", alt);
        if (w) img.setAttribute("width", w);
        if (h) img.setAttribute("height", h);
        if (caption) caption.textContent = cap;

        buttons.forEach((b) => {
          b.setAttribute("aria-pressed", String(b === btn));
        });
      });
    });
  });
}

function initScrollControls() {
  const NEAR_TARGET_OFFSET_PX = 70;
  const EDGE_THRESHOLD_PX = 8;
  let pendingRaf = null;

  function maxScrollY() {
    return Math.max(0, document.documentElement.scrollHeight - window.innerHeight);
  }

  function scrollWithSnapApproach(rawDestY) {
    if (pendingRaf !== null) {
      window.cancelAnimationFrame(pendingRaf);
      pendingRaf = null;
    }

    const maxY = maxScrollY();
    const destY = Math.max(0, Math.min(maxY, rawDestY));
    const currentY = window.scrollY || window.pageYOffset || 0;
    const distance = Math.abs(destY - currentY);
    if (distance <= 1) return;

    const reduced = window.matchMedia("(prefers-reduced-motion: reduce)").matches;
    if (reduced) {
      window.scrollTo({ top: destY, behavior: "auto" });
      return;
    }

    if (distance > NEAR_TARGET_OFFSET_PX) {
      // Phase 1: instant jump to 70px away from destination
      const movingDown = destY > currentY;
      const approachY = movingDown
        ? Math.max(currentY, destY - NEAR_TARGET_OFFSET_PX)
        : Math.min(currentY, destY + NEAR_TARGET_OFFSET_PX);
      window.scrollTo({ top: approachY, behavior: "instant" });
      // Phase 2: smooth settle for the final 70px on the next painted frame
      pendingRaf = window.requestAnimationFrame(() => {
        pendingRaf = window.requestAnimationFrame(() => {
          pendingRaf = null;
          window.scrollTo({ top: destY, behavior: "smooth" });
        });
      });
    } else {
      window.scrollTo({ top: destY, behavior: "smooth" });
    }
  }

  // Share the exact same snap-approach scroll behavior with every in-page anchor link (except skip-link)
  document.querySelectorAll('a[href^="#"]:not(.skip-link)').forEach((link) => {
    link.addEventListener("click", (ev) => {
      if (ev.defaultPrevented || ev.button !== 0 || ev.metaKey || ev.ctrlKey || ev.shiftKey || ev.altKey) {
        return;
      }
      const hash = link.getAttribute("href");
      if (!hash || hash.length < 2) return;
      const target = document.getElementById(hash.slice(1));
      if (!target) return;
      ev.preventDefault();
      if (hash === "#opening") {
        scrollWithSnapApproach(0);
        return;
      }
      const scrollMarginTop = parseFloat(getComputedStyle(target).scrollMarginBlockStart) || 0;
      const destY = target.getBoundingClientRect().top + window.scrollY - scrollMarginTop;
      scrollWithSnapApproach(destY);
    });
  });

  const root = document.querySelector("[data-scroll-controls]");
  if (!root) return;

  const topBtn = root.querySelector('[data-scroll-to="top"]');
  const bottomBtn = root.querySelector('[data-scroll-to="bottom"]');
  let ticking = false;

  function updateButtonStates() {
    ticking = false;
    const y = window.scrollY || window.pageYOffset || 0;
    const maxY = maxScrollY();
    if (topBtn) {
      topBtn.setAttribute("aria-disabled", String(y <= EDGE_THRESHOLD_PX));
    }
    if (bottomBtn) {
      bottomBtn.setAttribute("aria-disabled", String(y >= maxY - EDGE_THRESHOLD_PX));
    }
  }

  function scheduleStateUpdate() {
    if (!ticking) {
      ticking = true;
      window.requestAnimationFrame(updateButtonStates);
    }
  }

  if (topBtn) {
    topBtn.addEventListener("click", () => {
      if (topBtn.getAttribute("aria-disabled") === "true") return;
      scrollWithSnapApproach(0);
    });
  }
  if (bottomBtn) {
    bottomBtn.addEventListener("click", () => {
      if (bottomBtn.getAttribute("aria-disabled") === "true") return;
      scrollWithSnapApproach(maxScrollY());
    });
  }

  updateButtonStates();
  window.addEventListener("scroll", scheduleStateUpdate, { passive: true });
  window.addEventListener("resize", scheduleStateUpdate, { passive: true });
}

document.documentElement.classList.add("js-ready");
initFloatingHeader();
initMobileMenu();
initScrollControls();
initFlowDemo();
initScreenshotSwitchers();
initMotion();
initManifest();
