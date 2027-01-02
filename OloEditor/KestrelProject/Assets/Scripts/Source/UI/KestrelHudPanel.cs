using System;
using System.Collections.Generic;
using OloEngine;

namespace Kestrel.UI
{
    // The selected lift, piste or building (#1753, #2071, #1861): its state and the signs that change
    // it, what it says about itself, a lift's figures and queue, and the actions below. The title and
    // the buttons stay in view; what is between them grows with the text, then scrolls (#2097).
    public sealed partial class KestrelHud
    {
        private static readonly string[] s_StateKeys = { "Close", "Test", "Open" };
        private static readonly string[] s_WideKeys = { "Return", "Edit" };

        private PanelFrame m_LiftFrame;
        private (int Lift, ulong Building) m_FramedSubject = (-1, 0);
        private UIImageComponent m_LiftCloseIcon;
        private NameField m_Name;

        /// <summary>The selected thing if the player can give it a name: a lift, a piste or a building.</summary>
        private ulong NamedThing => m_SelectedBuilding != 0 && m_BuildMode?.Construction.HasActions(m_SelectedBuilding) == true ? m_SelectedBuilding : 0;

        // Before anything else hears of a click: one beside the field keeps the name, then does what it does.
        private void UpdateName()
        {
            ulong thing = NamedThing;
            if (m_Name.Update(thing, m_View.FindBuilding(thing)?.Name) is string name)
            {
                CommandReceipt receipt = GivenNames.Rename(thing, name);
                if (!receipt.Accepted)
                {
                    m_Name.Refused();
                    Notice(receipt.Reason);
                }
            }
            if (m_Name.TakeChange())
                m_PresentedRevision = -1;
        }

