using System;
using System.Collections.Generic;
using System.Linq;
using System.Runtime.InteropServices;
using Kestrel.UI;
using OloEngine;

namespace Kestrel
{
    public static class BuildModeChecks
    {
        private static void Require(bool good, string description)
        {
            if (!good)
                throw new InvalidOperationException(description);
        }

        private static BuildingDefinition[] Definitions(long price) => Enumerable.Range(0, 12)
            .Select(i => new BuildingDefinition($"building.{i}", $"Building {i}", new Vector3(1), price, (uint)i)).ToArray();

        // The script-core test calls this without an active game module.
        public static void Run()
        {
            ulong revision = 1;
            BuildingDefinition[] buildings = Definitions(200);
            var catalog = new BuildToolCatalog(() => revision, () => (buildings, buildings == null ? "refused content" : null));
            catalog.Load();
            catalog.PressKey(1);
            catalog.PressKey(1);
            Require(catalog.SelectedBuilding.Id == "building.10", "second keypress reaches the second row");
            buildings = Definitions(300).Reverse().ToArray();
            ++revision;
            Require(catalog.RefreshIfStale(), "catalog refreshes on revision change");
            Require(catalog.SelectedBuilding.Id == "building.10" && catalog.SelectedBuilding.Cost == 300, "selection follows the ID and sees the new price");
            buildings = null;
            ++revision;
            catalog.RefreshIfStale();
            Require(catalog.SelectedBuilding == null && catalog.Problem == "refused content", "refused content clears the tools");

            CheckBuildRequest();
            CheckTrail();
            CheckFootprintFit();
            CheckMenuAndAvailability();
            CheckBuiltRows();
            CheckOverlayControl();
            CheckLiveNotes();
            CheckPointer();
            Require(Marshal.SizeOf<ConstructionCommands.Placement>() == 192, "native placement payload size");
        }

        // The pointer tells what the mouse does now (#2205).
        private static void CheckPointer()
        {
            const StrategyCameraGesture none = StrategyCameraGesture.None;
            Require(PointerChoice.For(none, false, true, false) == PointerShape.Select, "no tool selects");
            Require(PointerChoice.For(none, true, true, false) == PointerShape.Build, "a tool that can build here says so");
            Require(PointerChoice.For(none, true, true, true) == PointerShape.NotAllowed, "and says when a click would do nothing");
            Require(PointerChoice.For(none, true, false, true) == PointerShape.Select, "over a panel the pointer selects");
            Require(PointerChoice.For(StrategyCameraGesture.Turn, true, true, true) == PointerShape.Turn &&
                    PointerChoice.For(StrategyCameraGesture.Grab, true, false, false) == PointerShape.Drag,
                    "what the hand holds comes first, also when the pointer has run over a panel");
        }

        private static void CheckTrail()
        {
            Require(TrailTool.ApplyNameInput("B", "aa\u00df", out _) == "Baa\u00df", "preserve order, duplicates and the keyboard layout");
            string almost = new string('a', 31);
            Require(TrailTool.ApplyNameInput(almost, "\U0001F3BF", out _) == almost, "a full name does not split a surrogate pair");
            Require(TrailTool.ApplyNameInput("A", "\bB", out _) == "B" && TrailTool.ApplyNameInput("A", "B\b", out _) == "A",
                    "a backspace stays in order with the next typed character");
            Require(TrailTool.ApplyNameInput("A", "\U0001F3BF\bB\rC", out char finish) == "AB" && finish == '\r',
                    "a backspace deletes a whole character and Enter ends this edit");
            Require(TrailTool.ApplyNameInput(almost + "x", "y\bz", out _) == almost + "z", "a full name still accepts edits");
            int button = 2;
            Require(!ButtonClick.Advance(ref button, 1, false) && !ButtonClick.Advance(ref button, 1, true),
                    "a speed-button release during naming cannot fire afterwards");
            bool held = false;
            Require(TrailTool.Pressed(ref held, true, true) && !TrailTool.Pressed(ref held, true, true) &&
                    !TrailTool.Pressed(ref held, false, false) && TrailTool.Pressed(ref held, false, true),
                    "one letter per held key, and a short tap between ticks still counts");
            Require(Marshal.SizeOf<TrailTool.Command>() == 392, "native trail payload size");
            var sketch = new TrailTool();
            sketch.Place(new Vector3(1, 0, 3), 9, false);
            Require(!sketch.Confirm(true, true), "one point cannot be built");
            sketch.Place(new Vector3(2, 0, 4), 0, false);
            Require(!sketch.Confirm(true, false) && !sketch.Confirm(false, false) && sketch.Confirm(true, true),
                    "a held Enter does not buy a run when the second point appears");
            sketch.Resize(2);
            sketch.Place(new Vector3(5, 0, 7), 12, true);
            var command = sketch.Payload(1, 2);
            Require(command.Count == 2 && command.From == 9 && command.To == 12 && command.Points[2] == 500 &&
                    command.Points[3] == 700 && command.Widths[1] == command.Widths[0] + 200, "move, snap and resize just the selected point");
            sketch.Delete();
            Require(sketch.Payload(1, 2).Count == 1, "delete a point without committing a trail");
            for (int i = 1; i <= TrailTool.DrawLimit; ++i)
                sketch.Place(new Vector3(10 + i, 0, 3), 0, false);
            Require(sketch.Payload(1, 2).Count == 12 && sketch.EditRefusal?.Contains("12 points") == true,
                    "refuse point thirteen visibly and preserve the original sketch");
            sketch.Delete();
            Require(sketch.EditRefusal == null, "deleting a point makes room again");
            sketch = new TrailTool();
            sketch.Place(new Vector3(1, 0, 3), 9, false);
            sketch.Place(new Vector3(90, 0, 3), 12, false);
            sketch.Place(new Vector3(200, 0, 3), 0, false);
            Require(sketch.Payload(1, 2).Count == 2 && sketch.Payload(1, 2).To == 12, "a click beyond the station the piste ends at adds nothing");

            CheckTrailBuildSign();
            CheckTrailRightClick();
        }

        // #2287 item 2: right-click without drag deletes the pointed-at point or the last point.
        private static void CheckTrailRightClick()
        {
            bool wasDown = false, started = false, dragged = false;
            Vector2 press = Vector2.Zero;
            // Clean click over world fires on release.
            Require(!TrailTool.PollRightClick(ref wasDown, ref started, ref dragged, ref press, true, true, new Vector2(100, 100)), "press does not fire");
            Require(!TrailTool.PollRightClick(ref wasDown, ref started, ref dragged, ref press, true, true, new Vector2(102, 102)), "tiny jitter is not a drag");
            Require(TrailTool.PollRightClick(ref wasDown, ref started, ref dragged, ref press, false, true, new Vector2(102, 102)), "release within slop fires right-click");

            // Right-drag (turning the camera) must not fire.
            Require(!TrailTool.PollRightClick(ref wasDown, ref started, ref dragged, ref press, true, true, new Vector2(100, 100)), "drag press");
            Require(!TrailTool.PollRightClick(ref wasDown, ref started, ref dragged, ref press, true, true, new Vector2(120, 100)), "drag move");
            Require(!TrailTool.PollRightClick(ref wasDown, ref started, ref dragged, ref press, false, true, new Vector2(100, 100)), "drag release does not delete even if cursor returns");

            // Slow right-drag start (4 px at 1080p > 3.24 px threshold) that turns the camera must not delete.
            Require(!TrailTool.PollRightClick(ref wasDown, ref started, ref dragged, ref press, true, true, new Vector2(100, 100), 1080f, false), "slow drag press");
            Require(!TrailTool.PollRightClick(ref wasDown, ref started, ref dragged, ref press, true, true, new Vector2(104, 100), 1080f, true), "slow drag turns camera");
            Require(!TrailTool.PollRightClick(ref wasDown, ref started, ref dragged, ref press, false, true, new Vector2(100, 100), 1080f, false), "release after camera held pointer must not delete");

            // Press followed by a distant release in the very next update must not delete.
            Require(!TrailTool.PollRightClick(ref wasDown, ref started, ref dragged, ref press, true, true, new Vector2(100, 100), 1080f, false), "consecutive press");
            Require(!TrailTool.PollRightClick(ref wasDown, ref started, ref dragged, ref press, false, true, new Vector2(140, 100), 1080f, false), "distant release on next update must not delete");

            // Press or release off the world must not fire.
            Require(!TrailTool.PollRightClick(ref wasDown, ref started, ref dragged, ref press, true, false, new Vector2(10, 10)), "press on panel");
            Require(!TrailTool.PollRightClick(ref wasDown, ref started, ref dragged, ref press, false, true, new Vector2(10, 10)), "release after panel press does not fire");

            // DeleteAt removes the pointed-at point, else the last point — even from ~600 m away where width grips overlap the centre.
            var sketch = new TrailTool();
            sketch.Eye = new Vector3(80, 600, 100);
            sketch.Place(new Vector3(30, 0, 100), 0, false);
            sketch.Place(new Vector3(80, 0, 100), 0, false);
            sketch.Place(new Vector3(130, 0, 100), 0, false);
            Require(sketch.DeleteAt(new Vector3(80, 0, 100)) && sketch.Count == 2 &&
                    sketch.Payload(1, 2).Points[0] == 3000 && sketch.Payload(1, 2).Points[2] == 13000,
                    "right-clicking a point at 600 m deletes that point, not the last point");
            Require(sketch.DeleteAt(new Vector3(500, 0, 500)) && sketch.Count == 1 &&
                    sketch.Payload(1, 2).Points[0] == 3000,
                    "right-clicking away from any point deletes the last point");
            Require(sketch.DeleteAt(null) && sketch.Count == 0 && !sketch.DeleteAt(null),
                    "right-clicking deletes the final point and is a no-op on an empty sketch");

            // A refused 13th point sets EditRefusal without disabling Build for the valid 12-point sketch
            // (tested via SketchRefusal + IsSketchBuildable so this check needs no active game module).
            var full = new TrailTool();
            for (int i = 0; i < TrailTool.DrawLimit; ++i)
                full.Place(new Vector3(30 + i * 20, 0, 100), 0, false);
            Require(!full.Insert(TrailTool.DrawLimit, new Vector3(300, 0, 100), 0, 1200) && full.EditRefusal != null,
                    "13th point is refused with EditRefusal");
            Require(full.SketchRefusal == null &&
                    TrailTool.IsSketchBuildable(true, false, false, full.Count, full.SketchRefusal, null, 1),
                    "refused 13th point must not disable Build for an otherwise valid 12-point sketch");
            Require(TrailTool.ReadoutWithFallback("New piste\nHint", "Too steep", signShowsReason: false) == "New piste\nToo steep" &&
                    TrailTool.ReadoutWithFallback("New piste\nHint", "Too steep", signShowsReason: true) == "New piste\nHint",
                    "readout carries the refusal only when the floating sign does not show it");
        }

