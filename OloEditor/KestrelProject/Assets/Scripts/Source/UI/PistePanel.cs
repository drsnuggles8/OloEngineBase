using System;
using System.Collections.Generic;
using OloEngine;

namespace Kestrel.UI
{
    /// <summary>Everything the panel shows of a selected piste.</summary>
    internal sealed class PisteView
    {
        public IBuildingView Row;
        public IReadOnlyList<ResortProblem> About;
        public PisteSurface Surface;
        public PisteShape Shape;
        public PisteService? Service;
        public PatrolView Patrol;
        public ulong? Now; // the clock's second
        public string Demolish; // or the undo that gives the money back
    }

    /// <summary>What was pressed in the panel.</summary>
    internal enum PisteAction
    {
        None,
        Open,
        Close,
        Edit,
        Remove
    }

    /// <summary>The panel of a selected piste (#2288): whether guests can ski on it and why not, then today's snow,
    /// surface and work, or its facts. It stands in the frame of the selection's panel (KestrelHud).</summary>
    internal sealed class PistePanel
    {
        private const int Tiles = 6, Surfaces = 5, Orders = 2;

        private readonly WidgetVisibility m_Visibility;
        private readonly List<Entity> m_All = new List<Entity>();
        private readonly HashSet<ulong> m_Used = new HashSet<ulong>();
        private readonly Func<string, Entity> m_Find;

        private readonly Entity m_Sign, m_Toggle, m_SnowBar, m_SnowFill, m_Tip, m_SurfaceBar, m_Swatch, m_Edit, m_Demolish, m_TabRule, m_Base, m_Steep;
        private readonly UIImageComponent m_SignIcon;
        private readonly UITextComponent m_State, m_Why, m_ToggleLabel, m_SnowHas, m_SnowNeeds, m_TipText, m_SurfaceTitle, m_SurfaceNote, m_DifficultyTitle, m_Difficulty,
                                         m_DifficultyNote, m_SteepText, m_TopText, m_BottomText, m_EditLabel, m_DemolishLabel;
        private readonly Entity[] m_Tabs = new Entity[2], m_Rules = new Entity[2], m_Tile = new Entity[Tiles], m_Part = new Entity[Surfaces], m_Key = new Entity[Surfaces];
        private readonly UITextComponent[] m_TabLabels = new UITextComponent[2], m_TileCaption = new UITextComponent[Tiles], m_TileValue = new UITextComponent[Tiles], m_TileNote = new UITextComponent[Tiles],
                                           m_Share = new UITextComponent[Surfaces], m_KeyName = new UITextComponent[Surfaces], m_OrderName = new UITextComponent[Orders], m_OrderNote = new UITextComponent[Orders];
        private readonly UIImageComponent[] m_OrderIcon = new UIImageComponent[Orders];
        private readonly SwitchControl[] m_Switch = new SwitchControl[Orders];
        private readonly CheckControl[] m_First = new CheckControl[Orders];
        private readonly CrewRow m_Crew;
        private readonly PisteHoursBar m_Hours; // #2294
        private readonly Entity[] m_Column = new Entity[PisteShape.Points - 1], m_Stroke = new Entity[PisteShape.Points - 1];
        private readonly ButtonClick m_ToggleClick, m_EditClick, m_DemolishClick;
        private readonly ButtonClick[] m_TabClicks = new ButtonClick[2];
        private bool m_Shown;
        private PisteView m_View;

        /// <summary>0 today, 1 its facts.</summary>
        public int Tab { get; set; }
        public bool IsShown => m_Shown;
        /// <summary>It has to be laid out again though nothing in the resort changed: its hours are being set.</summary>
        public bool IsChanging => m_Shown && m_Hours.IsChanging;
        /// <summary>The piste whose buttons these are, or 0.</summary>
        public ulong PisteId => m_View?.Row.Id ?? 0;

        // The snow of each surface as it is drawn, light to dark; the last is the ground.
        private static readonly Vector4[] s_Snow =
        {
            new Vector4(0.81f, 0.89f, 0.97f, 1), new Vector4(0.56f, 0.66f, 0.79f, 1), new Vector4(0.18f, 0.50f, 0.61f, 1), new Vector4(0.42f, 0.47f, 0.71f, 1), new Vector4(0.45f, 0.38f, 0.27f, 1)
        };

