(() => {
  const base = window.SKETCH;
  const icon = (n) => n === "gun" ? window.icon("pause").replace(/<path d="[^"]*"/, `<path d="M3 9l9-4v8l-9-1zM12 6.5l3-1.500v9l-3-1.500M8 13l-3 8M8.500 13v8M9 13l4 8M18 5l3-2M18.500 9.500H22M18 14l3 2"`) : window.icon(n);
  const goals = (list, fold) => fold ? `<div class="goals fold white" data-f="plate" data-box="goals"><header><b>Goals</b><b class="num">${fold}</b>${icon("plus")}</header></div>`
    : `<div class="goals white" data-f="station" data-box="goals"><header><b>Goals</b>${icon("minus")}</header>${list.map(([t, n, ok]) => `<div class="g"><i class="${ok ? "ok" : ""}">${ok ? icon("check") : ""}</i><span>${t}</span><span class="num">${n}</span></div>`).join("")}</div>`;
  const tile = (ic, name, paint = "white", on) => `<button class="tile ${on ? "blue on" : paint}" data-f="plate">${icon(ic)}${name}</button>`;
  const MAPS = [["slope", "Steepness"], ["runs", "Pistes"], ["depth", "Depth"], ["quality", "Quality"], ["guests", "Guests"]];
  const left = (on) => `<nav class="bar2 l" data-box="build bar">${[["chair", "Lifts"], ["piste", "Pistes"], ["building", "Buildings"], ["gun", "Snow guns"]].map(([i, n]) => tile(i, n, "white", n === on)).join("")}<span class="gap"></span>${[["research", "Research"], ["funds", "Finance"], ["map", "Resort"]].map(([i, n]) => tile(i, n)).join("")}</nav>`;
  const right = () => `<nav class="bar2 r" data-box="map views">${MAPS.map(([i, n]) => tile(i, n, "yellow")).join("")}</nav>`;
  const MSG = [["chair", 3, "10:41", "Lift #4 has stopped", "", 1], ["quality", 2, "08:15", "Larch Meadow is icy", "", 1], ["building", 0, "13 Jan", "Ski school is built", "", 0]];
  const sign = (level, ic) => `<div class="tl"><span class="topic l${level}" data-f="${["ring", "ring", "diamond", "tri"][level]}">${icon(ic)}</span>${level === 3 ? `<em class="bang red" data-f="stop">!</em>` : ""}</div>`;
  const msgs = () => MSG.map(([ic, l, t, h]) => `<div class="pill white" data-f="plate">${sign(l, ic)}<div class="grow"><b>${h}</b></div><span class="small when2">${t}</span></div>`).join("");
  const problems = (n) => !n ? "" : `<button class="alarm" data-box="problem sign"><span class="tri white" data-f="tri" style="--rim:${n ? "var(--red)" : "var(--blue)"}">${n}</span><span class="txt white" data-f="plate">Problems</span></button>`;
  const NOW = [["Build a piste and open it", "1/1", 1], ["Test the lift and open it", "0/1", 0]];

  window.LAYOUT = {
    // The top edge: numbers left, time right. No sign that repeats the speed.
    hud: (html, screen) => {
      html = html.replace(/(<button class="disc white" data-f="ring">)1<\/button>/, `$1W</button>$11</button>`);
      html = html.replace(/<button class="alarm"[\s\S]*?<\/button>/, "").replace(/<nav class="post"[\s\S]*?<\/nav>/, `<nav class="post" style="visibility:hidden"></nav>`);
      if (screen === "l1") html = html.replace("Sat 14 Jan 1956", "Wed 1 Nov 1950").replace("Clear -6 °C, snow 84 cm", "Cloudy 3 °C, no snow").replace("Tomorrow 57 % wet, -13 to -2 °C", "Tomorrow dry, 0 to 7 °C").replace(/18,640<span class="trend">\+1,340 today<\/span>/, "10,000").replace(">742<", ">0<").replace(/<small>Rating 3.9 \/ 5<\/small><span class="stars"[\s\S]*?<\/span><\/button>/, `<small>Rating</small><b style="font-size:1.05rem;line-height:1.5">not rated yet</b></button>`);
      return html;
    },
  };
  window.SKETCH = (kit) => {
    const K = base(kit), old = kit.screens;
    Object.assign(K.screens, {
      l1: () => `<div class="tl2">${problems(0)}</div><div class="tr2">${goals([["Build a lift", "0/1", 0]])}</div>${left()}${right()}`,
      l2: () => `<div class="tl2">${problems(2)}${msgs()}</div><div class="tr2">${goals(NOW)}</div>${left()}${right()}`,
      l3: () => { const r = kit.D.build.rows; return `<div class="tl2">${problems(2)}</div><div class="tr2">${goals(NOW)}</div>
        <section class="panel board pop white" data-f="board" data-box="lift choice"><div class="head"><div class="title high blue" data-f="archtitle"><h1>Lifts</h1><span>Funds 18,640</span>${kit.close}</div></div><div class="body"><div class="pick3">${r.map((q) => `<button class="${q.cannot ? "cannot" : q.selected ? "blue" : "white"}" data-f="plate"><h2>${icon(q.icon)}${q.name}</h2><span class="small">${q.facts.replace(", ", "<br>")}</span><b class="num">${q.price}</b>${q.cannot ? `<span class="no small">${q.cannot}</span>` : `<span class="small">${q.rates}</span>`}</button>`).join("")}</div></div></section>${left("Lifts")}${right()}`; },
      l4: () => `<div class="tl2">${problems(2)}${msgs()}</div><div class="tr2">${goals(NOW, "1/2")}</div>${window.LIFTPANEL()}${left()}${right()}`,
      l5: () => `<div class="tl2">${problems(2)}${msgs()}</div><div class="tr2">${goals(NOW)}</div>
        <nav class="colb" data-box="build column">${[["map", "Resort"], ["funds", "Finance"], ["research", "Research"]].map(([i, n]) => `<button class="arm white" data-f="arm">${icon(i)}${n}</button>`).join("")}<button class="arm bigb blue" data-f="arm">${icon("build")}Build</button></nav>
        <nav class="colr" data-box="map views">${MAPS.map(([i, n]) => `<button class="arm yellow" data-f="calls2">${icon(i)}${n}</button>`).join("")}</nav>`,
      l0: () => [["left:20px;top:118px;width:470px;height:270px", "How is it going?", "Numbers on top,<br>problems and messages below"], ["right:20px;top:86px;width:430px;height:250px", "What is next?", "Time on top,<br>goals below"], ["left:20px;bottom:18px;width:760px;height:120px", "What do I do?", "Build, research, finance"], ["right:20px;bottom:18px;width:560px;height:120px", "What do I want to see?", "Map views"], ["left:600px;top:330px;width:720px;height:380px", "The mountain", "Stays free. A panel opens at the edge<br>it belongs to, never in the middle."]].map(([s, a, b]) => `<div class="zone" style="${s}"><b>${a}</b>${b}</div>`).join(""),
    });
    Object.assign(K.backs, { l0: "first", l1: "november", l2: "first", l3: "first", l4: "first", l5: "first" });
    return K;
  };
})();