        private void PresentInfoPanel()
        {
            ILiftView lift = m_SelectedLift >= 0 ? m_View.FindLift(m_SelectedLift) : null;
            IBuildingView building = m_SelectedBuilding != 0 ? m_View.FindBuilding(m_SelectedBuilding) : null;
            if (lift == null && building == null && (m_SelectedLift >= 0 || m_SelectedBuilding != 0))
                Select(-1, 0); // the selected thing is gone (an undone building): do not reopen on redo
            ShowActions(building);
            m_Visibility.SetShown(m_LiftPanel, lift != null || building != null);
            if (building == null || !IsPiste(building.Id))
                m_Piste.Hide();
            if (lift == null && building == null)
                return;
            if (building != null && IsPiste(building.Id))
            {
                PresentPiste(building);
                return;
            }

            bool route = building != null && m_BuildMode?.Construction.IsRouteAsset(building.Id) == true;
            bool isLift = route && m_BuildMode.Construction.IsLift(building.Id);
            InfoPanelContent content;
            if (route)
                content = RoutePanel(m_View, building, isLift, m_ShowDetail);
            else if ((lift ?? SelectedLift()) is ILiftView selected)
                content = InfoPanel.ForLift(selected);
            else
                content = InfoPanel.ForBuilding(building);
            bool plant = building != null && m_BuildMode?.Construction.Snow.IsPlant(building.Id) == true;
            // Every placed building opens directly from its panel; only lifts are tested.
            bool operable = building != null && m_BuildMode?.Construction.IsBuilding(building.Id) == true;
            bool food = operable && BuildingService.ServesFood(m_BuildMode.Construction.DefinitionOf(building.Id));
            bool school = operable && m_BuildMode.Construction.SkiSchool.Has(building.Id);
            if (plant)
                content = m_BuildMode.Construction.Snow.Describe(building, content);
            else if (operable)
            {
                content = school ? m_BuildMode.Construction.SkiSchool.Describe(building, content, FoodStop.At(building.Center))
                    : BuildingService.Describe(building, content, food ? FoodStop.At(building.Center) : (FoodStop?)null,
                                               food ? Seating.Of(building.Id) : null);
            }
            // A lift or piste has it from RoutePanel.
            if (building != null && !route)
            {
                IReadOnlyList<ResortProblem> about = m_Resort.About(building.Id);
                content = new InfoPanelContent(content.Title, content.Subtitle, ProblemList.PanelBadge(content.Badge, about),
                                               ProblemList.PanelSummary(content.Summary, about), content.Detail);
            }
            SetText(m_LiftEyebrow, plant ? "SNOW SERVICE" : food ? "FOOD AND SHELTER" : school ? "SKI SCHOOL" : PanelEyebrow(route, isLift, lift != null));
            ulong named = NamedThing;
            SetText(m_LiftTitle, m_Name.Shown(named, content.Title));
            SetText(m_LiftSubtitle, content.Subtitle);
            SetText(m_LiftSummary, content.Summary);
            SetText(m_LiftGlyph, content.Badge.Glyph);
            if (m_LiftTone != content.Badge.Tone || m_LiftCard?.GetComponent<UIPanelComponent>()?.BorderWidth == 0)
            {
                m_LiftTone = content.Badge.Tone;
                StyleLiftCard();
            }
            m_Visibility.SetShown(m_LiftCard, true);
            m_Visibility.SetShown(m_LiftDetailsButton, true);
            SetText(m_LiftDetailsLabel, m_ShowDetail ? "Hide details" : "Show details");
            m_Visibility.SetShown(m_LiftDetail, m_ShowDetail);
            if (m_ShowDetail)
                SetText(m_LiftDetailText, content.Detail);

            // Another thing starts at the top; the same one keeps the place the player scrolled to.
            if (m_FramedSubject != (m_SelectedLift, m_SelectedBuilding))
            {
                m_FramedSubject = (m_SelectedLift, m_SelectedBuilding);
                m_LiftFrame.Rewind();
            }
            ILiftView line = isLift ? LineFor(m_View, building.Id) : building == null ? lift ?? SelectedLift() : null;
            bool form = KestrelChrome.HasForm;
            float g = UiText.Growth, pad = PanelFrame.Pad;
            float panel = HudLayout.Grow(form ? 318 : KestrelStyle.LiftPanelWidth, 0.46f), width = panel - 2 * pad;
            string badge = isLift || line != null ? "lift" : route ? "piste" : plant ? "snow" : "building";
            float head = m_LiftFrame.Head(panel, m_LiftEyebrow, m_LiftTitle, m_LiftSubtitle, m_LiftCloseEntity, KestrelChrome.CloseSize, badge, m_Name.Reserve(named, m_LiftTitle));
            m_Name.Place(named, m_LiftTitle);
            KestrelChrome.FitIcon(m_LiftCloseIcon, KestrelChrome.CloseSize, g);
            m_Visibility.SetShown(m_LiftRule, !form);
            m_Visibility.Place(m_LiftRule, new Vector2(0, head), new Vector2(panel, 1));

            // The middle, top to bottom, skipping what this selection does not have.
            float y = form ? 0 : 7;
            bool states = route || operable;
            m_Visibility.SetShown(m_LiftStateHeading?.Entity, states && !form);
            if (states && !form)
            {
                float caps = UiText.Line(m_LiftStateHeading, 10);
                m_Visibility.Place(m_LiftStateHeading?.Entity, new Vector2(pad, y), new Vector2(width, caps));
                y += caps + 4;
            }
            if (states)
                y += KestrelChrome.IsNotebook ? LayStateTags(pad, y, width, g) : form ? LayStateSigns(pad, y, width, g, building) : LayStateTiles(pad, y, width, g);
            m_Visibility.SetShown(m_LiftBodyRule, form && states);
            if (form && states)
            {
                m_Visibility.Place(m_LiftBodyRule, new Vector2(pad, y), new Vector2(width, KestrelChrome.RuleHeight));
                y += KestrelChrome.RuleHeight + KestrelChrome.Px(11);
            }

            y += LayStatusCard(pad, y, width, g, building);
            foreach (string key in s_WideKeys)
            {
                if (!m_Actions.TryGetValue(key, out var action) || !m_Visibility.IsShown(action.Entity))
                    continue;
                float text = UiText.Wrap(action.Label, width - 12), tall = Math.Max(KestrelStyle.ActionHeight - 4, text + KestrelChrome.Px(form ? 15 : 9));
                m_Visibility.Place(action.Entity, new Vector2(pad, y), new Vector2(width, tall));
                SetRect(action.Label?.Entity, 6, 0, width - 12, tall);
                y += tall + 6;
            }
            // Glacier's three cards; a form shows the queue large, counts it out, and keeps the rest for last.
            for (int i = 0; i < LiftStats; ++i)
                m_Visibility.SetShown(m_LiftStat[i], line != null);
            if (line != null)
            {
                for (int i = 0; i < LiftStats; ++i)
                {
                    var (title, value, note) = LiftStat(line, i);
                    SetText(m_LiftStatTitle[i], form ? title.Substring(0, 1) + title.Substring(1).ToLowerInvariant() : title);
                    SetText(m_LiftStatValue[i], value);
                    SetText(m_LiftStatNote[i], note);
                }
                y += form ? LayQueueFigure(pad, y, width, line) : LayStats(pad, y, width);
            }
            y += m_QueueCard.Present(line, pad, y, width);
            if (line != null && form)
                y += LayFacts(pad, y, width);
            bool staffed = m_ShowDetail && line is IOperatorCoverage coverage && !coverage.FixtureStaffing;
            m_LiftCrew.Show(staffed);
            y += LayTicketPrices(operable && IsTicketOffice(building.Id), pad, y, width);
            if (staffed)
            {
                var staff = (IOperatorCoverage)line;
                bool automatic = staff.OperatorLimit == NativeLifts.Automatic;
                y += m_LiftCrew.Place("Operators, for all lifts", $"{HudFormat.Number(staff.Hired)} hired, {HudFormat.Number(staff.OnDuty)} on duty{(automatic ? ", as many as needed" : $", at most {HudFormat.Number(staff.OperatorLimit)}")}",
                                      automatic, automatic ? staff.Hired > 0 : staff.OperatorLimit > 0, KestrelHud.NextOperators(staff, CrewStep.More) != staff.OperatorLimit, pad, y, width) + KestrelChrome.Px(10);
            }
            if (m_ShowDetail)
            {
                float detail = UiText.Wrap(m_LiftDetailText, width);
                m_Visibility.Place(m_LiftDetail, new Vector2(pad, y), new Vector2(width, detail));
                y += detail + 4;
            }

            // The foot: details on the left, demolish on the right, below each other where they do not fit.
            float buttonHeight = Math.Max(KestrelStyle.ActionHeight - 4, UiText.Line(m_LiftDetailsLabel) + KestrelChrome.Px(form ? 15 : 9));
            float details = Math.Max(100, UiText.Width(m_LiftDetailsLabel) + 20);
            bool removes = m_Actions.TryGetValue("Remove", out var remove) && m_Visibility.IsShown(remove.Entity);
            float demolish = removes ? Math.Max(78, UiText.Width(remove.Label) + 20) : 0;
            bool stacked = removes && details + demolish + 6 > width;
            float top = form ? KestrelChrome.Px(8) : 7, foot = top + buttonHeight * (stacked ? 2 : 1) + (stacked ? 5 : 0) + (form ? KestrelChrome.Px(20) : 10);
            float upper = HudLayout.TopAtRight(panel), at = m_LiftFrame.FitAtRight(head, y, foot, upper);
            m_LiftFrame.MoveTo(-HudLayout.Margin - (form ? KestrelChrome.Px(14) : 0), upper);
            m_Visibility.SetShown(m_LiftFooterRule, !form);
            m_Visibility.Place(m_LiftFooterRule, new Vector2(0, at), new Vector2(panel, 1));
            SetRect(m_LiftDetailsLabel?.Entity, 0, 0, details, buttonHeight);
            m_Visibility.Place(m_LiftDetailsButton, new Vector2(pad, at + top), new Vector2(details, buttonHeight));
            if (removes)
            {
                m_Visibility.Place(remove.Entity, new Vector2(stacked ? pad : pad + width - demolish, at + top + (stacked ? buttonHeight + 5 : 0)), new Vector2(demolish, buttonHeight));
                SetRect(remove.Label?.Entity, 0, 0, demolish, buttonHeight);
            }
        }