        public PistePanel(Func<string, Entity> find, WidgetVisibility visibility)
        {
            m_Visibility = visibility;
            m_Find = find;
            Entity Part(string name)
            {
                Entity entity = find("Piste " + name);
                if (entity != null)
                    m_All.Add(entity);
                return entity;
            }
            UITextComponent Text(string name) => Part(name)?.GetComponent<UITextComponent>();
            m_Sign = Part("Sign");
            m_SignIcon = Part("Sign Icon")?.GetComponent<UIImageComponent>();
            m_State = Text("State");
            m_Why = Text("Why");
            m_Toggle = Part("Toggle");
            m_ToggleLabel = Text("Toggle Label");
            m_SnowBar = Part("Snow Bar");
            m_SnowFill = Part("Snow Fill");
            m_SnowHas = Text("Snow Has");
            m_SnowNeeds = Text("Snow Needs");
            m_Tip = Part("Tip");
            m_TipText = Text("Tip Text");
            m_TabRule = Part("Tab Rule");
            m_SurfaceTitle = Text("Surface Title");
            m_SurfaceNote = Text("Surface Note");
            m_SurfaceBar = Part("Surface Bar");
            m_DifficultyTitle = Text("Difficulty Title");
            m_Swatch = Part("Difficulty Swatch");
            m_Difficulty = Text("Difficulty");
            m_DifficultyNote = Text("Difficulty Note");
            m_Base = Part("Profile Base");
            m_Steep = Part("Profile Steep");
            m_SteepText = Text("Profile Steep Text");
            m_TopText = Text("Profile Top");
            m_BottomText = Text("Profile Bottom");
            m_Edit = Part("Edit");
            m_EditLabel = Text("Edit Label");
            m_Demolish = Part("Demolish");
            m_DemolishLabel = Text("Demolish Label");
            for (int i = 0; i < 2; ++i)
            {
                m_Tabs[i] = Part($"Tab {i}");
                m_TabLabels[i] = Text($"Tab Label {i}");
                m_TabClicks[i] = new ButtonClick(m_Tabs[i]);
                m_Rules[i] = Part($"Rule {i}");
            }
            for (int i = 0; i < Tiles; ++i)
            {
                m_Tile[i] = Part($"Tile {i}");
                m_TileCaption[i] = Text($"Tile Caption {i}");
                m_TileValue[i] = Text($"Tile Value {i}");
                m_TileNote[i] = Text($"Tile Note {i}");
            }
            for (int i = 0; i < Surfaces; ++i)
            {
                m_Part[i] = Part($"Surface Part {i}");
                m_Share[i] = Text($"Surface Share {i}");
                m_Key[i] = Part($"Surface Key {i}");
                m_KeyName[i] = Text($"Surface Name {i}");
            }
            for (int i = 0; i < Orders; ++i)
            {
                m_OrderIcon[i] = Part($"Order Icon {i}")?.GetComponent<UIImageComponent>();
                m_OrderName[i] = Text($"Order Name {i}");
                m_OrderNote[i] = Text($"Order Note {i}");
                m_Switch[i] = new SwitchControl(find, visibility, $"Piste Order Switch {i}");
                m_First[i] = new CheckControl(find, visibility, $"Piste Order First {i}");
            }
            m_Crew = new CrewRow(find, visibility, "Piste Crew");
            m_Hours = new PisteHoursBar(Part);
            for (int i = 0; i < m_Column.Length; ++i)
            {
                m_Column[i] = Part($"Profile Column {i}");
                m_Stroke[i] = Part($"Profile Stroke {i}");
            }
            m_ToggleClick = new ButtonClick(m_Toggle);
            m_EditClick = new ButtonClick(m_Edit);
            m_DemolishClick = new ButtonClick(m_Demolish);
            SetText(m_TabLabels[0], "Today");
            SetText(m_TabLabels[1], "Facts");
            SetText(m_SurfaceTitle, "Surface");
            SetText(m_DifficultyTitle, "Difficulty on the signs");
            SetText(m_OrderName[0], "Groom every night");
            SetText(m_OrderName[1], "Patrol checks it first");
            m_Shown = true;
            Hide();
        }

        public void Hide()
        {
            if (!m_Shown)
                return;
            m_Shown = false;
            m_View = null;
            foreach (Entity part in m_All)
                m_Visibility.SetShown(part, false);
            for (int i = 0; i < Orders; ++i)
            {
                m_Switch[i].Show(false);
                m_First[i].Show(false);
            }
            m_Crew.Show(false);
        }