        // #2287 item 1: floating Build/Cancel buttons stay inside the safe room, never overlap panels,
        // carry a non-colour reason beside the disabled button, and use "Change" when editing.
        private static void CheckTrailBuildSign()
        {
            Require(TrailBuildSign.ActionWord(false) == "Build" && TrailBuildSign.ActionWord(true) == "Change",
                    "new piste says Build, edit piste says Change");
            var safe = new Vector4(120, 64, 960, 640);
            var buttons = new Vector2(160, 34);
            var reason = new Vector2(190, 36);
            const float gap = 6;

            // Off-screen / panel edges: buttons always stay strictly inside safeRoom.
            foreach (Vector2 anchor in new[] { new Vector2(-50, -20), new Vector2(1400, 800), new Vector2(130, 70), new Vector2(950, 635), new Vector2(500, 300) })
            {
                var (pos, _, _) = TrailBuildSign.Place(anchor, buttons, Vector2.Zero, safe, gap);
                Require(pos.X >= safe.X - 0.01f && pos.Y >= safe.Y - 0.01f &&
                        pos.X + buttons.X <= safe.Z + 0.01f && pos.Y + buttons.Y <= safe.W + 0.01f,
                        $"buttons must stay inside safe room for anchor ({anchor.X}, {anchor.Y})");
            }

            // Reason stands beside the buttons without overlapping them or leaving safeRoom.
            var (bRight, rRight, onLeftRight) = TrailBuildSign.Place(new Vector2(500, 300), buttons, reason, safe, gap);
            Require(!onLeftRight && rRight.X >= bRight.X + buttons.X + gap - 0.01f &&
                    rRight.X + reason.X <= safe.Z + 0.01f && rRight.Y >= safe.Y - 0.01f && rRight.Y + reason.Y <= safe.W + 0.01f,
                    "reason stands to the right of Build/Cancel when there is room");

            // Near the right panel edge: reason flips to the left of Build/Cancel instead of overlapping the right panel.
            var (bEdge, rEdge, onLeftEdge) = TrailBuildSign.Place(new Vector2(955, 300), buttons, reason, safe, gap);
            Require(onLeftEdge && rEdge.X >= safe.X - 0.01f && rEdge.X + reason.X + gap <= bEdge.X + 0.01f &&
                    bEdge.X + buttons.X <= safe.Z + 0.01f,
                    "reason flips to the left near the right panel edge");

            // Narrow room between two open panels: reason stacks cleanly below buttons without overlapping.
            var narrow = new Vector4(360, 64, 620, 640);
            var (bNarrow, rNarrow, _) = TrailBuildSign.Place(new Vector2(480, 300), buttons, reason, narrow, gap);
            Require(bNarrow.X >= narrow.X - 0.01f && bNarrow.X + buttons.X <= narrow.Z + 0.01f &&
                    rNarrow.X >= narrow.X - 0.01f && rNarrow.X + reason.X <= narrow.Z + 0.01f &&
                    rNarrow.Y >= bNarrow.Y + buttons.Y + gap - 0.01f && rNarrow.Y + reason.Y <= narrow.W + 0.01f,
                    "in a narrow gap between panels the reason stacks below the buttons inside safeRoom");

            // Obstacle avoidance: HUD Feed or Run Hover inside safeRoom must never cover the buttons or reason.
            var feed = new Vector4(120, 64, 420, 140);
            var (bFeed, _, _) = TrailBuildSign.Place(new Vector2(300, 120), buttons, Vector2.Zero, safe, gap, feed);
            bool overlapsFeed = bFeed.X < feed.Z && bFeed.X + buttons.X > feed.X && bFeed.Y < feed.W && bFeed.Y + buttons.Y > feed.Y;
            Require(!overlapsFeed && bFeed.X >= safe.X - 0.01f && bFeed.Y >= safe.Y - 0.01f &&
                    bFeed.X + buttons.X <= safe.Z + 0.01f && bFeed.Y + buttons.Y <= safe.W + 0.01f,
                    "buttons dodge HUD Feed inside safeRoom instead of hiding behind it");

            // #2287 item 3: width metre sign formats metres cleanly, stays inside safeRoom and clears the Build buttons.
            Require(TrailBuildSign.FormatWidth(2400) == "24 m" && TrailBuildSign.FormatWidth(1250) == "12.5 m",
                    "width sign formats whole and half metres");
            var tagSize = new Vector2(48, 22);
            Vector2 wPos = TrailBuildSign.PlaceWidthTag(new Vector2(420, 300), new Vector2(480, 300), tagSize, safe, Vector4.Zero, 10);
            Require(wPos.X >= 490 - 0.01f && wPos.X + tagSize.X <= safe.Z + 0.01f && wPos.Y >= safe.Y - 0.01f && wPos.Y + tagSize.Y <= safe.W + 0.01f,
                    "width tag stands beside the outer right edge grip inside safeRoom");
            var avoid = new Vector4(480, 280, 640, 314);
            Vector2 wClear = TrailBuildSign.PlaceWidthTag(new Vector2(420, 300), new Vector2(480, 300), tagSize, safe, avoid, 10);
            Require(wClear.Y >= avoid.W - 0.01f || wClear.Y + tagSize.Y <= avoid.Y + 0.01f,
                    "width tag nudges clear of the Build/Cancel buttons when they would overlap");

            // Moving/hovered sign and press-hold-release capture: clicking Build or Cancel never
            // leaks through to the mountain even if the sign shifts mid-click.
            Require(TrailBuildSign.HoldsPosition(true, true, sameAnchor: true, pointerInside: true, buttonPressed: false) &&
                    TrailBuildSign.HoldsPosition(true, true, sameAnchor: true, pointerInside: false, buttonPressed: true) &&
                    !TrailBuildSign.HoldsPosition(true, true, sameAnchor: true, pointerInside: false, buttonPressed: false) &&
                    !TrailBuildSign.HoldsPosition(true, true, sameAnchor: false, pointerInside: true, buttonPressed: false),
                    "sign holds its position while hovered or pressed on the same anchor, and moves for a new point");
            var vp = KestrelStyle.CanvasSize;
            // Setting a point near the top-left edge must never spawn the Build button under the cursor,
            // so clicking nearby snow after the double-click window never triggers Build by accident.
            var cornerCursor = new Vector2(140, 80);
            Vector4 cursorClearance = TrailBuildSign.CursorClearanceBox(cornerCursor, vp, 36);
            var (bClear, _, _) = TrailBuildSign.Place(cornerCursor, buttons, Vector2.Zero, safe, gap, cursorClearance);
            var bClearBox = new Vector4(bClear.X, bClear.Y, bClear.X + buttons.X, bClear.Y + buttons.Y);
            Require(!TrailBuildSign.PointInBox(cornerCursor, vp, bClearBox) &&
                    !TrailBuildSign.PointInBox(new Vector2(cornerCursor.X + 20, cornerCursor.Y + 20), vp, bClearBox),
                    "newly placed sign dodges the cursor so clicking nearby snow never hits Build");
            var signBox = new Vector4(400, 300, 560, 340);
            Require(TrailBuildSign.PointInBox(new Vector2(450, 320), vp, signBox) &&
                    !TrailBuildSign.PointInBox(new Vector2(200, 320), vp, signBox),
                    "previous-frame sign box catches clicks on a moving sign");
            bool wasLeft = false, captured = false;
            Require(!TrailBuildSign.PollWorldConfirm(true, ref wasLeft, ref captured, overWorld: false) && captured,
                    "press on Build/Cancel captures the pointer and never confirms a mountain point");
            Require(!TrailBuildSign.PollWorldConfirm(true, ref wasLeft, ref captured, overWorld: true) && captured,
                    "holding after pressing Build/Cancel keeps the pointer captured even if the sign moves");
            Require(!TrailBuildSign.PollWorldConfirm(false, ref wasLeft, ref captured, overWorld: true) && !captured,
                    "release clears UI capture without confirming a mountain point");
            Require(TrailBuildSign.PollWorldConfirm(true, ref wasLeft, ref captured, overWorld: true) && !captured,
                    "a fresh click on open snow confirms normally");
            Require(!TrailBuildSign.PollWorldConfirm(false, ref wasLeft, ref captured, overWorld: true),
                    "release after a world click does not double-confirm");

            // Press and release must be on the same button: a drag starting on the mountain or on another button never fires Build/Cancel.
            bool originWasLeft = false;
            int pressedBtn = 0;
            TrailBuildSign.UpdatePressOrigin(true, ref originWasLeft, ref pressedBtn, overBuild: false, overCancel: false);
            TrailBuildSign.UpdatePressOrigin(true, ref originWasLeft, ref pressedBtn, overBuild: true, overCancel: false);
            TrailBuildSign.UpdatePressOrigin(false, ref originWasLeft, ref pressedBtn, overBuild: true, overCancel: false);
            Require(!TrailBuildSign.AcceptButtonClick(true, pressedBtn, 1),
                    "drag from mountain released over Build must not activate Build");
            pressedBtn = 0;
            TrailBuildSign.UpdatePressOrigin(true, ref originWasLeft, ref pressedBtn, overBuild: true, overCancel: false);
            TrailBuildSign.UpdatePressOrigin(false, ref originWasLeft, ref pressedBtn, overBuild: false, overCancel: true);
            Require(!TrailBuildSign.AcceptButtonClick(true, pressedBtn, 2),
                    "press on Build released over Cancel must not activate Cancel");
            pressedBtn = 0;
            TrailBuildSign.UpdatePressOrigin(true, ref originWasLeft, ref pressedBtn, overBuild: true, overCancel: false);
            TrailBuildSign.UpdatePressOrigin(false, ref originWasLeft, ref pressedBtn, overBuild: true, overCancel: false);
            Require(TrailBuildSign.AcceptButtonClick(true, pressedBtn, 1),
                    "press and release on Build activates Build");

            // When a reason plate ("Building...") becomes visible while buttons are held, place it beside
            // the held buttons rather than reusing (0, 0).
            Vector2 heldButtons = new Vector2(400, 300);
            Vector2 heldReason = TrailBuildSign.PlaceReasonBeside(heldButtons, buttons, reason, safe, gap);
            Require(heldReason.X >= heldButtons.X + buttons.X + gap - 0.01f &&
                    heldReason.Y >= safe.Y - 0.01f && heldReason.Y + reason.Y <= safe.W + 0.01f,
                    "newly shown reason beside held buttons stands at the sign, never at (0, 0)");

            // Narrow safe room: FitsInRoom refuses when panels leave less width than Build+Cancel.
            var narrowRoom = new Vector4(400, 64, 500, 640);
            Require(!TrailBuildSign.FitsInRoom(buttons, Vector2.Zero, narrowRoom),
                    "narrow room narrower than buttons reports does not fit instead of overflowing onto panels");

            // Diagonal obstacle search: when one obstacle blocks X and another blocks Y, Place finds the clear diagonal corner.
            var diagRoom = new Vector4(100, 100, 600, 500);
            var obsTop = new Vector4(100, 100, 420, 260);
            var obsRight = new Vector4(360, 100, 600, 380);
            var (diagPos, _, _) = TrailBuildSign.Place(new Vector2(300, 240), buttons, Vector2.Zero, diagRoom, gap, obsTop, obsRight);
            bool clearsTop = diagPos.Y >= obsTop.W - 0.01f || diagPos.Y + buttons.Y <= obsTop.Y + 0.01f || diagPos.X >= obsTop.Z - 0.01f || diagPos.X + buttons.X <= obsTop.X + 0.01f;
            bool clearsRight = diagPos.Y >= obsRight.W - 0.01f || diagPos.Y + buttons.Y <= obsRight.Y + 0.01f || diagPos.X >= obsRight.Z - 0.01f || diagPos.X + buttons.X <= obsRight.X + 0.01f;
            Require(clearsTop && clearsRight && diagPos.X >= diagRoom.X - 0.01f && diagPos.X + buttons.X <= diagRoom.Z + 0.01f &&
                    diagPos.Y >= diagRoom.Y - 0.01f && diagPos.Y + buttons.Y <= diagRoom.W + 0.01f,
                    "Place finds a diagonal clear corner when two obstacles block single-axis moves");
        }