        // The ticket office is where a player looks for the prices: both passes, each with its - and +.
        private float LayTicketPrices(bool shown, float x, float y, float width)
        {
            float top = y;
            for (int i = 0; i < m_PassRows.Length; ++i)
            {
                if (!shown || !(m_Finance.PassPrice(i) is { } pass))
                {
                    m_PassRows[i].Show(false);
                    continue;
                }
                y += m_PassRows[i].Place($"{pass.Name}: {KestrelMoney.FormatMoney(pass.Price)}", pass.Note, true, pass.Price > 0, true, x, y, width) + KestrelChrome.Px(10);
            }
            return y - top;
        }

        private PisteShape m_PisteShape;
        private (ulong Piste, long Construction) m_PisteShapeOf;

        // The selected piste: the frame is the selection's, everything in it is PistePanel's.
        private void PresentPiste(IBuildingView row)
        {
            foreach (Entity part in new[] { m_LiftStateHeading?.Entity, m_LiftBodyRule, m_LiftCard, m_LiftProgressEntity, m_LiftDetail, m_LiftDetailsButton, m_LiftFooterRule, m_LiftStat[0], m_LiftStat[1], m_LiftStat[2] })
                m_Visibility.SetShown(part, false);
            m_QueueCard.Present(null, 0, 0, 0);
            m_LiftCrew.Show(false);
            LayTicketPrices(false, 0, 0, 0);
            if (m_PisteShapeOf != (row.Id, m_Resort.ConstructionVersion))
            {
                m_PisteShapeOf = (row.Id, m_Resort.ConstructionVersion);
                m_PisteShape = PisteShape.Read(row.Id);
            }
            var view = new PisteView
            {
                Row = row, About = m_Resort.About(row.Id), Surface = PisteSurface.Read(row.Id), Shape = m_PisteShape, Service = m_BuildMode.Construction.Snow.PisteOf(row.Id),
                Patrol = m_Resort.Patrol, Demolish = RemoveLabel(row.Id)
            };
            SetText(m_LiftEyebrow, PanelEyebrow(true, false, false));
            SetText(m_LiftTitle, m_Name.Shown(row.Id, row.Name));
            SetText(m_LiftSubtitle, view.Demolish == "Keep it" ? "Goes when the last people are down"
                                    : row.Built is ResortDate built && built.Year != 0 ? $"Piste, built {built.Year}" : "Piste");
            if (m_FramedSubject != (m_SelectedLift, m_SelectedBuilding))
            {
                m_FramedSubject = (m_SelectedLift, m_SelectedBuilding);
                m_LiftFrame.Rewind();
            }
            bool form = KestrelChrome.HasForm;
            float pad = PanelFrame.Pad, panel = HudLayout.Grow(form ? 318 : KestrelStyle.LiftPanelWidth + 40, 0.46f), width = panel - 2 * pad;
            float head = m_LiftFrame.Head(panel, m_LiftEyebrow, m_LiftTitle, m_LiftSubtitle, m_LiftCloseEntity, KestrelChrome.CloseSize, "flag", m_Name.Reserve(row.Id, m_LiftTitle));
            m_Name.Place(row.Id, m_LiftTitle);
            KestrelChrome.FitIcon(m_LiftCloseIcon, KestrelChrome.CloseSize, UiText.Growth);
            m_Visibility.SetShown(m_LiftRule, !form);
            m_Visibility.Place(m_LiftRule, new Vector2(0, head), new Vector2(panel, 1));
            float content = m_Piste.Present(view, m_View.Calendar, pad, form ? 0 : 7, width);
            float top = form ? KestrelChrome.Px(8) : 7, foot = top + m_Piste.FootHeight(view, width) + (form ? KestrelChrome.Px(20) : 10);
            float upper = HudLayout.TopAtRight(panel), at = m_LiftFrame.FitAtRight(head, content, foot, upper);
            m_LiftFrame.MoveTo(-HudLayout.Margin - (form ? KestrelChrome.Px(14) : 0), upper);
            m_Piste.PlaceFoot(pad, at + top, width);
        }