        public void ApplyStyle()
        {
            KestrelChrome.Title(m_State);
            foreach (UITextComponent text in new[] { m_Why, m_SnowHas, m_SnowNeeds, m_SurfaceNote, m_DifficultyNote, m_SteepText, m_TopText, m_BottomText })
                KestrelChrome.Small(text, muted: false);
            foreach (UITextComponent text in new[] { m_ToggleLabel, m_SurfaceTitle, m_DifficultyTitle, m_Difficulty, m_EditLabel, m_DemolishLabel })
                KestrelChrome.Strong(text);
            foreach (Entity button in new[] { m_Toggle, m_Edit, m_Demolish })
                KestrelChrome.Control(button?.GetComponent<UIButtonComponent>());
            var demolish = m_Demolish?.GetComponent<UIButtonComponent>();
            if (demolish != null)
                demolish.BorderColor = KestrelStyle.StateClosed;
            if (m_DemolishLabel != null)
                m_DemolishLabel.Color = KestrelChrome.InkOver(KestrelStyle.StateClosedText, demolish?.NormalColor ?? KestrelStyle.SurfaceRaised);
            foreach (Entity rule in new[] { m_Rules[0], m_Rules[1], m_TabRule })
                KestrelChrome.Rule(rule?.GetComponent<UIPanelComponent>());
            for (int i = 0; i < Tiles; ++i)
            {
                KestrelChrome.Inset(m_Tile[i]?.GetComponent<UIPanelComponent>());
                KestrelChrome.Small(m_TileCaption[i]);
                KestrelChrome.Value(m_TileValue[i]);
                KestrelChrome.Small(m_TileNote[i]);
            }
            Vector4 dark = new Vector4(0.07f, 0.09f, 0.11f, 1);
            KestrelChrome.Bar(m_SnowBar?.GetComponent<UIPanelComponent>(), KestrelStyle.SurfaceInset, KestrelStyle.BorderStrong);
            KestrelChrome.Bar(m_SnowFill?.GetComponent<UIPanelComponent>(), new Vector4(0.37f, 0.60f, 0.84f, 1), Vector4.Zero);
            KestrelChrome.Bar(m_SurfaceBar?.GetComponent<UIPanelComponent>(), dark, Vector4.Zero);
            for (int i = 0; i < Surfaces; ++i)
            {
                KestrelChrome.Bar(m_Part[i]?.GetComponent<UIPanelComponent>(), s_Snow[i], Vector4.Zero);
                KestrelChrome.Bar(m_Key[i]?.GetComponent<UIPanelComponent>(), s_Snow[i], dark);
                KestrelChrome.Small(m_Share[i], muted: false);
                if (m_Share[i] != null)
                    m_Share[i].Color = KestrelStyle.ContrastInkOn(s_Snow[i]);
                KestrelChrome.Small(m_KeyName[i], muted: false);
            }
            for (int i = 0; i < Orders; ++i)
            {
                KestrelChrome.Icon(m_OrderIcon[i], i == 0 ? "groom" : "cross", KestrelChrome.AccentInk);
                KestrelChrome.Strong(m_OrderName[i]);
                KestrelChrome.Small(m_OrderNote[i]);
                m_First[i].ApplyStyle();
            }
            m_Crew.ApplyStyle();
            m_Hours.ApplyStyle();
            KestrelChrome.Tip(m_Tip?.GetComponent<UIPanelComponent>(), m_TipText);
            Vector4 line = KestrelChrome.AccentInk;
            foreach (Entity column in m_Column)
                KestrelChrome.Bar(column?.GetComponent<UIPanelComponent>(), new Vector4(line.X, line.Y, line.Z, 0.18f), Vector4.Zero);
            foreach (Entity stroke in m_Stroke)
                KestrelChrome.Stroke(stroke?.GetComponent<UIPanelComponent>(), line, 4);
            KestrelChrome.Stroke(m_Steep?.GetComponent<UIPanelComponent>(), KestrelStyle.Tone(BadgeTone.Caution), 9);
            KestrelChrome.Bar(m_Base?.GetComponent<UIPanelComponent>(), KestrelStyle.TextMuted, Vector4.Zero);
        }

        /// <summary>Once per frame: the clicks. Grooming and the patrol are ordered here.</summary>
        public PisteAction Update(ConstructionView construction)
        {
            bool toggle = m_ToggleClick.Poll(), edit = m_EditClick.Poll(), demolish = m_DemolishClick.Poll();
            int? tab = null;
            for (int i = 0; i < 2; ++i)
                if (m_TabClicks[i].Poll())
                    tab = i;
            bool groom = m_Switch[0].Poll(), check = m_Switch[1].Poll(), groomFirst = m_First[0].Poll(), checkFirst = m_First[1].Poll();
            CrewStep crew = m_Crew.Poll();
            m_Hours.Update(m_Shown && Tab == 0);
            if (!m_Shown || m_View == null)
                return PisteAction.None;
            if (tab.HasValue)
                Tab = tab.Value;
            ulong id = m_View.Row.Id;
            if ((groom || groomFirst) && m_View.Service is PisteService service)
                construction.Snow.SetGrooming(id, groom ? service.IsGroomed ? PisteService.Order.Natural : PisteService.Order.Normal
                                                        : service.Grooming == PisteService.Order.First ? PisteService.Order.Normal : PisteService.Order.First);
            if ((check || checkFirst) && m_View.Patrol?.OrderOf(id) is PatrolView.Order order)
                m_View.Patrol.SetOrder(id, check ? order == PatrolView.Order.Waived ? PatrolView.Order.Normal : PatrolView.Order.Waived
                                                 : order == PatrolView.Order.First ? PatrolView.Order.Normal : PatrolView.Order.First);
            if (crew != CrewStep.None)
                m_View.Patrol?.SetCrew(crew);
            if (toggle)
                return m_View.Row.Lifecycle == BuildingLifecycle.Open ? PisteAction.Close : PisteAction.Open;
            return edit ? PisteAction.Edit : demolish ? PisteAction.Remove : PisteAction.None;
        }

