#pragma once

#include "Kestrel/Playtest/MenuTheme.h"

#include "OloEngine/Scene/Components.h"

// What the front end's screens are made of in a theme with a form (#2095): enamel signs, larch boards
// or paper. The HUD's forms are KestrelForm.cs; this is the part of them the menus use, with the same
// numbers, because the menus draw natively where no script runs. KestrelMenuThemeTest compares every
// part and paint below with the loaded C# assembly, so a change there must be made here too.
namespace Kestrel::Menu
{
    // KestrelForms' UiPart, by the same names.
    enum class Part : u8
    {
        Board,   // a window
        Title,   // the plate, gable or tape a window's title goes with
        Station, // a notice over everything
        Button,
        Tab,
        Disc, // a round button
        Card, // what holds a value: a field, a track
    };

    // KestrelForms' UiPaint, by the same names.
    enum class Paint : u8
    {
        Board,
        Title,
        Plain,
        Main, // the main action, and what is chosen
        Off,  // cannot be used now
    };

    // KestrelMaterials' textures, which the start scene and the pack hold.
    enum class Material : u8
    {
        None,
        WoodDark,
        WoodLight,
        Paper,
    };

    // The texture's asset handle; 0 for None. The asset registry has the same number for its file.
    [[nodiscard]] u64 HandleOf(Material material);
    // The file it was registered from, relative to the project.
    [[nodiscard]] std::string_view PathOf(Material material);
    // How wide one repeat is, in mockup pixels.
    inline constexpr f32 kMaterialTile = 700.0f;

    // A part cut and painted, in mockup pixels at 1920 x 1080 as the kit's units are.
    struct PartStyle
    {
        // The shape with its paint at rest. Its background is the material's average colour until the
        // kit binds the texture.
        OloEngine::UIPanelComponent Rest;
        glm::vec4 Hover{};
        glm::vec4 Pressed{};
        glm::vec4 Ink{};
        Material Texture = Material::None;
    };

    [[nodiscard]] inline bool HasForm(const Theme& theme)
    {
        return theme.Style != Form::Instrument;
    }

    // The font a part that is pressed is lettered in (KestrelForms.Lettering): one of the theme's three.
    // `on` is the main action, and what is chosen. Only for a theme with a form.
    [[nodiscard]] std::string_view LetteringOf(const Theme& theme, Part part, bool on);

    // The part in the theme's form. Only for a theme with one.
    [[nodiscard]] PartStyle StyleOf(const Theme& theme, Part part, Paint paint);
} // namespace Kestrel::Menu