        // The receipt lifecycle, with the module's status and refusal reason faked by id.
        private static void CheckBuildRequest()
        {
            var status = new System.Collections.Generic.Dictionary<ulong, CommandStatus>();
            var request = new BuildRequest(id => status.TryGetValue(id, out CommandStatus s) ? s : CommandStatus.Unknown,
                                           id => id == 8 ? "Not enough funds: the hut costs 250" : "");
            Require(request.State == BuildRequestState.Idle && !request.Poll(), "a new request is idle");

            Require(request.Track(new CommandReceipt(0, "The world is not running"), "placed") &&
                    request.State == BuildRequestState.Refused && request.Message == "The world is not running",
                    "a receipt refused at submission is refused at once, with its reason");

            status[7] = CommandStatus.Queued;
            Require(request.Track(new CommandReceipt(7, null), "Hut placed") && request.IsPending && request.PendingId == 7,
                    "an accepted receipt is pending");
            Require(!request.Track(new CommandReceipt(9, null), "other") && request.PendingId == 7,
                    "a second decision waits for the first outcome");
            Require(!request.Poll() && request.IsPending, "queued stays pending");
            status[7] = CommandStatus.Applied;
            Require(request.Poll() && request.State == BuildRequestState.Applied && request.Message == "Hut placed" &&
                    request.PendingId == 0 && !request.Poll(), "applied reports the completion once");

            status[8] = CommandStatus.Refused;
            Require(request.Track(new CommandReceipt(8, null), "Hut placed") && request.Poll() &&
                    request.State == BuildRequestState.Refused && request.Message == "Not enough funds: the hut costs 250",
                    "a refusal at the command point carries the module's reason");

            Require(request.Track(new CommandReceipt(10, null), "x") && request.Poll() &&
                    request.State == BuildRequestState.Refused && request.Message.Contains("no longer available"),
                    "an unknown outcome is reported, not left pending");

            // A refused move leaves the sign in hand, at once or at the tick; one carried out empties it.
            var signs = new SignTool();
            signs.PickUp(3, "Marker 3");
            signs.Sent(request, new CommandReceipt(0, "Too far from its piste."), "moved", true);
            Require(signs.Submitted && signs.Carrying && request.Message == "Too far from its piste.", "a move refused at once leaves the sign in hand");
            signs.Sent(request, new CommandReceipt(8, null), "moved", true);
            Require(request.IsPending && request.Poll(), "the sign's command is over");
            signs.Outcome(request);
            Require(signs.Carrying && request.State == BuildRequestState.Refused, "a move refused at the tick leaves the sign in hand");
            signs.Sent(request, new CommandReceipt(7, null), "removed", false);
            Require(request.Poll(), "another command is over");
            signs.Outcome(request);
            Require(signs.Carrying, "another command does not empty the hand");
            signs.Sent(request, new CommandReceipt(7, null), "moved", true);
            Require(request.Poll(), "the sign's second move is over");
            signs.Outcome(request);
            Require(!signs.Carrying, "a sign that was moved is out of the hand");
        }