        /// <summary>Lays out the middle within the panel's width, from <paramref name="y"/> down. Returns where it ends.</summary>
        public float Present(PisteView view, ResortCalendar? calendar, float pad, float y, float width)
        {
            m_Shown = true;
            m_View = view;
            m_Used.Clear();
            string opens = view.Patrol?.OpensAt(view.Row.Id, calendar);
            PisteStatus status = PisteStatus.Of(view.Row, view.About, view.Surface?.Guests ?? 0, opens);
            y = LayStatus(status, view, pad, y, width);
            y = LayTabs(pad, y, width);
            if (Tab == 0)
                y = LayToday(status, view, calendar, pad, y, width);
            else
            {
                for (int i = 0; i < Orders; ++i)
                {
                    m_Switch[i].Show(false);
                    m_First[i].Show(false);
                }
                m_Crew.Show(false);
                y = LayFacts(view, pad, y, width);
            }
            foreach (Entity part in m_All)
                m_Visibility.SetShown(part, m_Used.Contains(part.ID));
            return y;
        }

        /// <summary>The buttons under the middle: their height, and Place once the middle is fitted.</summary>
        public float FootHeight(PisteView view, float width)
        {
            bool closed = view.Row.Lifecycle != BuildingLifecycle.Open;
            var edit = m_Edit?.GetComponent<UIButtonComponent>();
            // The ground under guests' skis is not changed: the button says what to do first.
            SetText(m_EditLabel, closed ? "Edit piste" : "Close it to edit");
            KestrelChrome.Enable(edit, m_EditLabel, closed);
            if (m_EditLabel != null)
                m_EditLabel.Color = closed ? KestrelChrome.InkOver(KestrelStyle.Text, edit?.NormalColor ?? KestrelStyle.SurfaceRaised)
                                           : KestrelChrome.InkOver(KestrelStyle.TextDisabled, edit?.DisabledColor ?? KestrelStyle.DisabledFill);
            SetText(m_DemolishLabel, view.Demolish);
            float button = Line(m_EditLabel);
            return Stacked(width) ? 2 * button + KestrelChrome.Px(8) : button;
        }

        private static float Line(UITextComponent label) => UiText.Line(label) + KestrelChrome.Px(KestrelChrome.HasForm ? 17 : 10);
        private float Wide(UITextComponent label) => UiText.Width(label) + KestrelChrome.Px(34);
        private bool Stacked(float width) => Wide(m_EditLabel) + Wide(m_DemolishLabel) + KestrelChrome.Px(8) > width;

        public void PlaceFoot(float pad, float y, float width)
        {
            float button = Line(m_EditLabel), edit = Math.Min(width, Wide(m_EditLabel)), demolish = Math.Min(width, Wide(m_DemolishLabel));
            bool stacked = Stacked(width);
            foreach (Entity part in new[] { m_Edit, m_EditLabel?.Entity, m_Demolish, m_DemolishLabel?.Entity })
                m_Visibility.SetShown(part, true);
            m_Visibility.Place(m_Edit, new Vector2(pad, y), new Vector2(edit, button));
            m_Visibility.Place(m_EditLabel?.Entity, Vector2.Zero, new Vector2(edit, button));
            m_Visibility.Place(m_Demolish, new Vector2(stacked ? pad : pad + width - demolish, stacked ? y + button + KestrelChrome.Px(8) : y), new Vector2(demolish, button));
            m_Visibility.Place(m_DemolishLabel?.Entity, Vector2.Zero, new Vector2(demolish, button));
        }

        private void Put(Entity entity, float x, float y, float width, float height)
        {
            if (entity == null)
                return;
            m_Used.Add(entity.ID);
            m_Visibility.Place(entity, new Vector2(x, y), new Vector2(width, height));
        }