        private int ShownStates()
        {
            int tiles = 0;
            foreach (string key in s_StateKeys)
                if (m_Actions.TryGetValue(key, out var action) && m_Visibility.IsShown(action.Entity))
                    ++tiles;
            return tiles;
        }

        // Three tiles side by side: a lamp, the state's word and its shortcut.
        private float LayStateTiles(float x, float y, float width, float g)
        {
            int tiles = Math.Max(1, ShownStates()), n = 0;
            float tile = (width - KestrelStyle.TileGap * (tiles - 1)) / tiles, word = 13, keyLine = 10, lamp = 15 * g;
            foreach (string key in s_StateKeys)
            {
                if (!m_Actions.TryGetValue(key, out var action) || !m_Visibility.IsShown(action.Entity))
                    continue;
                word = Math.Max(word, UiText.Wrap(action.Label, tile - 4));
                if (m_ActionParts.TryGetValue(key, out var parts))
                    keyLine = Math.Max(keyLine, UiText.Wrap(parts.Key, tile - 4));
            }
            float height = Math.Max(KestrelStyle.TileHeight, 6 + lamp + 2 + word + keyLine + 4);
            foreach (string key in s_StateKeys)
            {
                if (!m_Actions.TryGetValue(key, out var action) || !m_Visibility.IsShown(action.Entity))
                    continue;
                m_Visibility.Place(action.Entity, new Vector2(x + n++ * (tile + KestrelStyle.TileGap), y), new Vector2(tile, height));
                SetRect(action.Label?.Entity, 2, 8 + lamp, tile - 4, word);
                Centre(action.Label);
                if (!m_ActionParts.TryGetValue(key, out var parts))
                    continue;
                SetRect(parts.Lamp?.Entity, (tile - lamp) * 0.5f, 6, lamp, lamp);
                SetRect(parts.Key?.Entity, 2, 8 + lamp + word, tile - 4, keyLine);
                Centre(parts.Key);
            }
            return height + KestrelStyle.PanelGap - 1;
        }