        private sealed class Locks : IBuildAvailability
        {
            public ulong Revision { get; set; } = 1;
            public string Locked;
            public string LockedReason(string definitionId) => definitionId == Locked ? "Needs research: Lifts (from 1955)" : null;
        }

        // The menu shows what can be built with its cost, hides what is locked and greys out
        // what the funds cannot pay, with the reason in words (#1754 seam).
        private static void CheckMenuAndAvailability()
        {
            var locks = new Locks { Locked = "building.3" };
            BuildingDefinition[] buildings = Definitions(200);
            var catalog = new BuildToolCatalog(() => 1, () => (buildings, null), locks);
            catalog.Load();
            Require(catalog.Buildings.Length == 11 && Array.TrueForAll(catalog.Buildings, b => b.Id != "building.3"),
                    "a locked building is hidden from the tools and the menu");
            Require(!catalog.Select("building.3") && catalog.Select("building.4") && catalog.SelectedBuilding.Id == "building.4",
                    "the menu selects an offered building by ID, never a locked one");
            Require(catalog.Defined.Length == 12, "names cover every defined building, locked ones too");
            ulong generation = catalog.Generation;
            locks.Locked = null;
            ++locks.Revision;
            Require(catalog.RefreshIfStale() && catalog.Buildings.Length == 12 && catalog.SelectedBuilding.Id == "building.4",
                    "an availability change re-filters and keeps the selection");
            Require(catalog.Revision == 1 && catalog.Generation != generation,
                    "an unlock alone (content unchanged) still moves the generation, so cached names rebuild");

            var waits = new BuildToolCatalog(() => 1, () => (new[] { buildings[0], new BuildingDefinition("building.waits", "Waits", new Vector3(1), 1, 99, offered: false) }, null), locks);
            waits.Load();
            Require(waits.Buildings.Length == 1 && !waits.Select("building.waits") && waits.Defined.Length == 2, "one without an effect is not offered, but keeps its name");
            locks.Locked = "building.0";
            waits = new BuildToolCatalog(() => 1, () => (new[] { new BuildingDefinition("building.waits", "Waits", new Vector3(1), 1, 99, offered: false), buildings[0] }, null), locks);
            waits.Load();
            Require(waits.AllLocked && waits.Problem.Contains("Needs research"), "and it is not the one that says why nothing is unlocked");
            locks.Locked = null;

            BuildMenuRow[] rows = BuildMenuModel.Buildings(catalog, 100);
            Require(rows.Length == 12 && Array.TrueForAll(rows, r => !r.Enabled && r.Reason == "Needs 2, funds 1" && r.Detail == "2" && r.Glyph == "$"),
                    $"an unaffordable building is greyed out with the reason in words: {rows[0].Reason}");
            rows = BuildMenuModel.Buildings(catalog, 200);
            Require(Array.TrueForAll(rows, r => r.Enabled && r.Reason == null), "a building the funds cover can be chosen");
            Require(Array.Exists(rows, r => r.Selected && r.Id == "building.4"), "the selected tool is marked in the menu");
            Require(BuildMenuModel.Buildings(catalog, null)[0].Reason == "Funds unavailable", "unknown funds are said, not guessed");

            var lifts = new[] { new LiftOffer("lift.t_bar", "T-bar", 800_000, 2_000, 60_000), new LiftOffer("lift.chair", "Chairlift", 2_000_000, 6_000, 150_000) };
            locks.Locked = "lift.chair";
            BuildMenuRow[] liftRows = BuildMenuModel.Lifts(lifts, locks, 1_000_000, "lift.t_bar");
            Require(liftRows.Length == 1 && liftRows[0].Detail == "8,000 + 20/m + 600/tower" && liftRows[0].Enabled && liftRows[0].Selected &&
                        liftRows[0].Reason == null,
                    "a lift type is listed with its price per metre and per tower and can be chosen; a locked one is hidden");
            liftRows = BuildMenuModel.Lifts(lifts, locks, 500_000);
            Require(!liftRows[0].Enabled && liftRows[0].Reason == "Needs 8,000, funds 5,000" && !liftRows[0].Selected,
                    $"a lift type the funds cannot start is greyed out with the reason: {liftRows[0].Reason}");
        }

        private sealed class FakeOverlaySource : IMapOverlaySource
        {
            public ulong Rev = 5;
            public string Refusal;
            public int Fields;

            public string Describe(MapOverlay overlay) => overlay == MapOverlay.Slope
                ? "Slope\n0\tsolid\t0 0 1\tUp to 25 %: Blue grade\n4\tdots\t0.5 0.1 0.7\tOver 100 %: steeper than any grade\n--"
                : overlay == MapOverlay.Guests ? "Guests\n0\tsolid\t0 0 1\tQuiet run\n--\n" + Queue : "Run difficulty\n--";

            public string Queue = "Lift #1: 120 waiting, 14 min.";

            public bool ChangeWhileBuilding;

            public string GetField(MapOverlay overlay, out byte[] classes, out int width, out int height, out ulong terrain)
            {
                ++Fields;
                if (ChangeWhileBuilding)
                {
                    ChangeWhileBuilding = false;
                    ++Rev;
                }
                classes = Refusal == null ? new byte[] { 0, 1, 1, TerrainOverlay.NoData } : null;
                width = height = Refusal == null ? 2 : 0;
                terrain = Refusal == null ? 77UL : 0;
                return Refusal;
            }

            public ulong Revision(MapOverlay overlay) => Rev;
        }

        private sealed class FakeOverlayDisplay : IMapOverlayDisplay
        {
            public ulong Shown;
            public TerrainOverlayClass[] Legend;
            public byte[] Classes;

            public string Show(ulong terrain, byte[] classes, int width, int height, TerrainOverlayClass[] legend)
            {
                Shown = terrain;
                Classes = classes;
                Legend = legend;
                return null;
            }

            public void Hide(ulong terrain)
            {
                if (terrain == Shown)
                    Shown = 0;
            }

            public bool Lose;
            public bool IsShown(ulong terrain) => !Lose && terrain != 0 && terrain == Shown;
        }

        // The Built tab: each building's lifecycle as glyph and words, never colour alone, and the
        // last refusal on that building's own row (#1754 owner comment, 2026-12-09).
        private static void CheckBuiltRows()
        {
            var records = new[] { new BuildingRecord(41, "Hut", 25_000, new Vector3(0), new Vector3(1)),
                                   new BuildingRecord(42, "Restaurant", 160_000, new Vector3(0), new Vector3(1)) };
            var refusals = new Dictionary<ulong, string> { [42] = "The building has not finished its test run." };
            BuildMenuRow[] rows = BuildMenuModel.Built(records, null, refusals);
            Require(rows.Length == 2 && Array.TrueForAll(rows, r => r.Glyph.Length > 0 && r.Detail.Length > 0),
                    "every built row carries a glyph and its lifecycle in words");
            Require(rows[0].Reason == "Paid 250" && rows[1].Reason == "Refused: The building has not finished its test run.",
                    "the refusal shows on the building it concerned, and only there");
            refusals[41] = "Funds cannot cover it.";
            rows = BuildMenuModel.Built(records, null, refusals);
            Require(rows[0].Reason == "Refused: Funds cannot cover it." && rows[1].Reason == "Refused: The building has not finished its test run.",
                    "a refusal about another building keeps the first one's: each building keeps its own");
            Require(KestrelBuildDock.PagesFor(0) == 1 && KestrelBuildDock.PagesFor(KestrelBuildDock.NoteLines) == 1 &&
                        KestrelBuildDock.PagesFor(KestrelBuildDock.NoteLines + 1) == 2,
                    "notes page at NoteLines lines, at least one page");
            var lines = new List<string>();
            for (int i = 0; i < 30; ++i)
                lines.Add("line " + i);
            Require(KestrelBuildDock.NotesPage(lines, 2).Count == 30 - 2 * KestrelBuildDock.NoteLines &&
                        KestrelBuildDock.NotesPage(lines, 2)[0] == "line " + 2 * KestrelBuildDock.NoteLines,
                    "the last page holds the rest: every note stays reachable");
        }