        // The sign, the state and why, and the button that opens or closes it; under them the snow it lacks and what helps.
        private float LayStatus(PisteStatus status, PisteView view, float pad, float y, float width)
        {
            bool open = view.Row.Lifecycle == BuildingLifecycle.Open;
            float g = UiText.Growth, side = KestrelChrome.Px(50) * g, gap = KestrelChrome.Px(14);
            string icon = status.Sign == PisteSign.Open ? "check" : status.Sign == PisteSign.Closed ? "no" : MessageText.IconOf(status.Topic);
            MessageLevel level = status.Sign == PisteSign.Open ? MessageLevel.Good : status.Sign == PisteSign.Closed ? MessageLevel.Note
                               : status.Level == ProblemLevel.Serious ? MessageLevel.Serious : MessageLevel.Warning;
            KestrelChrome.MessageSign(m_Sign?.GetComponent<UIPanelComponent>(), m_SignIcon, icon, level);
            SetText(m_State, status.Head);
            SetText(m_Why, status.Why);
            SetText(m_ToggleLabel, open ? "Close piste" : "Open piste");
            var toggle = m_Toggle?.GetComponent<UIButtonComponent>();
            if (KestrelChrome.HasForm)
            {
                KestrelChrome.Dress(toggle, UiPart.Button, open ? UiPaint.Plain : UiPaint.Go);
                if (m_ToggleLabel != null)
                    m_ToggleLabel.Color = KestrelChrome.Paint(UiPart.Button, open ? UiPaint.Plain : UiPaint.Go).Ink;
            }
            else
                KestrelChrome.Toggle(toggle, m_ToggleLabel, !open);

            float button = Wide(m_ToggleLabel), buttonHeight = Line(m_ToggleLabel), left = pad + side + gap, room = pad + width - left;
            // The button stands beside the words while that leaves them a readable width.
            bool beside = room - button - gap >= KestrelChrome.Px(170) * Math.Min(g, 1.6f);
            float words = beside ? room - button - gap : room, head = UiText.Wrap(m_State, words), why = UiText.Wrap(m_Why, words), tall = Math.Max(side, head + why);
            float icons = side * (level == MessageLevel.Serious ? 0.42f : 0.54f);
            Put(m_Sign, pad, y, side, side);
            Put(m_SignIcon?.Entity, (side - icons) * 0.5f, level == MessageLevel.Serious ? side * 0.43f : (side - icons) * 0.5f, icons, icons);
            Put(m_State?.Entity, left, y + Math.Max(0, (tall - head - why) * 0.5f), words, head);
            Put(m_Why?.Entity, left, y + Math.Max(0, (tall - head - why) * 0.5f) + head, words, why);
            if (!beside)
                tall += KestrelChrome.Px(6);
            Put(m_Toggle, beside ? pad + width - button : left, beside ? y + (Math.Min(tall, side) - buttonHeight) * 0.5f : y + tall, Math.Min(button, room), buttonHeight);
            Put(m_ToggleLabel?.Entity, 0, 0, Math.Min(button, room), buttonHeight);
            y += beside ? tall : tall + buttonHeight;
            y += KestrelChrome.Px(10);

            if (status.WaitsForSnow && view.Service is PisteService service && service.IsMeasured && service.OpensAt > 0)
            {
                float bar = KestrelChrome.Px(20) * Math.Min(g, 1.5f), rim = KestrelChrome.Px(2);
                Put(m_SnowBar, pad, y, width, bar);
                Put(m_SnowFill, rim, rim, Math.Max(0.1f, (width - 2 * rim) * Math.Min(1, (float)service.Millimetres / service.OpensAt)), bar - 2 * rim);
                y += bar + KestrelChrome.Px(4);
                SetText(m_SnowHas, $"{service.Millimetres / 10} cm at the thinnest place");
                SetText(m_SnowNeeds, $"needs {service.OpensAt / 10} cm");
                y = Ends(m_SnowHas, m_SnowNeeds, pad, y, width) + KestrelChrome.Px(8);
            }
            if (status.Helps.Length > 0)
            {
                SetText(m_TipText, "Helps: " + status.Helps);
                float inX = KestrelChrome.Px(14), inY = KestrelChrome.Px(8), tip = width - 2 * inX - KestrelChrome.Px(22), tall2 = UiText.Wrap(m_TipText, tip);
                Put(m_Tip, pad, y, width, tall2 + 2 * inY);
                Put(m_TipText?.Entity, inX, inY, tip, tall2);
                y += tall2 + 2 * inY + KestrelChrome.Px(10);
            }
            return y;
        }

        // One text at each end of a line, below each other where both do not fit.
        private float Ends(UITextComponent first, UITextComponent second, float pad, float y, float width)
        {
            float a = UiText.Width(first), b = UiText.Width(second), line = Math.Max(UiText.Line(first), UiText.Line(second));
            bool beside = a + b + KestrelChrome.Px(12) <= width;
            float below = beside ? 0 : UiText.Wrap(first, width);
            Put(first?.Entity, pad, y, beside ? a : width, beside ? line : below);
            float rest = beside ? line : UiText.Wrap(second, width);
            Put(second?.Entity, beside ? pad + width - b : pad, y + below, beside ? b : width, rest);
            return y + below + rest;
        }

