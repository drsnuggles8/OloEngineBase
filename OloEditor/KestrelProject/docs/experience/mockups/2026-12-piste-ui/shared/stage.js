// The page around a design: picks the screen, the text size and the window size, draws the frames
// behind the elements and scales the picture into the browser window.
//
//   design.html#screen=lift&text=200&size=720&shot=1
//
// Text sizes are rem and follow the player's text size; everything else is px and does not. Frames
// are drawn for the size an element ended up with, so a panel that grew for large text gets a
// larger sign, board or sheet and not a stretched picture.
(() => {
  const SCREENS = [["normal", "Normal view"], ["lift", "A lift and its queue"], ["build", "Build"], ["finance", "Finance"], ["problems", "Problems"], ["save", "Save and load"], ["states", "Button states"]];
  const PAGES = [["enamel-signs.html", "1 Enamel signs"], ["wood-and-brass.html", "2 Wood and brass"], ["map-and-notebook.html", "3 Map and notebook"]];
  const SIZES = { 1080: { w: 1920, h: 1080, scale: 1, text: 1 }, 720: { w: 1280, h: 720, scale: 0.75, text: 1.1 } };
  const state = { screen: "normal", text: 100, size: 1080, shot: false, valid: false };
  const $ = (s, r = document) => r.querySelector(s), $$ = (s, r = document) => [...r.querySelectorAll(s)];

  function read() {
    const q = new URLSearchParams(location.hash.slice(1));
    state.screen = q.get("screen") || "normal";
    state.text = +(q.get("text") || 100);
    state.size = +(q.get("size") || 1080);
    state.shot = q.has("shot");
    state.valid = q.has("valid");
  }
  function link(change) {
    const s = { ...state, ...change };
    return `#screen=${s.screen}&text=${s.text}&size=${s.size}${s.valid ? "&valid=1" : ""}`;
  }

  // A panel whose middle does not fit says so, and scrolls on when the hint is clicked.
  function hints() {
    for (const body of $$(".panel > .body")) {
      body.parentElement.querySelector(":scope > .more")?.remove();
      const long = body.scrollHeight > body.clientHeight + 4;
      body.classList.toggle("long", long);
      if (!long) continue;
      body.insertAdjacentHTML("afterend", `<button class="more">${window.DESIGN.more}</button>`);
      body.nextElementSibling.onclick = () => body.scrollBy({ top: body.clientHeight * 0.8, behavior: "smooth" });
    }
  }

  function frames() {
    hints();
    for (const el of $$("[data-f]")) {
      el.querySelector(":scope > svg.fr")?.remove();
      const w = el.offsetWidth, h = el.offsetHeight, draw = window.DESIGN.frames[el.dataset.f];
      if (!w || !h || !draw) continue;
      el.insertAdjacentHTML("afterbegin", `<svg class="fr" width="${w}" height="${h}" viewBox="0 0 ${w} ${h}" aria-hidden="true">${draw(w, h, el)}</svg>`);
    }
    window.DESIGN.after?.(state);
    // A map sign under a panel is not half shown.
    const panels = $$(".panel").map((p) => p.getBoundingClientRect());
    for (const m of $$(".mark")) {
      const r = m.getBoundingClientRect();
      m.style.visibility = panels.some((p) => r.right > p.left && r.left < p.right && r.bottom > p.top && r.top < p.bottom) ? "hidden" : "";
    }
  }

  function fit() {
    const size = SIZES[state.size], bar = state.shot ? 0 : 58;
    const window_ = Math.min(innerWidth / size.w, (innerHeight - bar) / size.h);
    const k = state.shot ? 1 : window_;
    const stage = $("#stage");
    stage.style.transform = `scale(${k * size.scale})`;
    const box = $("#box");
    box.style.width = `${size.w * k}px`;
    box.style.height = `${size.h * k}px`;
  }

  function draw() {
    read();
    const size = SIZES[state.size];
    document.documentElement.style.fontSize = `${16 * size.text * (state.text / 100)}px`;
    document.body.className = `s-${state.screen} t-${state.text} z-${state.size}${state.shot ? " shot" : ""}`;
    const stage = $("#stage");
    stage.style.width = `${size.w / size.scale}px`;
    stage.style.height = `${size.h / size.scale}px`;
    stage.innerHTML = window.DESIGN.render(state);
    $("#bar").innerHTML = state.shot ? "" :
      `<div>${PAGES.map(([f, n]) => `<a href="${f}${link({})}" class="${location.pathname.endsWith(f) ? "on" : ""}">${n}</a>`).join("")}</div>` +
      `<div>${SCREENS.map(([id, n]) => `<a href="${link({ screen: id })}" class="${state.screen === id ? "on" : ""}">${n}</a>`).join("")}</div>` +
      `<div>${[100, 200].map((t) => `<a href="${link({ text: t })}" class="${state.text === t ? "on" : ""}">Text ${t} %</a>`).join("")}` +
      `${[1080, 720].map((z) => `<a href="${link({ size: z })}" class="${state.size === z ? "on" : ""}">${SIZES[z].w} x ${z}</a>`).join("")}</div>`;
    fit();
    document.fonts.ready.then(() => { frames(); document.body.dataset.ready = "1"; });
  }

  document.addEventListener("DOMContentLoaded", () => {
    document.body.innerHTML = `<div id="box"><div id="stage"></div></div><nav id="bar"></nav>`;
    addEventListener("hashchange", draw);
    addEventListener("resize", fit);
    // A design moved something after measuring it: its frames are drawn again for the new sizes.
    addEventListener("frames", frames);
    // The panels answer: a screen's own buttons lead to the other screens.
    document.addEventListener("click", (e) => {
      const to = e.target.closest("[data-go]");
      if (to) location.hash = link({ screen: to.dataset.go });
    });
    Promise.all((window.DESIGN.fonts || []).map((f) => document.fonts.load(f))).then(draw);
  });
  window.SHOT = { SCREENS };
})();