        // The Guests overlay's numbers follow the queue while its picture stands still: the notes
        // are read again, and nothing is built or drawn for them (#1861).
        private static void CheckLiveNotes()
        {
            var source = new FakeOverlaySource();
            var control = new MapOverlayControl(source, new FakeOverlayDisplay());
            control.Set(MapOverlay.Guests);
            int version = control.Version, fields = source.Fields;
            for (int i = 0; i < 4; ++i)
                control.Update(0.5f);
            Require(control.Version == version && source.Fields == fields, "the same notes redraw nothing");
            source.Queue = "Lift #1: 121 waiting, 14 min.";
            for (int i = 0; i < 4; ++i)
                control.Update(0.5f);
            Require(control.Version == version + 1 && source.Fields == fields && control.Description.Notes[0] == source.Queue &&
                        control.Active == MapOverlay.Guests,
                    "a longer queue changes the notes and builds no new picture");
            control.Set(MapOverlay.Guests);
            fields = source.Fields;
            ++source.Rev;
            for (float t = 0; t < MapOverlayControl.GuestsPictureSeconds - 1; t += 0.5f)
                control.Update(0.5f);
            Require(source.Fields == fields, "a crowd's picture is not redrawn every second");
            for (int i = 0; i < 4; ++i)
                control.Update(0.5f);
            Require(source.Fields == fields + 1, "a new class redraws it after a few seconds, once");
        }

        // Overlays are presentation: the module only describes and builds one (read-only getters),
        // and the engine's TerrainOverlay draws it.
        private static void CheckOverlayControl()
        {
            OverlayDescription parsed = OverlayDescription.Parse(
                "Run difficulty\n0\tsolid\t0.100 0.350 0.850\tBlue: as advertised\n4\tdots\t1 0.15 0.55\tInvalid: see the run's reasons\n--\n" +
                "Panorama: advertised Blue, assessed Red. Advertised easier than it is: guests expect an easier run.\nWidth not checked");
            Require(parsed.Title == "Run difficulty" && parsed.Legend.Length == 2 && parsed.Legend[1].Pattern == "dots" &&
                    parsed.Legend[1].Kind == TerrainOverlayPattern.Dots && parsed.Legend[1].Icon == "dots" && parsed.Legend[0].Icon == "" &&
                    Math.Abs(parsed.Legend[0].Color.Z - 0.85f) < 1e-4f && parsed.Notes.Length == 2 &&
                    parsed.Notes[0].StartsWith("Panorama: advertised Blue, assessed Red"),
                    "the legend keeps pattern, colour and label; the notes keep each run's reasons");

            OverlayDescription escaped = OverlayDescription.Parse("T\n0\tsolid\t0 0 1\tA\\tB\n1\tdots\t1 0 0\tC\n--\nx\\ny");
            Require(escaped.Legend.Length == 2 && escaped.Legend[0].Label == "A\tB" && escaped.Legend[1].Label == "C" &&
                    escaped.Notes.Length == 1 && escaped.Notes[0] == "x\ny",
                    "a tab or line break inside a label or note stays inside it, and every class keeps its row");

            var wrapped = OverlayDescription.Wrap("Couloir: advertised Red, assessed Red. Invalid: the gradient is too steep", 24);
            Require(wrapped.TrueForAll(l => l.Length <= 24) && string.Join(" ", wrapped) ==
                        "Couloir: advertised Red, assessed Red. Invalid: the gradient is too steep",
                    "legend notes wrap at spaces without losing a word");
            var broken = OverlayDescription.Wrap(string.Join("\n", Enumerable.Repeat("A", 30)), 68);
            Require(broken.Count == 30 && broken.TrueForAll(l => l == "A"),
                    "a line break inside a note ends a line, so each entry is one rendered line and the pages count it");

            var source = new FakeOverlaySource();
            var display = new FakeOverlayDisplay();
            var control = new MapOverlayControl(source, display);
            control.Toggle(MapOverlay.Slope);
            Require(control.Active == MapOverlay.Slope && display.Shown == 77 && control.Description.Title == "Slope" &&
                    display.Legend.Length == 2 && display.Legend[1].Pattern == TerrainOverlayPattern.Dots && display.Classes.Length == 4,
                    "the Slope button draws the module's field with the legend's colours and patterns on its terrain");
            control.Toggle(MapOverlay.Slope);
            Require(display.Shown == 0 && control.Active == MapOverlay.None, "pressing it again hides it");
            control.Set(MapOverlay.RunDifficulty);
            int version = control.Version, fields = source.Fields;
            control.Update(0.5f);
            control.Update(0.6f);
            Require(control.Version == version && source.Fields == fields, "no rebuild while nothing changed");
            ++source.Rev;
            control.Update(1.1f);
            Require(control.Version == version + 1 && source.Fields == fields + 1 && control.Active == MapOverlay.RunDifficulty,
                    "a changed run network rebuilds and redraws the overlay");
            source.Refusal = "The construction parcel has no terrain.";
            control.Set(MapOverlay.Slope);
            Require(control.Active == MapOverlay.None && control.Problem == source.Refusal && display.Shown == 0 &&
                        control.Description.Legend.Length == 0,
                    "an overlay the module cannot build says why, lists no classes and leaves none showing");
            control.Toggle(MapOverlay.Slope);
            Require(control.Problem == null && control.Requested == MapOverlay.None && source.Fields == fields + 2,
                    "pressing the button again dismisses the reason instead of retrying");

            // Accepted, then never placed at the drain: the control says so instead of
            // showing a legend for an overlay that is not on the map.
            source.Refusal = null;
            control.Set(MapOverlay.Slope);
            control.Update(0.0f);
            Require(control.Active == MapOverlay.Slope && control.Problem == null, "an overlay placed at the drain stays on");
            control.Update(0.0f);
            Require(control.Active == MapOverlay.Slope, "a placed overlay is confirmed, not dropped");
            display.Lose = true;
            control.Set(MapOverlay.RunDifficulty);
            control.Update(0.0f);
            control.Update(0.0f);
            Require(control.Active == MapOverlay.None && control.Problem != null && control.Requested == MapOverlay.RunDifficulty &&
                        control.Description.Legend.Length == 0,
                    "an overlay that never reached the map is reported, with no legend rows");
            display.Lose = false;

            // The state changes while the field is being built: the shown revision is the one
            // read before the build, so the next poll sees the change and redraws.
            source.ChangeWhileBuilding = true;
            control.Set(MapOverlay.Slope);
            int built = source.Fields;
            control.Update(0.0f);
            control.Update(0.0f);
            control.Update(1.1f);
            Require(source.Fields == built + 1, "a change during the build redraws the overlay at the next poll");
        }

        // Geometry only: economy is the module's refusal reason, never a fit.
        private static void CheckFootprintFit()
        {
            var footprint = new BuildFootprint(new Vector2(0, 0), new Vector2(5, 5));
            Func<Vector2, Vector3?> flat = _ => new Vector3(0, 1, 0);
            Func<Vector2, Vector3?> steep = p => p.X > 0 ? new Vector3(0.7f, 0.7f, 0) : new Vector3(0, 1, 0);
            Func<Vector2, Vector3?> hole = p => p.Y > 0 ? (Vector3?)null : new Vector3(0, 1, 0);
            const float minimumUpDot = 0.95f;
            Require(footprint.Check(flat, minimumUpDot) == FootprintFit.Fits, "flat ground fits");
            Require(footprint.Check(steep, minimumUpDot) == FootprintFit.TooSteep, "a steep corner is too steep");
            Require(footprint.Check(hole, minimumUpDot) == FootprintFit.NoGround, "a corner off the terrain has no ground");
            var neighbour = new BuildFootprint(new Vector2(9, 0), new Vector2(5, 5));
            var clear = new BuildFootprint(new Vector2(10, 0), new Vector2(5, 5));
            Require(footprint.Check(flat, minimumUpDot, neighbour) == FootprintFit.Occupied, "an overlap is occupied");
            Require(footprint.Check(flat, minimumUpDot, clear) == FootprintFit.Fits, "touching edges do not overlap");
            Require(Enum.GetNames(typeof(FootprintFit)).Length == 4 && !Enum.IsDefined(typeof(FootprintFit), "Unaffordable"),
                    "the fit enum carries no economy");
        }