        private float LayTabs(float pad, float y, float width)
        {
            float x = pad, line = UiText.Line(m_TabLabels[0]) + KestrelChrome.Px(14);
            for (int i = 0; i < 2; ++i)
            {
                KestrelChrome.Part(m_Tabs[i]?.GetComponent<UIButtonComponent>(), m_TabLabels[i], UiPart.Tab, i == Tab, quiet: true);
                if (m_TabLabels[i] != null)
                    m_TabLabels[i].FontSize = KestrelChrome.BodyType;
                float tab = UiText.Width(m_TabLabels[i]) + KestrelChrome.Px(40);
                Put(m_Tabs[i], x, y, tab, line);
                Put(m_TabLabels[i]?.Entity, 0, 0, tab, line);
                x += tab + KestrelChrome.Px(6);
            }
            Put(m_TabRule, pad, y + line, width, KestrelChrome.RuleHeight);
            return y + line + KestrelChrome.RuleHeight + KestrelChrome.Px(11);
        }

        private float LayToday(PisteStatus status, PisteView view, ResortCalendar? calendar, float pad, float y, float width)
        {
            bool grown = false;
            if (!status.WaitsForSnow && view.Service is PisteService snow)
            {
                uint guests = view.Surface?.Guests ?? 0;
                y = LayTiles(new[]
                {
                    snow.IsMeasured ? ("Snow depth", $"{snow.Millimetres / 10} cm", "at the thinnest place") : ("Snow depth", "?", "not measured yet"),
                    ("Guests now", HudFormat.Number(guests), "skiing here")
                }, 2, pad, y, width);
                grown = true;
            }
            if (!status.WaitsForSnow && view.Surface?.IsMeasured == true)
            {
                y = LaySurface(view.Surface, pad, y + KestrelChrome.Px(4), width);
                grown = true;
            }
            float hours = m_Hours.Lay(view.Row.Id, view.Now is ulong clock ? (int)(clock % ResortCalendar.SecondsPerDay) : (int?)null, Put, (first, second, at) => Ends(first, second, pad, at, width), pad, y + KestrelChrome.Px(4), width);
            grown |= hours > y + KestrelChrome.Px(4);
            if (grown)
            {
                y = Math.Max(y, hours);
                Put(m_Rules[0], pad, y, width, KestrelChrome.RuleHeight);
                y += KestrelChrome.RuleHeight + KestrelChrome.Px(9);
            }

            bool groomed = view.Service is PisteService service;
            ShowOrder(0, groomed);
            if (groomed)
            {
                PisteService order = view.Service.Value;
                y = LayOrder(0, order.Note(view.Surface?.Groomed == true), order.IsGroomed, order.Grooming == PisteService.Order.First, "before the other pistes", pad, y, width);
            }
            PatrolView.Order? sweep = view.Patrol?.OrderOf(view.Row.Id);
            ShowOrder(1, sweep.HasValue);
            if (sweep is PatrolView.Order check)
                y = LayOrder(1, view.Patrol.Note(view.Row.Id, calendar), check != PatrolView.Order.Waived, check == PatrolView.Order.First, "before the other pistes", pad, y, width);
            if (sweep.HasValue)
            {
                float icon = KestrelChrome.Px(32) * UiText.Growth + KestrelChrome.Px(13);
                y += m_Crew.Place("Ski patrol, for all pistes", view.Patrol.CrewNote, view.Patrol.IsAutomatic, view.Patrol.Crew > 0, view.Patrol.CanHire, pad + icon, y, width - icon) + KestrelChrome.Px(8);
            }
            else
                m_Crew.Show(false);
            return y;
        }

        private void ShowOrder(int row, bool shown)
        {
            m_Switch[row].Show(shown);
            m_First[row].Show(shown);
        }

        // An icon, what is done and how it goes, the switch, and whether this piste comes first.
        private float LayOrder(int row, string note, bool on, bool first, string firstWords, float pad, float y, float width)
        {
            float g = UiText.Growth, icon = KestrelChrome.Px(32) * g, left = icon + KestrelChrome.Px(13), gap = KestrelChrome.Px(10);
            m_Switch[row].Set(true);
            float switchWidth = m_Switch[row].Width;
            m_Switch[row].Set(false);
            switchWidth = Math.Max(switchWidth, m_Switch[row].Width);
            m_Switch[row].Set(on);
            SetText(m_OrderNote[row], note);
            float room = width - left - switchWidth - gap, name = UiText.Wrap(m_OrderName[row], room), words = UiText.Wrap(m_OrderNote[row], room), tall = Math.Max(SwitchControl.Height, name + words);
            Put(m_OrderIcon[row]?.Entity, pad, y + (Math.Min(tall, name + words) - icon) * 0.5f, icon, icon);
            Put(m_OrderName[row]?.Entity, pad + left, y, room, name);
            Put(m_OrderNote[row]?.Entity, pad + left, y + name, room, words);
            m_Switch[row].Place(pad + width, y + (tall - SwitchControl.Height) * 0.5f, switchWidth, on);
            y += tall;
            m_First[row].Show(on);
            if (on)
            {
                m_First[row].Set(first, firstWords);
                y += KestrelChrome.Px(4) + m_First[row].Place(pad + left, y + KestrelChrome.Px(4), width - left);
            }
            return y + KestrelChrome.Px(12);
        }