        // The same three as tags: after the eyelet the icon, then the word over its shortcut. Tags that do
        // not fit side by side hang below each other.
        private float LayStateTags(float x, float y, float width, float g)
        {
            int tags = Math.Max(1, ShownStates()), n = 0;
            float gap = KestrelChrome.Px(8), eyelet = KestrelChrome.Px(16), icon = KestrelChrome.Px(24) * g, words = 0, word = 0, keyLine = 0;
            foreach (string key in s_StateKeys)
            {
                if (!m_Actions.TryGetValue(key, out var action) || !m_Visibility.IsShown(action.Entity))
                    continue;
                m_ActionParts.TryGetValue(key, out var parts);
                words = Math.Max(words, Math.Max(UiText.Width(action.Label), UiText.Width(parts.Key)));
                word = Math.Max(word, UiText.Line(action.Label));
                keyLine = Math.Max(keyLine, UiText.Line(parts.Key));
            }
            float before = eyelet + icon + KestrelChrome.Px(6), beside = (width - gap * (tags - 1)) / tags;
            bool below = before + words + KestrelChrome.Px(6) > beside;
            float tag = below ? width : beside, height = Math.Max(icon, word + keyLine) + KestrelChrome.Px(12);
            foreach (string key in s_StateKeys)
            {
                if (!m_Actions.TryGetValue(key, out var action) || !m_Visibility.IsShown(action.Entity))
                    continue;
                m_Visibility.Place(action.Entity, below ? new Vector2(x, y + n * (height + gap)) : new Vector2(x + n * (tag + gap), y), new Vector2(tag, height));
                ++n;
                float room = tag - before - KestrelChrome.Px(4), top = (height - word - keyLine) * 0.5f;
                SetRect(action.Label?.Entity, before, top, room, word);
                if (action.Label != null)
                    action.Label.Alignment = 3;
                if (!m_ActionParts.TryGetValue(key, out var parts))
                    continue;
                SetRect(parts.Lamp?.Entity, eyelet, (height - icon) * 0.5f, icon, icon);
                SetRect(parts.Key?.Entity, before, top + word, room, keyLine);
                if (parts.Key != null)
                    parts.Key.Alignment = 3;
            }
            return (below ? tags * (height + gap) - gap : height) + KestrelChrome.Px(11);
        }