        // The module test calls these with an active scene and the real content.
        public static void CheckTrailText()
        {
            string input = Input.GetTypedText();
            Require(input == "baa\u00e9\bB\r", "ordered native character and editing events cross the managed binding once");
            Require(TrailTool.ApplyNameInput("", input, out char finish) == "baaB" && finish == '\r',
                    "the managed field consumes the events in order");
            var sketch = new TrailTool();
            sketch.Start();
            sketch.Place(new Vector3(30, 0, 100), 0, false);
            sketch.Place(new Vector3(130, 0, 100), 0, false);
            var request = new BuildRequest(id => CommandStatus.Refused, id => "Payment failed");
            Require(sketch.WantsKeyboard, "F2 owns the tick before the HUD can process shortcuts");
            Require(sketch.Update(null, false, true, request) == "baaB" && !sketch.Naming && !request.IsPending,
                    "F2 consumes the first batch and Enter confirms only the name");
            Require(sketch.WantsKeyboard, "the F2 batch still owns the tick after Enter closes the field");
            request.Track(new CommandReceipt(7, null), "Bought");
            sketch.TrackSubmission(request);
            Require(request.Poll(), "the submitted request finished");
            sketch.Outcome(request);
            sketch.RefreshQuote();
            Require(sketch.Refusal == "Payment failed", "refreshing the price preserves a payment refusal");
            sketch.Resize(2);
            sketch.RefreshQuote();
            Require(sketch.Refusal == null, "an edited sketch gets its own fresh verdict");
            sketch.Place(new Vector3(230, 0, 100), 0, false);
            sketch.Place(new Vector3(230.01f, 0, 100), 0, false);
            sketch.RefreshQuote();
            Require(sketch.Refusal == null, $"a point clicked twice is one point: {sketch.Refusal}");
            sketch.Delete();
            sketch.Delete();
            sketch.Place(new Vector3(130, 0, 400), 0, false);
            sketch.RefreshQuote();
            Require(sketch.BadSection > 0 && sketch.Refusal != null && sketch.Card != null &&
                    !sketch.Card.Contains(sketch.Refusal) && sketch.Card.Contains("steepest") && sketch.CardPlace.HasValue,
                    "the hover card keeps length and steepness without repeating the refusal reason");
            Require(!sketch.CanBuild && sketch.BuildBlockedReason == sketch.Refusal,
                    "Build is disabled with the refusal reason beside it when the piste cannot be built");
        }

        private static TrailTool s_NamingSketch;
        private static TrailTool s_HeldSketch;
        private static BuildRequest s_HeldRequest;
        private static ulong s_HeldInitialRating;

        // Two ticks: F2 opens the field over the viewport, then the pointer
        // leaves it while the name is typed and confirmed.
        public static void OpenTrailName()
        {
            s_NamingSketch = new TrailTool();
            s_NamingSketch.Start();
            var request = new BuildRequest(id => CommandStatus.Queued, id => null);
            s_NamingSketch.Update(null, false, true, request);
            Require(s_NamingSketch.Naming, "F2 over the viewport opens the name field");
        }

        public static void FinishTrailNameOffViewport()
        {
            var request = new BuildRequest(id => CommandStatus.Queued, id => null);
            string status = s_NamingSketch.Update(null, false, false, request);
            Require(!s_NamingSketch.Naming && status == "Ridge",
                    $"an open name field consumes text and Enter off the viewport, got '{status}'");
            s_NamingSketch.Cancel();
            s_NamingSketch = null;
        }

        // PR #2034 review: holding R while closing the name field must not
        // cycle the advertised rating on the first post-naming tick.
        public static void BeginTrailHoldRThroughNaming()
        {
            s_HeldSketch?.Cancel();
            s_HeldSketch = new TrailTool();
            s_HeldSketch.Start();
            s_HeldInitialRating = s_HeldSketch.Rating;
            s_HeldRequest = new BuildRequest();
            s_HeldSketch.Update(null, false, true, s_HeldRequest);
            Require(s_HeldSketch.Naming, "F2 opens the name field before R is held");
        }

        public static void CloseTrailNamingWhileHoldingR()
        {
            string status = s_HeldSketch.Update(null, false, true, s_HeldRequest);
            Require(!s_HeldSketch.Naming && status == "Ridge",
                    $"Enter closes the name field while R is held, got '{status}'");
        }

        public static void VerifyTrailHeldRDidNotCycleRating()
        {
            s_HeldSketch.Update(null, false, true, s_HeldRequest);
            Require(s_HeldSketch.Rating == s_HeldInitialRating,
                    "holding R across naming close must not change the advertised rating");
        }

        public static void ReleaseTrailHeldR()
        {
            s_HeldSketch.Update(null, false, true, s_HeldRequest);
            Require(s_HeldSketch.Rating == s_HeldInitialRating,
                    "releasing R does not change the advertised rating");
        }

        public static void VerifyTrailFreshRPressCyclesRating()
        {
            s_HeldSketch.Update(null, false, true, s_HeldRequest);
            Require(s_HeldSketch.Rating != s_HeldInitialRating,
                    "a fresh R press after releasing R cycles the advertised rating");
            s_HeldSketch.Cancel();
            s_HeldSketch = null;
            s_HeldRequest = null;
        }

        // PR #2034 review: holding Enter outside the viewport and moving the
        // pointer back in must not submit Kestrel.BuildTrail.
        public static void BeginTrailHoldEnterOutsideViewport()
        {
            s_HeldSketch?.Cancel();
            s_HeldSketch = new TrailTool();
            s_HeldSketch.Start();
            s_HeldSketch.Place(new Vector3(30, 0, 100), 0, false);
            s_HeldSketch.Place(new Vector3(130, 0, 100), 0, false);
            s_HeldRequest = new BuildRequest();
            s_HeldSketch.Update(null, false, false, s_HeldRequest);
            Require(!s_HeldRequest.IsPending, "holding Enter outside the viewport does not build");
        }

        public static void VerifyTrailHeldEnterAcrossViewportReentryDoesNotBuild()
        {
            s_HeldSketch.Update(null, false, true, s_HeldRequest);
            Require(!s_HeldRequest.IsPending,
                    "re-entering the viewport while still holding Enter must not submit BuildTrail");
        }

        public static void ReleaseTrailHeldEnter()
        {
            s_HeldSketch.Update(null, false, true, s_HeldRequest);
            Require(!s_HeldRequest.IsPending, "releasing Enter does not submit BuildTrail");
        }

        public static void VerifyTrailFreshEnterTapBuilds()
        {
            s_HeldSketch.Update(null, false, true, s_HeldRequest);
            Require(s_HeldRequest.IsPending,
                    "a fresh Enter tap after releasing Enter submits BuildTrail");
            s_HeldSketch.Cancel();
            s_HeldSketch = null;
            s_HeldRequest = null;
        }

        public static void SubmitTrail()
        {
            var sketch = new TrailTool();
            sketch.Place(new Vector3(30, 0, 100), 0, false);
            sketch.Place(new Vector3(130, 0, 100), 0, false);
            sketch.Resize(2);
            var command = sketch.Payload(GameContent.GetReference("kestrel.work.trail"), GameContent.GetReference("kestrel.piste_rule.eu_red"));
            var sign = SignTool.Payload(SignTool.Action.Move, 7, new Vector3(1.234f, 9, -5.678f));
            Require(System.Runtime.InteropServices.Marshal.SizeOf<SignTool.Command>() == 24 && sign.Sign == 7 && sign.X == 123 && sign.Z == -568,
                    "The sign tool's command is not the native SignCommand.");
            string refusal = TrailTool.Quote(ref command, out string assessed);
            Require(refusal == null && command.Cost == 30000 && assessed.StartsWith("Blue"), refusal ?? "unexpected trail price or rating");
            var receipt = GameCommands.Submit("Kestrel.BuildTrail", command);
            Require(receipt.Accepted && GameCommands.GetStatus(receipt.Id) == CommandStatus.Queued, receipt.Reason ?? "trail was not queued");
        }