        // Captions over their values, as many beside each other as fit.
        private float LayTiles(IReadOnlyList<(string Caption, string Value, string Note)> tiles, int columns, float pad, float y, float width)
        {
            float gap = KestrelChrome.Px(10), inX = KestrelChrome.Px(11), inY = KestrelChrome.Px(7), need = 0;
            int count = Math.Min(Tiles, tiles.Count);
            for (int i = 0; i < count; ++i)
            {
                SetText(m_TileCaption[i], tiles[i].Caption);
                SetText(m_TileValue[i], tiles[i].Value);
                SetText(m_TileNote[i], tiles[i].Note);
                need = Math.Max(need, Math.Max(UiText.Width(m_TileCaption[i]), Math.Max(UiText.Width(m_TileValue[i]), UiText.Width(m_TileNote[i]))) + 2 * inX);
            }
            columns = Math.Max(1, Math.Min(columns, (int)((width + gap) / (need + gap))));
            float tile = (width - gap * (columns - 1)) / columns, room = tile - 2 * inX;
            for (int from = 0; from < count; from += columns)
            {
                float caption = 0, value = 0, note = 0;
                for (int i = from; i < Math.Min(count, from + columns); ++i)
                {
                    caption = Math.Max(caption, UiText.Wrap(m_TileCaption[i], room));
                    value = Math.Max(value, UiText.Wrap(m_TileValue[i], room));
                    note = Math.Max(note, tiles[i].Note.Length > 0 ? UiText.Wrap(m_TileNote[i], room) : 0);
                }
                float height = caption + value + note + 2 * inY;
                for (int i = from; i < Math.Min(count, from + columns); ++i)
                {
                    Put(m_Tile[i], pad + (i - from) * (tile + gap), y, tile, height);
                    Put(m_TileCaption[i]?.Entity, inX, inY, room, caption);
                    Put(m_TileValue[i]?.Entity, inX, inY + caption, room, value);
                    if (note > 0)
                        Put(m_TileNote[i]?.Entity, inX, inY + caption + value, room, note);
                }
                y += height + gap;
            }
            return y;
        }

        // How much of it is smooth, bumpy, icy, wet or bare: one bar, and the names of what is there.
        private float LaySurface(PisteSurface surface, float pad, float y, float width)
        {
            SetText(m_SurfaceNote, surface.Groomed ? "groomed last night" : "not groomed last night");
            y = Ends(m_SurfaceTitle, m_SurfaceNote, pad, y, width) + KestrelChrome.Px(5);
            float bar = Math.Max(KestrelChrome.Px(28), UiText.Line(m_Share[0]) + KestrelChrome.Px(6)), rim = KestrelChrome.Px(2);
            Put(m_SurfaceBar, pad, y, width, bar);
            float x = rim, room = width - 2 * rim, key = pad, keySide = KestrelChrome.Px(16) * UiText.Growth, keyLine = UiText.Line(m_KeyName[0]), keyY = y + bar + KestrelChrome.Px(6);
            for (int i = 0; i < Surfaces; ++i)
            {
                int percent = surface.Percent[i];
                // The three every piste can have are always named; the others when they are there.
                bool named = i < 3 || percent > 0;
                if (percent > 0)
                {
                    float part = room * percent / 100;
                    Put(m_Part[i], x, rim, Math.Max(0.1f, part - rim * 0.5f), bar - 2 * rim);
                    SetText(m_Share[i], $"{percent} %");
                    if (UiText.Width(m_Share[i]) + KestrelChrome.Px(4) <= part)
                        Put(m_Share[i]?.Entity, 0, 0, part - rim * 0.5f, bar - 2 * rim);
                    x += part;
                }
                if (!named)
                    continue;
                SetText(m_KeyName[i], percent > 0 ? $"{PisteSurface.Names[i]} {percent} %" : PisteSurface.Names[i]);
                float word = UiText.Width(m_KeyName[i]), wide = keySide + KestrelChrome.Px(7) + word;
                if (key > pad && key + wide > pad + width)
                {
                    key = pad;
                    keyY += keyLine + KestrelChrome.Px(3);
                }
                Put(m_Key[i], key, keyY + (keyLine - keySide) * 0.5f, keySide, keySide);
                Put(m_KeyName[i]?.Entity, key + keySide + KestrelChrome.Px(7), keyY, word, keyLine);
                key += wide + KestrelChrome.Px(18);
            }
            return keyY + keyLine + KestrelChrome.Px(10);
        }

