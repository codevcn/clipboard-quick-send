/*
 * Kinetic 404 page controller powered by self-hosted Anime.js v5.1.0.
 * - Keeps header mobile menu & floating pill behavior consistent with homepage.
 * - Populates missing route path safely via textContent (zero XSS).
 * - Animates the Dot Matrix "404" formation, detached center packet node,
 *   and broken transfer wire packet recoil on load and whenever clicked.
 * - Respects prefers-reduced-motion: reduce with crisp static artwork.
 */

import { animate, createTimeline, cubicBezier, set, spring, stagger } from "./vendor/anime.esm.min.js";

function initFloatingHeader() {
  const header = document.querySelector("[data-site-header]");
  if (!header) return;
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

function initMissingPathLabel() {
  const el = document.querySelector("[data-nf-path]");
  if (!el) return;
  const raw = window.location.pathname || "/";
  el.textContent = raw.length > 64 ? `${raw.slice(0, 61)}…` : raw;
}

function initDotMatrix404() {
  const stage = document.querySelector("[data-nf-stage]");
  const dots = [...document.querySelectorAll("[data-nf-matrix] .nf-dots circle")];
  const lostNode = document.querySelector("[data-nf-lost-node]");
  const packet = document.querySelector("[data-nf-packet]");
  const gap = document.querySelector("[data-nf-gap]");
  const wire = document.querySelector("[data-nf-wire]");
  const trigger = document.querySelector("[data-nf-trigger]");
  const staggerItems = [...document.querySelectorAll("[data-nf-stagger]")];

  if (!stage || dots.length === 0) return;

  const reduced = window.matchMedia("(prefers-reduced-motion: reduce)").matches;
  const easeOut = cubicBezier(0.22, 1, 0.36, 1);
  const popSpring = spring({ bounce: 0.36, duration: 560 });

  let loopAnim = null;
  let activeTl = null;

  function maxPacketTravel() {
    if (!wire || !gap || !packet) return 32;
    const wireRect = wire.getBoundingClientRect();
    const gapRect = gap.getBoundingClientRect();
    const targetRight = gapRect.left - wireRect.left - packet.offsetWidth * 0.55;
    return Math.max(8, targetRight);
  }

  function startPacketRecoilLoop() {
    if (loopAnim) {
      loopAnim.cancel();
      loopAnim = null;
    }
    if (!packet || !gap || reduced) return;
    const travel = maxPacketTravel();
    set(packet, { translateX: 0, translateY: -12, rotate: -3 });
    loopAnim = createTimeline({ loop: true, defaults: { ease: easeOut } })
      .add(packet, { translateX: [0, travel], rotate: [-3, 4], duration: 760 }, 0)
      .add(gap, { scale: [1, 1.24, 1], rotate: [0, 12, -8, 0], duration: 420 }, 690)
      .add(packet, { translateX: [travel, travel * 0.52, 0], rotate: [4, -6, -3], duration: 680, ease: popSpring }, 780)
      .add(packet, { opacity: 1, duration: 820 }, 1460);
  }

  function playMatrixFormation(includeCopy = false) {
    if (activeTl) {
      activeTl.cancel();
      activeTl = null;
    }
    if (reduced) {
      set(dots, { opacity: 1, scale: 1, translateX: 0, translateY: 0 });
      if (lostNode) set(lostNode, { opacity: 1, scale: 1, rotate: 0 });
      if (staggerItems.length) set(staggerItems, { opacity: 1, translateY: 0 });
      if (packet) set(packet, { translateX: maxPacketTravel() * 0.45, translateY: -12 });
      return;
    }

    const tl = createTimeline({
      defaults: { ease: easeOut },
      onComplete: () => {
        activeTl = null;
      },
    });
    activeTl = tl;

    // Gentle randomized scatter -> spring snap back into crisp "404" dot matrix
    dots.forEach((dot, i) => {
      const angle = ((i * 137.5) % 360) * (Math.PI / 180);
      const radius = 12 + (i % 5) * 6;
      const dx = Math.cos(angle) * radius;
      const dy = Math.sin(angle) * radius;
      tl.set(dot, { opacity: 0.25, scale: 0.35, translateX: dx, translateY: dy }, 0);
    });

    tl.add(
      dots,
      {
        opacity: 1,
        scale: 1,
        translateX: 0,
        translateY: 0,
        duration: 640,
        ease: popSpring,
        delay: stagger(14, { from: "center" }),
      },
      20
    );

    if (lostNode) {
      tl.add(
        lostNode,
        {
          opacity: [0, 1],
          scale: [0.4, 1],
          rotate: [-28, 12],
          duration: 680,
          ease: popSpring,
        },
        180
      );
    }

    if (includeCopy && staggerItems.length) {
      tl.add(
        staggerItems,
        {
          opacity: [0, 1],
          translateY: [14, 0],
          duration: 460,
          delay: stagger(65),
        },
        120
      );
    }
  }

  // Subtle ambient float on the detached "lost packet" square inside the teal 0
  if (!reduced && lostNode) {
    animate(lostNode, {
      translateY: [-3, 3],
      rotate: [8, 16],
      duration: 2100,
      alternate: true,
      loop: true,
      ease: "inOutSine",
    });
  }

  if (trigger) {
    trigger.addEventListener("click", () => {
      playMatrixFormation(false);
    });
  }

  playMatrixFormation(true);
  startPacketRecoilLoop();

  let resizeTimer = null;
  window.addEventListener(
    "resize",
    () => {
      window.clearTimeout(resizeTimer);
      resizeTimer = window.setTimeout(() => {
        if (!reduced) startPacketRecoilLoop();
      }, 150);
    },
    { passive: true }
  );
}

document.documentElement.classList.add("js-ready");
initFloatingHeader();
initMobileMenu();
initMissingPathLabel();
initDotMatrix404();