        public static void CheckTrailView()
        {
            var point = new Vector3(132, 0, 103);
            Require(InternalCalls.Trail_GetSnap(ref point) != 0 && Math.Abs(point.X - 130) < 0.001f && Math.Abs(point.Z - 100) < 0.001f,
                    "the endpoint is available to the next sketch");
            Require(InternalCalls.Trail_GetNames().Last() == "New piste", "the menu shows the name chosen by the author");
            var tools = ResearchAvailability.CreateBuildTools(new ResearchAvailability());
            tools.Load();
            var view = new ConstructionView();
            view.Refresh(tools);
            Require(view.IsNamedTrail(view.Records().Last().Id) && !view.IsNamedTrail(view.Records().First().Id),
                    "only the named trail uses the Built row for selection");
            var resort = new NativeResort();
            resort.Refresh();
            ulong id = view.Records().Last().Id;
            var sketch = new TrailTool();
            Require(sketch.Edit(id), "load the named piste as an editable sketch");
            sketch.Insert(1, new Vector3(80, 0, 100), 0, 1400);
            var edit = sketch.Payload(GameContent.GetReference("kestrel.work.trail"), sketch.Rating);
            Require(edit.Edit == id && edit.Count == 3 && edit.Points[2] == 8000 && edit.Points[4] == 13000,
                    "inserting after the first point keeps the endpoint");
            sketch.Place(new Vector3(81, 0, 100), 0, true);
            sketch.Delete();
            edit = sketch.Payload(edit.Work, edit.Advertised);
            Require(edit.Count == 2 && TrailTool.Quote(ref edit, out _) == null, "removing the moved point restores a valid quote");
            var request = new BuildRequest(_ => CommandStatus.Refused, _ => "Payment failed");
            request.Track(new CommandReceipt(7, null), "Edited");
            sketch.TrackSubmission(request);
            Require(sketch.SubmittedSubject == id && request.Poll(), "a delayed edit outcome belongs to the edited piste");
            sketch.Outcome(request);
            Require(sketch.Refusal == "Payment failed", "the edited piste keeps the execution refusal");
            PisteShape shape = PisteShape.Read(id);
            Require(shape != null && shape.Length > 0 && shape.Widest > 0 && shape.Signed.Length > 0 && shape.Measured.Length > 0 && shape.Heights[0] >= shape.Heights[PisteShape.Points - 1] - 0.5f,
                    "the selected piste has its facts from the network");
            Require(resort.FindBuilding(id)?.Name == "New piste" && resort.FindBuilding(id).BuildCost == 30_000 && PisteSurface.Read(id) != null && PisteShape.Read(id + 1000) == null,
                    "and its price and name from its record");

            // #2287 item 1: double-click on the last point builds, and the status line no longer says "Enter builds it".
            var dc = new TrailTool();
            dc.Start();
            var dcReq = new BuildRequest(r => CommandStatus.Queued, r => null);
            dc.Update(new Vector3(30, 0, 160), true, true, dcReq, 0.016f);
            Require(!dc.CanBuild && dc.BuildBlockedReason != null && !dcReq.IsPending, "one point cannot be built and says why");
            dc.Update(new Vector3(30, 0, 160), false, true, dcReq, 0.016f);
            dc.Update(new Vector3(30, 0, 160), true, true, dcReq, 0.05f);
            Require(!dcReq.IsPending, "double-clicking a single point does not build");
            dc.Update(new Vector3(30, 0, 160), false, true, dcReq, 0.016f);
            string twoPt = dc.Update(new Vector3(130, 0, 160), true, true, dcReq, 0.5f);
            Require(dc.CanBuild && !twoPt.Contains("Enter builds it") && !dcReq.IsPending,
                    $"placing the second point enables Build and replaces 'Enter builds it': {twoPt}");
            // #2287 item 3: fitted piste exposes edge grips separated by its full width in metres.
            Require(dc.TryGetWidthGrips(out Vector3 gLeft, out Vector3 gRight), "fitted piste exposes two edge grips on the selected point");
            float span = TrailDrawing.Distance(gLeft, gRight);
            Require(Math.Abs(span - dc.SelectedWidthCm / 100.0f) < 0.5f, $"edge grips span the piste width ({span} m vs {dc.SelectedWidthCm / 100.0f} m)");
            dc.Update(new Vector3(130, 0, 160), false, true, dcReq, 0.016f);
            // Clicking a width grip never adds a point.
            int countBeforeGrip = dc.Count;
            dc.Update(gRight, true, true, dcReq, 0.5f);
            Require(dc.Count == countBeforeGrip && !dcReq.IsPending, "clicking a width grip does not add a point");
            dc.Update(gRight, false, true, dcReq, 0.016f);
            // Slow second click (> DoubleClickSeconds) only selects the last point.
            dc.Update(new Vector3(130, 0, 160), true, true, dcReq, TrailTool.DoubleClickSeconds + 0.1f);
            Require(!dcReq.IsPending && dc.Count == countBeforeGrip, "a slow click on the last point does not build or add a point");
            dc.Update(new Vector3(130, 0, 160), false, true, dcReq, 0.016f);
            // Fast second click (<= DoubleClickSeconds) on the last point builds without adding a point.
            dc.Update(new Vector3(130, 0, 160), true, true, dcReq, 0.1f);
            Require(dcReq.IsPending && dc.Count == countBeforeGrip, "double-clicking the last point submits BuildTrail without adding a point");
            dc.Cancel();
            Require(!dc.Active && dc.Count == 0 && !dc.LastPoint.HasValue && !dc.CanBuild, "cancelling clears the tool and its sign state");
        }

        public static void SubmitHut()
        {
            BuildingDefinition hut = BuildingCatalog.Load(out string problem).Single(building => building.Id == "kestrel.building.hut");
            Require(problem == null, problem);
            var site = new Vector3(30, 0, 30);
            ConstructionCommands.BuildingQuote quote = ConstructionCommands.QuoteBuilding(hut, site);
            Require(quote.Refusal == null && Math.Abs(quote.CenterY - 2) < 0.001f,
                    quote.Refusal ?? "the native preview quotes the valid hut site at its authoritative height");
            Require(quote.Cost == hut.Cost && quote.Earthworks == 0 && ConstructionCommands.PriceText(quote.Cost, quote.Earthworks) == "Cost 250",
                    "level ground adds nothing to the price");
            Require(ConstructionCommands.PriceText(37_000, 12_000) == "Cost 370 (earthworks 120)", "earthworks are named beside the whole price");
            Require(ConstructionCommands.PriceText(37_000, 12_000, 7_200) == "Cost 370 (earthworks 120, clearing 72)" &&
                        ConstructionCommands.PriceText(37_000, 0, 7_200) == "Cost 370 (clearing 72)",
                    "and so is the forest cleared at a lift's stations");
            Require(InternalCalls.Construction_GetPreviewPad(0, out Vector3 pad, out Vector2 padSize, out float heading) && Math.Abs(pad.Y) < 0.001f &&
                        padSize.X >= 9 && padSize.Y >= 9 && Math.Abs(heading) < 0.001f && !InternalCalls.Construction_GetPreviewPad(1, out _, out _, out _),
                    "the preview outlines one pad, the hut and its margin");
            string refusal = ConstructionCommands.QuoteBuilding(hut, new Vector3(-30, 0, -30)).Refusal;
            Require(refusal != null && refusal.Contains("over the edge"), "the native preview refuses a footprint outside the parcel");
            CommandReceipt receipt = ConstructionCommands.Place(hut, site, quote);
            Require(receipt.Accepted && GameCommands.GetStatus(receipt.Id) == CommandStatus.Queued, receipt.Reason ?? "placement was not queued");
        }

        // The module test grades the ground around (60, 30) first. The tool's quote names that
        // grading; the placement sends it as Uses, and the module refuses the same placement
        // without it (#1990): the dependency check runs on the game's own path.
        public static void SubmitHutOnGrading()
        {
            BuildingDefinition hut = BuildingCatalog.Load(out string problem).Single(building => building.Id == "kestrel.building.hut");
            Require(problem == null, problem);
            var site = new Vector3(60, 0, 30);
            ConstructionCommands.BuildingQuote quote = ConstructionCommands.QuoteBuilding(hut, site);
            Require(quote.Refusal == null && quote.Uses.TerrainSource != 0 && quote.Uses.ForestSource == 0 && quote.Uses.Support == 0,
                    quote.Refusal ?? "the native quote names the grading under the footprint");
            CommandReceipt bare = ConstructionCommands.Place(hut, site, new ConstructionCommands.BuildingQuote { Cost = quote.Cost });
            Require(!bare.Accepted && bare.Reason != null && bare.Reason.Contains("must name that grading"),
                    bare.Reason ?? "a placement that leaves its grading out was accepted");
            CommandReceipt receipt = ConstructionCommands.Place(hut, site, quote);
            Require(receipt.Accepted && GameCommands.GetStatus(receipt.Id) == CommandStatus.Queued, receipt.Reason ?? "placement was not queued");
        }