        private float LayFacts(PisteView view, float pad, float y, float width)
        {
            PisteShape shape = view.Shape;
            var facts = new List<(string, string, string)>();
            if (shape != null)
            {
                float title = UiText.Wrap(m_DifficultyTitle, width), dot = KestrelChrome.Px(20) * UiText.Growth, gap = KestrelChrome.Px(9);
                Put(m_DifficultyTitle?.Entity, pad, y, width, title);
                y += title + KestrelChrome.Px(4);
                SetText(m_Difficulty, shape.Signed);
                float line = UiText.Line(m_Difficulty);
                KestrelChrome.Pill(m_Swatch?.GetComponent<UIPanelComponent>(), shape.Colour, KestrelStyle.BorderStrong);
                Put(m_Swatch, pad, y + (line - dot) * 0.5f, dot, dot);
                Put(m_Difficulty?.Entity, pad + dot + gap, y, width - dot - gap, line);
                y += line + KestrelChrome.Px(3);
                SetText(m_DifficultyNote, shape.Rated);
                float note = UiText.Wrap(m_DifficultyNote, width);
                Put(m_DifficultyNote?.Entity, pad, y, width, note);
                y = LayProfile(shape, pad, y + note + KestrelChrome.Px(6), width);
                facts.Add(("Length", $"{HudFormat.Number((long)Math.Round(shape.Length))} m", ""));
                facts.Add(("Height", shape.Drop, ""));
                facts.Add(("Width", shape.Width, ""));
            }
            if (view.Service is PisteService service)
            {
                facts.Add(("Grooming", service.Cost > 0 ? KestrelMoney.FormatMoney(service.Cost) : view.Surface?.Groomed == true ? "groomed" : "not groomed", "last night"));
                facts.Add(("Opens with", $"{service.OpensAt / 10} cm", "of packed snow"));
            }
            facts.Add(("Building cost", KestrelMoney.FormatMoney(view.Row.BuildCost), ""));
            return LayTiles(facts, 3, pad, y, width);
        }

        // From the side, top to bottom, with the steepest stretch marked. The height is drawn larger than the length,
        // or a gentle piste would be a flat line.
        private float LayProfile(PisteShape shape, float pad, float y, float width)
        {
            float tall = KestrelChrome.Px(96), low = float.MaxValue, high = float.MinValue, thick = KestrelChrome.Px(4);
            foreach (float height in shape.Heights)
            {
                low = Math.Min(low, height);
                high = Math.Max(high, height);
            }
            float span = Math.Max(1, high - low), under = KestrelChrome.Px(14), step = width / (shape.Heights.Length - 1);
            float At(int i) => y + thick + (high - shape.Heights[i]) / span * (tall - under - thick);
            float floor = y + tall;
            for (int i = 0; i + 1 < shape.Heights.Length; ++i)
            {
                float from = At(i), to = At(i + 1);
                Put(m_Column[i], pad + i * step, (from + to) * 0.5f, step, floor - (from + to) * 0.5f);
                m_Used.Add(m_Stroke[i]?.ID ?? 0);
                KestrelChrome.PlaceStroke(m_Visibility, m_Stroke[i], pad + i * step, from, pad + (i + 1) * step, to, thick);
            }
            int steep = Math.Max(0, Math.Min(shape.Heights.Length - 2, (int)(shape.SteepestAt * (shape.Heights.Length - 1))));
            m_Used.Add(m_Steep?.ID ?? 0);
            KestrelChrome.PlaceStroke(m_Visibility, m_Steep, pad + steep * step, At(steep), pad + (steep + 1) * step, At(steep + 1), KestrelChrome.Px(9));
            Put(m_Base, pad, floor, width, KestrelChrome.Px(2));
            SetText(m_SteepText, $"steepest, {Math.Round(shape.Steepest):0} %");
            // Beside the mark, over the line: to its right on the way down, else to its left.
            float words = UiText.Width(m_SteepText), line = UiText.Line(m_SteepText), right = pad + (steep + 1) * step + KestrelChrome.Px(10);
            bool fits = right + words <= pad + width;
            float textY = fits ? At(steep) - line * 0.5f : floor - line - KestrelChrome.Px(4);
            Put(m_SteepText?.Entity, fits ? right : Math.Max(pad, pad + steep * step - words - KestrelChrome.Px(10)), Math.Max(y, textY), Math.Min(words, width), line);
            SetText(m_TopText, $"top, {HudFormat.Number((long)Math.Round(shape.Top))} m");
            SetText(m_BottomText, $"bottom, {HudFormat.Number((long)Math.Round(shape.Bottom))} m");
            return Ends(m_TopText, m_BottomText, pad, floor + KestrelChrome.Px(4), width) + KestrelChrome.Px(10);
        }

        private static void SetText(UITextComponent text, string value)
        {
            if (text != null && text.Text != value)
                text.Text = value;
        }
    }
}