        // The same three as signs: the current state's is larger. The button is the sign itself; its
        // word and shortcut stand under it.
        private float LayStateSigns(float x, float y, float width, float g, IBuildingView building)
        {
            int columns = Math.Max(1, ShownStates()), n = 0;
            float column = width / columns, sign = KestrelChrome.Px(58) * g, current = KestrelChrome.Px(68) * g, word = 0, keyLine = 0;
            current = Math.Min(current, column - KestrelChrome.Px(6));
            sign = Math.Min(sign, current * 0.86f);
            foreach (string key in s_StateKeys)
            {
                if (!m_Actions.TryGetValue(key, out var action) || !m_Visibility.IsShown(action.Entity))
                    continue;
                word = Math.Max(word, UiText.Wrap(action.Label, column - 4));
                if (m_ActionParts.TryGetValue(key, out var parts))
                    keyLine = Math.Max(keyLine, UiText.Wrap(parts.Key, column - 4));
            }
            foreach (string key in s_StateKeys)
            {
                if (!m_Actions.TryGetValue(key, out var action) || !m_Visibility.IsShown(action.Entity))
                    continue;
                float size = IsCurrent(key, building) ? current : sign, left = x + n++ * column;
                m_Visibility.Place(action.Entity, new Vector2(left + (column - size) * 0.5f, y + (current - size) * 0.5f), new Vector2(size, size));
                // Children of the sign, so placed from its corner.
                float labelX = -(column - 4 - size) * 0.5f, below = current - (current - size) * 0.5f + KestrelChrome.Px(4);
                SetRect(action.Label?.Entity, labelX, below, column - 4, word);
                Centre(action.Label);
                if (!m_ActionParts.TryGetValue(key, out var parts))
                    continue;
                float icon = size * 0.5f;
                SetRect(parts.Lamp?.Entity, (size - icon) * 0.5f, (size - icon) * 0.5f, icon, icon);
                SetRect(parts.Key?.Entity, labelX, below + word, column - 4, keyLine);
                Centre(parts.Key);
            }
            return current + KestrelChrome.Px(4) + word + keyLine + KestrelChrome.Px(11);
        }

        // The notebook's tags write to the right of the icon; tiles and signs centre their words again.
        private static void Centre(UITextComponent text)
        {
            if (text != null && text.Alignment != 4)
                text.Alignment = 4;
        }

        private static bool IsCurrent(string key, IBuildingView row) => row != null && key switch
        {
            "Close" => row.Lifecycle == BuildingLifecycle.Closed,
            "Test" => row.Lifecycle == BuildingLifecycle.TestRun,
            _ => row.Lifecycle == BuildingLifecycle.Open
        };

        // What the thing says about itself, in its state's colour, with the test's progress.
        private float LayStatusCard(float x, float y, float width, float g, IBuildingView building)
        {
            bool testing = building?.Lifecycle == BuildingLifecycle.TestRun;
            float progress = testing ? InternalCalls.Construction_GetTestProgress(building.Id) : 0;
            m_Visibility.SetShown(m_LiftProgressEntity, testing);
            KestrelChrome.Progress(m_LiftProgress, BadgeTone.Caution, progress);
            float badge = 12 * g, left = 9 + badge + 6, text = width - left - 6;
            float summary = Math.Max(KestrelChrome.HasForm ? 0 : 42, UiText.Wrap(m_LiftSummary, text)), height = 4 + summary + 4;
            SetRect(m_LiftBadge?.Entity, 9, 4 + Math.Max(0, UiText.Line(m_LiftSummary) - badge) * 0.5f, badge, badge);
            SetRect(m_LiftGlyph?.Entity, 0, 0, badge, badge);
            SetRect(m_LiftSummary?.Entity, left, 4, text, summary);
            if (testing)
            {
                SetRect(m_LiftProgressEntity, 9, height, width - 18, 5);
                height += 12;
            }
            m_Visibility.Place(m_LiftCard, new Vector2(x, y), new Vector2(width, height));
            return height + 6;
        }

