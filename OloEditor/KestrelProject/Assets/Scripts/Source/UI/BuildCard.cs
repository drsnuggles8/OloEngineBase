using System;
using System.Collections.Generic;
using OloEngine;

namespace Kestrel.UI
{
    /// <summary>What a tool knows about the building or the lift under the pointer: one fact a row.</summary>
    internal sealed class BuildFacts
    {
        public string Title = "", Price = "", Refusal, Hint = "";
        public readonly List<(string Name, string Value)> Rows = new List<(string, string)>();

        public void Add(string name, string value)
        {
            if (!string.IsNullOrEmpty(value))
                Rows.Add((name, value));
        }

        /// <summary>Everything the card shows as one text: it is laid out again only when this changes.</summary>
        public override string ToString()
        {
            string text = $"{Title}\t{Price}";
            foreach (var (name, value) in Rows)
                text += $"\n{name}\t{value}";
            return $"{text}\n{Refusal}\n{Hint}";
        }
    }

    /// <summary>The card of the building or lift being placed (#5 of the playtest of 1 January): its name and price, a few
    /// short rows, and what is wrong with the place on its own below them. It stands where a tool's line does, at the
    /// lower left beside the tools.</summary>
    internal sealed class BuildCard
    {
        internal const int MostRows = 8;

        private readonly WidgetVisibility m_Visibility;
        private readonly Entity m_Panel, m_Rule, m_Icon;
        private readonly UITextComponent m_Title, m_Price, m_Problem, m_Hint;
        private readonly UITextComponent[] m_Names = new UITextComponent[MostRows], m_Values = new UITextComponent[MostRows];
        private string m_Shown;
        private (float Growth, int Layout) m_Laid;

        public BuildCard(Func<string, Entity> find, WidgetVisibility visibility)
        {
            m_Visibility = visibility;
            UITextComponent Text(string name) => find(name)?.GetComponent<UITextComponent>();
            m_Panel = find("Build Card");
            m_Rule = find("Build Card Rule");
            m_Icon = find("Build Card Problem Icon");
            m_Title = Text("Build Card Title");
            m_Price = Text("Build Card Price");
            m_Problem = Text("Build Card Problem");
            m_Hint = Text("Build Card Hint");
            for (int i = 0; i < MostRows; ++i)
            {
                m_Names[i] = Text($"Build Card Name {i}");
                m_Values[i] = Text($"Build Card Value {i}");
            }
        }

        public bool IsShown => m_Shown != null;
        public Entity Panel => m_Panel;

        private IEnumerable<Entity> Parts()
        {
            yield return m_Panel;
            yield return m_Rule;
            yield return m_Icon;
            foreach (UITextComponent text in new[] { m_Title, m_Price, m_Problem, m_Hint })
                yield return text?.Entity;
            for (int i = 0; i < MostRows; ++i)
            {
                yield return m_Names[i]?.Entity;
                yield return m_Values[i]?.Entity;
            }
        }

        public void ApplyStyle()
        {
            KestrelChrome.Card(m_Panel?.GetComponent<UIPanelComponent>());
            KestrelChrome.Rule(m_Rule?.GetComponent<UIPanelComponent>());
            KestrelChrome.Title(m_Title);
            KestrelChrome.Value(m_Price);
            KestrelChrome.Small(m_Hint);
            KestrelChrome.Strong(m_Problem);
            Vector4 warning = KestrelChrome.InkOver(KestrelStyle.StateClosedText, KestrelChrome.PanelOnSnow);
            if (m_Problem != null)
                m_Problem.Color = warning;
            var icon = m_Icon?.GetComponent<UIImageComponent>();
            if (icon != null)
                icon.Color = warning;
            for (int i = 0; i < MostRows; ++i)
            {
                KestrelChrome.Small(m_Names[i]);
                KestrelChrome.Small(m_Values[i], muted: false);
            }
            m_Laid = default;
        }

        public void Hide()
        {
            if (m_Shown == null)
                return;
            m_Shown = null;
            foreach (Entity part in Parts())
                m_Visibility.SetShown(part, false);
        }

        public void HideAtStart()
        {
            m_Shown = "";
            Hide();
        }