        // The lift tool (#1741) on the module test's flat parcel with every 1950s lift
        // researched: the native quote prices and engineers a T-bar line and refuses one
        // that leaves the parcel, the preview's supports are readable for the stand-in
        // drawing, and two clicks submit Kestrel.BuildLift. The module builds it at the
        // next command point; the tool writes no state.
        public static void SubmitLift()
        {
            var tool = new LiftTool(new ResearchAvailability());
            Require(Array.Exists(tool.Types, type => type.Id == "kestrel.lift.rope_tow") && tool.Types[0].Id == "kestrel.lift.rope_tow",
                    "the lift tool offers the researched lift types, cheapest first");
            Require(tool.Select("kestrel.lift.t_bar") && tool.IsActive, "the T-bar can be selected");
            ulong tBar = tool.Selected.Reference;

            string refusal = InternalCalls.Construction_GetLiftQuote(tBar, 60, 20, 60, 220, 0, 0, 0, 0, 0, 0, out long cost, out long earthworks, out long clearing, out float clearedArea, out float halfWidth,
                                                                     out float length, out float rise, out int capacity, out int towers,
                                                                     out float least, out int kind, out _, out _);
            Require(refusal == null, refusal ?? "");
            Require(cost > 0 && Math.Abs(length - 200) < 0.01f && Math.Abs(rise) < 0.01f && towers == 2 && capacity > 0 && kind == 0 &&
                        halfWidth >= 3 && least >= 4,
                    $"the native quote engineers the T-bar: {length} m, {towers} towers, {capacity}/h, {least} m clearance, cost {cost}");
            int supports = 0;
            while (InternalCalls.Construction_GetLiftPreviewSupport(supports, out Vector3 pivot, out float height, out float heading))
            {
                Require(Math.Abs(pivot.X - 60) < 0.01f && height > 0 && Math.Abs(heading) < 0.001f, "a preview support stands on the line, facing up it");
                ++supports;
            }
            Require(supports == towers + 2, "the preview lists both stations and every tower");

            Require(clearing > 0 && clearedArea > 0 && clearing < cost, $"the price includes the forest cleared: {clearing} of {cost} ({clearedArea} m2)");
            Require(earthworks == 0 && InternalCalls.Construction_GetPreviewPad(1, out _, out _, out _) &&
                        !InternalCalls.Construction_GetPreviewPad(2, out _, out _, out _),
                    "both stations have a pad, and level ground costs nothing");
            refusal = InternalCalls.Construction_GetLiftQuote(tBar, 60, 20, 60, 400, 0, 0, 0, 0, 0, 0, out _, out _, out _, out _, out _, out _, out _, out _, out _,
                                                              out _, out _, out _, out _);
            Require(refusal != null && refusal.Contains("over the edge"), refusal ?? "a line off the parcel was accepted");

            // Two clicks: the bottom station, then the top station, which builds. A click on a line the
            // module refuses sends nothing and says why, with the refusal's kind.
            Vector3 origin = ConstructionCommands.WorldOrigin;
            tool.Update(new Vector3(60, 0, 20), origin, true, false, false, out CommandReceipt? none, out _);
            Require(!none.HasValue, "the first click places the bottom station only");

            // Fine-tuning: Shift+click fixes the top, Shift+clicks pin towers, Backspace takes back the
            // latest pin first (not the farthest), then the fixed top.
            tool.Update(new Vector3(60, 0, 220), origin, true, true, false, out _, out _);
            tool.Update(new Vector3(60, 0, 140), origin, true, true, false, out _, out _); // 120 m along
            tool.Update(new Vector3(60, 0, 70), origin, true, true, false, out _, out _);  // 50 m along
            Require(tool.Pins.Count == 2 && Math.Abs(tool.Pins[0] - 50) < 0.01f && Math.Abs(tool.Pins[1] - 120) < 0.01f,
                    "pins are kept in order along the line");
            tool.StepBack();
            Require(tool.Pins.Count == 1 && Math.Abs(tool.Pins[0] - 120) < 0.01f, "Backspace takes back the latest pin, the one at 50 m");
            tool.StepBack();
            tool.StepBack(); // the fixed top station
            Require(tool.Pins.Count == 0, "both pins are taken back");

            // The preview comes back after the cursor leaves the terrain and returns to the same point.
            tool.Update(new Vector3(60, 0, 220), origin, false, false, false, out _, out _);
            Require(tool.PreviewBoxes > 0 && tool.PadBoxes == 16, "the preview draws the line and the level ground of both stations");
            tool.Update(null, origin, false, false, false, out _, out _);
            Require(tool.PreviewBoxes == 0, "off the terrain the preview is hidden");
            tool.Update(new Vector3(60, 0, 220), origin, false, false, false, out _, out _);
            Require(tool.PreviewBoxes > 0, "back on the same point, the preview is drawn again at once");
            string invalid = tool.Update(new Vector3(60, 0, 400), origin, true, false, false, out CommandReceipt? refused, out _);
            Require(!refused.HasValue && invalid.Contains("over the edge"),
                    $"a click on an invalid line submits nothing and shows the reason: {invalid}");
            string status = tool.Update(new Vector3(60, 0, 220), origin, true, false, false, out CommandReceipt? receipt, out string completion);
            Require(receipt.HasValue && receipt.Value.Accepted && GameCommands.GetStatus(receipt.Value.Id) == CommandStatus.Queued,
                    receipt.HasValue ? receipt.Value.Reason ?? status : status);
            Require(completion != null && completion.StartsWith("T-bar built"), completion ?? "no completion message");
            tool.Cancel();
        }

        public static void CheckHut()
        {
            BuildingDefinition[] definitions = BuildingCatalog.Load(out string problem);
            Require(problem == null, problem);
            BuildingDefinition office = definitions.Single(building => building.Id == "kestrel.building.ticket_office");
            Require(office.Cost == 45_000 && KestrelMoney.FormatMoney(office.Cost) == "450", "the authored ticket office price is displayed in whole units");
            ulong revision = GameContent.Revision;
            var catalog = new BuildToolCatalog(() => revision, () => (definitions, null));
            catalog.Load();
            var view = new ConstructionView();
            view.Refresh(catalog);
            BuildingRecord record = view.Records().Single();
            var resort = new NativeResort();
            resort.Refresh();
            Require(record.Name == "Hut" && record.Cost == 25_000 && resort.Money == 975_000 && view.Undo == 1 && view.Undoable == 1,
                    "managed building view and HUD cash must reflect the applied ledger transaction");
            Require(HudFormat.Indicators(resort, HudIndicators.Money) == "Funds 9,750", "HUD funds agree with the ledger cash column");
            IBuildingView hut = resort.FindBuilding(record.Id);
            Require(hut != null && hut.Lifecycle == BuildingLifecycle.Open && hut.Closures == BuildingClosures.None,
                    "the HUD reads the hut's native lifecycle: built and opened by itself");
            Require(hut != null && hut.Built is ResortDate built && HudFormat.Date(built) == HudFormat.Date(resort.Date),
                    $"the HUD's build date is the native BuiltAt on the clock's calendar: {(hut?.Built is ResortDate b ? HudFormat.Date(b) : "none")} vs {HudFormat.Date(resort.Date)}");
            // Research (#1752) through the menu's seam: the ski school needs a technology a new
            // world has not researched, so the tools and the menu leave it out and say why;
            // the hut needs none and stays.
            var research = new ResearchAvailability();
            Require(research.Revision != 0, "the running world has published its unlocks, so this checks research, not its absence");
            BuildToolCatalog tools = ResearchAvailability.CreateBuildTools(research);
            tools.Load();
            BuildMenuRow[] menu = BuildMenuModel.Buildings(tools, resort.Money);
            Require(research.LockedReason("kestrel.building.ski_school") != null &&
                        !Array.Exists(tools.Buildings, b => b.Id == "kestrel.building.ski_school") &&
                        !Array.Exists(menu, r => r.Id == "kestrel.building.ski_school") && !tools.Select("kestrel.building.ski_school"),
                    "a building research has not unlocked is hidden from the tools, the keys and the menu");
            Require(Array.Exists(menu, r => r.Id == "kestrel.building.hut"), "an ungated building stays in the menu");

            definitions = Array.Empty<BuildingDefinition>();
            ++revision;
            Require(catalog.RefreshIfStale(), "catalog must refresh after removing a definition");
            view.Refresh(catalog);
            BuildingRecord renamed = view.Records().Single();
            Require(renamed.Id == record.Id && renamed.Name == "Building" && renamed.Cost == record.Cost,
                    "the same built object uses the fallback label when its definition is removed");
        }
    }
}