        // Riders, queue and line as three cards; fewer in a row when their numbers need the room.
        private float LayStats(float x, float y, float width)
        {
            float need = 0, title = 9, value = 13, note = 10;
            for (int i = 0; i < LiftStats; ++i)
            {
                need = Math.Max(need, Math.Max(UiText.Width(m_LiftStatTitle[i]), Math.Max(UiText.Width(m_LiftStatValue[i]), UiText.Width(m_LiftStatNote[i]))) + 10);
                title = Math.Max(title, UiText.Line(m_LiftStatTitle[i]));
                value = Math.Max(value, UiText.Line(m_LiftStatValue[i]));
                note = Math.Max(note, UiText.Line(m_LiftStatNote[i]));
            }
            // At 100 % the authored thirds hold every number the game shows.
            int columns = UiText.Growth < 1.05f ? LiftStats : Math.Max(1, Math.Min(LiftStats, (int)((width + KestrelStyle.TileGap) / (need + KestrelStyle.TileGap))));
            float card = (width - KestrelStyle.TileGap * (columns - 1)) / columns, height = Math.Max(40, 4 + title + value + note + 4);
            for (int i = 0; i < LiftStats; ++i)
            {
                m_Visibility.Place(m_LiftStat[i], new Vector2(x + i % columns * (card + KestrelStyle.TileGap), y + i / columns * (height + KestrelStyle.TileGap)), new Vector2(card, height));
                SetRect(m_LiftStatTitle[i]?.Entity, 7, 4, card - 9, title);
                SetRect(m_LiftStatValue[i]?.Entity, 7, 4 + title, card - 9, value);
                SetRect(m_LiftStatNote[i]?.Entity, 7, 4 + title + value, card - 9, note);
            }
            return (LiftStats + columns - 1) / columns * (height + KestrelStyle.TileGap);
        }

        // The queue as the panel's largest words; past the wait guests accept, the wait is red and says so.
        private float LayQueueFigure(float x, float y, float width, ILiftView line)
        {
            const int queue = 1;
            UITextComponent value = m_LiftStatValue[queue], note = m_LiftStatNote[queue];
            m_Visibility.SetShown(m_LiftStatTitle[queue]?.Entity, false);
            bool late = line is ILiftQueueView view && view.QueueTooLong;
            if (note != null)
            {
                SetText(note, late ? $"wait {line.WaitMinutes} min, too long" : $"wait {line.WaitMinutes} min");
                note.Color = late ? KestrelStyle.StateClosedText : KestrelStyle.Text;
            }
            float first = UiText.Width(value), second = UiText.Width(note), gap = KestrelChrome.Px(16);
            float tall = UiText.Line(value), low = UiText.Line(note);
            bool beside = first + gap + second <= width;
            SetRect(value?.Entity, 0, 0, Math.Min(first, width), tall);
            SetRect(note?.Entity, beside ? first + gap : 0, beside ? (tall - low) * 0.5f : tall, Math.Min(second, width), low);
            float height = beside ? tall : tall + low;
            m_Visibility.Place(m_LiftStat[queue], new Vector2(x, y), new Vector2(width, height));
            return height + KestrelChrome.Px(4);
        }