        /// <summary>Shows the facts and lays the card out; false when nothing has changed since.</summary>
        public bool Show(BuildFacts facts)
        {
            string shown = facts.ToString();
            if (shown == m_Shown && m_Laid == (UiText.Growth, HudLayout.Revision))
                return false;
            m_Shown = shown;
            Set(m_Title, facts.Title);
            Set(m_Price, facts.Price);
            Set(m_Problem, facts.Refusal ?? "");
            Set(m_Hint, facts.Hint);
            bool refused = !string.IsNullOrEmpty(facts.Refusal);
            int rows = Math.Min(MostRows, facts.Rows.Count);
            for (int i = 0; i < MostRows; ++i)
            {
                Set(m_Names[i], i < rows ? facts.Rows[i].Name : "");
                Set(m_Values[i], i < rows ? facts.Rows[i].Value : "");
            }
            foreach (Entity part in Parts())
                m_Visibility.SetShown(part, true);

            float pad = PanelFrame.Pad, gap = 5 * Math.Min(1.6f, UiText.Growth), column = 12;
            float left = Math.Max(HudLayout.StripRight, HudLayout.RailRight) + KestrelStyle.PanelGap, bottom = HudLayout.CornerBand;
            float width = Math.Max(160, Math.Min(HudLayout.Grow(310, 0.56f), HudLayout.FreeRight - left)), inner = width - 2 * pad;

            // From the card's upper edge down; the scene anchors every part at the lower edge.
            var places = new List<(Entity Part, float X, float Y, float Width, float Height)>();
            float y = pad;
            float price = facts.Price.Length > 0 ? UiText.Width(m_Price) : 0;
            bool beside = UiText.Width(m_Title) + column + price <= inner;
            float title = UiText.Wrap(m_Title, beside ? inner - price : inner, UiText.Line(m_Title));
            places.Add((m_Title?.Entity, pad, y, beside ? inner - price : inner, title));
            if (!beside)
                y += title;
            float money = facts.Price.Length > 0 ? UiText.Line(m_Price) : 0;
            places.Add((m_Price?.Entity, beside ? pad + inner - price : pad, beside ? y + (title - money) * 0.5f : y, Math.Max(1, price), Math.Max(1, money)));
            y += (beside ? Math.Max(title, money) : money) + gap;
            places.Add((m_Rule, pad, y, inner, 1));
            y += 1 + gap;

            float names = 0;
            for (int i = 0; i < rows; ++i)
                names = Math.Max(names, UiText.Width(m_Names[i]));
            names = Math.Min(names, inner * 0.42f);
            for (int i = 0; i < rows; ++i)
            {
                float value = inner - names - column;
                float height = Math.Max(UiText.Wrap(m_Names[i], names), UiText.Wrap(m_Values[i], value));
                places.Add((m_Names[i]?.Entity, pad, y, names, height));
                places.Add((m_Values[i]?.Entity, pad + names + column, y, value, height));
                y += height + gap * 0.6f;
            }
            m_Visibility.SetShown(m_Problem?.Entity, refused);
            m_Visibility.SetShown(m_Icon, refused);
            if (refused)
            {
                if (rows > 0)
                    y += gap;
                float line = UiText.Line(m_Problem), sign = line * 0.9f, text = inner - sign - 7, height = UiText.Wrap(m_Problem, text, line);
                places.Add((m_Icon, pad, y + (line - sign) * 0.5f, sign, sign));
                places.Add((m_Problem?.Entity, pad + sign + 7, y, text, height));
                y += height + gap;
            }
            m_Visibility.SetShown(m_Hint?.Entity, facts.Hint.Length > 0);
            if (facts.Hint.Length > 0)
            {
                float height = UiText.Wrap(m_Hint, inner);
                places.Add((m_Hint?.Entity, pad, y + gap * 0.5f, inner, height));
                y += height + gap * 0.5f;
            }
            for (int i = rows; i < MostRows; ++i)
            {
                m_Visibility.SetShown(m_Names[i]?.Entity, false);
                m_Visibility.SetShown(m_Values[i]?.Entity, false);
            }
            float tall = y + pad * 0.8f;
            m_Visibility.Place(m_Panel, new Vector2(left, -bottom), new Vector2(width, tall));
            foreach (var (part, x, from, wide, height) in places)
                m_Visibility.Place(part, new Vector2(left + x, -(bottom + tall - from - height)), new Vector2(wide, height));
            HudLayout.Set(readoutTop: Math.Min(HudLayout.StripTop, HudLayout.Canvas.Y - bottom - tall), readoutRight: left + width);
            m_Laid = (UiText.Growth, HudLayout.Revision);
            return true;
        }

        private static void Set(UITextComponent text, string value)
        {
            if (text != null && text.Text != value)
                text.Text = value;
        }
    }
}
