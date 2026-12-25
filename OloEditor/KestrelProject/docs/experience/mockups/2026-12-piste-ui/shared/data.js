// What the six screens show. The words are the game's own: HudFormat, FinanceText, LiftTool,
// GuestFlow and KestrelLifts on master, the rating, ski patrol and save pages from their branches
// (#1860, #1857, #2163). Prices, capacities and limits are the content files' values. The resort
// itself (one Saturday in January 1956) is made up so that every figure agrees with the others.
window.DATA = {
  date: "Sat 14 Jan 1956", time: "10:42", hour: 10, minute: 42,
  weather: { kind: "Clear", degrees: -6, snow: 84, tomorrow: "Tomorrow 57 % wet, -13 to -2 °C" },
  funds: "18,640", guests: "742", rating: 3.9,
  speed: 2,
  tools: [
    { id: "build", name: "Build", icon: "build" },
    { id: "research", name: "Research", icon: "research" }, { id: "map", name: "Map", icon: "map" },
  ],
  maps: [
    { id: "slope", name: "Steepness", icon: "slope" }, { id: "runs", name: "Pistes", icon: "runs" },
    { id: "depth", name: "Snow depth", icon: "depth" }, { id: "quality", name: "Snow quality", icon: "quality" },
    { id: "guests", name: "Guests", icon: "guests" },
    { id: "sun", name: "Sun", icon: "sun" }, { id: "where", name: "Where to build", icon: "where" },
  ],

  lift: {
    name: "Lift #3", type: "Single chairlift, built 1955",
    waiting: 112, wait: 15, limit: 10, atLimit: 76, riders: 458, rated: 480, onWay: 23, length: 612, rise: 187,
    skills: [["Beginners", 17, 15], ["Intermediates", 51, 46], ["Experts", 44, 39]],
    why: "At its limit of 480 an hour: 52 joined in the last 5 min, 38 boarded.",
    helps: "A second lift here, a type that carries more, or a run to another lift.",
    // Minutes of wait since the lifts opened at 08:30, every 12 minutes.
    history: [0, 1, 2, 2, 4, 5, 7, 9, 10, 12, 14, 15],
    states: [
      { id: "close", name: "Close", key: "Ctrl+L", icon: "stop", state: "can" },
      { id: "test", name: "Test", note: "Close first", icon: "test", state: "cannot" },
      { id: "open", name: "Open", note: "Open now", icon: "open", state: "now" },
    ],
  },

  build: {
    tabs: ["Lifts", "Pistes", "Buildings", "Built"],
    rows: [
      { id: "rope", name: "Rope tow", price: "2,000", rates: "+ 5/m + 50/tower", icon: "ropetow", facts: "600 an hour, slopes to 40 %" },
      { id: "tbar", name: "T-bar", price: "8,000", rates: "+ 20/m + 600/tower", icon: "tbar", facts: "900 an hour, slopes to 60 %", selected: true },
      { id: "chair", name: "Single chairlift", price: "20,000", rates: "+ 60/m + 1,500/tower", icon: "chair", facts: "480 an hour, slopes to 90 %", cannot: "Needs 20,000, funds 18,640" },
    ],
    bad: {
      title: "Too steep for a T-bar",
      why: "The ground is 71 % steep 148 m from the bottom station; a T-bar takes at most 60 %.", helps: "Choose flatter ground.",
      steep: 71, max: 60, at: 148,
      figures: [["Length", "286 m"], ["Rise", "104 m"], ["Capacity", "900/h"], ["Towers", "-"], ["Cost", "-"]],
    },
    good: {
      title: "Valid: click to build",
      steep: 48, max: 60, at: 148,
      figures: [["Length", "286 m"], ["Rise", "104 m"], ["Capacity", "900/h"], ["Towers", "5"], ["Clearance", "4.6 m"], ["Cost", "16,720"]],
    },
  },

  finance: {
    tabs: ["Results", "Guests and prices", "Loans"],
    headline: "January 1956 so far: running the resort made 18,760.",
    text: ["Ski passes brought 30,900 of the 35,080 income. The largest cost was wages, 9,240.",
      "You also paid 21,300 for building. That lowers cash now and profit slowly, as wear."],
    columns: ["This month", "Last month", "Season 1955/56"],
    lines: [
      ["Ski passes", "30,900", "41,250", "72,150"], ["Food and drink", "4,180", "5,020", "9,200"],
      ["Income", "35,080", "46,270", "81,350", "sum"],
      ["Wages", "-9,240", "-12,600", "-23,910"], ["Lift energy and upkeep", "-5,060", "-6,870", "-11,930"],
      ["Snowmaking and grooming", "-1,420", "-2,310", "-3,730"], ["Tests, research and other", "-600", "-1,500", "-17,800"],
      ["Result of running the resort", "18,760", "22,990", "23,980", "sum"],
      ["Interest on loans", "0", "-175", "-525"], ["Wear on what you built", "-1,120", "-2,480", "-5,310"],
      ["Profit or loss", "17,640", "20,335", "18,145", "sum"],
      ["Paid for building", "-21,300", "-6,450", "-87,420"], ["Borrowed less repaid", "0", "-500", "58,500"],
      ["Change in cash", "-2,540", "15,865", "-5,465", "sum"],
    ],
    income: 35080, costs: 16320, result: 18760,
    days: [2450, 740, 720, 790, 770, 1250, 2960, 2700, 790, 760, -640, 780, 1510, 3180],
    pass: { name: "Day pass", price: "5", usual: "The usual price", sold: "Sold today 689, 3,445" },
  },

  problems: [
    { level: 3, what: "Skier hurt on Larch Meadow", why: "Help arrives in 4 min. The injured waited for help.", helps: "Station the patrol nearer the runs.", where: "Larch Meadow" },
    { level: 3, what: "Lift #4 does not run", why: "No lift operator.", helps: "Raise the resort operator limit or restore automatic hiring.", where: "Lift #4" },
    { level: 2, what: "Lift #3: 112 waiting, 15 min", why: "At its limit of 480 an hour: 52 joined in the last 5 min, 38 boarded.", helps: "A second lift here, a type that carries more, or a run to another lift.", where: "Lift #3" },
    { level: 2, what: "Panorama is rated too easy", why: "Advertised Blue, assessed Red: guests expect an easier run.", helps: "Advertise it as Red.", where: "Panorama" },
    { level: 1, what: "Icy runs: 23 % of runs", why: "Skiers wore the snow down to ice.", helps: "Groom them overnight.", where: "2 runs" },
    { level: 1, what: "Went hungry: 18 % of guests", why: "No food where they pass.", helps: "Build a hut or restaurant where they pass.", where: "Map" },
  ],
  levels: ["", "Note", "Warning", "Serious"],

  save: {
    name: "Sandbox 4, 14 January 1956, 10:42",
    note: "A named save stays until you replace or delete it. F5 makes a quick save.",
    groups: [
      { resort: "Sandbox 4", saves: [
        { label: "Quick save, 22 Dec 2026, 13:00", detail: "14 January 1956, 10:40, 4 lifts", img: "line" },
        { label: "Before the Zürich lift – second try", detail: "Named save, 22 Dec 2026, 12:30", img: "offices" },
        { label: "Quick save, 22 Dec 2026, 11:00", detail: "2 January 1956, 14:05, 3 lifts", img: "slope" },
      ] },
      { resort: "First Descent lab 3", saves: [
        { label: "Quick save, 21 Dec 2026, 13:00", detail: "1 January 1950, 10:15", bad: "Cannot be loaded: Kestrel save version 12; this build loads 13", img: "strategy" },
      ] },
    ],
  },
};