        // Riders and the line under a rule at the end: a caption over its value, wrapping as they need.
        private float LayFacts(float x, float y, float width)
        {
            m_Visibility.Place(m_LiftStat[0], new Vector2(x, y), new Vector2(width, 1));
            float at = 0, top = y + KestrelChrome.Px(8), row = 0;
            foreach (int i in new[] { 0, 2 })
            {
                float title = UiText.Line(m_LiftStatTitle[i]), value = UiText.Line(m_LiftStatValue[i]), note = UiText.Line(m_LiftStatNote[i]);
                float need = Math.Max(UiText.Width(m_LiftStatTitle[i]), Math.Max(UiText.Width(m_LiftStatValue[i]), UiText.Width(m_LiftStatNote[i])));
                if (at > 0 && at + need > width)
                {
                    at = 0;
                    top += row;
                    row = 0;
                }
                m_Visibility.Place(m_LiftStat[i], new Vector2(x + at, top), new Vector2(need, title + value + note));
                SetRect(m_LiftStatTitle[i]?.Entity, 0, 0, need, title);
                SetRect(m_LiftStatValue[i]?.Entity, 0, title, need, value);
                SetRect(m_LiftStatNote[i]?.Entity, 0, title + value, need, note);
                row = Math.Max(row, title + value + note + KestrelChrome.Px(8));
                at += need + KestrelChrome.Px(28);
            }
            return top + row - y;
        }

        private void StyleLiftCard()
        {
            KestrelChrome.Inset(m_LiftCard?.GetComponent<UIPanelComponent>(),
                                KestrelStyle.CompositeOver(KestrelStyle.ToneSoft(m_LiftTone), KestrelStyle.CompositeOver(KestrelStyle.SurfaceInset, KestrelStyle.Surface)),
                                KestrelStyle.ToneBorder(m_LiftTone));
            KestrelChrome.Pill(m_LiftBadge, KestrelStyle.Tone(m_LiftTone), Vector4.Zero);
            KestrelStyle.BadgeGlyphColor(m_LiftGlyph, m_LiftTone);
            if (m_LiftGlyph != null)
                m_LiftGlyph.FontSize = KestrelChrome.MicroType;
            KestrelChrome.Small(m_LiftSummary, muted: false);
        }

        private void StyleInfoPanel()
        {
            bool form = KestrelChrome.HasForm;
            m_LiftFrame.ApplyStyle(UiPart.Subject);
            KestrelChrome.Caps(m_LiftEyebrow, accent: true);
            KestrelChrome.PlateTitle(m_LiftTitle);
            KestrelChrome.PlateSmall(m_LiftSubtitle);
            KestrelChrome.Small(m_LiftDetailText);
            KestrelChrome.Caps(m_LiftStateHeading);
            KestrelChrome.Rule(m_LiftRule?.GetComponent<UIPanelComponent>());
            KestrelChrome.Rule(m_LiftFooterRule?.GetComponent<UIPanelComponent>());
            KestrelChrome.Rule(m_LiftBodyRule?.GetComponent<UIPanelComponent>());
            StyleLiftCard();
            for (int i = 0; i < LiftStats; ++i)
            {
                var card = m_LiftStat[i]?.GetComponent<UIPanelComponent>();
                m_Visibility.SetShown(m_LiftStatTitle[i]?.Entity, true);
                KestrelChrome.Caps(m_LiftStatTitle[i], accent: !form);
                KestrelChrome.Value(m_LiftStatValue[i]);
                KestrelChrome.Small(m_LiftStatNote[i]);
                if (form)
                    KestrelChrome.Clear(card);
                else
                    KestrelChrome.Inset(card);
            }
            if (form)
            {
                foreach (var text in new[] { m_LiftStatValue[1], m_LiftStatNote[1] })
                {
                    if (text == null)
                        continue;
                    text.SetFont(KestrelStyle.DisplayFont);
                    text.FontSize = KestrelChrome.BodyType * (text == m_LiftStatValue[1] ? 1.9f : 1.3f);
                }
            }
            m_QueueCard?.ApplyStyle();
            m_Piste?.ApplyStyle();
            m_LiftCrew?.ApplyStyle();
            foreach (CrewRow row in m_PassRows)
                row?.ApplyStyle();
            KestrelChrome.IconButton(m_LiftCloseEntity?.GetComponent<UIButtonComponent>());
            KestrelChrome.Icon(m_LiftCloseIcon, "close", KestrelChrome.KnobInk);
            KestrelChrome.Control(m_LiftDetailsButton?.GetComponent<UIButtonComponent>());
            KestrelChrome.Small(m_LiftDetailsLabel, muted: false);
        }
    }
}
