// Outlines the designs share. Every outline is a function of an inset, so a rim, a painted line
// or a carved groove follows the shape at any distance from its edge.
window.SHAPES = (() => {
  const n = (v) => Math.round(v * 100) / 100;
  // A polygon (clockwise on screen) moved inwards by `d`.
  function inset(points, d) {
    if (!d) return points;
    const count = points.length, lines = points.map((p, i) => {
      const q = points[(i + 1) % count], dx = q[0] - p[0], dy = q[1] - p[1], l = Math.hypot(dx, dy) || 1;
      return { x: p[0] - (dy / l) * d, y: p[1] + (dx / l) * d, dx, dy };
    });
    return lines.map((b, i) => {
      const a = lines[(i + count - 1) % count], cross = a.dx * b.dy - a.dy * b.dx;
      if (Math.abs(cross) < 1e-6) return [b.x, b.y];
      const t = ((b.x - a.x) * b.dy - (b.y - a.y) * b.dx) / cross;
      return [a.x + a.dx * t, a.y + a.dy * t];
    });
  }
  // The polygon with its corners rounded; `r` is one radius or one per corner.
  function poly(points, r = 0) {
    const count = points.length;
    return points.map((p, i) => {
      const a = points[(i + count - 1) % count], b = points[(i + 1) % count];
      const la = Math.hypot(a[0] - p[0], a[1] - p[1]), lb = Math.hypot(b[0] - p[0], b[1] - p[1]);
      const c = Math.min(Array.isArray(r) ? r[i] : r, la / 2, lb / 2);
      const s = [p[0] + ((a[0] - p[0]) / la) * c, p[1] + ((a[1] - p[1]) / la) * c], e = [p[0] + ((b[0] - p[0]) / lb) * c, p[1] + ((b[1] - p[1]) / lb) * c];
      return `${i ? "L" : "M"}${n(s[0])} ${n(s[1])}Q${n(p[0])} ${n(p[1])} ${n(e[0])} ${n(e[1])}`;
    }).join("") + "Z";
  }
  const rect = (w, h) => [[0, 0], [w, 0], [w, h], [0, h]];
  return {
    inset, poly,
    box: (w, h, r) => (i) => poly(inset(rect(w, h), i), Math.max(0, r - i)),
    // Corners bitten out in a quarter circle, as on station plates and brass plaques.
    notched: (w, h, r) => (i) => {
      const R = r + i, a = Math.sqrt(R * R - i * i), arc = `A${n(R)} ${n(R)} 0 0 0 `;
      return `M${n(a)} ${i}H${n(w - a)}${arc}${n(w - i)} ${n(a)}V${n(h - a)}${arc}${n(w - a)} ${n(h - i)}H${n(a)}${arc}${i} ${n(h - a)}V${n(a)}${arc}${n(a)} ${i}Z`;
    },
    arrow: (w, h, tip, r = 4) => (i) => poly(inset([[0, 0], [w - tip, 0], [w, h / 2], [w - tip, h], [0, h]], i), [r, r, 2, r, r]),
    arrowLeft: (w, h, tip, r = 4) => (i) => poly(inset([[tip, 0], [w, 0], [w, h], [tip, h], [0, h / 2]], i), [r, r, r, r, 2]),
    // A plate whose upper edge rises to an arch in the middle.
    arched: (w, h, rise, r = 4) => (i) => {
      const span = Math.min(w * 0.36, rise * 7), a = (w - span) / 2;
      return `M${i} ${n(rise + r + i)}Q${i} ${rise + i} ${n(r + i)} ${rise + i}H${n(a)}C${n(a + span * 0.16)} ${rise + i} ${n(a + span * 0.2)} ${i} ${n(w / 2)} ${i}S${n(w - a - span * 0.16)} ${rise + i} ${n(w - a)} ${rise + i}H${n(w - r - i)}Q${w - i} ${rise + i} ${w - i} ${n(rise + r + i)}V${n(h - r - i)}Q${w - i} ${h - i} ${n(w - r - i)} ${h - i}H${n(r + i)}Q${i} ${h - i} ${i} ${n(h - r - i)}Z`;
    },
    cut: (w, h, c, r = 1) => (i) => poly(inset([[c, 0], [w - c, 0], [w, c], [w, h - c], [w - c, h], [c, h], [0, h - c], [0, c]], i), r),
    triangle: (w, h, r = 6) => (i) => poly(inset([[w / 2, 0], [w, h], [0, h]], i), Math.max(1, r - i * 0.4)),
    diamond: (w, h, r = 4) => (i) => poly(inset([[w / 2, 0], [w, h / 2], [w / 2, h], [0, h / 2]], i), r),
    disc: (w, h) => (i) => `M${w / 2} ${i}A${n(w / 2 - i)} ${n(h / 2 - i)} 0 1 1 ${n(w / 2 - 0.01)} ${i}Z`,
  };
})();
